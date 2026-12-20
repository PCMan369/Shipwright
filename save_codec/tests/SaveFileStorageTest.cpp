#ifdef NDEBUG
#undef NDEBUG
#endif

#include "../SaveBlockCache.h"
#include "../SaveFileStorage.h"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {
using ootsplit::json;

std::string ReadBytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    assert(input.good());
    const std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    assert(!input.bad());
    return bytes;
}

void WriteBytes(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream output(path, std::ios::binary);
    assert(output.good());
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    assert(output.good());
}

json ReadJson(const std::filesystem::path& path) {
    return json::parse(ReadBytes(path));
}
}  // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    const std::filesystem::path goldenDir = argv[1];
    json legacy = ReadJson(goldenDir / "synthetic-early.legacy.json");
    assert(ootsplit::ClassifySlot(legacy).cls == ootsplit::SlotClass::Legacy);
    assert(ootsplit::ExtractSlotMetaFromContainer(legacy).has_value());

    // M1: a failed B load invalidates the cache key. A subsequent A save reloads A instead of
    // accidentally treating an empty/partial B block as A.
    int cachedSlot = -1;
    json cachedBlock = json::object();
    int slotALoads = 0;
    ootsplit::EnsureCachedSaveBlockForSlot(0, cachedSlot, cachedBlock, [&](int slot) {
        assert(slot == 0);
        ++slotALoads;
        return legacy;
    });
    assert(cachedSlot == 0);
    const json expectedA = cachedBlock;
    bool failedB = false;
    try {
        ootsplit::EnsureCachedSaveBlockForSlot(1, cachedSlot, cachedBlock, [](int slot) -> json {
            assert(slot == 1);
            throw std::runtime_error("injected slot-B read failure");
        });
    } catch (const std::exception&) {
        failedB = true;
    }
    assert(failedB);
    assert(cachedSlot == -1);
    assert(cachedBlock == expectedA); // retained only as unreachable stale data
    ootsplit::EnsureCachedSaveBlockForSlot(0, cachedSlot, cachedBlock, [&](int slot) {
        assert(slot == 0);
        ++slotALoads;
        return legacy;
    });
    assert(cachedSlot == 0 && slotALoads == 2);

    // Partial-save mutation preserves siblings. A throwing handler rolls the entire block back.
    legacy["sections"]["hostTestSibling"] = {{"version", 1}, {"data", {{"value", "before"}}}};
    cachedBlock = legacy;
    const json sectionsBefore = cachedBlock["sections"];
    ootsplit::MutateSaveBlockTransactionally(cachedBlock, [&] {
        cachedBlock["sections"]["hostTestSibling"]["data"]["value"] = "partial-save";
    });
    assert(cachedBlock["sections"]["hostTestSibling"]["data"]["value"] == "partial-save");
    for (const char* section : {"base", "sohStats", "hostTestSibling"}) {
        assert(cachedBlock["sections"].contains(section));
    }
    assert(cachedBlock["sections"]["base"] == sectionsBefore["base"]);
    assert(cachedBlock["sections"]["sohStats"] == sectionsBefore["sohStats"]);
    const json beforeThrow = cachedBlock;
    bool buildFailed = false;
    try {
        ootsplit::MutateSaveBlockTransactionally(cachedBlock, [&] {
            cachedBlock["sections"]["hostTestSibling"]["data"]["value"] = "half-written";
            cachedBlock["sections"]["base"]["data"]["deaths"] = -999;
            throw std::runtime_error("injected save-handler failure");
        });
    } catch (const std::exception&) {
        buildFailed = true;
    }
    assert(buildFailed && cachedBlock == beforeThrow);

    // Build an isolated split fixture, then exercise the host-only split-aware full/partial writer.
    legacy["sections"]["hostTestSibling"] = {{"version", 1}, {"data", {{"value", "before"}}}};
    ootsplit::SplitParams params;
    params.campaign_id = "0123456789abcdef0123456789abcdef";
    params.player_id = "fedcba9876543210fedcba9876543210";
    params.created_at = 1700000000000LL;
    params.updated_at = 1700000000100LL;
    params.skulltula_mode = "individual";
    json existingSplit = ootsplit::SplitRfc(legacy, ootsplit::MaskTable::V1(), params);
    existingSplit["sections"]["world"]["data"]["campaign"]["skulltulaModeLockedAtRevision"] = 7;
    existingSplit["sections"]["world"]["data"]["completion"]["hostMarker"] = "keep-world-metadata";
    existingSplit["sections"]["player"]["data"]["local"]["transient"]["hostMarker"] = "keep-local-metadata";

    json updatedLegacy = legacy;
    updatedLegacy["sections"]["base"]["data"]["deaths"] =
        updatedLegacy["sections"]["base"]["data"].value("deaths", 0) + 1;
    updatedLegacy["sections"]["hostTestSibling"]["data"]["value"] = "full-save";
    params.updated_at = 1700000000200LL;
    const json fullCandidate =
        ootsplit::BuildSplitSaveCandidateForHostTest(existingSplit, updatedLegacy, true, params);
    const auto oldCampaignId = existingSplit["sections"]["world"]["data"]["campaign"]["id"];
    const auto oldPlayerId = existingSplit["sections"]["player"]["data"]["playerId"];
    assert(fullCandidate["sections"]["world"]["data"]["campaign"]["id"] == oldCampaignId);
    assert(fullCandidate["sections"]["player"]["data"]["playerId"] == oldPlayerId);
    assert(fullCandidate["sections"]["world"]["data"]["revision"] == 1);
    assert(fullCandidate["sections"]["world"]["data"]["campaign"]["skulltulaModeLockedAtRevision"] == 7);
    assert(fullCandidate["sections"]["world"]["data"]["completion"]["hostMarker"] == "keep-world-metadata");
    assert(fullCandidate["sections"]["player"]["data"]["local"]["transient"]["hostMarker"] == "keep-local-metadata");
    assert(fullCandidate["sections"]["hostTestSibling"] == updatedLegacy["sections"]["hostTestSibling"]);
    assert(ootsplit::CanonicalBytes(ootsplit::RecombineRfc(fullCandidate, ootsplit::MaskTable::V1())) ==
           ootsplit::CanonicalBytes(updatedLegacy));

    json partialLegacy = updatedLegacy;
    partialLegacy["sections"]["hostTestSibling"]["data"]["value"] = "partial-save";
    const json partialCandidate =
        ootsplit::BuildSplitSaveCandidateForHostTest(existingSplit, partialLegacy, false, params);
    assert(partialCandidate["sections"]["world"] == existingSplit["sections"]["world"]);
    assert(partialCandidate["sections"]["player"] == existingSplit["sections"]["player"]);
    assert(partialCandidate["sections"]["hostTestSibling"] == partialLegacy["sections"]["hostTestSibling"]);
    assert(!partialCandidate["sections"].contains("base"));

    // L3: a vanilla candidate that classifies as Legacy but would fail the startup scan is rejected
    // before replacement, leaving the existing file byte-identical.
    const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::temp_directory_path() / ("ootsplit-storage-" + std::to_string(unique));
    std::filesystem::create_directories(dir);
    const auto mainFile = dir / "file1.sav";
    WriteBytes(mainFile, "previous-save");
    json invalidMetadata = legacy;
    invalidMetadata["sections"]["sohStats"].erase("data");
    assert(ootsplit::ClassifySlot(invalidMetadata).cls == ootsplit::SlotClass::Legacy);
    auto invalidWrite =
        ootsplit::WriteVerifiedSaveFileAtomically(mainFile, invalidMetadata.dump(1), false);
    assert(invalidWrite.outcome == ootsplit::CommitOutcome::NOT_COMMITTED);
    assert(ReadBytes(mainFile) == "previous-save");

    // A valid split candidate is also refused before replacement on an injected pre-replace failure.
    const auto splitWrite = ootsplit::WriteVerifiedSaveFileAtomically(
        mainFile, fullCandidate.dump(1), true, ootsplit::WriteFailurePoint::BEFORE_REPLACE);
    assert(splitWrite.outcome == ootsplit::CommitOutcome::NOT_COMMITTED);
    assert(ReadBytes(mainFile) == "previous-save");

    // L3 also applies to split-form candidates: validate the recombined legacy startup metadata
    // before replacement, not merely the outer split classification.
    json invalidSplitMetadata = fullCandidate;
    invalidSplitMetadata["sections"]["sohStats"].erase("data");
    assert(ootsplit::ClassifySlot(invalidSplitMetadata).cls == ootsplit::SlotClass::Split);
    const auto invalidSplitWrite =
        ootsplit::WriteVerifiedSaveFileAtomically(mainFile, invalidSplitMetadata.dump(1), true);
    assert(invalidSplitWrite.outcome == ootsplit::CommitOutcome::NOT_COMMITTED);
    assert(ReadBytes(mainFile) == "previous-save");

    // M2: an ordinary legacy replacement that reaches rename but fails directory-sync confirmation
    // must remain INDETERMINATE (never falsely reported as NOT_COMMITTED or published as success).
    const auto indeterminateMain = dir / "indeterminate.sav";
    WriteBytes(indeterminateMain, "previous-save");
    const auto indeterminateLegacyWrite = ootsplit::WriteVerifiedSaveFileAtomically(
        indeterminateMain, updatedLegacy.dump(1), false, ootsplit::WriteFailurePoint::BEFORE_DIRECTORY_SYNC);
    assert(indeterminateLegacyWrite.outcome == ootsplit::CommitOutcome::INDETERMINATE);
    assert(ootsplit::CanonicalBytes(ReadJson(indeterminateMain)) == ootsplit::CanonicalBytes(updatedLegacy));

    // Existing older but valid legacy backups are reusable after a failed split stage; they are never
    // overwritten and the newly generated candidate still reflects the current legacy snapshot.
    json olderLegacy = legacy;
    olderLegacy["sections"]["base"]["data"]["deaths"] =
        olderLegacy["sections"]["base"]["data"].value("deaths", 0) - 1;
    const auto backupPath = std::filesystem::path(mainFile.string() + ".pre-split.bak");
    WriteBytes(backupPath, olderLegacy.dump(1));
    const std::string originalBackup = ReadBytes(backupPath);
    const auto migration = ootsplit::PrepareLegacyMigration(mainFile, updatedLegacy, params, true);
    assert(migration.prepared && !migration.backupCreated);
    assert(ReadBytes(backupPath) == originalBackup);
    assert(ootsplit::CanonicalBytes(ootsplit::RecombineRfc(
               json::parse(migration.serialized), ootsplit::MaskTable::V1())) ==
           ootsplit::CanonicalBytes(updatedLegacy));

    // Default-OFF behavior performs no backup I/O. Unsupported and ambiguous legacy files stay excluded.
    const auto failedBackupMain = dir / "failed-backup.sav";
    const auto failedBackup = ootsplit::PrepareLegacyMigration(
        failedBackupMain, legacy, params, true, ootsplit::WriteFailurePoint::BEFORE_REPLACE);
    assert(!failedBackup.prepared);
    assert(!std::filesystem::exists(failedBackupMain.string() + ".pre-split.bak"));

    const auto invalidBackupMain = dir / "invalid-backup.sav";
    const auto invalidBackupPath = std::filesystem::path(invalidBackupMain.string() + ".pre-split.bak");
    WriteBytes(invalidBackupPath, "not-json");
    const std::string invalidBackupBytes = ReadBytes(invalidBackupPath);
    const auto invalidBackup = ootsplit::PrepareLegacyMigration(invalidBackupMain, legacy, params, true);
    assert(!invalidBackup.prepared);
    assert(ReadBytes(invalidBackupPath) == invalidBackupBytes);

    const auto offPath = dir / "off.sav";
    const auto disabled = ootsplit::PrepareLegacyMigration(offPath, legacy, params, false);
    assert(!disabled.prepared && !std::filesystem::exists(offPath.string() + ".pre-split.bak"));
    json randomizerLegacy = legacy;
    randomizerLegacy["fileType"] = 1;
    assert(!ootsplit::IsSupportedVanillaLegacyForMigration(randomizerLegacy));
    json speedrunLegacy = legacy;
    speedrunLegacy["fileType"] = 4;
    assert(!ootsplit::IsSupportedVanillaLegacyForMigration(speedrunLegacy));
    json absentTypeRando = legacy;
    absentTypeRando.erase("fileType");
    absentTypeRando["sections"]["randomizer"] = {{"version", 1}, {"data", {{"seed", "ambiguous"}}}};
    assert(!ootsplit::IsSupportedVanillaLegacyForMigration(absentTypeRando));

    // A newly-created backup is atomically written and verified before migration is prepared.
    const auto newBackupMain = dir / "new-slot.sav";
    const auto newBackupMigration = ootsplit::PrepareLegacyMigration(newBackupMain, legacy, params, true);
    assert(newBackupMigration.prepared && newBackupMigration.backupCreated);
    assert(ReadBytes(newBackupMain.string() + ".pre-split.bak") == legacy.dump(1));

    // Simulate the two-stage migration commit. Failure before the split replacement leaves the
    // latest verified legacy image in place.
    const auto legacyStage = ootsplit::WriteVerifiedSaveFileAtomically(mainFile, updatedLegacy.dump(1), false);
    assert(legacyStage.outcome == ootsplit::CommitOutcome::COMMITTED);
    const auto splitStage = ootsplit::WriteVerifiedSaveFileAtomically(
        mainFile, fullCandidate.dump(1), true, ootsplit::WriteFailurePoint::BEFORE_REPLACE);
    assert(splitStage.outcome == ootsplit::CommitOutcome::NOT_COMMITTED);
    assert(ootsplit::CanonicalBytes(ReadJson(mainFile)) == ootsplit::CanonicalBytes(updatedLegacy));

    // Cleanup covers the same sidecars used by copy/erase, without touching the main save.
    WriteBytes(mainFile.string() + ".temp", "temp");
    WriteBytes(mainFile.string() + ".prev", "prev");
    WriteBytes(mainFile.string() + ".pre-split.bak.temp", "backup-temp");
    assert(ootsplit::RemoveSaveSidecars(mainFile));
    assert(std::filesystem::exists(mainFile));
    assert(!std::filesystem::exists(mainFile.string() + ".temp"));
    assert(!std::filesystem::exists(mainFile.string() + ".prev"));
    assert(!std::filesystem::exists(mainFile.string() + ".pre-split.bak"));
    assert(!std::filesystem::exists(mainFile.string() + ".pre-split.bak.temp"));

    std::error_code cleanupError;
    std::filesystem::remove_all(dir, cleanupError);
    assert(!cleanupError);
    return 0;
}
