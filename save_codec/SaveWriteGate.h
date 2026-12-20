// TASK-004 Checkpoint 5: linearizable save-request admission and slot generations.
// This header is deliberately independent of the game and JSON libraries so the ordering rules can
// be exercised by host-only tests.
#ifndef OOTSPLIT_SAVE_WRITE_GATE_H
#define OOTSPLIT_SAVE_WRITE_GATE_H

#include <array>
#include <cassert>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace ootsplit {

class SaveWriteGate {
  public:
    static constexpr int kSlotCount = 3;

    struct Token {
        int slot = -1;
        std::uint64_t generation = 0;
        std::uint64_t sequence = 0;
    };

    class Barrier {
      public:
        Barrier() = default;
        explicit Barrier(SaveWriteGate* gate) : gate_(gate) {}
        Barrier(const Barrier&) = delete;
        Barrier& operator=(const Barrier&) = delete;
        Barrier(Barrier&& other) noexcept : gate_(other.gate_) { other.gate_ = nullptr; }
        Barrier& operator=(Barrier&& other) noexcept {
            if (this != &other) {
                Release();
                gate_ = other.gate_;
                other.gate_ = nullptr;
            }
            return *this;
        }
        ~Barrier() { Release(); }

        explicit operator bool() const { return gate_ != nullptr; }

        Token NextToken(int slot) {
            assert(gate_ != nullptr);
            return gate_->NextTokenUnderBarrier(slot);
        }

        void InvalidateSlot(int slot) {
            assert(gate_ != nullptr);
            gate_->InvalidateSlotUnderBarrier(slot);
        }

        void Release() {
            if (gate_ != nullptr) {
                gate_->EndBarrier();
                gate_ = nullptr;
            }
        }

      private:
        SaveWriteGate* gate_ = nullptr;
    };

    // The callback is invoked while admission is locked. It must capture the immutable request and
    // register/enqueue it before returning. This is the linearization point against BeginBarrier().
    // Lock order in SaveManager is gate mutex -> saveMtx during admission. Never call MarkCommitted
    // while saveMtx is held: MarkCommitted reacquires the gate mutex and would invert that order.
    template <typename RegisterFn> Token Admit(int slot, RegisterFn&& registerRequest) {
        ValidateSlot(slot);
        std::unique_lock<std::mutex> lock(mutex_);
        condition_.wait(lock, [this] { return !barrierActive_; });
        Token token{slot, generations_[slot], ++nextSequence_};
        std::forward<RegisterFn>(registerRequest)(token);
        return token;
    }

    // Closes admission before the caller drains its worker queue. The internal mutex is released
    // before returning, so workers can still validate tokens and complete while the caller waits.
    Barrier BeginBarrier() {
        std::unique_lock<std::mutex> lock(mutex_);
        condition_.wait(lock, [this] { return !barrierActive_; });
        barrierActive_ = true;
        return Barrier(this);
    }

    bool IsCurrent(const Token& token) const {
        if (token.slot < 0 || token.slot >= kSlotCount) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        return token.generation == generations_[token.slot] && token.sequence > committed_[token.slot];
    }

    void MarkCommitted(const Token& token) {
        ValidateSlot(token.slot);
        std::lock_guard<std::mutex> lock(mutex_);
        if (token.generation == generations_[token.slot] && token.sequence > committed_[token.slot]) {
            committed_[token.slot] = token.sequence;
        }
    }

    std::uint64_t Generation(int slot) const {
        ValidateSlot(slot);
        std::lock_guard<std::mutex> lock(mutex_);
        return generations_[slot];
    }

    std::uint64_t HighestCommitted(int slot) const {
        ValidateSlot(slot);
        std::lock_guard<std::mutex> lock(mutex_);
        return committed_[slot];
    }

  private:
    static void ValidateSlot(int slot) {
        if (slot < 0 || slot >= kSlotCount) throw std::out_of_range("save slot is out of range");
    }

    Token NextTokenUnderBarrier(int slot) {
        ValidateSlot(slot);
        std::lock_guard<std::mutex> lock(mutex_);
        assert(barrierActive_);
        return Token{slot, generations_[slot], ++nextSequence_};
    }

    void InvalidateSlotUnderBarrier(int slot) {
        ValidateSlot(slot);
        std::lock_guard<std::mutex> lock(mutex_);
        assert(barrierActive_);
        ++generations_[slot];
    }

    void EndBarrier() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            assert(barrierActive_);
            barrierActive_ = false;
        }
        condition_.notify_all();
    }

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    bool barrierActive_ = false;
    std::uint64_t nextSequence_ = 0;
    std::array<std::uint64_t, kSlotCount> generations_{};
    std::array<std::uint64_t, kSlotCount> committed_{};
};

}  // namespace ootsplit

#endif

