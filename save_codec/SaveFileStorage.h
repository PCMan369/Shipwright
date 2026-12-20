// TASK-004 Checkpoint 5: host-testable save-file validation, migration preparation and split-write planning.
// These helpers have no SaveManager, game-state, CVar, platform UI or gameplay dependencies.
#ifndef OOTSPLIT_SAVE_FILE_STORAGE_H
#define OOTSPLIT_SAVE_FILE_STORAGE_H

#include <filesystem>
#include <string>

#include "AtomicSaveFile.h"
#include "OwnershipCodec.h"

namespace ootsplit {

struct MigrationPreparation {
    bool prepared = false;
    bool backupCreated = false;
    std::string serialized;
    std::string detail;
};

// Validates a complete candidate BEFORE replacement. Vanilla candidates must also pass the same metadata
// extraction used by the startup scan. Non-vanilla legacy files retain their existing legacy behavior.
CommitResult WriteVerifiedSaveFileAtomically(const std::filesystem::path& path, const std::string& contents,
                                             bool expectedSplitFormat,
                                             WriteFailurePoint failurePoint = WriteFailurePoint::NONE);

bool RemoveSaveSidecars(const std::filesystem::path& mainPath);

// Conservative eligibility for migration. An absent fileType is accepted only when no non-empty
// randomizer or speedrun payload makes the legacy file ambiguous.
bool IsSupportedVanillaLegacyForMigration(const json& legacyBlock);

// Backup-first, non-destructive preparation. An existing backup is reusable when it is itself a valid
// vanilla legacy save; it is intentionally not required to equal a newer legacy snapshot after a prior
// split-stage failure. Existing backups are never overwritten.
MigrationPreparation PrepareLegacyMigration(const std::filesystem::path& mainPath, const json& legacySnapshot,
                                             const SplitParams& params, bool enabled,
                                             WriteFailurePoint backupFailurePoint = WriteFailurePoint::NONE);

// Isolated host-test writer for an already-split slot. It is deliberately not wired into normal runtime.
// A full save regenerates world/player from the latest legacy snapshot while retaining split identity and
// local/world-only metadata. A partial save updates legacy sibling sections while preserving world/player.
json BuildSplitSaveCandidateForHostTest(const json& existingSplit, const json& latestLegacySnapshot, bool fullSave,
                                        const SplitParams& params);

}  // namespace ootsplit

#endif
