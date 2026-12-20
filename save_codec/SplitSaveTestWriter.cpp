#include "SaveFileStorage.h"

#include "SlotClassifier.h"
#include "SlotMeta.h"

#include <limits>

namespace ootsplit {
namespace {

bool ValidateVanillaMetadata(const json& legacyContainer, std::string& error) {
    return ExtractSlotMetaFromContainer(legacyContainer, &error).has_value();
}

void ValidateBuiltSplitCandidate(const json& candidate) {
    const SlotClassification classification = ClassifySlot(candidate);
    if (classification.cls != SlotClass::Split)
        throw SplitError("refusing invalid split-save candidate: " + classification.reason);
    std::string error;
    if (!ValidateVanillaMetadata(classification.legacy, error))
        throw SplitError("refusing split-save candidate that fails startup metadata validation: " + error);
}

}  // namespace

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
        if (it.key() != "id" && it.key() != "createdAt" && it.key() != "quest") {
            // Split-only campaign metadata (notably skulltulaModeLockedAtRevision) is not present
            // in the legacy snapshot and must survive a full split-aware save.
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
