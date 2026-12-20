// TASK-004 Checkpoint 5: atomic save replacement result semantics.
// The helper reports an indeterminate result after replacement if a later durability/read-back
// step fails. It deliberately makes no power-loss guarantee for any platform.
#ifndef OOTSPLIT_ATOMIC_SAVE_FILE_H
#define OOTSPLIT_ATOMIC_SAVE_FILE_H

#include <filesystem>
#include <string>

namespace ootsplit {

enum class CommitOutcome { NOT_COMMITTED, COMMITTED, INDETERMINATE };

struct CommitResult {
    CommitOutcome outcome = CommitOutcome::NOT_COMMITTED;
    std::string detail;
    bool IsCommitted() const { return outcome == CommitOutcome::COMMITTED; }
};

enum class WriteFailurePoint {
    NONE,
    BEFORE_TEMP_WRITE,
    AFTER_TEMP_SYNC,
    BEFORE_REPLACE,
    AFTER_REPLACE,
    BEFORE_DIRECTORY_SYNC,
    BEFORE_READBACK,
    READBACK_MISMATCH,
};

CommitResult WriteFileAtomically(const std::filesystem::path& destination, const std::string& contents,
                                 WriteFailurePoint failurePoint = WriteFailurePoint::NONE);

}  // namespace ootsplit

#endif

