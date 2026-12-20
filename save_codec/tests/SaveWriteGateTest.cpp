#ifdef NDEBUG
#undef NDEBUG // Keep assert-based test checks active in Release configurations.
#endif

#include "../SaveWriteGate.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

int main() {
    ootsplit::SaveWriteGate gate;

    // Admission captures a token and registers its work before a barrier can close admission.
    std::mutex workMutex;
    std::condition_variable workCondition;
    bool workerStarted = false;
    bool releaseWorker = false;
    bool workerFinished = false;
    ootsplit::SaveWriteGate::Token first;
    gate.Admit(0, [&](const auto& token) {
        first = token;
        std::thread([&, token] {
            assert(gate.IsCurrent(token));
            {
                std::lock_guard<std::mutex> lock(workMutex);
                workerStarted = true;
            }
            workCondition.notify_all();
            std::unique_lock<std::mutex> lock(workMutex);
            workCondition.wait(lock, [&] { return releaseWorker; });
            lock.unlock();
            gate.MarkCommitted(token);
            {
                std::lock_guard<std::mutex> doneLock(workMutex);
                workerFinished = true;
            }
            workCondition.notify_all();
        }).detach();
    });

    {
        std::unique_lock<std::mutex> lock(workMutex);
        assert(workCondition.wait_for(lock, 2s, [&] { return workerStarted; }));
    }

    std::promise<void> barrierAcquired;
    auto barrierAcquiredFuture = barrierAcquired.get_future();
    auto barrierFuture = std::async(std::launch::async, [&] {
        auto barrier = gate.BeginBarrier();
        barrierAcquired.set_value();
        return barrier;
    });
    assert(barrierAcquiredFuture.wait_for(2s) == std::future_status::ready);

    std::atomic<bool> lateAdmitted{false};
    auto lateFuture = std::async(std::launch::async, [&] {
        return gate.Admit(0, [&](const auto&) { lateAdmitted = true; });
    });
    assert(lateFuture.wait_for(30ms) == std::future_status::timeout);
    assert(!lateAdmitted.load());

    // A barrier does not hold the gate mutex while the owner drains the worker.
    {
        std::lock_guard<std::mutex> lock(workMutex);
        releaseWorker = true;
    }
    workCondition.notify_all();
    {
        std::unique_lock<std::mutex> lock(workMutex);
        assert(workCondition.wait_for(lock, 2s, [&] { return workerFinished; }));
    }
    auto barrier = barrierFuture.get();
    assert(barrier);
    assert(gate.HighestCommitted(0) == first.sequence);
    assert(!gate.IsCurrent(first));
    barrier.InvalidateSlot(0);
    assert(gate.Generation(0) == first.generation + 1);
    barrier.Release();

    const auto late = lateFuture.get();
    assert(lateAdmitted.load());
    assert(late.generation == first.generation + 1);
    assert(late.sequence > first.sequence);
    assert(gate.IsCurrent(late));
    gate.MarkCommitted(late);
    assert(!gate.IsCurrent(late));

    // A synchronous token created inside a barrier is later than all earlier admissions.
    {
        auto syncBarrier = gate.BeginBarrier();
        auto syncToken = syncBarrier.NextToken(1);
        assert(syncToken.sequence > late.sequence);
        syncBarrier.InvalidateSlot(1);
        assert(!gate.IsCurrent(syncToken));
    }


    // An in-progress admission must finish registering its request before a barrier can begin.
    std::promise<void> registrationEntered;
    std::promise<void> allowRegistrationToFinish;
    auto allowRegistrationFuture = allowRegistrationToFinish.get_future();
    ootsplit::SaveWriteGate::Token registeringToken;
    std::atomic<bool> registered{false};
    auto registrationEnteredFuture = registrationEntered.get_future();
    auto registeringFuture = std::async(std::launch::async, [&] {
        return gate.Admit(2, [&](const auto& token) {
            registeringToken = token;
            registrationEntered.set_value();
            allowRegistrationFuture.wait();
            registered = true; // represents queue registration before Admit releases its lock
        });
    });
    assert(registrationEnteredFuture.wait_for(2s) == std::future_status::ready);
    std::promise<void> secondBarrierAcquired;
    auto secondBarrierAcquiredFuture = secondBarrierAcquired.get_future();
    auto secondBarrierFuture = std::async(std::launch::async, [&] {
        auto secondBarrier = gate.BeginBarrier();
        secondBarrierAcquired.set_value();
        return secondBarrier;
    });
    assert(secondBarrierAcquiredFuture.wait_for(30ms) == std::future_status::timeout);
    assert(!registered.load());
    allowRegistrationToFinish.set_value();
    const auto registeredToken = registeringFuture.get();
    assert(registered.load());
    assert(registeredToken.sequence == registeringToken.sequence);
    assert(secondBarrierAcquiredFuture.wait_for(2s) == std::future_status::ready);
    auto secondBarrier = secondBarrierFuture.get();
    assert(secondBarrier);
    assert(gate.IsCurrent(registeredToken));
    secondBarrier.Release();

    // The highest committed sequence is the stale-request fence: once a later request commits,
    // an older token for the same slot must no longer be considered current.
    {
        ootsplit::SaveWriteGate sequenceGate;
        const auto older = sequenceGate.Admit(0, [](const auto&) {});
        const auto newer = sequenceGate.Admit(0, [](const auto&) {});
        assert(older.sequence < newer.sequence);
        assert(sequenceGate.IsCurrent(older));
        sequenceGate.MarkCommitted(newer);
        assert(sequenceGate.HighestCommitted(0) == newer.sequence);
        assert(!sequenceGate.IsCurrent(older));
        assert(!sequenceGate.IsCurrent(newer));
    }

    return 0;
}

