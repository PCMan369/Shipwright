// TASK-004 Checkpoint 4, Step 1: generic snapshot / restore-on-failure helper (plan s3, decision D1).
//
// Header-only, no game types. The game will instantiate it with Context = SaveContext (Step 3): the snapshot is taken
// BEFORE any step runs (before InitFile), and if any step throws, the live context is put back exactly as it was.
// Validation is NOT a step: it happens earlier, in the side-effect-free classifier, so only loader failures reach here.
#ifndef OOTSPLIT_STAGED_LOAD_H
#define OOTSPLIT_STAGED_LOAD_H

#include <exception>
#include <string>
#include <utility>

namespace ootsplit {

struct StagedLoadResult {
    bool ok = false;
    bool snapshotFailed = false;  // snapshotFn threw: no step ran, live is untouched
    int failedStep = -1;          // zero-based index of the step that threw; -1 when none
    bool restored = false;        // live was restored from the snapshot after a step failure
    bool restoreFailed = false;   // restoreFn itself threw: live state is unspecified; the caller must treat the slot as not loaded
    std::string error;            // what() of the first failure (steps / snapshot)
    std::string restoreError;     // what() of the restore failure
};

// steps: any iterable of callables `void(Ctx&)`. Steps run in order against `live`; the first throw stops the run.
// Success leaves `live` in the state the steps produced. Never lets an exception escape.
template <class Ctx, class SnapshotFn, class RestoreFn, class Steps>
StagedLoadResult StagedLoad(Ctx& live, SnapshotFn snapshotFn, RestoreFn restoreFn, const Steps& steps) {
    StagedLoadResult r;
    // The snapshot type is whatever snapshotFn returns (a copy of the context in practice).
    try {
        auto snap = snapshotFn(live);
        int i = 0;
        try {
            for (const auto& step : steps) {
                step(live);
                ++i;
            }
            r.ok = true;
            return r;
        } catch (const std::exception& e) {
            r.error = e.what();
        } catch (...) {
            r.error = "unknown exception";
        }
        r.failedStep = i;
        try {
            restoreFn(live, snap);
            r.restored = true;
        } catch (const std::exception& e) {
            r.restoreFailed = true;
            r.restoreError = e.what();
        } catch (...) {
            r.restoreFailed = true;
            r.restoreError = "unknown exception";
        }
        return r;
    } catch (const std::exception& e) {
        r.snapshotFailed = true;
        r.error = e.what();
    } catch (...) {
        r.snapshotFailed = true;
        r.error = "unknown exception";
    }
    return r;
}

}  // namespace ootsplit

#endif
