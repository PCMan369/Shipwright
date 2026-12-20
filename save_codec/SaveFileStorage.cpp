#include "SaveFileStorage.h"

#include "SlotClassifier.h"
#include "SlotMeta.h"

#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace ootsplit {
namespace {

std::filesystem::path SidecarPath(const std::filesystem::path& mainPath, const char* suffix) {
    std::filesystem::path sidecar = mainPath;
    sidecar += suffix;
    return sidecar;
}

CommitResult NotCommitted(std::string detail) {
    return {CommitOutcome::NOT_COMMITTED, std::move(detail)};
}

CommitResult Indeterminate(std::string detail) {
    return {CommitOutcome::INDETERMINATE, "replacement occurred; post-write save verification failed: " + std::move(detail)};
}

bool ReadBytes(const std::filesystem::path& path, std::string& bytes, std::string& error) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "could not open " + path.string();
        return false;
    }
    bytes.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    if (input.bad()) {
        error = "could not read " + path.string();
        return false;
    }
    return true;
}

bool ValidateVanillaMetadata(const json& legacyContainer, std::string& error) {
    if (!ExtractSlotMetaFromContainer(legacyContainer, &error).has_value()) return false;
    return true;
}

bool ValidateLegacyBackup(const json& backup, std::string& error) {
    const SlotClassification classification = ClassifySlot(backup);
    if (classification.cls != SlotClass::Legacy) {
        error = "existing pre-split backup is not a valid legacy container: " + classification.reason;
        return false;
    }
    if (!IsSupportedVanillaLegacyForMigration(backup)) {
        error = "existing pre-split backup is not an unambiguous vanilla legacy save";
        return false;
    }
    if (!ValidateVanillaMetadata(backup, error)) {
        error = "existing pre-split backup fails startup metadata validation: " + error;
        return false;
    }
    return true;
}

bool ValidateCandidateBeforeWrite(const json& candidate, bool expectedSplitFormat, std::string& campaignId,
                                  std::string& playerId, std::string& error) {
    const SlotClass requiredClass = expectedSplitFormat ? SlotClass::Split : SlotClass::Legacy;
    const SlotClassification classification = ClassifySlot(candidate);
    if (classification.cls != requiredClass) {
        error = "candidate does not classify as " + std::string(expectedSplitFormat ? "split" : "legacy") +
                ": " + classification.reason;
        return false;
    }

    const json& metadataContainer = expectedSplitFormat ? classification.legacy : candidate;
    if (expectedSplitFormat || IsSupportedVanillaLegacyForMigration(candidate)) {
        if (!ValidateVanillaMetadata(metadataContainer, error)) {
            error = "candidate fails startup metadata validation: " + error;
            return false;
        }
    }

    if (expectedSplitFormat) {
        try {
            campaignId = candidate.at("sections").at("world").at("data").at("campaign").at("id").get<std::string>();
            playerId = candidate.at("sections").at("player").at("data").at("playerId").get<std::string>();
        } catch (const std::exception& e) {
            error = e.what();
            return false;
        }
    }
    return true;
}

}  // namespace

bool IsSupportedVanillaLegacyForMigration(const json& legacyBlock) {
    // A just-created in-memory slot is empty before its first full save.
    if (legacyBlock.empty()) return true;

    const auto fileType = legacyBlock.find("fileType");
    if (fileType != legacyBlock.end()) {
        return (fileType->is_number_integer() || fileType->is_number_unsigned()) && *fileType == 0;
    }

    // Absent fileType is ambiguous for older saves. Never guess when non-empty rando/speedrun payloads exist.
    try {
        const auto& sections = legacyBlock.at("sections");
        if (sections.contains("randomizer") && !sections.at("randomizer").at("data").empty()) return false;
        if (sections.contains("speedrun") && !sections.at("speedrun").at("data").empty()) return false;
    } catch (const std::exception&) {
        return false;
    }
    return true;
}

bool RemoveSaveSidecars(const std::filesystem::path& mainPath) {
    bool allRemoved = true;
    for (const char* suffix : {".temp", ".prev", ".pre-split.bak", ".pre-split.bak.temp"}) {
        std::error_code error;
        std::filesystem::remove(SidecarPath(mainPath, suffix), error);
        if (error) allRemoved = false;
    }
    return allRemoved;
}

CommitResult WriteVerifiedSaveFileAtomically(const std::filesystem::path& path, const std::string& contents,
                                             bool expectedSplitFormat, WriteFailurePoint failurePoint) {
    json expected;
    std::string expectedCampaignId;
    std::string expectedPlayerId;
    std::string error;
    try {
        expected = json::parse(contents);
        if (!ValidateCandidateBeforeWrite(expected, expectedSplitFormat, expectedCampaignId, expectedPlayerId, error))
            return NotCommitted("refusing to replace save: " + error);
    } catch (const std::exception& e) {
        return NotCommitted("refusing to replace save with an invalid candidate: " + std::string(e.what()));
    }

    const CommitResult writeResult = WriteFileAtomically(path, contents, failurePoint);
    if (writeResult.outcome != CommitOutcome::COMMITTED) return writeResult;

    try {
        std::string readBackBytes;
        if (!ReadBytes(path, readBackBytes, error)) return Indeterminate(error);
        const json readBack = json::parse(readBackBytes);
        if (CanonicalBytes(expected) != CanonicalBytes(readBack))
            return Indeterminate("reparsed JSON does not match the requested snapshot");

        std::string readBackCampaignId;
        std::string readBackPlayerId;
        if (!ValidateCandidateBeforeWrite(readBack, expectedSplitFormat, readBackCampaignId, readBackPlayerId, error))
            return Indeterminate("replaced save no longer passes candidate validation: " + error);
        if (expectedSplitFormat &&
            (expectedCampaignId != readBackCampaignId || expectedPlayerId != readBackPlayerId))
            return Indeterminate("replaced save campaign.id or playerId does not match the requested identity");
    } catch (const std::exception& e) {
        return Indeterminate(e.what());
    }
    return writeResult;
}

MigrationPreparation PrepareLegacyMigration(const std::filesystem::path& mainPath, const json& legacySnapshot,
                                             const SplitParams& params, bool enabled,
                                             WriteFailurePoint backupFailurePoint) {
    MigrationPreparation result;
    if (!enabled) {
        result.detail = "developer migration is disabled";
        return result;
    }

    const SlotClassification currentClass = ClassifySlot(legacySnapshot);
    if (currentClass.cls != SlotClass::Legacy || !IsSupportedVanillaLegacyForMigration(legacySnapshot)) {
        result.detail = "current snapshot is not an eligible vanilla legacy save";
        return result;
    }
    std::string metadataError;
    if (!ValidateVanillaMetadata(legacySnapshot, metadataError)) {
        result.detail = "current legacy snapshot fails startup metadata validation: " + metadataError;
        return result;
    }

    const std::string legacyBytes = legacySnapshot.dump(1);
    const std::filesystem::path backupPath = SidecarPath(mainPath, ".pre-split.bak");
    std::error_code existsError;
    const bool backupExists = std::filesystem::exists(backupPath, existsError);
    if (existsError) {
        result.detail = "could not inspect pre-split backup: " + existsError.message();
        return result;
    }

    if (backupExists) {
        std::string backupBytes;
        if (!ReadBytes(backupPath, backupBytes, result.detail)) return result;
        try {
            const json backup = json::parse(backupBytes);
            if (!ValidateLegacyBackup(backup, result.detail)) return result;
        } catch (const std::exception& e) {
            result.detail = "existing pre-split backup is not valid JSON: " + std::string(e.what());
            return result;
        }
    } else {
        const CommitResult backupResult = WriteFileAtomically(backupPath, legacyBytes, backupFailurePoint);
        if (backupResult.outcome != CommitOutcome::COMMITTED) {
            result.detail = "pre-split backup was not confirmed committed: " + backupResult.detail;
            return result;
        }
        result.backupCreated = true;

        std::string backupBytes;
        if (!ReadBytes(backupPath, backupBytes, result.detail)) return result;
        if (backupBytes != legacyBytes) {
            result.detail = "pre-split backup byte verification failed";
            return result;
        }
        try {
            const json backup = json::parse(backupBytes);
            if (CanonicalBytes(backup) != CanonicalBytes(legacySnapshot)) {
                result.detail = "pre-split backup JSON does not match the snapshot just written";
                return result;
            }
            if (!ValidateLegacyBackup(backup, result.detail)) return result;
        } catch (const std::exception& e) {
            result.detail = "pre-split backup verification failed: " + std::string(e.what());
            return result;
        }
    }

    try {
        const json split = SplitRfc(legacySnapshot, MaskTable::V1(), params);
        const json recombined = RecombineRfc(split, MaskTable::V1());
        if (CanonicalBytes(recombined) != CanonicalBytes(legacySnapshot)) {
            result.detail = "split/recombine parity check failed";
            return result;
        }
        std::string campaignId;
        std::string playerId;
        if (!ValidateCandidateBeforeWrite(split, true, campaignId, playerId, result.detail)) return result;
        result.serialized = split.dump(1);
        result.prepared = true;
        return result;
    } catch (const std::exception& e) {
        result.detail = "could not prepare split candidate: " + std::string(e.what());
        return result;
    }
}

}  // namespace ootsplit
