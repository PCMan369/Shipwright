#include "SaveFileStorage.h"

#include "SlotClassifier.h"
#include "SlotMeta.h"

#include <fstream>
#include <iterator>
#include <limits>
#include <system_error>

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

bool ValidateSplitCandidate(const json& candidate, std::string& campaignId, std::string& playerId,
                            std::string& error) {
    const SlotClassification classification = ClassifySlot(candidate);
    if (classification.cls != SlotClass::Split) {
        error = "candidate is not a valid split container: " + classification.reason;
        return false;
    }
    if (!ValidateVanillaMetadata(classification.legacy, error)) {
        error = "split candidate fails startup metadata validation: " + error;
        return false;
    }
    try {
        campaignId = candidate.at("sections").at("world").at("data").at("campaign").at("id").get<std::string>();
        playerId = candidate.at("sections").at("player").at("data").at("playerId").get<std::string>();
    } catch (const std::exception& e) {
        error = e.what();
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

void ValidateBuiltSplitCandidate(const json& candidate) {
    std::string campaignId;
    std::string playerId;
    std::string error;
    if (!ValidateCandidateBeforeWrite(candidate, true, campaignId, playerId, error))
        throw SplitError("refusing invalid split-save candidate: " + error);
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

json BuildSplitSaveCandidateForHostTest(const json& existingSplit, const json& latestLegacySnapshot, bool fullSave,
                                        const SplitParams& params) {
    const SlotClassification existingClass = ClassifySlot(existingSplit);
    if (existingClass.cls != SlotClass::Split)
        throw SplitError("existing split-save source is invalid: " + existingClass.reason);
    const SlotClassification latestClass = ClassifySlot(latestLegacySnapshot);
    if (latestClass.cls != SlotClass::Legacy)
        throw SplitError("latest save snapshot is not legacy: " + latestClass.reason);
    std::string metadataError;
    if (!ValidateVanillaMetadata(existingClass.legacy, metadataError))
        throw SplitError("existing split save fails startup metadata validation: " + metadataError);
    if (!ValidateVanillaMetadata(latestLegacySnapshot, metadataError))
        throw SplitError("latest legacy snapshot fails startup metadata validation: " + metadataError);

    json candidate;
    if (!fullSave) {
        candidate = existingSplit;
        candidate["version"] = latestLegacySnapshot.value("version", json(1));
        if (latestLegacySnapshot.contains("fileType"))
            candidate["fileType"] = latestLegacySnapshot["fileType"];
        else
            candidate.erase("fileType");

        const json& latestSections = latestLegacySnapshot.at("sections");
        json& outputSections = candidate["sections"];
        for (auto it = latestSections.begin(); it != latestSections.end(); ++it) {
            if (it.key() != "base") outputSections[it.key()] = it.value();
        }
        outputSections.erase("base");
        ValidateBuiltSplitCandidate(candidate);
        return candidate;
    }

    const json& oldWorld = existingSplit.at("sections").at("world").at("data");
    const json& oldPlayer = existingSplit.at("sections").at("player").at("data");
    const json& oldCampaign = oldWorld.at("campaign");
    SplitParams effective = params;
    effective.campaign_id = oldCampaign.at("id").get<std::string>();
    effective.player_id = oldPlayer.at("playerId").get<std::string>();
    effective.created_at = oldCampaign.at("createdAt").get<int64_t>();
    effective.skulltula_mode = oldCampaign.value("skulltulaMode", std::string("individual"));
    if (oldWorld.contains("sourcePlayerId") && oldWorld["sourcePlayerId"].is_string())
        effective.source_player_id = oldWorld["sourcePlayerId"].get<std::string>();
    else
        effective.source_player_id = effective.player_id;
    if (oldPlayer.contains("lastCampaignId") && oldPlayer["lastCampaignId"].is_string())
        effective.last_campaign_id = oldPlayer["lastCampaignId"].get<std::string>();
    else
        effective.last_campaign_id.reset();

    candidate = SplitRfc(latestLegacySnapshot, MaskTable::V1(), effective);
    json& newWorld = candidate["sections"]["world"]["data"];
    json& newCampaign = newWorld["campaign"];
    for (auto it = oldCampaign.begin(); it != oldCampaign.end(); ++it) {
        if (it.key() != "id" && it.key() != "createdAt" && it.key() != "quest" &&
            !newCampaign.contains(it.key())) {
            newCampaign[it.key()] = it.value();
        }
    }
    newCampaign["id"] = effective.campaign_id;
    newCampaign["createdAt"] = effective.created_at;

    const json& oldRevision = oldWorld.at("revision");
    if (!oldRevision.is_number_integer() || oldRevision.get<int64_t>() < 0 ||
        oldRevision.get<int64_t>() == std::numeric_limits<int64_t>::max()) {
        throw SplitError("existing split save has an invalid or exhausted world revision");
    }
    newWorld["revision"] = oldRevision.get<int64_t>() + 1;
    newWorld["sourcePlayerId"] = effective.source_player_id.value_or(effective.player_id);
    for (const char* key : {"gsConsumed", "completion"}) {
        if (oldWorld.contains(key)) newWorld[key] = oldWorld[key];
    }
    newWorld["updatedAt"] = effective.updated_at;

    json& newPlayer = candidate["sections"]["player"]["data"];
    newPlayer["playerId"] = effective.player_id;
    newPlayer["lastCampaignId"] =
        oldPlayer.contains("lastCampaignId") ? oldPlayer["lastCampaignId"] : json(nullptr);
    if (oldPlayer.contains("local")) newPlayer["local"] = oldPlayer["local"];

    ValidateBuiltSplitCandidate(candidate);
    const json recombined = RecombineRfc(candidate, MaskTable::V1());
    if (CanonicalBytes(recombined) != CanonicalBytes(latestLegacySnapshot))
        throw SplitError("full split-save candidate does not recombine to the latest legacy snapshot");
    return candidate;
}

}  // namespace ootsplit
