#include <ship/Context.h>
#include <fstream>
#include <algorithm>
#include <iterator>
#include <filesystem>
#include <array>
#include <optional>
#include <stdexcept>
#include <vector>
#include <memory>
#include <functional>
#include <mutex>
#include <random>
#ifdef _WIN32
#include <io.h>
#elif !defined(__SWITCH__) && !defined(__WIIU__)
#include <unistd.h>
#endif
#include <spdlog/spdlog.h>
#include <libultraship/bridge/consolevariablebridge.h>

#include "SaveManager.h"
#include "OTRGlobals.h"
#include "Enhancements/game-interactor/GameInteractor.h"
#include "Enhancements/randomizer/SeedContext.h"
#include "Enhancements/randomizer/entrance.h"
#include "Enhancements/randomizer/dungeon.h"
#include "Enhancements/randomizer/trial.h"
#include "soh/util.h"
#include "Enhancements/randomizer/hint.h"
#include "soh/Enhancements/randomizer/settings.h"
#include "ResourceManagerHelpers.h"
#include "soh/SohGui/SohGui.hpp"
// Pure slot classification / metadata (TASK-004). Relative path: the sources are added to the game build in Step 7.
#include "../../save_codec/SlotClassifier.h"
#include "../../save_codec/SlotMeta.h"
#include "../../save_codec/AtomicSaveFile.h"
#include "../../save_codec/SaveWriteGate.h"
#include "../../save_codec/StagedLoad.h"

extern "C" {
#include "z64.h"
#include "functions.h"
#include "macros.h"
#include <variables.h>
}

extern "C" SaveContext gSaveContext;
using namespace std::string_literals;

namespace {
std::filesystem::path SaveSidecarPath(const std::filesystem::path& mainPath, const char* suffix);
bool RemoveSaveSidecars(const std::filesystem::path& mainPath);
}

#if defined(__WIIU__) || defined(__SWITCH__)
// std::filesystem::copy_file doesn't work properly with the Wii U's toolchain atm
int copy_file(const char* src, const char* dst) {
    alignas(0x40) uint8_t buf[4096];
    FILE* r = fopen(src, "r");
    if (!r) {
        return -1;
    }
    FILE* w = fopen(dst, "w");
    if (!w) {
        return -2;
    }

    size_t res;
    while ((res = fread(buf, 1, sizeof(buf), r)) > 0) {
        if (fwrite(buf, 1, res, w) != res) {
            break;
        }
    }

    fclose(r);
    fclose(w);
    return res >= 0 ? 0 : res;
}
#endif

bool SaveManager::WriteFileSafely(const std::filesystem::path& fileName, const std::string& contents) {
    std::filesystem::path tempFile = fileName;
    tempFile += ".temp";
#ifdef _WIN32
    FILE* w = _wfopen(tempFile.c_str(), L"wb");
#else
    FILE* w = fopen(tempFile.c_str(), "wb");
#endif
    bool written =
        w != nullptr && fwrite(contents.c_str(), 1, contents.length(), w) == contents.length() && fflush(w) == 0;
    // Push data from OS cache to disk. Without this system crash after rename can leave file at full size but zeroed
#ifdef _WIN32
    written = written && _commit(_fileno(w)) == 0;
#elif !defined(__SWITCH__) && !defined(__WIIU__)
    written = written && fsync(fileno(w)) == 0;
#endif
    if (w != nullptr) {
        written = fclose(w) == 0 && written;
    }

    std::error_code ec;
    if (!written) {
        SPDLOG_ERROR("Failed to write {}, keeping previous {}", tempFile.string(), fileName.string());
        std::filesystem::remove(tempFile, ec);
        return false;
    }
#if defined(__SWITCH__) || defined(__WIIU__)
    std::filesystem::remove(fileName, ec);
    copy_file(tempFile.c_str(), fileName.c_str());
    std::filesystem::remove(tempFile, ec);
#else
    std::filesystem::rename(tempFile, fileName, ec);
    if (ec) {
        SPDLOG_ERROR("Failed to replace {}: {}", fileName.string(), ec.message());
        std::filesystem::remove(tempFile, ec);
        return false;
    }
#endif
    return true;
}

void SaveManager::WriteSaveFile(const std::filesystem::path& savePath, const uintptr_t addr, void* dramAddr,
                                const size_t size) {
    std::ofstream saveFile = std::ofstream(savePath, std::fstream::in | std::fstream::out | std::fstream::binary);
    saveFile.seekp(addr);
    saveFile.write((char*)dramAddr, size);
    saveFile.close();
}

void SaveManager::ReadSaveFile(std::filesystem::path savePath, uintptr_t addr, void* dramAddr, size_t size) {
    std::ifstream saveFile = std::ifstream(savePath, std::fstream::in | std::fstream::out | std::fstream::binary);

    // If the file doesn't exist, initialize DRAM
    if (saveFile.good()) {
        saveFile.seekg(addr);
        saveFile.read((char*)dramAddr, size);
    } else {
        memset(dramAddr, 0, size);
    }

    saveFile.close();
}

std::filesystem::path SaveManager::GetFileName(int fileNum) {
    const std::filesystem::path sSavePath(Ship::Context::GetPathRelativeToAppDirectory("Save"));
    return sSavePath / ("file" + std::to_string(fileNum + 1) + ".sav");
}

std::vector<RandomizerHint> Rando::StaticData::oldVerHintOrder{
    RH_COLOSSUS_GOSSIP_STONE,
    RH_DMC_GOSSIP_STONE,
    RH_DMC_UPPER_GROTTO_GOSSIP_STONE,
    RH_DMT_GOSSIP_STONE,
    RH_DMT_STORMS_GROTTO_GOSSIP_STONE,
    RH_DODONGOS_CAVERN_GOSSIP_STONE,
    RH_ZF_FAIRY_GOSSIP_STONE,
    RH_GC_MAZE_GOSSIP_STONE,
    RH_GC_MEDIGORON_GOSSIP_STONE,
    RH_GV_GOSSIP_STONE,
    RH_GRAVEYARD_GOSSIP_STONE,
    RH_HC_MALON_GOSSIP_STONE,
    RH_HC_ROCK_WALL_GOSSIP_STONE,
    RH_HC_STORMS_GROTTO_GOSSIP_STONE,
    RH_HF_COW_GROTTO_GOSSIP_STONE,
    RH_HF_NEAR_MARKET_GROTTO_GOSSIP_STONE,
    RH_HF_OPEN_GROTTO_GOSSIP_STONE,
    RH_HF_SOUTHEAST_GROTTO_GOSSIP_STONE,
    RH_ZF_JABU_GOSSIP_STONE,
    RH_KF_DEKU_TREE_LEFT_GOSSIP_STONE,
    RH_KF_DEKU_TREE_RIGHT_GOSSIP_STONE,
    RH_KF_GOSSIP_STONE,
    RH_KF_STORMS_GROTTO_GOSSIP_STONE,
    RH_KAK_OPEN_GROTTO_GOSSIP_STONE,
    RH_LH_LAB_GOSSIP_STONE,
    RH_LH_SOUTHEAST_GOSSIP_STONE,
    RH_LH_SOUTHWEST_GOSSIP_STONE,
    RH_LW_GOSSIP_STONE,
    RH_LW_NEAR_SHORTCUTS_GROTTO_GOSSIP_STONE,
    RH_SFM_MAZE_NEAR_LW_GOSSIP_STONE,
    RH_SFM_MAZE_CENTER_GOSSIP_STONE,
    RH_SFM_SARIA_GOSSIP_STONE,
    RH_TOT_LEFT_CENTER_GOSSIP_STONE,
    RH_TOT_LEFTMOST_GOSSIP_STONE,
    RH_TOT_RIGHT_CENTER_GOSSIP_STONE,
    RH_TOT_RIGHTMOST_GOSSIP_STONE,
    RH_ZD_GOSSIP_STONE,
    RH_ZR_NEAR_DOMAIN_GOSSIP_STONE,
    RH_ZR_NEAR_GROTTOS_GOSSIP_STONE,
    RH_ZR_OPEN_GROTTO_GOSSIP_STONE,
};

uint16_t Rando::StaticData::oldVerGossipStoneStart = 706;

SaveManager::SaveManager() {
    coreSectionIDsByName["base"] = SECTION_ID_BASE;
    coreSectionIDsByName["randomizer"] = SECTION_ID_RANDOMIZER;
    coreSectionIDsByName["sohStats"] = SECTION_ID_STATS;
    coreSectionIDsByName["entrances"] = SECTION_ID_ENTRANCES;
    coreSectionIDsByName["scenes"] = SECTION_ID_SCENES;
    coreSectionIDsByName["trackerData"] = SECTION_ID_TRACKER_DATA;
    AddLoadFunction("base", 1, LoadBaseVersion1);
    AddLoadFunction("base", 2, LoadBaseVersion2);
    AddLoadFunction("base", 3, LoadBaseVersion3);
    AddLoadFunction("base", 4, LoadBaseVersion4);
    AddSaveFunction("base", 4, SaveBase, true, SECTION_PARENT_NONE);

    AddLoadFunction("randomizer", 1, LoadRandomizer);
    AddSaveFunction("randomizer", 1, SaveRandomizer, true, SECTION_PARENT_NONE);

    AddInitFunction(InitFileImpl);

    GameInteractor::Instance->RegisterGameHook<GameInteractor::OnExitGame>([this](uint32_t fileNum) {
        ThreadPoolWait();
        ProcessPendingSaveFileHooks();
    });
    // OnSaveFile consumers may read live game state (Anchor currently does). Worker threads only
    // enqueue the notification; dispatch it from the game-frame hook on the game thread.
    GameInteractor::Instance->RegisterGameHook<GameInteractor::OnGameFrameUpdate>(
        [this]() { ProcessPendingSaveFileHooks(); });

    smThreadPool = std::make_shared<BS::thread_pool>(1);

    for (SaveFileMetaInfo& info : fileMetaInfo) {
        info.valid = false;
        info.deaths = 0;
        for (int i = 0; i < ARRAY_COUNT(info.playerName); i++) {
            info.playerName[i] = '\0';
        }
        info.healthCapacity = 0;
        info.questItems = 0;
        info.defense = 0;
        info.health = 0;

        for (int i = 0; i < ARRAY_COUNT(info.seedHash); i++) {
            info.seedHash[i] = 0;
        }

        info.quest = QUEST_NORMAL;
        info.requiresMasterQuest = 0;
        info.requiresOriginal = 0;
        info.slotStatus = SAVE_LOAD_OK;
        info.splitFormat = false;

        info.buildVersionMajor = 0;
        info.buildVersionMinor = 0;
        info.buildVersionPatch = 0;
        memset(&info.buildVersion, 0, sizeof(info.buildVersion));
    }
}

void SaveManager::LoadRandomizer() {
    if (gSaveContext.ship.quest.id != QUEST_RANDOMIZER) {
        return;
    }

    auto randoContext = Rando::Context::GetInstance();
    SaveManager::Instance->LoadArray("itemLocations", RC_MAX, [&](size_t i) {
        SaveManager::Instance->LoadStruct("", [&]() {
            SaveManager::Instance->LoadData("rgID", randoContext->GetItemLocation(i)->RefPlacedItem());
            RandomizerGet rg = RG_NONE;
            SaveManager::Instance->LoadData("fakeRgID", rg, RG_NONE);
            if (rg != RG_NONE) {
                randoContext->overrides.emplace(static_cast<RandomizerCheck>(i),
                                                Rando::ItemOverride(static_cast<RandomizerCheck>(i), rg));
                SaveManager::Instance->LoadStruct("trickName", [&]() {
                    SaveManager::Instance->LoadData("english", randoContext->GetItemOverride(i).GetTrickName().english);
                    SaveManager::Instance->LoadData("german", randoContext->GetItemOverride(i).GetTrickName().german);
                    SaveManager::Instance->LoadData("french", randoContext->GetItemOverride(i).GetTrickName().french);
                });
                SaveManager::Instance->LoadStruct("trickArticle", [&]() {
                    Text& article = randoContext->GetItemOverride(i).GetTrickArticle();
                    SaveManager::Instance->LoadData("english", article.english);
                    SaveManager::Instance->LoadData("german", article.german);
                    SaveManager::Instance->LoadData("french", article.french);
                });
            }
            uint16_t price = 0;
            SaveManager::Instance->LoadData("price", price, (uint16_t)0);
            if (price > 0) {
                // Technically an item with a custom price (scrub/shopsanity) could have
                // a 0 rupee price, meaning it would not be loaded after the first save and
                // disappear from the save file. However, this is fine, as the default price on
                // all ItemLocations is 0 anyway.
                randoContext->GetItemLocation(i)->SetCustomPrice(price);
            }
            bool excluded = false;
            SaveManager::Instance->LoadData("excluded", excluded, false);
            randoContext->GetItemLocation(i)->SetExcludedOption(excluded);
        });
    });

    auto entranceCtx = randoContext->GetEntranceShuffler();
    SaveManager::Instance->LoadArray("entrances", ARRAY_COUNT(entranceCtx->entranceOverrides), [&](size_t i) {
        SaveManager::Instance->LoadStruct("", [&]() {
            SaveManager::Instance->LoadData("type", entranceCtx->entranceOverrides[i].type);
            SaveManager::Instance->LoadData("index", entranceCtx->entranceOverrides[i].index);
            SaveManager::Instance->LoadData("destination", entranceCtx->entranceOverrides[i].destination);
            SaveManager::Instance->LoadData("override", entranceCtx->entranceOverrides[i].override);
            SaveManager::Instance->LoadData("overrideDestination",
                                            entranceCtx->entranceOverrides[i].overrideDestination);
        });
    });

    SaveManager::Instance->LoadArray("seed", randoContext->hashIconIndexes.size(), [&](size_t i) {
        SaveManager::Instance->LoadData("", randoContext->hashIconIndexes[i]);
    });

    std::string inputSeed;
    SaveManager::Instance->LoadData("inputSeed", inputSeed);
    randoContext->SetSeedString(inputSeed);

    uint32_t finalSeed;
    SaveManager::Instance->LoadData("finalSeed", finalSeed);
    randoContext->SetSeed(finalSeed);

    SaveManager::Instance->LoadArray("randoSettings", RSK_MAX, [&](size_t i) {
        int value = 0;
        SaveManager::Instance->LoadData("", value);
        randoContext->GetOption(RandomizerSettingKey(i)).Set(value);
    });

    SaveManager::Instance->LoadArray("hintLocations", RH_MAX, [&](size_t i) {
        auto hint = RandomizerHint(i);
        nlohmann::json json;
        SaveManager::Instance->LoadData("", json);
        randoContext->AddHint(hint, Rando::Hint(hint, json));
    });

    SaveManager::Instance->LoadData("triforcePiecesCollected",
                                    gSaveContext.ship.quest.data.randomizer.triforcePiecesCollected);
    SaveManager::Instance->LoadData("bombchuUpgradeLevel", gSaveContext.ship.quest.data.randomizer.bombchuUpgradeLevel);
    SaveManager::Instance->LoadData("silverShadowBlades", gSaveContext.ship.quest.data.randomizer.silverShadowBlades);
    SaveManager::Instance->LoadData("silverShadowPit", gSaveContext.ship.quest.data.randomizer.silverShadowPit);
    SaveManager::Instance->LoadData("silverShadowSpikes", gSaveContext.ship.quest.data.randomizer.silverShadowSpikes);
    SaveManager::Instance->LoadData("silverSpiritChild", gSaveContext.ship.quest.data.randomizer.silverSpiritChild);
    SaveManager::Instance->LoadData("silverSpiritSun", gSaveContext.ship.quest.data.randomizer.silverSpiritSun);
    SaveManager::Instance->LoadData("silverSpiritBoulders",
                                    gSaveContext.ship.quest.data.randomizer.silverSpiritBoulders);
    SaveManager::Instance->LoadData("silverBotw", gSaveContext.ship.quest.data.randomizer.silverBotw);
    SaveManager::Instance->LoadData("silverIceCavernBlades",
                                    gSaveContext.ship.quest.data.randomizer.silverIceCavernBlades);
    SaveManager::Instance->LoadData("silverIceCavernBlock",
                                    gSaveContext.ship.quest.data.randomizer.silverIceCavernBlock);
    SaveManager::Instance->LoadData("silverGtgSlope", gSaveContext.ship.quest.data.randomizer.silverGtgSlope);
    SaveManager::Instance->LoadData("silverGtgLava", gSaveContext.ship.quest.data.randomizer.silverGtgLava);
    SaveManager::Instance->LoadData("silverGtgWater", gSaveContext.ship.quest.data.randomizer.silverGtgWater);
    SaveManager::Instance->LoadData("silverGanonLight", gSaveContext.ship.quest.data.randomizer.silverGanonLight);
    SaveManager::Instance->LoadData("silverGanonForest", gSaveContext.ship.quest.data.randomizer.silverGanonForest);
    SaveManager::Instance->LoadData("silverGanonFire", gSaveContext.ship.quest.data.randomizer.silverGanonFire);
    SaveManager::Instance->LoadData("silverGanonSpirit", gSaveContext.ship.quest.data.randomizer.silverGanonSpirit);
    SaveManager::Instance->LoadData("silverMqDodongosCavern",
                                    gSaveContext.ship.quest.data.randomizer.silverMqDodongosCavern);
    SaveManager::Instance->LoadData("silverMqShadowInvisibleBlades",
                                    gSaveContext.ship.quest.data.randomizer.silverMqShadowInvisibleBlades);
    SaveManager::Instance->LoadData("silverMqSpiritLobby", gSaveContext.ship.quest.data.randomizer.silverMqSpiritLobby);
    SaveManager::Instance->LoadData("silverMqSpiritBigWall",
                                    gSaveContext.ship.quest.data.randomizer.silverMqSpiritBigWall);
    SaveManager::Instance->LoadData("silverMqGanonWater", gSaveContext.ship.quest.data.randomizer.silverMqGanonWater);
    SaveManager::Instance->LoadData("silverMqGanonShadow", gSaveContext.ship.quest.data.randomizer.silverMqGanonShadow);

    SaveManager::Instance->LoadData("pendingIceTrapCount", gSaveContext.ship.pendingIceTrapCount);

    std::shared_ptr<Randomizer> randomizer = OTRGlobals::Instance->gRandomizer;

    size_t mqDungeonCount;
    SaveManager::Instance->LoadData("masterQuestDungeonCount", mqDungeonCount, (size_t)0);

    randoContext->GetDungeons()->ClearAllMQ();
    SaveManager::Instance->LoadArray("masterQuestDungeons", mqDungeonCount, [&](size_t i) {
        size_t dungeonId;
        SaveManager::Instance->LoadData("", dungeonId);
        randoContext->GetDungeon(dungeonId)->SetMQ();
    });

    randoContext->GetTrials()->SkipAll();
    SaveManager::Instance->LoadArray("requiredTrials", randoContext->GetOption(RSK_TRIAL_COUNT).Get(), [&](size_t i) {
        size_t trialId;
        SaveManager::Instance->LoadData("", trialId);
        randoContext->GetTrial(trialId)->SetAsRequired();
    });

    SaveManager::Instance->LoadArray("trickOptions", RT_MAX, [&](size_t i) {
        uint8_t value = 0;
        SaveManager::Instance->LoadData("", value);
        randoContext->GetTrickOption(RandomizerTrick(i)).Set(value);
    });
}

void SaveManager::SaveRandomizer(const SaveContext& saveContext, int sectionID, bool fullSave) {
    if (saveContext.ship.quest.id != QUEST_RANDOMIZER) {
        return;
    }

    auto randoContext = Rando::Context::GetInstance();

    SaveManager::Instance->SaveArray("itemLocations", RC_MAX, [&](size_t i) {
        SaveManager::Instance->SaveStruct("", [&]() {
            SaveManager::Instance->SaveData("rgID", randoContext->GetItemLocation(i)->GetPlacedRandomizerGet());
            if (randoContext->GetItemLocation(i)->GetPlacedRandomizerGet() == RG_ICE_TRAP) {
                SaveManager::Instance->SaveData("fakeRgID", randoContext->GetItemOverride(i).LooksLike());
                SaveManager::Instance->SaveStruct("trickName", [&]() {
                    SaveManager::Instance->SaveData("english",
                                                    randoContext->GetItemOverride(i).GetTrickName().GetEnglish());
                    SaveManager::Instance->SaveData("german",
                                                    randoContext->GetItemOverride(i).GetTrickName().GetGerman());
                    SaveManager::Instance->SaveData("french",
                                                    randoContext->GetItemOverride(i).GetTrickName().GetFrench());
                });
                SaveManager::Instance->SaveStruct("trickArticle", [&]() {
                    SaveManager::Instance->SaveData("english",
                                                    randoContext->GetItemOverride(i).GetTrickArticle().GetEnglish());
                    SaveManager::Instance->SaveData("german",
                                                    randoContext->GetItemOverride(i).GetTrickArticle().GetGerman());
                    SaveManager::Instance->SaveData("french",
                                                    randoContext->GetItemOverride(i).GetTrickArticle().GetFrench());
                });
            }
            if (randoContext->GetItemLocation(i)->IsExcluded()) {
                SaveManager::Instance->SaveData("excluded", true);
            }
            if (randoContext->GetItemLocation(i)->HasCustomPrice()) {
                SaveManager::Instance->SaveData("price", randoContext->GetItemLocation(i)->GetPrice());
            }
        });
    });

    auto entranceCtx = randoContext->GetEntranceShuffler();
    SaveManager::Instance->SaveArray("entrances", ARRAY_COUNT(entranceCtx->entranceOverrides), [&](size_t i) {
        SaveManager::Instance->SaveStruct("", [&]() {
            SaveManager::Instance->SaveData("type", entranceCtx->entranceOverrides[i].type);
            SaveManager::Instance->SaveData("index", entranceCtx->entranceOverrides[i].index);
            SaveManager::Instance->SaveData("destination", entranceCtx->entranceOverrides[i].destination);
            SaveManager::Instance->SaveData("override", entranceCtx->entranceOverrides[i].override);
            SaveManager::Instance->SaveData("overrideDestination",
                                            entranceCtx->entranceOverrides[i].overrideDestination);
        });
    });

    SaveManager::Instance->SaveArray("seed", randoContext->hashIconIndexes.size(), [&](size_t i) {
        SaveManager::Instance->SaveData("", randoContext->hashIconIndexes[i]);
    });

    SaveManager::Instance->SaveData("inputSeed", randoContext->GetSeedString());

    SaveManager::Instance->SaveData("finalSeed", randoContext->GetSeed());

    SaveManager::Instance->SaveArray("randoSettings", RSK_MAX, [&](size_t i) {
        SaveManager::Instance->SaveData("", randoContext->GetOption((RandomizerSettingKey(i))).Get());
    });

    SaveManager::Instance->SaveArray("hintLocations", RH_MAX, [&](size_t i) {
        auto hint = randoContext->GetHint(RandomizerHint(i));
        // RANDOTODO a way for saveData to accept a raw JSON would make maintaining hint code nicer.
        // save manager forces code rewrites between the spoiler log and internal saves, when the code needs to do the
        // exact same thing in cases where data needs to be loaded in from the spoiler log for plando mode. fails as
        // push_back is ambiguous
        // SaveManager::Instance->SaveData(Rando::StaticData::hintNames[(uint32_t)hint].GetEnglish(), hint->toJSON());
        SaveManager::Instance->SaveStruct("", [&]() {
            bool enabled = hint->IsEnabled();
            SaveManager::Instance->SaveData("enabled", enabled);
            if (enabled) {
                std::vector<std::string> messages = hint->GetAllMessageStrings(MF_RAW);
                SaveManager::Instance->SaveArray("messages", messages.size(),
                                                 [&](size_t i) { SaveManager::Instance->SaveData("", messages[i]); });

                SaveManager::Instance->SaveData("distribution", hint->GetDistribution());
                SaveManager::Instance->SaveData(
                    "type", Rando::StaticData::hintTypeNames[hint->GetHintType()].GetEnglish(MF_CLEAN));

                std::vector<RandomizerHintTextKey> hintKeys = hint->GetHintTextKeys();
                SaveManager::Instance->SaveArray("hintKeys", hintKeys.size(),
                                                 [&](size_t i) { SaveManager::Instance->SaveData("", hintKeys[i]); });

                std::vector<RandomizerCheck> locations = hint->GetHintedLocations();
                SaveManager::Instance->SaveArray("locations", locations.size(), [&](size_t i) {
                    SaveManager::Instance->SaveData("", Rando::StaticData::GetLocation(locations[i])->GetName());
                });

                std::vector<RandomizerGet> items = hint->GetHintedItems();
                SaveManager::Instance->SaveArray("items", items.size(), [&](size_t i) {
                    SaveManager::Instance->SaveData("",
                                                    Rando::StaticData::GetItemTable()[items[i]].GetName().GetEnglish());
                });

                std::vector<uint8_t> itemNamesChosen = hint->GetItemNamesChosen();
                SaveManager::Instance->SaveArray("itemNamesChosen", itemNamesChosen.size(), [&](size_t i) {
                    SaveManager::Instance->SaveData("", itemNamesChosen[i]);
                });

                std::vector<uint8_t> hintTextsChosen = hint->GetHintTextsChosen();
                SaveManager::Instance->SaveArray("hintTextsChosen", hintTextsChosen.size(), [&](size_t i) {
                    SaveManager::Instance->SaveData("", hintTextsChosen[i]);
                });

                std::vector<uint8_t> areaTextsChosen = hint->GetAreaTextsChosen();
                SaveManager::Instance->SaveArray("areaTextsChosen", areaTextsChosen.size(), [&](size_t i) {
                    SaveManager::Instance->SaveData("", areaTextsChosen[i]);
                });

                std::vector<RandomizerArea> areas = hint->GetHintedAreas();
                SaveManager::Instance->SaveArray("areas", areas.size(), [&](size_t i) {
                    SaveManager::Instance->SaveData(
                        "", Rando::StaticData::hintTextTable[Rando::StaticData::areaNames[areas[i]]]
                                .GetClear()
                                .GetForCurrentLanguage(MF_CLEAN));
                });

                std::vector<TrialKey> trials = hint->GetHintedTrials();
                SaveManager::Instance->SaveArray("trials", trials.size(), [&](size_t i) {
                    SaveManager::Instance->SaveData(
                        "", randoContext->GetTrial(trials[i])->GetName().GetForCurrentLanguage(MF_CLEAN));
                });

                SaveManager::Instance->SaveData("num", hint->GetNum());
            }
        });
    });

    SaveManager::Instance->SaveData("triforcePiecesCollected",
                                    saveContext.ship.quest.data.randomizer.triforcePiecesCollected);
    SaveManager::Instance->SaveData("bombchuUpgradeLevel", saveContext.ship.quest.data.randomizer.bombchuUpgradeLevel);
    SaveManager::Instance->SaveData("silverShadowBlades", gSaveContext.ship.quest.data.randomizer.silverShadowBlades);
    SaveManager::Instance->SaveData("silverShadowPit", gSaveContext.ship.quest.data.randomizer.silverShadowPit);
    SaveManager::Instance->SaveData("silverShadowSpikes", gSaveContext.ship.quest.data.randomizer.silverShadowSpikes);
    SaveManager::Instance->SaveData("silverSpiritChild", gSaveContext.ship.quest.data.randomizer.silverSpiritChild);
    SaveManager::Instance->SaveData("silverSpiritSun", gSaveContext.ship.quest.data.randomizer.silverSpiritSun);
    SaveManager::Instance->SaveData("silverSpiritBoulders",
                                    gSaveContext.ship.quest.data.randomizer.silverSpiritBoulders);
    SaveManager::Instance->SaveData("silverBotw", gSaveContext.ship.quest.data.randomizer.silverBotw);
    SaveManager::Instance->SaveData("silverIceCavernBlades",
                                    gSaveContext.ship.quest.data.randomizer.silverIceCavernBlades);
    SaveManager::Instance->SaveData("silverIceCavernBlock",
                                    gSaveContext.ship.quest.data.randomizer.silverIceCavernBlock);
    SaveManager::Instance->SaveData("silverGtgSlope", gSaveContext.ship.quest.data.randomizer.silverGtgSlope);
    SaveManager::Instance->SaveData("silverGtgLava", gSaveContext.ship.quest.data.randomizer.silverGtgLava);
    SaveManager::Instance->SaveData("silverGtgWater", gSaveContext.ship.quest.data.randomizer.silverGtgWater);
    SaveManager::Instance->SaveData("silverGanonLight", gSaveContext.ship.quest.data.randomizer.silverGanonLight);
    SaveManager::Instance->SaveData("silverGanonForest", gSaveContext.ship.quest.data.randomizer.silverGanonForest);
    SaveManager::Instance->SaveData("silverGanonFire", gSaveContext.ship.quest.data.randomizer.silverGanonFire);
    SaveManager::Instance->SaveData("silverGanonSpirit", gSaveContext.ship.quest.data.randomizer.silverGanonSpirit);
    SaveManager::Instance->SaveData("silverMqDodongosCavern",
                                    gSaveContext.ship.quest.data.randomizer.silverMqDodongosCavern);
    SaveManager::Instance->SaveData("silverMqShadowInvisibleBlades",
                                    gSaveContext.ship.quest.data.randomizer.silverMqShadowInvisibleBlades);
    SaveManager::Instance->SaveData("silverMqSpiritLobby", gSaveContext.ship.quest.data.randomizer.silverMqSpiritLobby);
    SaveManager::Instance->SaveData("silverMqSpiritBigWall",
                                    gSaveContext.ship.quest.data.randomizer.silverMqSpiritBigWall);
    SaveManager::Instance->SaveData("silverMqGanonWater", gSaveContext.ship.quest.data.randomizer.silverMqGanonWater);
    SaveManager::Instance->SaveData("silverMqGanonShadow", gSaveContext.ship.quest.data.randomizer.silverMqGanonShadow);

    SaveManager::Instance->SaveData("pendingIceTrapCount", saveContext.ship.pendingIceTrapCount);

    std::shared_ptr<Randomizer> randomizer = OTRGlobals::Instance->gRandomizer;

    SaveManager::Instance->SaveData("masterQuestDungeonCount", randoContext->GetDungeons()->CountMQ());

    SaveManager::Instance->SaveArray("masterQuestDungeons", randoContext->GetDungeons()->GetDungeonListSize(),
                                     [&](size_t i) {
                                         if (randoContext->GetDungeon(i)->IsMQ()) {
                                             SaveManager::Instance->SaveData("", i);
                                         }
                                     });

    SaveManager::Instance->SaveArray("requiredTrials", randoContext->GetTrials()->GetTrialListSize(), [&](size_t i) {
        if (randoContext->GetTrial(i)->IsRequired()) {
            SaveManager::Instance->SaveData("", i);
        }
    });

    SaveManager::Instance->SaveArray("trickOptions", RT_MAX, [&](size_t i) {
        SaveManager::Instance->SaveData("", randoContext->GetTrickOption(RandomizerTrick(i)).Get());
    });
}

// Init() here is an extension of InitSram, and thus not truly an initializer for SaveManager itself. don't put any
// class initialization stuff here
void SaveManager::Init() {
    // Wait on saves that snuck through the Wait in OnExitGame
    ThreadPoolWait();
    const std::filesystem::path sSavePath(Ship::Context::GetPathRelativeToAppDirectory("Save"));
    const std::filesystem::path sGlobalPath = sSavePath / std::string("global.sav");
    auto sOldSavePath = Ship::Context::GetPathRelativeToAppDirectory("oot_save.sav");
    auto sOldBackupSavePath = Ship::Context::GetPathRelativeToAppDirectory("oot_save.bak");

    // If the save directory does not exist, create it
    if (!std::filesystem::exists(sSavePath)) {
        std::filesystem::create_directory(sSavePath);
    }

    // C5: temporary/recovery sidecars without a corresponding main save are orphaned. Remove only
    // these three known sidecars; timestamped quarantine .bak evidence is deliberately untouched.
    for (int fileNum = 0; fileNum < MaxFiles; ++fileNum) {
        const std::filesystem::path mainPath = GetFileName(fileNum);
        if (!std::filesystem::exists(mainPath)) RemoveSaveSidecars(mainPath);
    }

    // If there is a lingering unversioned save, convert it
    if (std::filesystem::exists(sOldSavePath)) {
        ConvertFromUnversioned();
        std::filesystem::rename(sOldSavePath, sOldBackupSavePath);
    }

    // If the global save file exist, load it. Otherwise, create it.
    if (std::filesystem::exists(sGlobalPath)) {
        std::ifstream input(sGlobalPath);

        nlohmann::json globalBlock;
        input >> globalBlock;

        if (!globalBlock.contains("version")) {
            SPDLOG_WARN("Global save does not contain a version. We are reconstructing it.");
            CreateDefaultGlobal();
            return;
        }

        switch (globalBlock["version"].get<int>()) {
            case 1:
                currentJsonContext = &globalBlock;
                LoadData("audioSetting", gSaveContext.audioSetting);
                LoadData("zTargetSetting", gSaveContext.zTargetSetting);
                LoadData("language", gSaveContext.language);
                break;
            default:
                SPDLOG_WARN("Global save has a unrecognized version. We are reconstructing it.");
                CreateDefaultGlobal();
                break;
        }
    } else {
        CreateDefaultGlobal();
    }

    // Load files to initialize metadata
    for (int fileNum = 0; fileNum < MaxFiles; fileNum++) {
        if (std::filesystem::exists(GetFileName(fileNum))) {
            StartupCheckAndInitMeta(fileNum);
        }
    }
    saveBlock = nlohmann::json::object();
    saveBlockFileNum = -1;
    OTRGlobals::Instance->gRandoContext->ClearItemLocations();
}

static void RegisterUnreadableSavePopup(int fileNum) {
    SohGui::RegisterPopup("Unreadable Save", "The file in slot " + std::to_string(fileNum + 1) +
                                                 " could not be read, so the slot is shown as empty.\n" +
                                                 "The file has been left on disk untouched.");
}

static void RegisterRefusedSavePopup(int fileNum, SaveLoadStatus status, const std::string& detail) {
    const char* why = "could not be read";
    switch (status) {
        case SAVE_LOAD_INCOMPATIBLE:
            why = "was saved by an incompatible version of the game";
            break;
        case SAVE_LOAD_INCONSISTENT:
            why = "has inconsistent contents (both a combined and a split save layout)";
            break;
        case SAVE_LOAD_UNSUPPORTED:
            why = "is a split-format save type this version does not support";
            break;
        default:
            break;
    }
    SohGui::RegisterPopup("Unreadable Save", "The file in slot " + std::to_string(fileNum + 1) + " " + why +
                                                 ", so the slot cannot be loaded.\n" + detail + "\n" +
                                                 "The file has been left on disk untouched.");
}

static SaveLoadStatus SaveLoadStatusFromSlotClass(ootsplit::SlotClass cls) {
    switch (cls) {
        case ootsplit::SlotClass::Legacy:
        case ootsplit::SlotClass::Split:
            return SAVE_LOAD_OK;
        case ootsplit::SlotClass::Incompatible:
            return SAVE_LOAD_INCOMPATIBLE;
        case ootsplit::SlotClass::Inconsistent:
            return SAVE_LOAD_INCONSISTENT;
        case ootsplit::SlotClass::Unsupported:
            return SAVE_LOAD_UNSUPPORTED;
        case ootsplit::SlotClass::Damaged:
            break;
    }
    return SAVE_LOAD_DAMAGED;
}

// Copies the 23 extracted metadata fields (ootsplit::ExtractSlotMeta, vanilla only) into a slot's meta info. Same field-by-field
// result as the legacy inline scan for a vanilla file. On any type error the slot is left invalid and false is returned.
static bool FillVanillaMetaFromExtracted(SaveFileMetaInfo& info, const nlohmann::json& m) {
    try {
        info.deaths = m.at("deaths").get<u16>();
        for (int i = 0; i < ARRAY_COUNT(info.playerName); i++) {
            info.playerName[i] = m.at("playerName").at(i).get<u8>();
        }
        info.healthCapacity = m.at("healthCapacity").get<u16>();
        info.questItems = m.at("questItems").get<u32>();
        for (int i = 0; i < ARRAY_COUNT(info.inventoryItems); i++) {
            info.inventoryItems[i] = m.at("inventoryItems").at(i).get<u8>();
        }
        info.equipment = m.at("equipment").get<u16>();
        info.upgrades = m.at("upgrades").get<u32>();
        info.isMagicAcquired = m.at("isMagicAcquired").get<u8>();
        info.isDoubleMagicAcquired = m.at("isDoubleMagicAcquired").get<u8>();
        info.rupees = m.at("rupees").get<s16>();
        info.gsTokens = m.at("gsTokens").get<s16>();
        info.isDoubleDefenseAcquired = m.at("isDoubleDefenseAcquired").get<u8>();
        info.filenameLanguage = m.at("filenameLanguage").get<s32>();
        info.defense = m.at("defense").get<s8>();
        info.health = m.at("health").get<u16>();
        const bool isMasterQuest = m.at("requiresMasterQuest").get<bool>();
        info.requiresOriginal = !isMasterQuest;
        info.requiresMasterQuest = isMasterQuest;
        info.quest = isMasterQuest ? QUEST_MASTER : QUEST_NORMAL;
        info.gregFound = false;
        info.hasWallet = true;
        info.triforcePieces = 0;
        info.maxTriforcePieces = 0;
        info.hasFishingRod = true;
        info.fishingPoleShuffled = false;
        info.buildVersionMajor = m.at("buildVersionMajor").get<s16>();
        info.buildVersionMinor = m.at("buildVersionMinor").get<s16>();
        info.buildVersionPatch = m.at("buildVersionPatch").get<s16>();
        SohUtils::CopyStringToCharArray(info.buildVersion, m.at("buildVersion").get<std::string>(),
                                        ARRAY_COUNT(info.buildVersion));
        info.valid = true;
        return true;
    } catch (const std::exception&) {
        info.valid = false;
        return false;
    }
}

// Reads and classifies a slot file. It updates per-slot write-safety/status markers under saveMtx, but does not modify
// on-disk bytes or load anything into game state.
SaveManager::LoadPlan SaveManager::PrepareLoad(int fileNum) {
    LoadPlan plan;
    std::filesystem::path fileName = GetFileName(fileNum);
    // saveMtx is held for the whole function: reading/parsing the file, classifying it and updating split-format/refusal markers are
    // one atomic step with respect to SaveFileThreaded, so a writer cannot act on a file before its classification is published.
    // Callers must not hold saveMtx (it is not recursive); ClassifySlot is pure and takes no locks.
    std::lock_guard<std::mutex> guard(saveMtx);
    plan.fileExists = std::filesystem::exists(fileName);
    if (!plan.fileExists) {
        plan.status = SAVE_LOAD_OK; // no file: an empty slot, nothing to refuse
        fileMetaInfo[fileNum].splitFormat = false; // a genuinely absent file cannot be split
        return plan;
    }
    {
        std::ifstream input(fileName);
        try {
            input >> plan.file;
            plan.parsed = true;
        } catch (const std::exception& e) {
            plan.detail = e.what();
            plan.file = nlohmann::json::object();
            plan.status = SAVE_LOAD_DAMAGED;
            // Publish the refusal while saveMtx is still held. A queued writer must not observe the
            // previous SAVE_LOAD_OK status and overwrite a file that this scan could not parse.
            fileMetaInfo[fileNum].valid = false;
            fileMetaInfo[fileNum].slotStatus = plan.status;
            return plan; // format unidentifiable: the existing splitFormat marker is preserved
        }
    }
    ootsplit::SlotClassification cls = ootsplit::ClassifySlot(plan.file);
    plan.classification = ootsplit::SlotClassName(cls.cls);
    plan.status = SaveLoadStatusFromSlotClass(cls.cls);
    plan.splitForm = cls.splitForm;
    plan.detail = cls.reason;
    if (plan.status != SAVE_LOAD_OK) {
        // Keep the write refusal atomic with classification. In particular, a damaged legacy-shaped file
        // must be marked non-OK before a queued worker can acquire saveMtx and consider writing it.
        fileMetaInfo[fileNum].valid = false;
        fileMetaInfo[fileNum].slotStatus = plan.status;
    }
    // Track the physical format of this slot's file. splitForm (not just a loadable split) so a split-shaped file that was
    // refused is still never overwritten by the legacy writer. A classified Legacy file clears the marker; anything that could
    // not be identified (parse failure above, or a refusal that is not split-shaped) leaves the existing marker as it was.
    if (cls.splitForm) {
        fileMetaInfo[fileNum].splitFormat = true;
    } else if (cls.cls == ootsplit::SlotClass::Legacy) {
        fileMetaInfo[fileNum].splitFormat = false;
    }
    if (cls.cls == ootsplit::SlotClass::Split) {
        plan.isSplit = true;
        plan.legacy = std::move(cls.legacy);
    }
    return plan;
}

void SaveManager::StartupCheckAndInitMeta(int fileNum) {
    SPDLOG_INFO("Init Meta - fileNum: {}", fileNum);
    std::filesystem::path fileName = GetFileName(fileNum);
    fileMetaInfo[fileNum].slotStatus = SAVE_LOAD_OK;

    LoadPlan plan = PrepareLoad(fileNum);
    if (!plan.fileExists) {
        return; // vanished between the exists() check and now: nothing to scan
    }
    if (!plan.parsed) {
        SPDLOG_ERROR("Save at {} could not be parsed: {}", fileName.string(), plan.detail);
        fileMetaInfo[fileNum].slotStatus = SAVE_LOAD_DAMAGED;
        RegisterUnreadableSavePopup(fileNum);
        return;
    }
    if (plan.status != SAVE_LOAD_OK) {
        fileMetaInfo[fileNum].slotStatus = plan.status;
        if (plan.status == SAVE_LOAD_DAMAGED && !plan.splitForm && !plan.file.is_object()) {
            // not even a JSON object: same as an unparseable file
            RegisterUnreadableSavePopup(fileNum);
        } else if (plan.status == SAVE_LOAD_DAMAGED && !plan.splitForm && !plan.file.contains("version")) {
            // pre-existing behavior for a legacy-shaped file with no version: log and hide the slot, no popup
            SPDLOG_ERROR("Save at {} contains no version", fileName.string());
            assert(false);
        } else {
            SPDLOG_ERROR("Save at {} refused ({}): {}", fileName.string(), plan.classification, plan.detail);
            RegisterRefusedSavePopup(fileNum, plan.status, plan.detail);
        }
        // Never rewrite, rename or quarantine here: the file stays on disk exactly as found.
        return;
    }

    if (plan.isSplit) {
        // Split form: metadata comes from the in-memory recombined legacy form. None of the legacy rewrite/rename handling
        // below applies, and nothing is written, so a split file can never be rewritten or renamed by the startup scan.
        std::string metaErr;
        std::optional<nlohmann::json> meta = ootsplit::ExtractSlotMetaFromContainer(plan.legacy, &metaErr);
        if (!meta.has_value()) {
            SPDLOG_ERROR("Save at {} could not be read: {}", fileName.string(), metaErr);
            fileMetaInfo[fileNum].valid = false;
            fileMetaInfo[fileNum].slotStatus = SAVE_LOAD_DAMAGED;
            RegisterUnreadableSavePopup(fileNum);
            return;
        }
        if (!FillVanillaMetaFromExtracted(fileMetaInfo[fileNum], *meta)) {
            SPDLOG_ERROR("Save at {} could not be read: unexpected metadata types", fileName.string());
            fileMetaInfo[fileNum].slotStatus = SAVE_LOAD_DAMAGED;
            RegisterUnreadableSavePopup(fileNum);
        }
        return;
    }

    // Legacy form (any fileType): the pre-existing handling, unchanged except that the file was read by PrepareLoad.
    nlohmann::json metaSaveBlock = std::move(plan.file);
    nlohmann::json& sections = metaSaveBlock["sections"];
    if (sections.contains("randomizer")) {
        // Old vanilla saves had a randomizer section from shared save block, so having section doesn't make a file
        // rando. Newer saves say so with fileType; older ones we infer by inspecting randomizer section.
        bool isRandoFile;
        if (metaSaveBlock.contains("fileType")) {
            isRandoFile = metaSaveBlock["fileType"] != FILE_TYPE_SAVE_VANILLA;
        } else {
            nlohmann::json& randoData = sections["randomizer"]["data"];
            isRandoFile = !randoData.empty() && !randoData.contains("aat0") && !randoData["entrances"].empty() &&
                          sections.contains("sohStats") &&
                          !SohUtils::IsStringEmpty(sections["sohStats"]["data"].value("buildVersion", ""s));
        }
        if (!isRandoFile) {
            SohGui::RegisterPopup(
                "Loading old file",
                "The file in slot " + std::to_string(fileNum + 1) +
                    " appears to contain randomizer data, but is a very old format or is empty.\n" +
                    "The randomizer data has been removed, and this file will be treated as a vanilla "
                    "file.\nIf this was a vanilla file, it still is, and you shouldn't see this "
                    "message again.\n" +
                    "If this was a randomizer file, the file will not work, and should be deleted.");
            sections.erase("randomizer");
            metaSaveBlock["fileType"] = FILE_TYPE_SAVE_VANILLA;
            std::lock_guard<std::mutex> guard(saveMtx);
            WriteFileSafely(fileName, metaSaveBlock.dump(1));
        } else {
            nlohmann::json& statsBlock = sections["sohStats"]["data"];
            s16 major = statsBlock.value("buildVersionMajor", 0);
            s16 minor = statsBlock.value("buildVersionMinor", 0);
            s16 patch = statsBlock.value("buildVersionPatch", 0);
            // block loading outdated rando save
            if (!(major == gBuildVersionMajor && minor == gBuildVersionMinor && patch == gBuildVersionPatch)) {
                std::string newFileName =
                    Ship::Context::GetPathRelativeToAppDirectory("Save") +
                    ("/file" + std::to_string(fileNum + 1) + "-" + std::to_string(GetUnixTimestamp()) + ".bak");
#if defined(__SWITCH__) || defined(__WIIU__)
                copy_file(fileName.c_str(), newFileName.c_str());
                std::filesystem::remove(fileName);
#else
                std::filesystem::rename(fileName, newFileName);
#endif
                SohGui::RegisterPopup(
                    "Outdated Randomizer Save",
                    "The SoH version in the file in slot " + std::to_string(fileNum + 1) +
                        " does not match the currently running version.\n" +
                        "Non-matching rando saves are unsupported, and the file has been renamed to\n    " +
                        newFileName + "\nIf this was not in error, the file should be deleted.");
                return;
            }
        }
    }
    int fileType = metaSaveBlock.value("fileType", (int)FILE_TYPE_SAVE_VANILLA);
    bool isRando = fileType == FILE_TYPE_SAVE_RANDO;

    if (fileType == FILE_TYPE_SAVE_VANILLA) {
        // Vanilla legacy slots use the same pure extractor as split slots, so both paths yield identical metadata.
        std::string metaErr;
        std::optional<nlohmann::json> meta = ootsplit::ExtractSlotMetaFromContainer(metaSaveBlock, &metaErr);
        if (meta.has_value() && FillVanillaMetaFromExtracted(fileMetaInfo[fileNum], *meta)) {
            return;
        }
        SPDLOG_ERROR("Save at {} could not be read: {}", fileName.string(), metaErr);
        fileMetaInfo[fileNum].valid = false;
        fileMetaInfo[fileNum].slotStatus = SAVE_LOAD_DAMAGED;
        RegisterUnreadableSavePopup(fileNum);
        return;
    }

    // Keys that came and went between base section versions are read with defaults, the rest are covered by the
    // catch: a file we can't make sense of is left on disk and hidden rather than taking the game down.
    try {
        fileMetaInfo[fileNum].valid = true;
        nlohmann::json& baseBlock = sections["base"]["data"];
        fileMetaInfo[fileNum].deaths = baseBlock["deaths"];
        for (int i = 0; i < ARRAY_COUNT(fileMetaInfo[fileNum].playerName); i++) {
            fileMetaInfo[fileNum].playerName[i] = baseBlock["playerName"][i];
        }
        fileMetaInfo[fileNum].healthCapacity = baseBlock["healthCapacity"];
        fileMetaInfo[fileNum].questItems = baseBlock["inventory"]["questItems"];
        for (int i = 0; i < ARRAY_COUNT(fileMetaInfo[fileNum].inventoryItems); i++) {
            fileMetaInfo[fileNum].inventoryItems[i] = baseBlock["inventory"]["items"][i];
        }
        fileMetaInfo[fileNum].equipment = baseBlock["inventory"]["equipment"];
        fileMetaInfo[fileNum].upgrades = baseBlock["inventory"]["upgrades"];
        fileMetaInfo[fileNum].isMagicAcquired = baseBlock["isMagicAcquired"];
        fileMetaInfo[fileNum].isDoubleMagicAcquired = baseBlock["isDoubleMagicAcquired"];
        fileMetaInfo[fileNum].rupees = baseBlock["rupees"];
        fileMetaInfo[fileNum].gsTokens = baseBlock["inventory"]["gsTokens"];
        // base version 1 and 2 called this doubleDefense
        fileMetaInfo[fileNum].isDoubleDefenseAcquired =
            baseBlock.value("isDoubleDefenseAcquired", baseBlock.value("doubleDefense", 0));
        fileMetaInfo[fileNum].gregFound = false;
        fileMetaInfo[fileNum].filenameLanguage = baseBlock.value("filenameLanguage", 0);
        fileMetaInfo[fileNum].hasWallet = !isRando;
        fileMetaInfo[fileNum].triforcePieces = 0;
        fileMetaInfo[fileNum].maxTriforcePieces = 0;
        fileMetaInfo[fileNum].hasFishingRod = !isRando;
        fileMetaInfo[fileNum].fishingPoleShuffled = false;
        fileMetaInfo[fileNum].defense = baseBlock["inventory"]["defenseHearts"];
        fileMetaInfo[fileNum].health = baseBlock["health"];

        // isMasterQuest arrived in base version 2
        bool isMasterQuest = baseBlock.value("isMasterQuest", false);
        fileMetaInfo[fileNum].requiresOriginal = !isMasterQuest;
        fileMetaInfo[fileNum].requiresMasterQuest = isMasterQuest;

        if (fileType == FILE_TYPE_SAVE_SPEEDRUN) {
            fileMetaInfo[fileNum].quest = isMasterQuest ? QUEST_SPEEDRUN_MASTER : QUEST_SPEEDRUN;
        } else {
            fileMetaInfo[fileNum].quest = isMasterQuest ? QUEST_MASTER : QUEST_NORMAL;
        }
        if (isRando) {
            fileMetaInfo[fileNum].quest = QUEST_RANDOMIZER;
            nlohmann::json& randoBlock = sections["randomizer"]["data"];

            for (int i = 0; i < ARRAY_COUNT(fileMetaInfo[fileNum].seedHash); i++) {
                fileMetaInfo[fileNum].seedHash[i] = randoBlock["seed"][i];
            }
            fileMetaInfo[fileNum].gregFound =
                (int16_t)baseBlock["randomizerInf"][RAND_INF_GREG_FOUND >> 4] & (1 << (RAND_INF_GREG_FOUND & 0xF));
            fileMetaInfo[fileNum].hasWallet =
                (int16_t)baseBlock["randomizerInf"][RAND_INF_HAS_WALLET >> 4] & (1 << (RAND_INF_HAS_WALLET & 0xF));
            fileMetaInfo[fileNum].triforcePieces = randoBlock.value("triforcePiecesCollected", 0);
            nlohmann::json& randoSettings = randoBlock["randoSettings"];
            fileMetaInfo[fileNum].maxTriforcePieces = randoSettings[RSK_TRIFORCE_HUNT_PIECES_TOTAL].get<uint8_t>();
            fileMetaInfo[fileNum].hasFishingRod =
                (int16_t)baseBlock["randomizerInf"][RAND_INF_FISHING_POLE_FOUND >> 4] &
                (1 << (RAND_INF_FISHING_POLE_FOUND & 0xF));
            fileMetaInfo[fileNum].fishingPoleShuffled = randoSettings[RSK_SHUFFLE_FISHING_POLE].get<uint8_t>() != 0;
            fileMetaInfo[fileNum].requiresMasterQuest = randoBlock["masterQuestDungeonCount"] > 0;
            // If the file is not marked as Master Quest, it could still theoretically be a rando save with all 12 MQ
            // dungeons, in which case we don't actually require a vanilla OTR.
            fileMetaInfo[fileNum].requiresOriginal = randoBlock["masterQuestDungeonCount"] < 12;
        }

        nlohmann::json& statsBlock = sections["sohStats"]["data"];
        fileMetaInfo[fileNum].buildVersionMajor = statsBlock.value("buildVersionMajor", 0);
        fileMetaInfo[fileNum].buildVersionMinor = statsBlock.value("buildVersionMinor", 0);
        fileMetaInfo[fileNum].buildVersionPatch = statsBlock.value("buildVersionPatch", 0);
        SohUtils::CopyStringToCharArray(fileMetaInfo[fileNum].buildVersion, statsBlock.value("buildVersion", ""s),
                                        ARRAY_COUNT(fileMetaInfo[fileNum].buildVersion));
    } catch (const std::exception& e) {
        SPDLOG_ERROR("Save at {} could not be read: {}", fileName.string(), e.what());
        fileMetaInfo[fileNum].valid = false;
        fileMetaInfo[fileNum].slotStatus = SAVE_LOAD_DAMAGED;
        RegisterUnreadableSavePopup(fileNum);
    }
}

void SaveManager::InitMeta(int fileNum) {
    fileMetaInfo[fileNum].valid = true;
    fileMetaInfo[fileNum].deaths = gSaveContext.deaths;
    for (int i = 0; i < ARRAY_COUNT(fileMetaInfo[fileNum].playerName); i++) {
        fileMetaInfo[fileNum].playerName[i] = gSaveContext.playerName[i];
    }
    fileMetaInfo[fileNum].healthCapacity = gSaveContext.healthCapacity;
    fileMetaInfo[fileNum].questItems = gSaveContext.inventory.questItems;
    for (int i = 0; i < ARRAY_COUNT(fileMetaInfo[fileNum].inventoryItems); i++) {
        fileMetaInfo[fileNum].inventoryItems[i] = gSaveContext.inventory.items[i];
    }
    fileMetaInfo[fileNum].equipment = gSaveContext.inventory.equipment;
    fileMetaInfo[fileNum].upgrades = gSaveContext.inventory.upgrades;
    fileMetaInfo[fileNum].isMagicAcquired = gSaveContext.isMagicAcquired;
    fileMetaInfo[fileNum].isDoubleMagicAcquired = gSaveContext.isDoubleMagicAcquired;
    fileMetaInfo[fileNum].rupees = gSaveContext.rupees;
    fileMetaInfo[fileNum].gsTokens = gSaveContext.inventory.gsTokens;
    fileMetaInfo[fileNum].isDoubleDefenseAcquired = gSaveContext.isDoubleDefenseAcquired;
    fileMetaInfo[fileNum].gregFound = Flags_GetRandomizerInf(RAND_INF_GREG_FOUND);
    fileMetaInfo[fileNum].filenameLanguage = gSaveContext.ship.filenameLanguage;
    fileMetaInfo[fileNum].hasWallet = Flags_GetRandomizerInf(RAND_INF_HAS_WALLET) || !IS_RANDO;
    fileMetaInfo[fileNum].triforcePieces =
        IS_RANDO ? gSaveContext.ship.quest.data.randomizer.triforcePiecesCollected : 0;
    fileMetaInfo[fileNum].hasFishingRod = Flags_GetRandomizerInf(RAND_INF_FISHING_POLE_FOUND) || !IS_RANDO;
    fileMetaInfo[fileNum].defense = gSaveContext.inventory.defenseHearts;
    fileMetaInfo[fileNum].health = gSaveContext.health;
    auto randoContext = Rando::Context::GetInstance();

    fileMetaInfo[fileNum].maxTriforcePieces =
        IS_RANDO ? randoContext->GetOption(RSK_TRIFORCE_HUNT_PIECES_TOTAL).Get() : 0;
    fileMetaInfo[fileNum].fishingPoleShuffled =
        IS_RANDO ? (bool)randoContext->GetOption(RSK_SHUFFLE_FISHING_POLE) : false;

    for (int i = 0; i < ARRAY_COUNT(fileMetaInfo[fileNum].seedHash); i++) {
        fileMetaInfo[fileNum].seedHash[i] = randoContext->hashIconIndexes[i];
    }

    fileMetaInfo[fileNum].quest = gSaveContext.ship.quest.id;
    // If the file is marked as a Master Quest file or if we're randomized and have at least one master quest dungeon,
    // we need the mq otr.
    fileMetaInfo[fileNum].requiresMasterQuest =
        IS_MASTER_QUEST || (IS_RANDO && randoContext->GetDungeons()->CountMQ() > 0);
    // If the file is not marked as Master Quest, it could still theoretically be a rando save with all 12 MQ dungeons,
    // in which case we don't actually require a vanilla OTR.
    fileMetaInfo[fileNum].requiresOriginal =
        !IS_MASTER_QUEST && (!IS_RANDO || randoContext->GetDungeons()->CountMQ() < 12);

    fileMetaInfo[fileNum].buildVersionMajor = gSaveContext.ship.stats.buildVersionMajor;
    fileMetaInfo[fileNum].buildVersionMinor = gSaveContext.ship.stats.buildVersionMinor;
    fileMetaInfo[fileNum].buildVersionPatch = gSaveContext.ship.stats.buildVersionPatch;
    SohUtils::CopyStringToCharArray(fileMetaInfo[fileNum].buildVersion, gSaveContext.ship.stats.buildVersion,
                                    ARRAY_COUNT(fileMetaInfo[fileNum].buildVersion));
}

void SaveManager::InitFile(bool isDebug) {
    for (InitFunc& func : initFuncs) {
        func(isDebug);
    }
}

void SaveManager::InitFileImpl(bool isDebug) {
    if (isDebug) {
        InitFileDebug();
    } else {
        InitFileNormal();
    }
}

void SaveManager::InitFileNormal() {
    gSaveContext.totalDays = 0;
    gSaveContext.bgsDayCount = 0;

    gSaveContext.deaths = 0;
    if (ResourceMgr_GetGameRegion(0) == GAME_REGION_PAL && gSaveContext.language != LANGUAGE_JPN) {
        for (int i = 0; i < ARRAY_COUNT(gSaveContext.playerName); i++) {
            gSaveContext.playerName[i] = 0x3E;
        }
        gSaveContext.ship.filenameLanguage = NAME_LANGUAGE_PAL;
    } else { // GAME_REGION_NTSC
        for (int i = 0; i < ARRAY_COUNT(gSaveContext.playerName); i++) {
            gSaveContext.playerName[i] = 0xDF;
        }
        gSaveContext.ship.filenameLanguage =
            (gSaveContext.language == LANGUAGE_JPN) ? NAME_LANGUAGE_NTSC_JPN : NAME_LANGUAGE_NTSC_ENG;
    }
    gSaveContext.healthCapacity = STARTING_HEALTH;
    gSaveContext.health = STARTING_HEALTH;
    gSaveContext.magicLevel = 0;
    gSaveContext.magic = MAGIC_NORMAL_METER;
    gSaveContext.rupees = 0;
    gSaveContext.swordHealth = 0;
    gSaveContext.naviTimer = 0;
    gSaveContext.isMagicAcquired = 0;
    gSaveContext.isDoubleMagicAcquired = 0;
    gSaveContext.isDoubleDefenseAcquired = 0;
    gSaveContext.bgsFlag = 0;
    gSaveContext.ocarinaGameRoundNum = 0;
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.childEquips.buttonItems); button++) {
        gSaveContext.childEquips.buttonItems[button] = ITEM_NONE;
    }
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.childEquips.cButtonSlots); button++) {
        gSaveContext.childEquips.cButtonSlots[button] = SLOT_NONE;
    }
    gSaveContext.childEquips.equipment = 0;
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.adultEquips.buttonItems); button++) {
        gSaveContext.adultEquips.buttonItems[button] = ITEM_NONE;
    }
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.adultEquips.cButtonSlots); button++) {
        gSaveContext.adultEquips.cButtonSlots[button] = SLOT_NONE;
    }
    gSaveContext.adultEquips.equipment = 0;
    gSaveContext.unk_54 = 0;
    gSaveContext.savedSceneNum = SCENE_LINKS_HOUSE;

    // Equipment
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.equips.buttonItems); button++) {
        gSaveContext.equips.buttonItems[button] = ITEM_NONE;
    }
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.equips.cButtonSlots); button++) {
        gSaveContext.equips.cButtonSlots[button] = SLOT_NONE;
    }
    gSaveContext.equips.equipment = 0x1100;

    // Inventory
    for (int item = 0; item < ARRAY_COUNT(gSaveContext.inventory.items); item++) {
        gSaveContext.inventory.items[item] = ITEM_NONE;
    }
    for (int ammo = 0; ammo < ARRAY_COUNT(gSaveContext.inventory.ammo); ammo++) {
        gSaveContext.inventory.ammo[ammo] = 0;
    }
    gSaveContext.inventory.equipment = 0x1100;
    gSaveContext.inventory.upgrades = 0;
    gSaveContext.inventory.questItems = 0;
    for (int dungeon = 0; dungeon < ARRAY_COUNT(gSaveContext.inventory.dungeonItems); dungeon++) {
        gSaveContext.inventory.dungeonItems[dungeon] = 0;
    }
    for (int dungeon = 0; dungeon < ARRAY_COUNT(gSaveContext.inventory.dungeonKeys); dungeon++) {
        gSaveContext.inventory.dungeonKeys[dungeon] = static_cast<u8>(0xFF);
    }
    gSaveContext.inventory.defenseHearts = 0;
    gSaveContext.inventory.gsTokens = 0;
    for (int scene = 0; scene < ARRAY_COUNT(gSaveContext.sceneFlags); scene++) {
        gSaveContext.sceneFlags[scene].chest = 0;
        gSaveContext.sceneFlags[scene].swch = 0;
        gSaveContext.sceneFlags[scene].clear = 0;
        gSaveContext.sceneFlags[scene].collect = 0;
        gSaveContext.sceneFlags[scene].unk = 0;
        gSaveContext.sceneFlags[scene].rooms = 0;
        gSaveContext.sceneFlags[scene].floors = 0;
    }
    gSaveContext.fw.pos.x = 0;
    gSaveContext.fw.pos.y = 0;
    gSaveContext.fw.pos.z = 0;
    gSaveContext.fw.yaw = 0;
    gSaveContext.fw.playerParams = 0;
    gSaveContext.fw.entranceIndex = 0;
    gSaveContext.fw.roomIndex = 0;
    gSaveContext.fw.set = 0;
    gSaveContext.fw.tempSwchFlags = 0;
    gSaveContext.fw.tempCollectFlags = 0;
    for (int flag = 0; flag < ARRAY_COUNT(gSaveContext.gsFlags); flag++) {
        gSaveContext.gsFlags[flag] = 0;
    }
    for (int highscore = 0; highscore < ARRAY_COUNT(gSaveContext.highScores); highscore++) {
        gSaveContext.highScores[highscore] = 0;
    }
    for (int flag = 0; flag < ARRAY_COUNT(gSaveContext.eventChkInf); flag++) {
        gSaveContext.eventChkInf[flag] = 0;
    }
    for (int flag = 0; flag < ARRAY_COUNT(gSaveContext.itemGetInf); flag++) {
        gSaveContext.itemGetInf[flag] = 0;
    }
    for (int flag = 0; flag < ARRAY_COUNT(gSaveContext.infTable); flag++) {
        gSaveContext.infTable[flag] = 0;
    }
    // Currently randomizer flags are accessible from all quests
    for (int flag = 0; flag < ARRAY_COUNT(gSaveContext.ship.randomizerInf); flag++) {
        gSaveContext.ship.randomizerInf[flag] = 0;
    }
    gSaveContext.worldMapAreaData = 0;
    gSaveContext.scarecrowLongSongSet = 0;
    for (int i = 0; i < ARRAY_COUNT(gSaveContext.scarecrowLongSong); i++) {
        gSaveContext.scarecrowLongSong[i].pitch = 0;
        gSaveContext.scarecrowLongSong[i].length = 0;
        gSaveContext.scarecrowLongSong[i].volume = 0;
        gSaveContext.scarecrowLongSong[i].vibrato = 0;
        gSaveContext.scarecrowLongSong[i].bend = 0;
        gSaveContext.scarecrowLongSong[i].bFlat4Flag = 0;
    }
    gSaveContext.scarecrowSpawnSongSet = 0;
    for (int i = 0; i < ARRAY_COUNT(gSaveContext.scarecrowSpawnSong); i++) {
        gSaveContext.scarecrowSpawnSong[i].pitch = 0;
        gSaveContext.scarecrowSpawnSong[i].length = 0;
        gSaveContext.scarecrowSpawnSong[i].volume = 0;
        gSaveContext.scarecrowSpawnSong[i].vibrato = 0;
        gSaveContext.scarecrowSpawnSong[i].bend = 0;
        gSaveContext.scarecrowSpawnSong[i].bFlat4Flag = 0;
    }

    gSaveContext.horseData.scene = SCENE_HYRULE_FIELD;
    gSaveContext.horseData.pos.x = -1840;
    gSaveContext.horseData.pos.y = 72;
    gSaveContext.horseData.pos.z = 5497;
    gSaveContext.horseData.angle = -0x6AD9;
    gSaveContext.magicLevel = 0;
    gSaveContext.infTable[29] = 1;
    gSaveContext.sceneFlags[5].swch = 0x40000000;

    // SoH specific
    gSaveContext.ship.backupFW = gSaveContext.fw;
    gSaveContext.ship.pendingSale = ITEM_NONE;
    gSaveContext.ship.pendingSaleMod = MOD_NONE;
    gSaveContext.ship.pendingIceTrapCount = 0;
    gSaveContext.ship.maskMemory = PLAYER_MASK_NONE;

    // Init with normal quest unless only an MQ rom is provided
    gSaveContext.ship.quest.id = OTRGlobals::Instance->HasOriginal() ? QUEST_NORMAL : QUEST_MASTER;
}

// Debug saves start with shuffled abilities
static void SetDebugRandoAbilities() {
    static const std::array<RandomizerInf, 22> sFlags = {
        RAND_INF_CAN_SWIM,
        RAND_INF_CAN_CLIMB,
        RAND_INF_CAN_CRAWL,
        RAND_INF_CAN_GRAB,
        RAND_INF_CAN_OPEN_CHEST,
        RAND_INF_CAN_OPEN_LARGE_CHEST,
        RAND_INF_CAN_SPEAK_DEKU,
        RAND_INF_CAN_SPEAK_GERUDO,
        RAND_INF_CAN_SPEAK_GORON,
        RAND_INF_CAN_SPEAK_HYLIAN,
        RAND_INF_CAN_SPEAK_KOKIRI,
        RAND_INF_CAN_SPEAK_ZORA,
        RAND_INF_HAS_WALLET,
        RAND_INF_HAS_OCARINA_A,
        RAND_INF_HAS_OCARINA_C_UP,
        RAND_INF_HAS_OCARINA_C_DOWN,
        RAND_INF_HAS_OCARINA_C_LEFT,
        RAND_INF_HAS_OCARINA_C_RIGHT,
        RAND_INF_FISHING_POLE_FOUND,
        RAND_INF_HAS_SCARECROWS_SONG,
        RAND_INF_OBTAINED_NAYRUS_LOVE,
        RAND_INF_OBTAINED_ROCS_FEATHER,
    };
    for (RandomizerInf flag : sFlags) {
        Flags_SetRandomizerInf(flag);
    }
    for (int flag = RAND_INF_DEATH_MOUNTAIN_CRATER_BEAN_SOUL; flag <= RAND_INF_ZORAS_RIVER_BEAN_SOUL; flag++) {
        Flags_SetRandomizerInf(static_cast<RandomizerInf>(flag));
    }
}

// Mirrors decomp Sram_InitDebugSave
static void InitDebugSave() {
    gSaveContext.totalDays = 0;
    gSaveContext.bgsDayCount = 0;

    gSaveContext.deaths = 0;
    if (ResourceMgr_GetGameRegion(0) == GAME_REGION_PAL && gSaveContext.language != LANGUAGE_JPN) {
        const static std::array<u8, 8> sPlayerName = { 0x15, 0x12, 0x17, 0x14, 0x3E, 0x3E, 0x3E, 0x3E };

        for (int i = 0; i < ARRAY_COUNT(gSaveContext.playerName); i++) {
            gSaveContext.playerName[i] = sPlayerName[i];
        }
        gSaveContext.ship.filenameLanguage = NAME_LANGUAGE_PAL;
    } else if (gSaveContext.language == LANGUAGE_JPN) { // Japanese
        const static std::array<u8, 8> sPlayerName = { 0x81, 0x87, 0x61, 0xDF, 0xDF, 0xDF, 0xDF, 0xDF };

        for (int i = 0; i < ARRAY_COUNT(gSaveContext.playerName); i++) {
            gSaveContext.playerName[i] = sPlayerName[i];
        }
        gSaveContext.ship.filenameLanguage = NAME_LANGUAGE_NTSC_JPN;
    } else { // GAME_REGION_NTSC
        const static std::array<u8, 8> sPlayerName = { 0xB6, 0xB3, 0xB8, 0xB5, 0xDF, 0xDF, 0xDF, 0xDF };

        for (int i = 0; i < ARRAY_COUNT(gSaveContext.playerName); i++) {
            gSaveContext.playerName[i] = sPlayerName[i];
        }
        gSaveContext.ship.filenameLanguage =
            (gSaveContext.language == LANGUAGE_JPN) ? NAME_LANGUAGE_NTSC_JPN : NAME_LANGUAGE_NTSC_ENG;
    }
    gSaveContext.healthCapacity = 0xE0;
    gSaveContext.health = 0xE0;
    gSaveContext.magicLevel = 0;
    gSaveContext.magic = 0x30;
    gSaveContext.rupees = 150;
    gSaveContext.swordHealth = 8;
    gSaveContext.naviTimer = 0;
    gSaveContext.isMagicAcquired = 1;
    gSaveContext.isDoubleMagicAcquired = 0;
    gSaveContext.isDoubleDefenseAcquired = 0;
    gSaveContext.bgsFlag = 0;
    gSaveContext.ocarinaGameRoundNum = 0;
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.childEquips.buttonItems); button++) {
        gSaveContext.childEquips.buttonItems[button] = ITEM_NONE;
    }
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.childEquips.cButtonSlots); button++) {
        gSaveContext.childEquips.cButtonSlots[button] = SLOT_NONE;
    }
    gSaveContext.childEquips.equipment = 0;
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.adultEquips.buttonItems); button++) {
        gSaveContext.adultEquips.buttonItems[button] = ITEM_NONE;
    }
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.adultEquips.cButtonSlots); button++) {
        gSaveContext.adultEquips.cButtonSlots[button] = SLOT_NONE;
    }
    gSaveContext.adultEquips.equipment = 0;
    gSaveContext.unk_54 = 0;
    gSaveContext.savedSceneNum = 0x51;

    // Equipment
    static std::array<u8, 8> sButtonItems = { ITEM_SWORD_MASTER, ITEM_BOW,  ITEM_BOMB, ITEM_OCARINA_FAIRY,
                                              ITEM_NONE,         ITEM_NONE, ITEM_NONE, ITEM_NONE };
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.equips.buttonItems); button++) {
        gSaveContext.equips.buttonItems[button] = sButtonItems[button];
    }
    static std::array<u8, 7> sCButtonSlots = { SLOT_BOW,  SLOT_BOMB, SLOT_OCARINA, SLOT_NONE,
                                               SLOT_NONE, SLOT_NONE, SLOT_NONE };
    for (int button = 0; button < ARRAY_COUNT(gSaveContext.equips.cButtonSlots); button++) {
        gSaveContext.equips.cButtonSlots[button] = sCButtonSlots[button];
    }
    gSaveContext.equips.equipment = 0x1122;

    // Inventory
    static std::array<u8, 24> sItems = {
        ITEM_STICK,     ITEM_NUT,           ITEM_BOMB,         ITEM_BOW,         ITEM_ARROW_FIRE,  ITEM_DINS_FIRE,
        ITEM_SLINGSHOT, ITEM_OCARINA_FAIRY, ITEM_BOMBCHU,      ITEM_HOOKSHOT,    ITEM_ARROW_ICE,   ITEM_FARORES_WIND,
        ITEM_BOOMERANG, ITEM_LENS,          ITEM_BEAN,         ITEM_HAMMER,      ITEM_ARROW_LIGHT, ITEM_NAYRUS_LOVE,
        ITEM_BOTTLE,    ITEM_POTION_RED,    ITEM_POTION_GREEN, ITEM_POTION_BLUE, ITEM_POCKET_EGG,  ITEM_WEIRD_EGG,
    };
    for (int item = 0; item < ARRAY_COUNT(gSaveContext.inventory.items); item++) {
        gSaveContext.inventory.items[item] = sItems[item];
    }
    static std::array<s8, 16> sAmmo = { 50, 50, 10, 30, 1, 1, 30, 1, 50, 1, 1, 1, 1, 1, 1, 1 };
    for (int ammo = 0; ammo < ARRAY_COUNT(gSaveContext.inventory.ammo); ammo++) {
        gSaveContext.inventory.ammo[ammo] = sAmmo[ammo];
    }
    gSaveContext.inventory.equipment = 0x7777;
    gSaveContext.inventory.upgrades = 0x125249;
    gSaveContext.inventory.questItems = 0x1E3FFFF;
    static std::array<u8, 20> sDungeonItems = { 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    for (int dungeon = 0; dungeon < ARRAY_COUNT(gSaveContext.inventory.dungeonItems); dungeon++) {
        gSaveContext.inventory.dungeonItems[dungeon] = sDungeonItems[dungeon];
    }
    for (int dungeon = 0; dungeon < ARRAY_COUNT(gSaveContext.inventory.dungeonKeys); dungeon++) {
        gSaveContext.inventory.dungeonKeys[dungeon] = 8;
    }
    gSaveContext.inventory.defenseHearts = 0;
    gSaveContext.inventory.gsTokens = 0;

    gSaveContext.horseData.scene = SCENE_HYRULE_FIELD;
    gSaveContext.horseData.pos.x = -1840;
    gSaveContext.horseData.pos.y = 72;
    gSaveContext.horseData.pos.z = 5497;
    gSaveContext.horseData.angle = -0x6AD9;
    gSaveContext.infTable[0] |= 0x5009;
    gSaveContext.infTable[29] = 0; // unset flag from normal file setup
    gSaveContext.eventChkInf[0] |= 0x123F;
    gSaveContext.eventChkInf[8] |= 1;
    gSaveContext.eventChkInf[12] |= 0x10;

    if (LINK_AGE_IN_YEARS == YEARS_CHILD) {
        gSaveContext.equips.buttonItems[0] = ITEM_SWORD_KOKIRI;
        Inventory_ChangeEquipment(EQUIP_TYPE_SWORD, EQUIP_VALUE_SWORD_KOKIRI);
        if (gSaveContext.fileNum == 0xFF) {
            gSaveContext.equips.buttonItems[1] = ITEM_SLINGSHOT;
            gSaveContext.equips.cButtonSlots[0] = SLOT_SLINGSHOT;
            Inventory_ChangeEquipment(EQUIP_TYPE_SHIELD, EQUIP_VALUE_SHIELD_DEKU);
        }
    }

    gSaveContext.entranceIndex = ENTR_HYRULE_FIELD_PAST_BRIDGE_SPAWN;
    gSaveContext.magicLevel = 0;
    gSaveContext.sceneFlags[5].swch = 0x40000000;

    SetDebugRandoAbilities();
}

void SaveManager::InitFileDebug() {
    InitFileNormal();

    // don't apply gDebugSaveFileMode on the title screen
    if (gSaveContext.fileNum != 0xFF) {
        if (CVarGetInteger(CVAR_DEVELOPER_TOOLS("DebugSaveFileMode"), 1) == 2) {
            InitFileMaxed();
            return;
        } else if (CVarGetInteger(CVAR_DEVELOPER_TOOLS("DebugSaveFileMode"), 1) == 0) {
            return;
        }
    }

    InitDebugSave();
}

// Debug save with everything maxed out
void SaveManager::InitFileMaxed() {
    InitDebugSave();

    gSaveContext.healthCapacity = MAX_HEALTH;
    gSaveContext.health = MAX_HEALTH;
    gSaveContext.magicLevel = 2;
    gSaveContext.magic = MAGIC_DOUBLE_METER;
    gSaveContext.rupees = 500;
    gSaveContext.isDoubleMagicAcquired = 1;
    gSaveContext.isDoubleDefenseAcquired = 1;
    gSaveContext.bgsFlag = 1;

    // only set the ocarina button, child age already changed the sword button
    gSaveContext.equips.buttonItems[3] = ITEM_OCARINA_TIME;

    // Inventory
    static std::array<u8, 24> sItems = {
        ITEM_STICK,     ITEM_NUT,          ITEM_BOMB,    ITEM_BOW,      ITEM_ARROW_FIRE,  ITEM_DINS_FIRE,
        ITEM_SLINGSHOT, ITEM_OCARINA_TIME, ITEM_BOMBCHU, ITEM_LONGSHOT, ITEM_ARROW_ICE,   ITEM_FARORES_WIND,
        ITEM_BOOMERANG, ITEM_LENS,         ITEM_BEAN,    ITEM_HAMMER,   ITEM_ARROW_LIGHT, ITEM_NAYRUS_LOVE,
        ITEM_FAIRY,     ITEM_FAIRY,        ITEM_BUG,     ITEM_FISH,     ITEM_CLAIM_CHECK, ITEM_MASK_BUNNY,
    };
    for (int item = 0; item < ARRAY_COUNT(gSaveContext.inventory.items); item++) {
        gSaveContext.inventory.items[item] = sItems[item];
    }
    static std::array<s8, 16> sAmmo = { 30, 40, 40, 50, 0, 0, 50, 0, 50, 0, 0, 0, 0, 0, 15, 0 };
    for (int ammo = 0; ammo < ARRAY_COUNT(gSaveContext.inventory.ammo); ammo++) {
        gSaveContext.inventory.ammo[ammo] = sAmmo[ammo];
    }
    gSaveContext.inventory.upgrades = 3597531;
    gSaveContext.inventory.questItems = 33554431;
    for (int dungeon = 0; dungeon < ARRAY_COUNT(gSaveContext.inventory.dungeonItems); dungeon++) {
        gSaveContext.inventory.dungeonItems[dungeon] = 7;
    }
    for (int dungeon = 0; dungeon < ARRAY_COUNT(gSaveContext.inventory.dungeonKeys); dungeon++) {
        gSaveContext.inventory.dungeonKeys[dungeon] = 9;
    }
    gSaveContext.inventory.defenseHearts = 20;
    gSaveContext.inventory.gsTokens = 100;

    // set all the "Entered *" flags for dungeons
    for (int i = 0; i < 0xF; i += 1) {
        Flags_SetInfTable(0x1A0 + i);
    }
    Flags_SetInfTable(INFTABLE_ENTERED_HYRULE_CASTLE);

    Flags_SetEventChkInf(EVENTCHKINF_OPENED_THE_DOOR_OF_TIME);
    Flags_SetEventChkInf(EVENTCHKINF_EPONA_OBTAINED);
    Flags_SetEventChkInf(EVENTCHKINF_KING_ZORA_MOVED);
    Flags_SetEventChkInf(EVENTCHKINF_BEGAN_NABOORU_BATTLE);
    Flags_SetEventChkInf(EVENTCHKINF_BEGAN_GOHMA_BATTLE);
    Flags_SetEventChkInf(EVENTCHKINF_BEGAN_KING_DODONGO_BATTLE);
    Flags_SetEventChkInf(EVENTCHKINF_BEGAN_PHANTOM_GANON_BATTLE);
    Flags_SetEventChkInf(EVENTCHKINF_BEGAN_VOLVAGIA_BATTLE);
    Flags_SetEventChkInf(EVENTCHKINF_BEGAN_MORPHA_BATTLE);
    Flags_SetEventChkInf(EVENTCHKINF_BEGAN_TWINROVA_BATTLE);
    Flags_SetEventChkInf(EVENTCHKINF_BEGAN_BARINA_BATTLE);
    Flags_SetEventChkInf(EVENTCHKINF_BEGAN_BONGO_BONGO_BATTLE);
    Flags_SetEventChkInf(EVENTCHKINF_BEGAN_GANONDORF_BATTLE);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_MASTER_SWORD_CHAMBER);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_HYRULE_FIELD);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_DEATH_MOUNTAIN_TRAIL);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_KAKARIKO_VILLAGE);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_ZORAS_DOMAIN);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_HYRULE_CASTLE);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_GORON_CITY);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_TEMPLE_OF_TIME);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_DEKU_TREE);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_DODONGOS_CAVERN);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_LAKE_HYLIA);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_GERUDO_VALLEY);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_GERUDOS_FORTRESS);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_LON_LON_RANCH);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_JABU_JABUS_BELLY);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_GRAVEYARD);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_ZORAS_FOUNTAIN);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_DESERT_COLOSSUS);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_DEATH_MOUNTAIN_CRATER);
    Flags_SetEventChkInf(EVENTCHKINF_ENTERED_GANONS_CASTLE_EXTERIOR);
}

// Threaded SaveFile takes copy of gSaveContext for local unmodified storage

namespace {

int SaveFileTypeFromContext(const SaveContext& saveContext) {
    const int quest = saveContext.ship.quest.id;
    if (quest == QUEST_RANDOMIZER) return FILE_TYPE_SAVE_RANDO;
    if (quest == QUEST_SPEEDRUN || quest == QUEST_SPEEDRUN_MASTER) return FILE_TYPE_SAVE_SPEEDRUN;
    return FILE_TYPE_SAVE_VANILLA;
}

bool SaveContextRandomizerInf(const SaveContext& saveContext, RandomizerInf flag) {
    return (saveContext.ship.randomizerInf[flag >> 4] & (1 << (flag & 0xF))) != 0;
}

bool ExistingFileIsSupportedVanillaForMigration(const nlohmann::json& legacyBlock) {
    // An absent main file is represented by the empty in-memory block when a new slot is first saved.
    // New slots are intentionally created in legacy form and may migrate at that first full save.
    if (legacyBlock.empty()) return true;
    auto fileType = legacyBlock.find("fileType");
    if (fileType != legacyBlock.end()) {
        return (fileType->is_number_integer() || fileType->is_number_unsigned()) && *fileType == FILE_TYPE_SAVE_VANILLA;
    }

    // An absent fileType is ambiguous for older files. Unlike the startup UI's legacy fallback,
    // migration must be conservative: any non-empty Randomizer/speedrun payload is excluded rather
    // than guessed to be vanilla (including old formats whose signature is incomplete).
    try {
        const auto& sections = legacyBlock.at("sections");
        if (sections.contains("randomizer") && !sections.at("randomizer").at("data").empty()) return false;
        if (sections.contains("speedrun") && !sections.at("speedrun").at("data").empty()) return false;
    } catch (const std::exception&) {
        return false;
    }
    return true;
}

std::string GeneratePlayerId() {
    static constexpr char kHex[] = "0123456789abcdef";
    std::random_device random;
    std::string id(32, '0');
    for (char& digit : id) digit = kHex[random() & 0x0F];
    return id;
}

std::filesystem::path SaveSidecarPath(const std::filesystem::path& mainPath, const char* suffix) {
    std::filesystem::path sidecar = mainPath;
    sidecar += suffix;
    return sidecar;
}

bool RemoveSaveSidecars(const std::filesystem::path& mainPath) {
    bool allRemoved = true;
    for (const char* suffix : {".temp", ".prev", ".pre-split.bak", ".pre-split.bak.temp"}) {
        std::error_code error;
        std::filesystem::remove(SaveSidecarPath(mainPath, suffix), error);
        if (error) {
            allRemoved = false;
            SPDLOG_WARN("Could not remove save sidecar {}: {}", SaveSidecarPath(mainPath, suffix).string(), error.message());
        }
    }
    return allRemoved;
}

// Atomic byte read-back is necessary but the game-level commit is not COMMITTED until the file
// also reparses, classifies as the expected container type, and retains the expected split identity.
ootsplit::CommitResult WriteVerifiedSaveFileAtomically(const std::filesystem::path& path, const std::string& contents,
                                                       bool expectedSplitFormat) {
    const ootsplit::SlotClass requiredClass =
        expectedSplitFormat ? ootsplit::SlotClass::Split : ootsplit::SlotClass::Legacy;
    nlohmann::json expected;
    std::string expectedCampaignId;
    std::string expectedPlayerId;

    // Validate the complete candidate before replacing the current save. A malformed snapshot must
    // be NOT_COMMITTED; discovering it only after rename would leave the old save replaced.
    try {
        expected = nlohmann::json::parse(contents);
        const ootsplit::SlotClassification candidateClass = ootsplit::ClassifySlot(expected);
        if (candidateClass.cls != requiredClass) {
            return {ootsplit::CommitOutcome::NOT_COMMITTED,
                    "refusing to replace save with an invalid " +
                        std::string(expectedSplitFormat ? "split" : "legacy") + " candidate: " +
                        candidateClass.reason};
        }

        if (expectedSplitFormat) {
            expectedCampaignId =
                expected.at("sections").at("world").at("data").at("campaign").at("id").get<std::string>();
            expectedPlayerId = expected.at("sections").at("player").at("data").at("playerId").get<std::string>();
        }
    } catch (const std::exception& e) {
        return {ootsplit::CommitOutcome::NOT_COMMITTED, "refusing to replace save with an invalid candidate: " +
                                                           std::string(e.what())};
    }

    const ootsplit::CommitResult writeResult = ootsplit::WriteFileAtomically(path, contents);
    if (writeResult.outcome != ootsplit::CommitOutcome::COMMITTED) return writeResult;

    auto indeterminate = [](const std::string& detail) {
        return ootsplit::CommitResult{ootsplit::CommitOutcome::INDETERMINATE,
                                      "replacement occurred; post-write save verification failed: " + detail};
    };

    try {
        std::ifstream input(path, std::ios::binary);
        if (!input) return indeterminate("could not reopen the replaced save");
        const std::string readBackBytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        if (input.bad()) return indeterminate("could not read the replaced save");

        const nlohmann::json readBack = nlohmann::json::parse(readBackBytes);
        if (ootsplit::CanonicalBytes(expected) != ootsplit::CanonicalBytes(readBack)) {
            return indeterminate("reparsed JSON does not match the requested snapshot");
        }

        const ootsplit::SlotClassification readBackClass = ootsplit::ClassifySlot(readBack);
        if (readBackClass.cls != requiredClass) {
            return indeterminate("replaced save did not classify as the expected " +
                                 std::string(expectedSplitFormat ? "split" : "legacy") + " container");
        }

        if (expectedSplitFormat) {
            const auto& readBackCampaignId = readBack.at("sections").at("world").at("data").at("campaign").at("id");
            const auto& readBackPlayerId = readBack.at("sections").at("player").at("data").at("playerId");
            if (expectedCampaignId != readBackCampaignId || expectedPlayerId != readBackPlayerId) {
                return indeterminate("replaced save campaign.id or playerId does not match the requested identity");
            }
        }
    } catch (const std::exception& e) {
        return indeterminate(e.what());
    }

    return writeResult;
}

}  // namespace

void SaveManager::EnsureSaveBlockForSlot(int fileNum) {
    if (saveBlockFileNum == fileNum) return;

    saveBlock = nlohmann::json::object();
    const std::filesystem::path fileName = GetFileName(fileNum);
    if (std::filesystem::exists(fileName)) {
        std::ifstream input(fileName);
        if (!input) throw std::runtime_error("could not open existing save file");
        input >> saveBlock;
        ootsplit::SlotClassification classification = ootsplit::ClassifySlot(saveBlock);
        if (classification.cls != ootsplit::SlotClass::Legacy) {
            fileMetaInfo[fileNum].splitFormat = classification.splitForm;
            throw std::runtime_error("existing save is not a supported legacy container");
        }
    }
    saveBlockFileNum = fileNum;
}

void SaveManager::BuildSaveBlock(int fileNum, int sectionID, const SaveContext& saveContext, int fileType) {
    EnsureSaveBlockForSlot(fileNum);
    saveBlock["version"] = 1;
    saveBlock["fileType"] = fileType;

    if (sectionID == SECTION_ID_BASE) {
        for (auto& sectionHandlerPair : sectionSaveHandlers) {
            auto& saveFuncInfo = sectionHandlerPair.second;
            if (!saveFuncInfo.saveWithBase ||
                (saveFuncInfo.name == "randomizer" && fileType != FILE_TYPE_SAVE_RANDO) ||
                (saveFuncInfo.name == "speedrun" && fileType != FILE_TYPE_SAVE_SPEEDRUN)) {
                continue;
            }
            nlohmann::json& sectionBlock = saveBlock["sections"][saveFuncInfo.name];
            sectionBlock["version"] = saveFuncInfo.version;
            currentJsonContext = &sectionBlock["data"];
            saveFuncInfo.func(saveContext, sectionID, true);
        }
    } else {
        auto handlerIt = sectionSaveHandlers.find(sectionID);
        if (handlerIt == sectionSaveHandlers.end()) {
            throw std::runtime_error("SaveSection: requested section handler is missing");
        }
        SaveFuncInfo info = handlerIt->second;
        std::string sectionName = info.name;
        int sectionVersion = info.version;
        if (info.parentSection != SECTION_PARENT_NONE && info.parentSection < sectionIndex) {
            auto parentIt = sectionSaveHandlers.find(info.parentSection);
            if (parentIt == sectionSaveHandlers.end()) {
                throw std::runtime_error("SaveSection: parent section handler is missing");
            }
            sectionName = parentIt->second.name;
            sectionVersion = parentIt->second.version;
        }
        nlohmann::json& sectionBlock = saveBlock["sections"][sectionName];
        sectionBlock["version"] = sectionVersion;
        currentJsonContext = &sectionBlock["data"];
        info.func(saveContext, sectionID, false);
    }
    currentJsonContext = nullptr;
}

SaveManager::SaveMetadataInput SaveManager::CaptureSaveMetadata(const SaveContext& saveContext,
                                                               const nlohmann::json& serializedBlock) {
    SaveMetadataInput input{};
    SaveFileMetaInfo& metadata = input.metadata;
    metadata.valid = true;
    metadata.slotStatus = SAVE_LOAD_OK;
    metadata.splitFormat = false;
    metadata.deaths = saveContext.deaths;
    for (int i = 0; i < ARRAY_COUNT(metadata.playerName); i++) metadata.playerName[i] = saveContext.playerName[i];
    metadata.healthCapacity = saveContext.healthCapacity;
    metadata.questItems = saveContext.inventory.questItems;
    for (int i = 0; i < ARRAY_COUNT(metadata.inventoryItems); i++) metadata.inventoryItems[i] = saveContext.inventory.items[i];
    metadata.equipment = saveContext.inventory.equipment;
    metadata.upgrades = saveContext.inventory.upgrades;
    metadata.isMagicAcquired = saveContext.isMagicAcquired;
    metadata.isDoubleMagicAcquired = saveContext.isDoubleMagicAcquired;
    metadata.rupees = saveContext.rupees;
    metadata.gsTokens = saveContext.inventory.gsTokens;
    metadata.isDoubleDefenseAcquired = saveContext.isDoubleDefenseAcquired;
    const bool isRando = saveContext.ship.quest.id == QUEST_RANDOMIZER;
    metadata.gregFound = isRando && SaveContextRandomizerInf(saveContext, RAND_INF_GREG_FOUND);
    metadata.filenameLanguage = saveContext.ship.filenameLanguage;
    metadata.hasWallet = SaveContextRandomizerInf(saveContext, RAND_INF_HAS_WALLET) || !isRando;
    metadata.triforcePieces = isRando ? saveContext.ship.quest.data.randomizer.triforcePiecesCollected : 0;
    metadata.hasFishingRod = SaveContextRandomizerInf(saveContext, RAND_INF_FISHING_POLE_FOUND) || !isRando;
    metadata.defense = saveContext.inventory.defenseHearts;
    metadata.health = saveContext.health;

    std::fill(std::begin(metadata.seedHash), std::end(metadata.seedHash), 0);
    size_t mqDungeonCount = 0;
    if (isRando) {
        // These fields must describe the exact JSON snapshot being written, not a potentially
        // different live Randomizer context (for example, during a slot switch).
        const auto& randomizerData = serializedBlock.at("sections").at("randomizer").at("data");
        const auto& seed = randomizerData.at("seed");
        for (int i = 0; i < ARRAY_COUNT(metadata.seedHash); i++) metadata.seedHash[i] = seed.at(i).get<u8>();
        metadata.triforcePieces = randomizerData.value("triforcePiecesCollected", 0);
        const auto& settings = randomizerData.at("randoSettings");
        metadata.maxTriforcePieces = settings.at(RSK_TRIFORCE_HUNT_PIECES_TOTAL).get<u8>();
        metadata.fishingPoleShuffled = settings.at(RSK_SHUFFLE_FISHING_POLE).get<u8>() != 0;
        mqDungeonCount = randomizerData.at("masterQuestDungeonCount").get<size_t>();
    }

    metadata.quest = saveContext.ship.quest.id;
    const bool isMasterQuest = saveContext.ship.quest.id == QUEST_MASTER || saveContext.ship.quest.id == QUEST_SPEEDRUN_MASTER;
    metadata.requiresMasterQuest = isMasterQuest || (isRando && mqDungeonCount > 0);
    metadata.requiresOriginal = !isMasterQuest && (!isRando || mqDungeonCount < 12);
    metadata.buildVersionMajor = saveContext.ship.stats.buildVersionMajor;
    metadata.buildVersionMinor = saveContext.ship.stats.buildVersionMinor;
    metadata.buildVersionPatch = saveContext.ship.stats.buildVersionPatch;
    SohUtils::CopyStringToCharArray(metadata.buildVersion, saveContext.ship.stats.buildVersion,
                                    ARRAY_COUNT(metadata.buildVersion));
    return input;
}

// Developer-only migration. The default is OFF. The pre-split backup is written and verified before
// constructing a split candidate; an existing backup is never overwritten and must match this exact
// legacy snapshot before it can be reused.
bool SaveManager::TryPrepareLegacyMigration(int fileNum, const SaveContext& saveContext, int fileType,
                                            bool existingFileIsSupportedVanilla, std::string& serialized,
                                            bool* backupCreated) {
    if (backupCreated != nullptr) *backupCreated = false;
#if defined(__SWITCH__) || defined(__WIIU__)
    // D-006: migration is disabled on these platforms, even when an old backup sidecar exists.
    (void)fileNum;
    (void)saveContext;
    (void)fileType;
    (void)existingFileIsSupportedVanilla;
    (void)serialized;
    return false;
#endif
    if (fileNum < 0 || fileNum >= MaxFiles || fileType != FILE_TYPE_SAVE_VANILLA || !existingFileIsSupportedVanilla ||
        CVarGetInteger(CVAR_DEVELOPER_TOOLS("SplitSaveMigration"), 0) == 0) {
        return false;
    }

    const std::string legacyBytes = saveBlock.dump(1);
    const nlohmann::json legacySnapshot = saveBlock;
    const std::filesystem::path backupPath = SaveSidecarPath(GetFileName(fileNum), ".pre-split.bak");
    try {
        if (std::filesystem::exists(backupPath)) {
            std::ifstream backupInput(backupPath, std::ios::binary);
            if (!backupInput) throw std::runtime_error("existing pre-split backup cannot be opened");
            const std::string backupBytes((std::istreambuf_iterator<char>(backupInput)), std::istreambuf_iterator<char>());
            if (backupInput.bad()) throw std::runtime_error("existing pre-split backup cannot be read");
            const nlohmann::json backupJson = nlohmann::json::parse(backupBytes);
            if (ootsplit::CanonicalBytes(backupJson) != ootsplit::CanonicalBytes(legacySnapshot)) {
                throw std::runtime_error("existing pre-split backup does not match this legacy snapshot; it was not overwritten");
            }
        } else {
            const ootsplit::CommitResult backupResult = ootsplit::WriteFileAtomically(backupPath, legacyBytes);
            if (backupResult.outcome != ootsplit::CommitOutcome::COMMITTED) {
                throw std::runtime_error("pre-split backup was not confirmed committed: " + backupResult.detail);
            }
            std::ifstream backupInput(backupPath, std::ios::binary);
            if (!backupInput) throw std::runtime_error("pre-split backup read-back failed");
            const std::string backupBytes((std::istreambuf_iterator<char>(backupInput)), std::istreambuf_iterator<char>());
            if (backupInput.bad() || backupBytes != legacyBytes) {
                throw std::runtime_error("pre-split backup byte verification failed");
            }
            const nlohmann::json backupJson = nlohmann::json::parse(backupBytes);
            if (ootsplit::CanonicalBytes(backupJson) != ootsplit::CanonicalBytes(legacySnapshot)) {
                throw std::runtime_error("pre-split backup JSON verification failed");
            }
            if (backupCreated != nullptr) *backupCreated = true;
        }

        ootsplit::SplitParams params;
        params.campaign_id = GeneratePlayerId();
        params.player_id = GeneratePlayerId();
        params.skulltula_mode = "individual";
        params.quest = (saveContext.ship.quest.id == QUEST_MASTER) ? "mq" : "vanilla";
        const auto now = static_cast<int64_t>(GetUnixTimestamp());
        params.updated_at = now;
        params.created_at = now;
        try {
            const auto& sections = legacySnapshot.at("sections");
            if (sections.contains("sohStats")) {
                const auto& stats = sections.at("sohStats").at("data");
                auto created = stats.find("fileCreatedAt");
                if (created != stats.end() && (created->is_number_integer() || created->is_number_unsigned())) {
                    const int64_t savedCreationTime = created->get<int64_t>();
                    if (savedCreationTime > 0) params.created_at = savedCreationTime;
                }
            }
        } catch (const std::exception&) {
            // The approved A3 fallback is the current Unix-millisecond timestamp.
            params.created_at = now;
        }

        const nlohmann::json split = ootsplit::SplitRfc(legacySnapshot, ootsplit::MaskTable::V1(), params);
        const nlohmann::json recombined = ootsplit::RecombineRfc(split, ootsplit::MaskTable::V1());
        if (ootsplit::CanonicalBytes(recombined) != ootsplit::CanonicalBytes(legacySnapshot)) {
            throw std::runtime_error("split/recombine parity check failed");
        }
        serialized = split.dump(1);
        return true;
    } catch (const std::exception& e) {
        SPDLOG_WARN("Split-save migration skipped for slot {}: {}", fileNum, e.what());
        return false;
    }
}

void SaveManager::QueueOnSaveFileHook(int fileNum, int sectionID) {
    std::lock_guard<std::mutex> guard(saveHookMutex);
    pendingSaveHooks.emplace_back(fileNum, sectionID);
}

void SaveManager::ProcessPendingSaveFileHooks() {
    std::vector<std::pair<int, int>> pending;
    {
        std::lock_guard<std::mutex> guard(saveHookMutex);
        pending.swap(pendingSaveHooks);
    }
    for (const auto& request : pending) {
        GameInteractor::Instance->ExecuteHooks<GameInteractor::OnSaveFile>(request.first, request.second);
    }
}

void SaveManager::SaveFileThreaded(const SaveRequest& request) {
    if (!saveWriteGate.IsCurrent(request.token)) {
        SPDLOG_WARN("Save File - dropping stale request for slot {} sequence {}", request.fileNum, request.token.sequence);
        return;
    }

    ootsplit::CommitResult result;
    bool legacyPlatformWriteSucceeded = false;
    {
        std::lock_guard<std::mutex> guard(saveMtx);
        if (request.fileNum < 0 || request.fileNum >= MaxFiles) return;
        if (fileMetaInfo[request.fileNum].splitFormat) {
            SPDLOG_ERROR("Save File - refusing C5 runtime write to existing split slot {}", request.fileNum);
            return;
        }
        if (fileMetaInfo[request.fileNum].slotStatus != SAVE_LOAD_OK) {
            SPDLOG_ERROR("Save File - refusing write to slot {} with non-OK status {}", request.fileNum,
                         static_cast<int>(fileMetaInfo[request.fileNum].slotStatus));
            return;
        }
        bool installedSplitFormat = false;
#if defined(__SWITCH__) || defined(__WIIU__)
        // D-006: retain the existing platform writer; C5 makes no atomic/durability claim here.
        legacyPlatformWriteSucceeded = WriteFileSafely(GetFileName(request.fileNum), request.serialized);
        result = {legacyPlatformWriteSucceeded ? ootsplit::CommitOutcome::INDETERMINATE : ootsplit::CommitOutcome::NOT_COMMITTED,
                  "existing Switch/Wii U write path ran; durability is unverified in C5"};
#else
        const std::filesystem::path mainPath = GetFileName(request.fileNum);
        if (request.splitFormat) {
            // First commit the latest legacy snapshot. This ensures that a failed pre-replacement
            // split migration (including the first save of a new slot) leaves a valid main save.
            // Only after that commit succeeds do we atomically replace it with the split candidate.
            const ootsplit::CommitResult legacyResult =
                WriteVerifiedSaveFileAtomically(mainPath, request.legacySerialized, false);
            if (legacyResult.outcome == ootsplit::CommitOutcome::COMMITTED) {
                const ootsplit::CommitResult splitResult =
                    WriteVerifiedSaveFileAtomically(mainPath, request.serialized, true);
                if (splitResult.outcome == ootsplit::CommitOutcome::NOT_COMMITTED) {
                    // The latest legacy snapshot is already committed and remains usable.
                    result = {ootsplit::CommitOutcome::COMMITTED,
                              "split migration did not replace the file; latest legacy snapshot remains committed: " +
                                  splitResult.detail};
                } else {
                    result = splitResult;
                    installedSplitFormat = true; // COMMITTED or INDETERMINATE after the split replacement attempt
                }
            } else {
                result = legacyResult;
            }
        } else {
            result = WriteVerifiedSaveFileAtomically(mainPath, request.serialized, false);
        }
        if (result.outcome == ootsplit::CommitOutcome::NOT_COMMITTED && request.migrationBackupCreated) {
            // A newly created slot never got a main save; remove only the backup created by this request.
            // A pre-existing backup is never deleted here. If checking the main path itself fails, leave
            // the backup untouched rather than risk deleting the only verified copy.
            std::error_code existsError;
            const bool mainExists = std::filesystem::exists(mainPath, existsError);
            if (!existsError && !mainExists) {
                std::error_code cleanupError;
                std::filesystem::remove(SaveSidecarPath(mainPath, ".pre-split.bak"), cleanupError);
            }
        }
#endif
        if (result.outcome == ootsplit::CommitOutcome::COMMITTED || legacyPlatformWriteSucceeded) {
            fileMetaInfo[request.fileNum] = request.metadata.metadata;
            fileMetaInfo[request.fileNum].splitFormat = installedSplitFormat;
        } else if (result.outcome == ootsplit::CommitOutcome::INDETERMINATE) {
            // Replacement may have happened. Stop further writes in this session until the slot is
            // re-read and classified. Only an indeterminate split replacement is marked split-form.
            if (installedSplitFormat) fileMetaInfo[request.fileNum].splitFormat = true;
            fileMetaInfo[request.fileNum].valid = false;
            fileMetaInfo[request.fileNum].slotStatus = SAVE_LOAD_DAMAGED;
        }
    }

    if (result.outcome == ootsplit::CommitOutcome::COMMITTED) {
        saveWriteGate.MarkCommitted(request.token);
        QueueOnSaveFileHook(request.fileNum, request.sectionID);
        SPDLOG_INFO("Save File Finish - fileNum: {}", request.fileNum);
#if defined(__SWITCH__) || defined(__WIIU__)
    } else if (legacyPlatformWriteSucceeded) {
        // The file may have changed, but INDETERMINATE never triggers OnSaveFile publication.
        SPDLOG_WARN("Save File written via legacy platform path; durability unverified, no OnSaveFile hook fired");
#endif
    } else {
        SPDLOG_ERROR("Save File - slot {} sequence {} was not confirmed committed ({}): {}", request.fileNum,
                     request.token.sequence,
                     result.outcome == ootsplit::CommitOutcome::INDETERMINATE ? "INDETERMINATE" : "NOT_COMMITTED",
                     result.detail);
    }
}

// SaveSection captures the complete serialized request on the caller thread. The worker only receives immutable bytes,
// metadata, and ordering tokens; it does not inspect live gSaveContext, IS_RANDO or IS_SPEEDRUN.
void SaveManager::SaveSection(int fileNum, int sectionID, bool threaded) {
    if (fileNum == 0xFF || fileNum == 0xFE) return; // Boss Rush has no persistent slot file.
    if (sectionID >= sectionIndex) {
        SPDLOG_ERROR("SaveSection: Section ID not registered.");
        return;
    }
    if (fileNum < 0 || fileNum >= MaxFiles) {
        SPDLOG_ERROR("SaveSection: slot {} is out of range", fileNum);
        return;
    }

    if (!threaded) {
        const ootsplit::CommitResult result = CommitSnapshotSync(fileNum, sectionID);
        if (result.outcome != ootsplit::CommitOutcome::COMMITTED) {
            SPDLOG_ERROR("Synchronous save for slot {} did not commit ({}): {}", fileNum,
                         result.outcome == ootsplit::CommitOutcome::INDETERMINATE ? "INDETERMINATE" : "NOT_COMMITTED",
                         result.detail);
        }
        return;
    }

    try {
        saveWriteGate.Admit(fileNum, [&](const ootsplit::SaveWriteGate::Token& token) {
            auto saveContext = std::make_shared<SaveContext>(gSaveContext);
            std::lock_guard<std::mutex> guard(saveMtx);
            if (fileMetaInfo[fileNum].splitFormat) {
                SPDLOG_ERROR("SaveSection: refusing to write slot {}: split saves remain read-only in this checkpoint", fileNum);
                return;
            }
            if (fileMetaInfo[fileNum].slotStatus != SAVE_LOAD_OK) {
                SPDLOG_ERROR("SaveSection: refusing to write slot {} with non-OK status {}", fileNum,
                             static_cast<int>(fileMetaInfo[fileNum].slotStatus));
                return;
            }
            try {
                EnsureSaveBlockForSlot(fileNum);
                const bool existingFileIsSupportedVanilla = ExistingFileIsSupportedVanillaForMigration(saveBlock);
                const int fileType = SaveFileTypeFromContext(*saveContext);
                BuildSaveBlock(fileNum, sectionID, *saveContext, fileType);
                SaveRequest request;
                request.fileNum = fileNum;
                request.sectionID = sectionID;
                request.fileType = fileType;
                request.saveContext = std::move(saveContext);
                request.metadata = CaptureSaveMetadata(*request.saveContext, saveBlock);
                request.token = token;
                request.legacySerialized = saveBlock.dump(1);
                request.serialized = request.legacySerialized;
                if (sectionID == SECTION_ID_BASE &&
                    TryPrepareLegacyMigration(fileNum, *request.saveContext, fileType, existingFileIsSupportedVanilla,
                                               request.serialized, &request.migrationBackupCreated)) {
                    request.splitFormat = true;
                }
                smThreadPool->detach_task([this, request = std::move(request)] { SaveFileThreaded(request); });
            } catch (const std::exception& e) {
                currentJsonContext = nullptr;
                SPDLOG_ERROR("SaveSection: could not prepare immutable save request for slot {}: {}", fileNum, e.what());
            }
        });
    } catch (const std::exception& e) {
        SPDLOG_ERROR("SaveSection: admission failed for slot {}: {}", fileNum, e.what());
    }
}

void SaveManager::SaveFile(int fileNum) {
    SaveSection(fileNum, SECTION_ID_BASE, true);
}

void SaveManager::SaveGlobal() {
    nlohmann::json globalBlock;
    globalBlock["version"] = 1;
    globalBlock["audioSetting"] = gSaveContext.audioSetting;
    globalBlock["zTargetSetting"] = gSaveContext.zTargetSetting;
    globalBlock["language"] = gSaveContext.language;

    const std::filesystem::path sSavePath(Ship::Context::GetPathRelativeToAppDirectory("Save"));
    const std::filesystem::path sGlobalPath = sSavePath / std::string("global.sav");

    WriteFileSafely(sGlobalPath, globalBlock.dump(1));
}

SaveLoadStatus SaveManager::LoadFile(int fileNum, const LoadPlan& plan) {
    std::lock_guard<std::mutex> guard(saveMtx);
    SPDLOG_INFO("Load File - fileNum: {}", fileNum);
    std::filesystem::path fileName = GetFileName(fileNum);

    // Validation refusals (and a vanished file) return before ANY load-side effect: gSaveContext, the rando context and the file
    // on disk are untouched, nothing is renamed or quarantined.
    if (!plan.fileExists) {
        SPDLOG_ERROR("Load File - {} does not exist", fileName.string());
        return SAVE_LOAD_DAMAGED;
    }
    if (plan.status != SAVE_LOAD_OK) {
        SPDLOG_ERROR("Load File - {} refused ({}): {}", fileName.string(), plan.classification, plan.detail);
        fileMetaInfo[fileNum].slotStatus = plan.status;
        fileMetaInfo[fileNum].valid = false;
        return plan.status;
    }

    // The validated plan is applied as is (for a split file, its in-memory recombined legacy form): the file is not re-read, so
    // what is loaded is exactly what was validated.
    const nlohmann::json& source = plan.LegacyForm();

    using Step = std::function<void(SaveContext&)>;
    std::vector<Step> steps;
    steps.emplace_back([this](SaveContext&) { InitFile(false); });
    steps.emplace_back([this, &source, &fileName, fileNum](SaveContext&) {
        saveBlock = source;
        saveBlockFileNum = fileNum;
        int fileType = saveBlock.value("fileType", (int)FILE_TYPE_SAVE_VANILLA);
        if (fileType == FILE_TYPE_SAVE_RANDO) {
            gSaveContext.ship.quest.id = QUEST_RANDOMIZER;
        } else if (fileType == FILE_TYPE_SAVE_SPEEDRUN) {
            // The base section changes this to QUEST_SPEEDRUN_MASTER for master quest files.
            gSaveContext.ship.quest.id = QUEST_SPEEDRUN;
        }
        // ClassifySlot has already refused every other top-level version; this is a defensive check only.
        if (saveBlock["version"].get<int>() != 1) {
            throw std::runtime_error("unrecognized save version after validation");
        }
        for (auto& block : saveBlock["sections"].items()) {
            std::string sectionName = block.key();
            int sectionVersion = block.value()["version"];
            if (sectionName == "randomizer" && sectionVersion != 1) {
                sectionVersion = 1;
            }
            if (!sectionLoadHandlers.contains(sectionName)) {
                // Unloadable sections aren't necessarily errors, they are probably mods that were unloaded
                // TODO report in a more noticeable manner
                SPDLOG_WARN("Save {} contains unloadable section {}", fileName.string(), sectionName);
                continue;
            }
            SectionLoadHandler& handler = sectionLoadHandlers[sectionName];
            if (!handler.contains(sectionVersion)) {
                // A section that has a loader without a handler for the specific version means that the user
                // has a mod at an earlier version than the save has. In this case, the user probably wants to
                // load the save. Report the error so that the user can rectify the error.
                // TODO report in a more noticeable manner
                SPDLOG_ERROR("Save {} contains section {} with an unloadable version {}", fileName.string(), sectionName,
                             sectionVersion);
                assert(false);
                continue;
            }
            currentJsonContext = &block.value()["data"];
            if (currentJsonContext->empty()) {
                continue;
            }
            handler[sectionVersion]();
        }
    });

    // Snapshot gSaveContext BEFORE InitFile (step 0); on any throw restore exactly that state (decision D1). State outside
    // gSaveContext (the rando context recreated by Save_LoadFile, trackers, other globals) is not covered by the snapshot.
    auto snapshot = [](SaveContext& live) { return std::make_unique<SaveContext>(live); };
    auto restore = [](SaveContext& live, const std::unique_ptr<SaveContext>& snap) { live = *snap; };
    ootsplit::StagedLoadResult result = ootsplit::StagedLoad(gSaveContext, snapshot, restore, steps);

    if (!result.ok) {
        currentJsonContext = nullptr; // may point into saveBlock
        saveBlock = nlohmann::json::object();
        saveBlockFileNum = -1;
        SPDLOG_ERROR("Load File - {} failed at step {}: {}{}", fileName.string(), result.failedStep, result.error,
                     result.restored ? " (gSaveContext restored)" : "");
        if (result.restoreFailed) {
            SPDLOG_CRITICAL("Load File - restoring gSaveContext failed: {}", result.restoreError);
        }
        fileMetaInfo[fileNum].valid = false;
        fileMetaInfo[fileNum].slotStatus = SAVE_LOAD_LOADER_FAILED;
        // The file is deliberately left on disk exactly as found: no rename, no quarantine (no recovery chain exists yet).
        SohGui::RegisterPopup("Error loading save file", "A problem occurred loading the save in slot " +
                                                             std::to_string(fileNum + 1) + ".\n" +
                                                             "The file has been left on disk untouched and was not loaded.");
        return SAVE_LOAD_LOADER_FAILED;
    }

    // Loading succeeded. InitMeta and the OnLoadFile hooks run only now, outside the staged region: a throwing hook or InitMeta is
    // logged and can neither undo nor quarantine a save that loaded correctly.
    try {
        InitMeta(fileNum);
    } catch (const std::exception& e) {
        SPDLOG_ERROR("Load File - InitMeta failed for {}: {}", fileName.string(), e.what());
    }
    fileMetaInfo[fileNum].slotStatus = SAVE_LOAD_OK;
    try {
        GameInteractor::Instance->ExecuteHooks<GameInteractor::OnLoadFile>(fileNum);
    } catch (const std::exception& e) {
        SPDLOG_ERROR("Load File - OnLoadFile hook failed for {}: {}", fileName.string(), e.what());
    }
    return SAVE_LOAD_OK;
}

void SaveManager::ThreadPoolWait() {
    if (smThreadPool) {
        smThreadPool->wait();
    }
}


// Closes request admission before draining the worker. No request can pass a marker check and
// enqueue after the drain has started. The barrier is released on every return path by RAII.
ootsplit::CommitResult SaveManager::CommitSnapshotSync(int fileNum, int sectionID) {
    if (fileNum < 0 || fileNum >= MaxFiles) {
        return {ootsplit::CommitOutcome::NOT_COMMITTED, "slot is out of range"};
    }
    if (sectionID >= sectionIndex) {
        return {ootsplit::CommitOutcome::NOT_COMMITTED, "section is not registered"};
    }

    auto barrier = saveWriteGate.BeginBarrier();
    ThreadPoolWait(); // Never hold saveMtx while waiting: the worker needs it to finish.
    const auto token = barrier.NextToken(fileNum);
    ootsplit::CommitResult result;
    bool hookAfterCommit = false;
    bool legacyPlatformWriteSucceeded = false;
    {
        std::lock_guard<std::mutex> guard(saveMtx);
        if (fileMetaInfo[fileNum].splitFormat) {
            return {ootsplit::CommitOutcome::NOT_COMMITTED, "split-format slots are read-only in this checkpoint"};
        }
        if (fileMetaInfo[fileNum].slotStatus != SAVE_LOAD_OK) {
            return {ootsplit::CommitOutcome::NOT_COMMITTED, "slot has a non-OK status and must be re-read before saving"};
        }
        try {
            auto saveContext = std::make_shared<SaveContext>(gSaveContext);
            EnsureSaveBlockForSlot(fileNum);
            const bool existingFileIsSupportedVanilla = ExistingFileIsSupportedVanillaForMigration(saveBlock);
            const int fileType = SaveFileTypeFromContext(*saveContext);
            BuildSaveBlock(fileNum, sectionID, *saveContext, fileType);
            SaveMetadataInput metadata = CaptureSaveMetadata(*saveContext, saveBlock);
            const std::string legacySerialized = saveBlock.dump(1);
            std::string serialized = legacySerialized;
            bool migrationBackupCreated = false;
            const bool migrationCandidate = sectionID == SECTION_ID_BASE &&
                                            TryPrepareLegacyMigration(fileNum, *saveContext, fileType,
                                                                      existingFileIsSupportedVanilla, serialized,
                                                                      &migrationBackupCreated);
            bool installedSplitFormat = false;
#if defined(__SWITCH__) || defined(__WIIU__)
            legacyPlatformWriteSucceeded = WriteFileSafely(GetFileName(fileNum), serialized);
            result = {legacyPlatformWriteSucceeded ? ootsplit::CommitOutcome::INDETERMINATE : ootsplit::CommitOutcome::NOT_COMMITTED,
                      "existing Switch/Wii U write path ran; durability is unverified in C5"};
#else
            const std::filesystem::path mainPath = GetFileName(fileNum);
            if (migrationCandidate) {
                const ootsplit::CommitResult legacyResult =
                    WriteVerifiedSaveFileAtomically(mainPath, legacySerialized, false);
                if (legacyResult.outcome == ootsplit::CommitOutcome::COMMITTED) {
                    const ootsplit::CommitResult splitResult = WriteVerifiedSaveFileAtomically(mainPath, serialized, true);
                    if (splitResult.outcome == ootsplit::CommitOutcome::NOT_COMMITTED) {
                        // Keep the current save in its valid legacy representation if conversion fails.
                        result = {ootsplit::CommitOutcome::COMMITTED,
                                  "split migration did not replace the file; latest legacy snapshot remains committed: " +
                                      splitResult.detail};
                    } else {
                        result = splitResult;
                        installedSplitFormat = true;
                    }
                } else {
                    result = legacyResult;
                }
            } else {
                result = WriteVerifiedSaveFileAtomically(mainPath, serialized, false);
            }
            if (result.outcome == ootsplit::CommitOutcome::NOT_COMMITTED && migrationBackupCreated) {
                std::error_code existsError;
                const bool mainExists = std::filesystem::exists(mainPath, existsError);
                if (!existsError && !mainExists) {
                    std::error_code cleanupError;
                    std::filesystem::remove(SaveSidecarPath(mainPath, ".pre-split.bak"), cleanupError);
                }
            }
#endif
            if (result.outcome == ootsplit::CommitOutcome::COMMITTED || legacyPlatformWriteSucceeded) {
                fileMetaInfo[fileNum] = metadata.metadata;
                fileMetaInfo[fileNum].splitFormat = installedSplitFormat;
                hookAfterCommit = result.outcome == ootsplit::CommitOutcome::COMMITTED;
            } else if (result.outcome == ootsplit::CommitOutcome::INDETERMINATE) {
                if (installedSplitFormat) fileMetaInfo[fileNum].splitFormat = true;
                fileMetaInfo[fileNum].valid = false;
                fileMetaInfo[fileNum].slotStatus = SAVE_LOAD_DAMAGED;
            }
        } catch (const std::exception& e) {
            currentJsonContext = nullptr;
            return {ootsplit::CommitOutcome::NOT_COMMITTED, std::string("could not prepare synchronous save: ") + e.what()};
        }
    }

    if (result.outcome == ootsplit::CommitOutcome::COMMITTED) {
        saveWriteGate.MarkCommitted(token);
    }
    barrier.Release(); // callbacks must not run while the admission barrier is closed
    if (hookAfterCommit) QueueOnSaveFileHook(fileNum, sectionID);
    return result;
}

bool SaveManager::SaveFile_Exist(int fileNum) {
    try {
        return std::filesystem::exists(GetFileName(fileNum));
    } catch ([[maybe_unused]] std::filesystem::filesystem_error const& ex) {
        SPDLOG_ERROR("Filesystem error");
        return false;
    }
}

void SaveManager::AddInitFunction(InitFunc func) {
    initFuncs.emplace_back(func);
}

void SaveManager::AddLoadFunction(const std::string& name, int version, LoadFunc func) {
    if (!sectionLoadHandlers.contains(name)) {
        sectionLoadHandlers[name] = SectionLoadHandler();
    }

    if (sectionLoadHandlers[name].contains(version)) {
        SPDLOG_ERROR("Adding load function for section and version that already has one: {}, {}", name, version);
        assert(false);
        return;
    }

    sectionLoadHandlers[name][version] = func;
}

int SaveManager::AddSaveFunction(const std::string& name, int version, SaveFunc func, bool saveWithBase,
                                 int parentSection = -1) {
    if (sectionRegistry.contains(name)) {
        SPDLOG_ERROR("Adding save function for section that already has one: {}", name);
        assert(false);
        return -1;
    }

    int index = sectionIndex;
    if (coreSectionIDsByName.contains(name)) {
        index = coreSectionIDsByName.find(name)->second;
    } else {
        sectionIndex++;
    }
    SaveFuncInfo sfi = { name, version, func, saveWithBase, parentSection };
    sectionSaveHandlers.emplace(index, sfi);
    sectionRegistry.emplace(name, index);
    return index;
}

void SaveManager::AddPostFunction(const std::string& name, PostFunc func) {
    if (postHandlers.contains(name)) {
        SPDLOG_ERROR("Adding post function for section that already has one: {}", name);
        assert(false);
        return;
    }

    postHandlers[name] = func;
}

// Returns -1 if section name not found
int SaveManager::GetSaveSectionID(std::string& sectionName) {
    if (sectionRegistry.contains(sectionName)) {
        return sectionRegistry.find(sectionName)->second;
    } else {
        return -1;
    }
}

void SaveManager::CreateDefaultGlobal() {
    gSaveContext.audioSetting = 0;
    gSaveContext.zTargetSetting = 0;
    gSaveContext.language = CVarGetInteger(CVAR_SETTING("Languages"), LANGUAGE_ENG);

    SaveGlobal();
}

void SaveManager::LoadBaseVersion1() {
    SaveManager::Instance->LoadData("entranceIndex", gSaveContext.entranceIndex);
    SaveManager::Instance->LoadData("linkAge", gSaveContext.linkAge);
    SaveManager::Instance->LoadData("cutsceneIndex", gSaveContext.cutsceneIndex);
    SaveManager::Instance->LoadData("dayTime", gSaveContext.dayTime);
    SaveManager::Instance->LoadData("nightFlag", gSaveContext.nightFlag);
    SaveManager::Instance->LoadData("totalDays", gSaveContext.totalDays);
    SaveManager::Instance->LoadData("bgsDayCount", gSaveContext.bgsDayCount);
    SaveManager::Instance->LoadData("deaths", gSaveContext.deaths);
    SaveManager::Instance->LoadArray("playerName", ARRAY_COUNT(gSaveContext.playerName),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.playerName[i]); });
    SaveManager::Instance->LoadData("healthCapacity", gSaveContext.healthCapacity);
    SaveManager::Instance->LoadData("health", gSaveContext.health);
    SaveManager::Instance->LoadData("magicLevel", gSaveContext.magicLevel);
    SaveManager::Instance->LoadData("magic", gSaveContext.magic);
    SaveManager::Instance->LoadData("rupees", gSaveContext.rupees);
    SaveManager::Instance->LoadData("swordHealth", gSaveContext.swordHealth);
    SaveManager::Instance->LoadData("naviTimer", gSaveContext.naviTimer);
    SaveManager::Instance->LoadData("magicAcquired", gSaveContext.isMagicAcquired);
    SaveManager::Instance->LoadData("doubleMagic", gSaveContext.isDoubleMagicAcquired);
    SaveManager::Instance->LoadData("doubleDefense", gSaveContext.isDoubleDefenseAcquired);
    SaveManager::Instance->LoadData("bgsFlag", gSaveContext.bgsFlag);
    SaveManager::Instance->LoadData("ocarinaGameRoundNum", gSaveContext.ocarinaGameRoundNum);
    SaveManager::Instance->LoadStruct("childEquips", []() {
        SaveManager::Instance->LoadArray(
            "buttonItems", ARRAY_COUNT(gSaveContext.childEquips.buttonItems), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.childEquips.buttonItems[i],
                                                static_cast<uint8_t>(ITEM_NONE));
            });
        SaveManager::Instance->LoadArray(
            "cButtonSlots", ARRAY_COUNT(gSaveContext.childEquips.cButtonSlots), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.childEquips.cButtonSlots[i],
                                                static_cast<uint8_t>(SLOT_NONE));
            });
        SaveManager::Instance->LoadData("equipment", gSaveContext.childEquips.equipment);
    });
    SaveManager::Instance->LoadStruct("adultEquips", []() {
        SaveManager::Instance->LoadArray(
            "buttonItems", ARRAY_COUNT(gSaveContext.adultEquips.buttonItems), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.adultEquips.buttonItems[i],
                                                static_cast<uint8_t>(ITEM_NONE));
            });
        SaveManager::Instance->LoadArray(
            "cButtonSlots", ARRAY_COUNT(gSaveContext.adultEquips.cButtonSlots), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.adultEquips.cButtonSlots[i],
                                                static_cast<uint8_t>(SLOT_NONE));
            });
        SaveManager::Instance->LoadData("equipment", gSaveContext.adultEquips.equipment);
    });
    SaveManager::Instance->LoadData("unk_54", gSaveContext.unk_54);
    SaveManager::Instance->LoadData("savedSceneNum", gSaveContext.savedSceneNum);
    SaveManager::Instance->LoadStruct("equips", []() {
        SaveManager::Instance->LoadArray("buttonItems", ARRAY_COUNT(gSaveContext.equips.buttonItems), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.equips.buttonItems[i], static_cast<uint8_t>(ITEM_NONE));
        });
        SaveManager::Instance->LoadArray("cButtonSlots", ARRAY_COUNT(gSaveContext.equips.cButtonSlots), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.equips.cButtonSlots[i], static_cast<uint8_t>(SLOT_NONE));
        });
        SaveManager::Instance->LoadData("equipment", gSaveContext.equips.equipment);
    });
    SaveManager::Instance->LoadStruct("inventory", []() {
        SaveManager::Instance->LoadArray("items", ARRAY_COUNT(gSaveContext.inventory.items), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.items[i]);
        });
        SaveManager::Instance->LoadArray("ammo", ARRAY_COUNT(gSaveContext.inventory.ammo), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.ammo[i]);
        });
        SaveManager::Instance->LoadData("equipment", gSaveContext.inventory.equipment);
        SaveManager::Instance->LoadData("upgrades", gSaveContext.inventory.upgrades);
        SaveManager::Instance->LoadData("questItems", gSaveContext.inventory.questItems);
        SaveManager::Instance->LoadArray(
            "dungeonItems", ARRAY_COUNT(gSaveContext.inventory.dungeonItems),
            [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.inventory.dungeonItems[i]); });
        SaveManager::Instance->LoadArray("dungeonKeys", ARRAY_COUNT(gSaveContext.inventory.dungeonKeys), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.dungeonKeys[i]);
        });
        SaveManager::Instance->LoadData("defenseHearts", gSaveContext.inventory.defenseHearts);
        SaveManager::Instance->LoadData("gsTokens", gSaveContext.inventory.gsTokens);
    });
    SaveManager::Instance->LoadArray("sceneFlags", ARRAY_COUNT(gSaveContext.sceneFlags), [](size_t i) {
        SaveManager::Instance->LoadStruct("", [&i]() {
            SaveManager::Instance->LoadData("chest", gSaveContext.sceneFlags[i].chest);
            SaveManager::Instance->LoadData("swch", gSaveContext.sceneFlags[i].swch);
            SaveManager::Instance->LoadData("clear", gSaveContext.sceneFlags[i].clear);
            SaveManager::Instance->LoadData("collect", gSaveContext.sceneFlags[i].collect);
            SaveManager::Instance->LoadData("unk", gSaveContext.sceneFlags[i].unk);
            SaveManager::Instance->LoadData("rooms", gSaveContext.sceneFlags[i].rooms);
            SaveManager::Instance->LoadData("floors", gSaveContext.sceneFlags[i].floors);
        });
    });
    SaveManager::Instance->LoadStruct("fw", []() {
        SaveManager::Instance->LoadStruct("pos", []() {
            SaveManager::Instance->LoadData("x", gSaveContext.fw.pos.x);
            SaveManager::Instance->LoadData("y", gSaveContext.fw.pos.y);
            SaveManager::Instance->LoadData("z", gSaveContext.fw.pos.z);
        });
        SaveManager::Instance->LoadData("yaw", gSaveContext.fw.yaw);
        SaveManager::Instance->LoadData("playerParams", gSaveContext.fw.playerParams);
        SaveManager::Instance->LoadData("entranceIndex", gSaveContext.fw.entranceIndex);
        SaveManager::Instance->LoadData("roomIndex", gSaveContext.fw.roomIndex);
        SaveManager::Instance->LoadData("set", gSaveContext.fw.set);
        SaveManager::Instance->LoadData("tempSwchFlags", gSaveContext.fw.tempSwchFlags);
        SaveManager::Instance->LoadData("tempCollectFlags", gSaveContext.fw.tempCollectFlags);
    });
    SaveManager::Instance->LoadArray("gsFlags", ARRAY_COUNT(gSaveContext.gsFlags),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.gsFlags[i]); });
    SaveManager::Instance->LoadArray("highScores", ARRAY_COUNT(gSaveContext.highScores),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.highScores[i]); });
    SaveManager::Instance->LoadArray("eventChkInf", ARRAY_COUNT(gSaveContext.eventChkInf), [](size_t i) {
        SaveManager::Instance->LoadData("", gSaveContext.eventChkInf[i]);
    });
    SaveManager::Instance->LoadArray("itemGetInf", ARRAY_COUNT(gSaveContext.itemGetInf),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.itemGetInf[i]); });
    SaveManager::Instance->LoadArray("infTable", ARRAY_COUNT(gSaveContext.infTable),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.infTable[i]); });
    SaveManager::Instance->LoadData("worldMapAreaData", gSaveContext.worldMapAreaData);
    SaveManager::Instance->LoadData("scarecrowCustomSongSet", gSaveContext.scarecrowLongSongSet);
    SaveManager::Instance->LoadArray("scarecrowCustomSong", sizeof(gSaveContext.scarecrowLongSong), [](size_t i) {
        SaveManager::Instance->LoadData("", ((u8*)&gSaveContext.scarecrowLongSong)[i]);
    });
    SaveManager::Instance->LoadData("scarecrowSpawnSongSet", gSaveContext.scarecrowSpawnSongSet);
    SaveManager::Instance->LoadArray("scarecrowSpawnSong", sizeof(gSaveContext.scarecrowSpawnSong), [](size_t i) {
        SaveManager::Instance->LoadData("", ((u8*)&gSaveContext.scarecrowSpawnSong)[i]);
    });
    SaveManager::Instance->LoadStruct("horseData", []() {
        SaveManager::Instance->LoadData("scene", gSaveContext.horseData.scene);
        SaveManager::Instance->LoadStruct("pos", []() {
            SaveManager::Instance->LoadData("x", gSaveContext.horseData.pos.x);
            SaveManager::Instance->LoadData("y", gSaveContext.horseData.pos.y);
            SaveManager::Instance->LoadData("z", gSaveContext.horseData.pos.z);
        });
        SaveManager::Instance->LoadData("angle", gSaveContext.horseData.angle);
    });

    SaveManager::Instance->LoadArray("randomizerInf", ARRAY_COUNT(gSaveContext.ship.randomizerInf), [](size_t i) {
        SaveManager::Instance->LoadData("", gSaveContext.ship.randomizerInf[i]);
    });
}

void SaveManager::LoadBaseVersion2() {
    SaveManager::Instance->LoadData("entranceIndex", gSaveContext.entranceIndex);
    SaveManager::Instance->LoadData("linkAge", gSaveContext.linkAge);
    SaveManager::Instance->LoadData("cutsceneIndex", gSaveContext.cutsceneIndex);
    SaveManager::Instance->LoadData("dayTime", gSaveContext.dayTime);
    SaveManager::Instance->LoadData("nightFlag", gSaveContext.nightFlag);
    SaveManager::Instance->LoadData("totalDays", gSaveContext.totalDays);
    SaveManager::Instance->LoadData("bgsDayCount", gSaveContext.bgsDayCount);
    SaveManager::Instance->LoadData("deaths", gSaveContext.deaths);
    SaveManager::Instance->LoadArray("playerName", ARRAY_COUNT(gSaveContext.playerName),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.playerName[i]); });
    SaveManager::Instance->LoadData("healthCapacity", gSaveContext.healthCapacity);
    SaveManager::Instance->LoadData("health", gSaveContext.health);
    SaveManager::Instance->LoadData("magicLevel", gSaveContext.magicLevel);
    SaveManager::Instance->LoadData("magic", gSaveContext.magic);
    SaveManager::Instance->LoadData("rupees", gSaveContext.rupees);
    SaveManager::Instance->LoadData("swordHealth", gSaveContext.swordHealth);
    SaveManager::Instance->LoadData("naviTimer", gSaveContext.naviTimer);
    SaveManager::Instance->LoadData("magicAcquired", gSaveContext.isMagicAcquired);
    SaveManager::Instance->LoadData("doubleMagic", gSaveContext.isDoubleMagicAcquired);
    SaveManager::Instance->LoadData("doubleDefense", gSaveContext.isDoubleDefenseAcquired);
    SaveManager::Instance->LoadData("bgsFlag", gSaveContext.bgsFlag);
    SaveManager::Instance->LoadData("ocarinaGameRoundNum", gSaveContext.ocarinaGameRoundNum);
    SaveManager::Instance->LoadStruct("childEquips", []() {
        SaveManager::Instance->LoadArray(
            "buttonItems", ARRAY_COUNT(gSaveContext.childEquips.buttonItems), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.childEquips.buttonItems[i],
                                                static_cast<uint8_t>(ITEM_NONE));
            });
        SaveManager::Instance->LoadArray(
            "cButtonSlots", ARRAY_COUNT(gSaveContext.childEquips.cButtonSlots), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.childEquips.cButtonSlots[i],
                                                static_cast<uint8_t>(SLOT_NONE));
            });
        SaveManager::Instance->LoadData("equipment", gSaveContext.childEquips.equipment);
    });
    SaveManager::Instance->LoadStruct("adultEquips", []() {
        SaveManager::Instance->LoadArray(
            "buttonItems", ARRAY_COUNT(gSaveContext.adultEquips.buttonItems), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.adultEquips.buttonItems[i],
                                                static_cast<uint8_t>(ITEM_NONE));
            });
        SaveManager::Instance->LoadArray(
            "cButtonSlots", ARRAY_COUNT(gSaveContext.adultEquips.cButtonSlots), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.adultEquips.cButtonSlots[i],
                                                static_cast<uint8_t>(SLOT_NONE));
            });
        SaveManager::Instance->LoadData("equipment", gSaveContext.adultEquips.equipment);
    });
    SaveManager::Instance->LoadData("unk_54", gSaveContext.unk_54);
    SaveManager::Instance->LoadData("savedSceneNum", gSaveContext.savedSceneNum);
    SaveManager::Instance->LoadStruct("equips", []() {
        SaveManager::Instance->LoadArray("buttonItems", ARRAY_COUNT(gSaveContext.equips.buttonItems), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.equips.buttonItems[i], static_cast<uint8_t>(ITEM_NONE));
        });
        SaveManager::Instance->LoadArray("cButtonSlots", ARRAY_COUNT(gSaveContext.equips.cButtonSlots), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.equips.cButtonSlots[i], static_cast<uint8_t>(SLOT_NONE));
        });
        SaveManager::Instance->LoadData("equipment", gSaveContext.equips.equipment);
    });
    SaveManager::Instance->LoadStruct("inventory", []() {
        SaveManager::Instance->LoadArray("items", ARRAY_COUNT(gSaveContext.inventory.items), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.items[i]);
        });
        SaveManager::Instance->LoadArray("ammo", ARRAY_COUNT(gSaveContext.inventory.ammo), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.ammo[i]);
        });
        SaveManager::Instance->LoadData("equipment", gSaveContext.inventory.equipment);
        SaveManager::Instance->LoadData("upgrades", gSaveContext.inventory.upgrades);
        SaveManager::Instance->LoadData("questItems", gSaveContext.inventory.questItems);
        SaveManager::Instance->LoadArray(
            "dungeonItems", ARRAY_COUNT(gSaveContext.inventory.dungeonItems),
            [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.inventory.dungeonItems[i]); });
        SaveManager::Instance->LoadArray("dungeonKeys", ARRAY_COUNT(gSaveContext.inventory.dungeonKeys), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.dungeonKeys[i]);
        });
        SaveManager::Instance->LoadData("defenseHearts", gSaveContext.inventory.defenseHearts);
        SaveManager::Instance->LoadData("gsTokens", gSaveContext.inventory.gsTokens);
    });
    SaveManager::Instance->LoadStruct("sohStats", []() {
        SaveManager::Instance->LoadData("heartPieces", gSaveContext.ship.stats.heartPieces);
        SaveManager::Instance->LoadData("heartContainers", gSaveContext.ship.stats.heartContainers);
        SaveManager::Instance->LoadArray("dungeonKeys", ARRAY_COUNT(gSaveContext.ship.stats.dungeonKeys), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.ship.stats.dungeonKeys[i]);
        });
        SaveManager::Instance->LoadData("rtaTiming", gSaveContext.ship.stats.rtaTiming);
        SaveManager::Instance->LoadData("firstInput", gSaveContext.ship.stats.firstInput);
        SaveManager::Instance->LoadData("fileCreatedAt", gSaveContext.ship.stats.fileCreatedAt);
        SaveManager::Instance->LoadData("playTimer", gSaveContext.ship.stats.playTimer);
        SaveManager::Instance->LoadData("pauseTimer", gSaveContext.ship.stats.pauseTimer);
        SaveManager::Instance->LoadArray(
            "timestamps", ARRAY_COUNT(gSaveContext.ship.stats.itemTimestamp),
            [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.ship.stats.itemTimestamp[i]); });
        SaveManager::Instance->LoadArray("counts", ARRAY_COUNT(gSaveContext.ship.stats.count), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.ship.stats.count[i]);
        });
        SaveManager::Instance->LoadArray(
            "scenesDiscovered", ARRAY_COUNT(gSaveContext.ship.stats.scenesDiscovered),
            [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.ship.stats.scenesDiscovered[i]); });
        SaveManager::Instance->LoadArray(
            "entrancesDiscovered", ARRAY_COUNT(gSaveContext.ship.stats.entrancesDiscovered),
            [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.ship.stats.entrancesDiscovered[i]); });
    });
    SaveManager::Instance->LoadArray("sceneFlags", ARRAY_COUNT(gSaveContext.sceneFlags), [](size_t i) {
        SaveManager::Instance->LoadStruct("", [&i]() {
            SaveManager::Instance->LoadData("chest", gSaveContext.sceneFlags[i].chest);
            SaveManager::Instance->LoadData("swch", gSaveContext.sceneFlags[i].swch);
            SaveManager::Instance->LoadData("clear", gSaveContext.sceneFlags[i].clear);
            SaveManager::Instance->LoadData("collect", gSaveContext.sceneFlags[i].collect);
            SaveManager::Instance->LoadData("unk", gSaveContext.sceneFlags[i].unk);
            SaveManager::Instance->LoadData("rooms", gSaveContext.sceneFlags[i].rooms);
            SaveManager::Instance->LoadData("floors", gSaveContext.sceneFlags[i].floors);
        });
    });
    SaveManager::Instance->LoadStruct("fw", []() {
        SaveManager::Instance->LoadStruct("pos", []() {
            SaveManager::Instance->LoadData("x", gSaveContext.fw.pos.x);
            SaveManager::Instance->LoadData("y", gSaveContext.fw.pos.y);
            SaveManager::Instance->LoadData("z", gSaveContext.fw.pos.z);
        });
        SaveManager::Instance->LoadData("yaw", gSaveContext.fw.yaw);
        SaveManager::Instance->LoadData("playerParams", gSaveContext.fw.playerParams);
        SaveManager::Instance->LoadData("entranceIndex", gSaveContext.fw.entranceIndex);
        SaveManager::Instance->LoadData("roomIndex", gSaveContext.fw.roomIndex);
        SaveManager::Instance->LoadData("set", gSaveContext.fw.set);
        SaveManager::Instance->LoadData("tempSwchFlags", gSaveContext.fw.tempSwchFlags);
        SaveManager::Instance->LoadData("tempCollectFlags", gSaveContext.fw.tempCollectFlags);
    });
    SaveManager::Instance->LoadArray("gsFlags", ARRAY_COUNT(gSaveContext.gsFlags),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.gsFlags[i]); });
    SaveManager::Instance->LoadArray("highScores", ARRAY_COUNT(gSaveContext.highScores),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.highScores[i]); });
    SaveManager::Instance->LoadArray("eventChkInf", ARRAY_COUNT(gSaveContext.eventChkInf), [](size_t i) {
        SaveManager::Instance->LoadData("", gSaveContext.eventChkInf[i]);
    });
    SaveManager::Instance->LoadArray("itemGetInf", ARRAY_COUNT(gSaveContext.itemGetInf),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.itemGetInf[i]); });
    SaveManager::Instance->LoadArray("infTable", ARRAY_COUNT(gSaveContext.infTable),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.infTable[i]); });
    SaveManager::Instance->LoadData("worldMapAreaData", gSaveContext.worldMapAreaData);
    SaveManager::Instance->LoadData("scarecrowCustomSongSet", gSaveContext.scarecrowLongSongSet);
    SaveManager::Instance->LoadArray("scarecrowCustomSong", ARRAY_COUNT(gSaveContext.scarecrowLongSong), [](size_t i) {
        SaveManager::Instance->LoadStruct("", [&i]() {
            SaveManager::Instance->LoadData("noteIdx", gSaveContext.scarecrowLongSong[i].pitch);
            SaveManager::Instance->LoadData("unk_02", gSaveContext.scarecrowLongSong[i].length);
            SaveManager::Instance->LoadData("volume", gSaveContext.scarecrowLongSong[i].volume);
            SaveManager::Instance->LoadData("vibrato", gSaveContext.scarecrowLongSong[i].vibrato);
            SaveManager::Instance->LoadData("tone", gSaveContext.scarecrowLongSong[i].bend);
            SaveManager::Instance->LoadData("semitone", gSaveContext.scarecrowLongSong[i].bFlat4Flag);
        });
    });
    SaveManager::Instance->LoadData("scarecrowSpawnSongSet", gSaveContext.scarecrowSpawnSongSet);
    SaveManager::Instance->LoadArray("scarecrowSpawnSong", ARRAY_COUNT(gSaveContext.scarecrowSpawnSong), [](size_t i) {
        SaveManager::Instance->LoadStruct("", [&i]() {
            SaveManager::Instance->LoadData("noteIdx", gSaveContext.scarecrowSpawnSong[i].pitch);
            SaveManager::Instance->LoadData("unk_02", gSaveContext.scarecrowSpawnSong[i].length);
            SaveManager::Instance->LoadData("volume", gSaveContext.scarecrowSpawnSong[i].volume);
            SaveManager::Instance->LoadData("vibrato", gSaveContext.scarecrowSpawnSong[i].vibrato);
            SaveManager::Instance->LoadData("tone", gSaveContext.scarecrowSpawnSong[i].bend);
            SaveManager::Instance->LoadData("semitone", gSaveContext.scarecrowSpawnSong[i].bFlat4Flag);
        });
    });
    SaveManager::Instance->LoadStruct("horseData", []() {
        SaveManager::Instance->LoadData("scene", gSaveContext.horseData.scene);
        SaveManager::Instance->LoadStruct("pos", []() {
            SaveManager::Instance->LoadData("x", gSaveContext.horseData.pos.x);
            SaveManager::Instance->LoadData("y", gSaveContext.horseData.pos.y);
            SaveManager::Instance->LoadData("z", gSaveContext.horseData.pos.z);
        });
        SaveManager::Instance->LoadData("angle", gSaveContext.horseData.angle);
    });

    SaveManager::Instance->LoadArray("randomizerInf", ARRAY_COUNT(gSaveContext.ship.randomizerInf), [](size_t i) {
        SaveManager::Instance->LoadData("", gSaveContext.ship.randomizerInf[i]);
    });
    int isMQ = 0;
    SaveManager::Instance->LoadData("isMasterQuest", isMQ);
    if (isMQ) {
        // Speedrun files have their own master quest id.
        gSaveContext.ship.quest.id = IS_SPEEDRUN ? QUEST_SPEEDRUN_MASTER : QUEST_MASTER;
    }

    // Workaround for breaking save compatibility from 5.0.2 -> 5.1.0 in commit d7c35221421bf712b5ead56a360f81f624aca4bc
    if (!gSaveContext.isMagicAcquired) {
        SaveManager::Instance->LoadData("isMagicAcquired", gSaveContext.isMagicAcquired);
    }
    if (!gSaveContext.isDoubleMagicAcquired) {
        SaveManager::Instance->LoadData("isDoubleMagicAcquired", gSaveContext.isDoubleMagicAcquired);
    }
    if (!gSaveContext.isDoubleDefenseAcquired) {
        SaveManager::Instance->LoadData("isDoubleDefenseAcquired", gSaveContext.isDoubleDefenseAcquired);
    }
    if (!gSaveContext.scarecrowLongSongSet) {
        SaveManager::Instance->LoadData("scarecrowLongSongSet", gSaveContext.scarecrowLongSongSet);
        if (gSaveContext.scarecrowLongSongSet) {
            SaveManager::Instance->LoadArray(
                "scarecrowLongSong", ARRAY_COUNT(gSaveContext.scarecrowLongSong), [](size_t i) {
                    SaveManager::Instance->LoadStruct("", [&i]() {
                        SaveManager::Instance->LoadData("noteIdx", gSaveContext.scarecrowLongSong[i].pitch);
                        SaveManager::Instance->LoadData("unk_02", gSaveContext.scarecrowLongSong[i].length);
                        SaveManager::Instance->LoadData("volume", gSaveContext.scarecrowLongSong[i].volume);
                        SaveManager::Instance->LoadData("vibrato", gSaveContext.scarecrowLongSong[i].vibrato);
                        SaveManager::Instance->LoadData("tone", gSaveContext.scarecrowLongSong[i].bend);
                        SaveManager::Instance->LoadData("semitone", gSaveContext.scarecrowLongSong[i].bFlat4Flag);
                    });
                });
        }
    }
}

void SaveManager::LoadBaseVersion3() {
    SaveManager::Instance->LoadData("entranceIndex", gSaveContext.entranceIndex);
    SaveManager::Instance->LoadData("linkAge", gSaveContext.linkAge);
    SaveManager::Instance->LoadData("cutsceneIndex", gSaveContext.cutsceneIndex);
    SaveManager::Instance->LoadData("dayTime", gSaveContext.dayTime);
    SaveManager::Instance->LoadData("nightFlag", gSaveContext.nightFlag);
    SaveManager::Instance->LoadData("totalDays", gSaveContext.totalDays);
    SaveManager::Instance->LoadData("bgsDayCount", gSaveContext.bgsDayCount);
    SaveManager::Instance->LoadData("deaths", gSaveContext.deaths);
    SaveManager::Instance->LoadArray("playerName", ARRAY_COUNT(gSaveContext.playerName),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.playerName[i]); });
    SaveManager::Instance->LoadData("healthCapacity", gSaveContext.healthCapacity);
    SaveManager::Instance->LoadData("health", gSaveContext.health);
    SaveManager::Instance->LoadData("magicLevel", gSaveContext.magicLevel);
    SaveManager::Instance->LoadData("magic", gSaveContext.magic);
    SaveManager::Instance->LoadData("rupees", gSaveContext.rupees);
    SaveManager::Instance->LoadData("swordHealth", gSaveContext.swordHealth);
    SaveManager::Instance->LoadData("naviTimer", gSaveContext.naviTimer);
    SaveManager::Instance->LoadData("isMagicAcquired", gSaveContext.isMagicAcquired);
    SaveManager::Instance->LoadData("isDoubleMagicAcquired", gSaveContext.isDoubleMagicAcquired);
    SaveManager::Instance->LoadData("isDoubleDefenseAcquired", gSaveContext.isDoubleDefenseAcquired);
    SaveManager::Instance->LoadData("bgsFlag", gSaveContext.bgsFlag);
    SaveManager::Instance->LoadData("ocarinaGameRoundNum", gSaveContext.ocarinaGameRoundNum);
    SaveManager::Instance->LoadStruct("childEquips", []() {
        SaveManager::Instance->LoadArray(
            "buttonItems", ARRAY_COUNT(gSaveContext.childEquips.buttonItems), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.childEquips.buttonItems[i],
                                                static_cast<uint8_t>(ITEM_NONE));
            });
        SaveManager::Instance->LoadArray(
            "cButtonSlots", ARRAY_COUNT(gSaveContext.childEquips.cButtonSlots), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.childEquips.cButtonSlots[i],
                                                static_cast<uint8_t>(SLOT_NONE));
            });
        SaveManager::Instance->LoadData("equipment", gSaveContext.childEquips.equipment);
    });
    SaveManager::Instance->LoadStruct("adultEquips", []() {
        SaveManager::Instance->LoadArray(
            "buttonItems", ARRAY_COUNT(gSaveContext.adultEquips.buttonItems), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.adultEquips.buttonItems[i],
                                                static_cast<uint8_t>(ITEM_NONE));
            });
        SaveManager::Instance->LoadArray(
            "cButtonSlots", ARRAY_COUNT(gSaveContext.adultEquips.cButtonSlots), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.adultEquips.cButtonSlots[i],
                                                static_cast<uint8_t>(SLOT_NONE));
            });
        SaveManager::Instance->LoadData("equipment", gSaveContext.adultEquips.equipment);
    });
    SaveManager::Instance->LoadData("unk_54", gSaveContext.unk_54);
    SaveManager::Instance->LoadData("savedSceneNum", gSaveContext.savedSceneNum);
    SaveManager::Instance->LoadStruct("equips", []() {
        SaveManager::Instance->LoadArray("buttonItems", ARRAY_COUNT(gSaveContext.equips.buttonItems), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.equips.buttonItems[i], static_cast<uint8_t>(ITEM_NONE));
        });
        SaveManager::Instance->LoadArray("cButtonSlots", ARRAY_COUNT(gSaveContext.equips.cButtonSlots), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.equips.cButtonSlots[i], static_cast<uint8_t>(SLOT_NONE));
        });
        SaveManager::Instance->LoadData("equipment", gSaveContext.equips.equipment);
    });
    SaveManager::Instance->LoadStruct("inventory", []() {
        SaveManager::Instance->LoadArray("items", ARRAY_COUNT(gSaveContext.inventory.items), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.items[i]);
        });
        SaveManager::Instance->LoadArray("ammo", ARRAY_COUNT(gSaveContext.inventory.ammo), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.ammo[i]);
        });
        SaveManager::Instance->LoadData("equipment", gSaveContext.inventory.equipment);
        SaveManager::Instance->LoadData("upgrades", gSaveContext.inventory.upgrades);
        SaveManager::Instance->LoadData("questItems", gSaveContext.inventory.questItems);
        SaveManager::Instance->LoadArray(
            "dungeonItems", ARRAY_COUNT(gSaveContext.inventory.dungeonItems),
            [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.inventory.dungeonItems[i]); });
        SaveManager::Instance->LoadArray("dungeonKeys", ARRAY_COUNT(gSaveContext.inventory.dungeonKeys), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.dungeonKeys[i]);
        });
        SaveManager::Instance->LoadData("defenseHearts", gSaveContext.inventory.defenseHearts);
        SaveManager::Instance->LoadData("gsTokens", gSaveContext.inventory.gsTokens);
    });
    SaveManager::Instance->LoadStruct("sohStats", []() {
        SaveManager::Instance->LoadCharArray("buildVersion", gSaveContext.ship.stats.buildVersion,
                                             ARRAY_COUNT(gSaveContext.ship.stats.buildVersion));
        SaveManager::Instance->LoadData("buildVersionMajor", gSaveContext.ship.stats.buildVersionMajor);
        SaveManager::Instance->LoadData("buildVersionMinor", gSaveContext.ship.stats.buildVersionMinor);
        SaveManager::Instance->LoadData("buildVersionPatch", gSaveContext.ship.stats.buildVersionPatch);

        SaveManager::Instance->LoadData("heartPieces", gSaveContext.ship.stats.heartPieces);
        SaveManager::Instance->LoadData("heartContainers", gSaveContext.ship.stats.heartContainers);
        SaveManager::Instance->LoadArray("dungeonKeys", ARRAY_COUNT(gSaveContext.ship.stats.dungeonKeys), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.ship.stats.dungeonKeys[i]);
        });
        SaveManager::Instance->LoadData("rtaTiming", gSaveContext.ship.stats.rtaTiming);
        SaveManager::Instance->LoadData("firstInput", gSaveContext.ship.stats.firstInput);
        SaveManager::Instance->LoadData("fileCreatedAt", gSaveContext.ship.stats.fileCreatedAt);
        SaveManager::Instance->LoadData("playTimer", gSaveContext.ship.stats.playTimer);
        SaveManager::Instance->LoadData("pauseTimer", gSaveContext.ship.stats.pauseTimer);
        SaveManager::Instance->LoadArray(
            "itemTimestamps", ARRAY_COUNT(gSaveContext.ship.stats.itemTimestamp),
            [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.ship.stats.itemTimestamp[i]); });
        SaveManager::Instance->LoadArray(
            "sceneTimestamps", ARRAY_COUNT(gSaveContext.ship.stats.sceneTimestamps), [](size_t i) {
                SaveManager::Instance->LoadStruct("", [&i]() {
                    SaveManager::Instance->LoadData("scene", gSaveContext.ship.stats.sceneTimestamps[i].scene);
                    SaveManager::Instance->LoadData("room", gSaveContext.ship.stats.sceneTimestamps[i].room);
                    SaveManager::Instance->LoadData("sceneTime", gSaveContext.ship.stats.sceneTimestamps[i].sceneTime);
                    SaveManager::Instance->LoadData("roomTime", gSaveContext.ship.stats.sceneTimestamps[i].roomTime);
                    SaveManager::Instance->LoadData("isRoom", gSaveContext.ship.stats.sceneTimestamps[i].isRoom);
                });
            });
        SaveManager::Instance->LoadData("tsIdx", gSaveContext.ship.stats.tsIdx);
        SaveManager::Instance->LoadArray("counts", ARRAY_COUNT(gSaveContext.ship.stats.count), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.ship.stats.count[i]);
        });
        SaveManager::Instance->LoadArray(
            "scenesDiscovered", ARRAY_COUNT(gSaveContext.ship.stats.scenesDiscovered),
            [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.ship.stats.scenesDiscovered[i]); });
        SaveManager::Instance->LoadArray(
            "entrancesDiscovered", ARRAY_COUNT(gSaveContext.ship.stats.entrancesDiscovered),
            [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.ship.stats.entrancesDiscovered[i]); });
    });
    SaveManager::Instance->LoadArray("sceneFlags", ARRAY_COUNT(gSaveContext.sceneFlags), [](size_t i) {
        SaveManager::Instance->LoadStruct("", [&i]() {
            SaveManager::Instance->LoadData("chest", gSaveContext.sceneFlags[i].chest);
            SaveManager::Instance->LoadData("swch", gSaveContext.sceneFlags[i].swch);
            SaveManager::Instance->LoadData("clear", gSaveContext.sceneFlags[i].clear);
            SaveManager::Instance->LoadData("collect", gSaveContext.sceneFlags[i].collect);
            SaveManager::Instance->LoadData("unk", gSaveContext.sceneFlags[i].unk);
            SaveManager::Instance->LoadData("rooms", gSaveContext.sceneFlags[i].rooms);
            SaveManager::Instance->LoadData("floors", gSaveContext.sceneFlags[i].floors);
        });
    });
    SaveManager::Instance->LoadStruct("fw", []() {
        SaveManager::Instance->LoadStruct("pos", []() {
            SaveManager::Instance->LoadData("x", gSaveContext.fw.pos.x);
            SaveManager::Instance->LoadData("y", gSaveContext.fw.pos.y);
            SaveManager::Instance->LoadData("z", gSaveContext.fw.pos.z);
        });
        SaveManager::Instance->LoadData("yaw", gSaveContext.fw.yaw);
        SaveManager::Instance->LoadData("playerParams", gSaveContext.fw.playerParams);
        SaveManager::Instance->LoadData("entranceIndex", gSaveContext.fw.entranceIndex);
        SaveManager::Instance->LoadData("roomIndex", gSaveContext.fw.roomIndex);
        SaveManager::Instance->LoadData("set", gSaveContext.fw.set);
        SaveManager::Instance->LoadData("tempSwchFlags", gSaveContext.fw.tempSwchFlags);
        SaveManager::Instance->LoadData("tempCollectFlags", gSaveContext.fw.tempCollectFlags);
    });
    SaveManager::Instance->LoadArray("gsFlags", ARRAY_COUNT(gSaveContext.gsFlags),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.gsFlags[i]); });
    SaveManager::Instance->LoadArray("highScores", ARRAY_COUNT(gSaveContext.highScores),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.highScores[i]); });
    SaveManager::Instance->LoadArray("eventChkInf", ARRAY_COUNT(gSaveContext.eventChkInf), [](size_t i) {
        SaveManager::Instance->LoadData("", gSaveContext.eventChkInf[i]);
    });
    SaveManager::Instance->LoadArray("itemGetInf", ARRAY_COUNT(gSaveContext.itemGetInf),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.itemGetInf[i]); });
    SaveManager::Instance->LoadArray("infTable", ARRAY_COUNT(gSaveContext.infTable),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.infTable[i]); });
    SaveManager::Instance->LoadData("worldMapAreaData", gSaveContext.worldMapAreaData);
    SaveManager::Instance->LoadData("scarecrowLongSongSet", gSaveContext.scarecrowLongSongSet);
    SaveManager::Instance->LoadArray("scarecrowLongSong", ARRAY_COUNT(gSaveContext.scarecrowLongSong), [](size_t i) {
        SaveManager::Instance->LoadStruct("", [&i]() {
            SaveManager::Instance->LoadData("noteIdx", gSaveContext.scarecrowLongSong[i].pitch);
            SaveManager::Instance->LoadData("unk_02", gSaveContext.scarecrowLongSong[i].length);
            SaveManager::Instance->LoadData("volume", gSaveContext.scarecrowLongSong[i].volume);
            SaveManager::Instance->LoadData("vibrato", gSaveContext.scarecrowLongSong[i].vibrato);
            SaveManager::Instance->LoadData("tone", gSaveContext.scarecrowLongSong[i].bend);
            SaveManager::Instance->LoadData("semitone", gSaveContext.scarecrowLongSong[i].bFlat4Flag);
        });
    });
    SaveManager::Instance->LoadData("scarecrowSpawnSongSet", gSaveContext.scarecrowSpawnSongSet);
    SaveManager::Instance->LoadArray("scarecrowSpawnSong", ARRAY_COUNT(gSaveContext.scarecrowSpawnSong), [](size_t i) {
        SaveManager::Instance->LoadStruct("", [&i]() {
            SaveManager::Instance->LoadData("noteIdx", gSaveContext.scarecrowSpawnSong[i].pitch);
            SaveManager::Instance->LoadData("unk_02", gSaveContext.scarecrowSpawnSong[i].length);
            SaveManager::Instance->LoadData("volume", gSaveContext.scarecrowSpawnSong[i].volume);
            SaveManager::Instance->LoadData("vibrato", gSaveContext.scarecrowSpawnSong[i].vibrato);
            SaveManager::Instance->LoadData("tone", gSaveContext.scarecrowSpawnSong[i].bend);
            SaveManager::Instance->LoadData("semitone", gSaveContext.scarecrowSpawnSong[i].bFlat4Flag);
        });
    });
    SaveManager::Instance->LoadStruct("horseData", []() {
        SaveManager::Instance->LoadData("scene", gSaveContext.horseData.scene);
        SaveManager::Instance->LoadStruct("pos", []() {
            SaveManager::Instance->LoadData("x", gSaveContext.horseData.pos.x);
            SaveManager::Instance->LoadData("y", gSaveContext.horseData.pos.y);
            SaveManager::Instance->LoadData("z", gSaveContext.horseData.pos.z);
        });
        SaveManager::Instance->LoadData("angle", gSaveContext.horseData.angle);
    });

    SaveManager::Instance->LoadArray("randomizerInf", ARRAY_COUNT(gSaveContext.ship.randomizerInf), [](size_t i) {
        SaveManager::Instance->LoadData("", gSaveContext.ship.randomizerInf[i]);
    });
    int isMQ = 0;
    SaveManager::Instance->LoadData("isMasterQuest", isMQ);
    if (isMQ) {
        // Speedrun files have their own master quest id.
        gSaveContext.ship.quest.id = IS_SPEEDRUN ? QUEST_SPEEDRUN_MASTER : QUEST_MASTER;
    }
    SaveManager::Instance->LoadStruct("backupFW", []() {
        SaveManager::Instance->LoadStruct("pos", []() {
            SaveManager::Instance->LoadData("x", gSaveContext.ship.backupFW.pos.x);
            SaveManager::Instance->LoadData("y", gSaveContext.ship.backupFW.pos.y);
            SaveManager::Instance->LoadData("z", gSaveContext.ship.backupFW.pos.z);
        });
        SaveManager::Instance->LoadData("yaw", gSaveContext.ship.backupFW.yaw);
        SaveManager::Instance->LoadData("playerParams", gSaveContext.ship.backupFW.playerParams);
        SaveManager::Instance->LoadData("entranceIndex", gSaveContext.ship.backupFW.entranceIndex);
        SaveManager::Instance->LoadData("roomIndex", gSaveContext.ship.backupFW.roomIndex);
        SaveManager::Instance->LoadData("set", gSaveContext.ship.backupFW.set);
        SaveManager::Instance->LoadData("tempSwchFlags", gSaveContext.ship.backupFW.tempSwchFlags);
        SaveManager::Instance->LoadData("tempCollectFlags", gSaveContext.ship.backupFW.tempCollectFlags);
    });
    SaveManager::Instance->LoadData("dogParams", gSaveContext.dogParams);
}

void SaveManager::LoadBaseVersion4() {
    SaveManager::Instance->LoadData("entranceIndex", gSaveContext.entranceIndex);
    SaveManager::Instance->LoadData("linkAge", gSaveContext.linkAge);
    SaveManager::Instance->LoadData("cutsceneIndex", gSaveContext.cutsceneIndex);
    SaveManager::Instance->LoadData("dayTime", gSaveContext.dayTime);
    SaveManager::Instance->LoadData("nightFlag", gSaveContext.nightFlag);
    SaveManager::Instance->LoadData("totalDays", gSaveContext.totalDays);
    SaveManager::Instance->LoadData("bgsDayCount", gSaveContext.bgsDayCount);
    SaveManager::Instance->LoadData("deaths", gSaveContext.deaths);
    SaveManager::Instance->LoadArray("playerName", ARRAY_COUNT(gSaveContext.playerName),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.playerName[i]); });
    SaveManager::Instance->LoadData("healthCapacity", gSaveContext.healthCapacity);
    SaveManager::Instance->LoadData("health", gSaveContext.health);
    SaveManager::Instance->LoadData("magicLevel", gSaveContext.magicLevel);
    SaveManager::Instance->LoadData("magic", gSaveContext.magic);
    SaveManager::Instance->LoadData("rupees", gSaveContext.rupees);
    SaveManager::Instance->LoadData("swordHealth", gSaveContext.swordHealth);
    SaveManager::Instance->LoadData("naviTimer", gSaveContext.naviTimer);
    SaveManager::Instance->LoadData("isMagicAcquired", gSaveContext.isMagicAcquired);
    SaveManager::Instance->LoadData("isDoubleMagicAcquired", gSaveContext.isDoubleMagicAcquired);
    SaveManager::Instance->LoadData("isDoubleDefenseAcquired", gSaveContext.isDoubleDefenseAcquired);
    SaveManager::Instance->LoadData("bgsFlag", gSaveContext.bgsFlag);
    SaveManager::Instance->LoadData("ocarinaGameRoundNum", gSaveContext.ocarinaGameRoundNum);
    SaveManager::Instance->LoadStruct("childEquips", []() {
        SaveManager::Instance->LoadArray(
            "buttonItems", ARRAY_COUNT(gSaveContext.childEquips.buttonItems), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.childEquips.buttonItems[i],
                                                static_cast<uint8_t>(ITEM_NONE));
            });
        SaveManager::Instance->LoadArray(
            "cButtonSlots", ARRAY_COUNT(gSaveContext.childEquips.cButtonSlots), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.childEquips.cButtonSlots[i],
                                                static_cast<uint8_t>(SLOT_NONE));
            });
        SaveManager::Instance->LoadData("equipment", gSaveContext.childEquips.equipment);
    });
    SaveManager::Instance->LoadStruct("adultEquips", []() {
        SaveManager::Instance->LoadArray(
            "buttonItems", ARRAY_COUNT(gSaveContext.adultEquips.buttonItems), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.adultEquips.buttonItems[i],
                                                static_cast<uint8_t>(ITEM_NONE));
            });
        SaveManager::Instance->LoadArray(
            "cButtonSlots", ARRAY_COUNT(gSaveContext.adultEquips.cButtonSlots), [](size_t i) {
                SaveManager::Instance->LoadData("", gSaveContext.adultEquips.cButtonSlots[i],
                                                static_cast<uint8_t>(SLOT_NONE));
            });
        SaveManager::Instance->LoadData("equipment", gSaveContext.adultEquips.equipment);
    });
    SaveManager::Instance->LoadData("unk_54", gSaveContext.unk_54);
    SaveManager::Instance->LoadData("savedSceneNum", gSaveContext.savedSceneNum);
    SaveManager::Instance->LoadStruct("equips", []() {
        SaveManager::Instance->LoadArray("buttonItems", ARRAY_COUNT(gSaveContext.equips.buttonItems), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.equips.buttonItems[i], static_cast<uint8_t>(ITEM_NONE));
        });
        SaveManager::Instance->LoadArray("cButtonSlots", ARRAY_COUNT(gSaveContext.equips.cButtonSlots), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.equips.cButtonSlots[i], static_cast<uint8_t>(SLOT_NONE));
        });
        SaveManager::Instance->LoadData("equipment", gSaveContext.equips.equipment);
    });
    SaveManager::Instance->LoadStruct("inventory", []() {
        SaveManager::Instance->LoadArray("items", ARRAY_COUNT(gSaveContext.inventory.items), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.items[i]);
        });
        SaveManager::Instance->LoadArray("ammo", ARRAY_COUNT(gSaveContext.inventory.ammo), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.ammo[i]);
        });
        SaveManager::Instance->LoadData("equipment", gSaveContext.inventory.equipment);
        SaveManager::Instance->LoadData("upgrades", gSaveContext.inventory.upgrades);
        SaveManager::Instance->LoadData("questItems", gSaveContext.inventory.questItems);
        SaveManager::Instance->LoadArray(
            "dungeonItems", ARRAY_COUNT(gSaveContext.inventory.dungeonItems),
            [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.inventory.dungeonItems[i]); });
        SaveManager::Instance->LoadArray("dungeonKeys", ARRAY_COUNT(gSaveContext.inventory.dungeonKeys), [](size_t i) {
            SaveManager::Instance->LoadData("", gSaveContext.inventory.dungeonKeys[i]);
        });
        SaveManager::Instance->LoadData("defenseHearts", gSaveContext.inventory.defenseHearts);
        SaveManager::Instance->LoadData("gsTokens", gSaveContext.inventory.gsTokens);
    });
    SaveManager::Instance->LoadArray("sceneFlags", ARRAY_COUNT(gSaveContext.sceneFlags), [](size_t i) {
        SaveManager::Instance->LoadStruct("", [&i]() {
            SaveManager::Instance->LoadData("chest", gSaveContext.sceneFlags[i].chest);
            SaveManager::Instance->LoadData("swch", gSaveContext.sceneFlags[i].swch);
            SaveManager::Instance->LoadData("clear", gSaveContext.sceneFlags[i].clear);
            SaveManager::Instance->LoadData("collect", gSaveContext.sceneFlags[i].collect);
            SaveManager::Instance->LoadData("unk", gSaveContext.sceneFlags[i].unk);
            SaveManager::Instance->LoadData("rooms", gSaveContext.sceneFlags[i].rooms);
            SaveManager::Instance->LoadData("floors", gSaveContext.sceneFlags[i].floors);
        });
    });
    SaveManager::Instance->LoadStruct("fw", []() {
        SaveManager::Instance->LoadStruct("pos", []() {
            SaveManager::Instance->LoadData("x", gSaveContext.fw.pos.x);
            SaveManager::Instance->LoadData("y", gSaveContext.fw.pos.y);
            SaveManager::Instance->LoadData("z", gSaveContext.fw.pos.z);
        });
        SaveManager::Instance->LoadData("yaw", gSaveContext.fw.yaw);
        SaveManager::Instance->LoadData("playerParams", gSaveContext.fw.playerParams);
        SaveManager::Instance->LoadData("entranceIndex", gSaveContext.fw.entranceIndex);
        SaveManager::Instance->LoadData("roomIndex", gSaveContext.fw.roomIndex);
        SaveManager::Instance->LoadData("set", gSaveContext.fw.set);
        SaveManager::Instance->LoadData("tempSwchFlags", gSaveContext.fw.tempSwchFlags);
        SaveManager::Instance->LoadData("tempCollectFlags", gSaveContext.fw.tempCollectFlags);
    });
    SaveManager::Instance->LoadArray("gsFlags", ARRAY_COUNT(gSaveContext.gsFlags),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.gsFlags[i]); });
    SaveManager::Instance->LoadArray("highScores", ARRAY_COUNT(gSaveContext.highScores),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.highScores[i]); });
    SaveManager::Instance->LoadArray("eventChkInf", ARRAY_COUNT(gSaveContext.eventChkInf), [](size_t i) {
        SaveManager::Instance->LoadData("", gSaveContext.eventChkInf[i]);
    });
    SaveManager::Instance->LoadArray("itemGetInf", ARRAY_COUNT(gSaveContext.itemGetInf),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.itemGetInf[i]); });
    SaveManager::Instance->LoadArray("infTable", ARRAY_COUNT(gSaveContext.infTable),
                                     [](size_t i) { SaveManager::Instance->LoadData("", gSaveContext.infTable[i]); });
    SaveManager::Instance->LoadData("worldMapAreaData", gSaveContext.worldMapAreaData);
    SaveManager::Instance->LoadData("scarecrowLongSongSet", gSaveContext.scarecrowLongSongSet);
    SaveManager::Instance->LoadArray("scarecrowLongSong", ARRAY_COUNT(gSaveContext.scarecrowLongSong), [](size_t i) {
        SaveManager::Instance->LoadStruct("", [&i]() {
            SaveManager::Instance->LoadData("noteIdx", gSaveContext.scarecrowLongSong[i].pitch);
            SaveManager::Instance->LoadData("unk_02", gSaveContext.scarecrowLongSong[i].length);
            SaveManager::Instance->LoadData("volume", gSaveContext.scarecrowLongSong[i].volume);
            SaveManager::Instance->LoadData("vibrato", gSaveContext.scarecrowLongSong[i].vibrato);
            SaveManager::Instance->LoadData("tone", gSaveContext.scarecrowLongSong[i].bend);
            SaveManager::Instance->LoadData("semitone", gSaveContext.scarecrowLongSong[i].bFlat4Flag);
        });
    });
    SaveManager::Instance->LoadData("scarecrowSpawnSongSet", gSaveContext.scarecrowSpawnSongSet);
    SaveManager::Instance->LoadArray("scarecrowSpawnSong", ARRAY_COUNT(gSaveContext.scarecrowSpawnSong), [](size_t i) {
        SaveManager::Instance->LoadStruct("", [&i]() {
            SaveManager::Instance->LoadData("noteIdx", gSaveContext.scarecrowSpawnSong[i].pitch);
            SaveManager::Instance->LoadData("unk_02", gSaveContext.scarecrowSpawnSong[i].length);
            SaveManager::Instance->LoadData("volume", gSaveContext.scarecrowSpawnSong[i].volume);
            SaveManager::Instance->LoadData("vibrato", gSaveContext.scarecrowSpawnSong[i].vibrato);
            SaveManager::Instance->LoadData("tone", gSaveContext.scarecrowSpawnSong[i].bend);
            SaveManager::Instance->LoadData("semitone", gSaveContext.scarecrowSpawnSong[i].bFlat4Flag);
        });
    });
    SaveManager::Instance->LoadStruct("horseData", []() {
        SaveManager::Instance->LoadData("scene", gSaveContext.horseData.scene);
        SaveManager::Instance->LoadStruct("pos", []() {
            SaveManager::Instance->LoadData("x", gSaveContext.horseData.pos.x);
            SaveManager::Instance->LoadData("y", gSaveContext.horseData.pos.y);
            SaveManager::Instance->LoadData("z", gSaveContext.horseData.pos.z);
        });
        SaveManager::Instance->LoadData("angle", gSaveContext.horseData.angle);
    });

    SaveManager::Instance->LoadArray("randomizerInf", ARRAY_COUNT(gSaveContext.ship.randomizerInf), [](size_t i) {
        SaveManager::Instance->LoadData("", gSaveContext.ship.randomizerInf[i]);
    });
    int isMQ = 0;
    SaveManager::Instance->LoadData("isMasterQuest", isMQ);
    if (isMQ) {
        // Speedrun files have their own master quest id.
        gSaveContext.ship.quest.id = IS_SPEEDRUN ? QUEST_SPEEDRUN_MASTER : QUEST_MASTER;
    }
    SaveManager::Instance->LoadStruct("backupFW", []() {
        SaveManager::Instance->LoadStruct("pos", []() {
            SaveManager::Instance->LoadData("x", gSaveContext.ship.backupFW.pos.x);
            SaveManager::Instance->LoadData("y", gSaveContext.ship.backupFW.pos.y);
            SaveManager::Instance->LoadData("z", gSaveContext.ship.backupFW.pos.z);
        });
        SaveManager::Instance->LoadData("yaw", gSaveContext.ship.backupFW.yaw);
        SaveManager::Instance->LoadData("playerParams", gSaveContext.ship.backupFW.playerParams);
        SaveManager::Instance->LoadData("entranceIndex", gSaveContext.ship.backupFW.entranceIndex);
        SaveManager::Instance->LoadData("roomIndex", gSaveContext.ship.backupFW.roomIndex);
        SaveManager::Instance->LoadData("set", gSaveContext.ship.backupFW.set);
        SaveManager::Instance->LoadData("tempSwchFlags", gSaveContext.ship.backupFW.tempSwchFlags);
        SaveManager::Instance->LoadData("tempCollectFlags", gSaveContext.ship.backupFW.tempCollectFlags);
    });
    SaveManager::Instance->LoadData("dogParams", gSaveContext.dogParams);
    SaveManager::Instance->LoadData("filenameLanguage", gSaveContext.ship.filenameLanguage);
    SaveManager::Instance->LoadData("maskMemory", gSaveContext.ship.maskMemory);
}

void SaveManager::SaveBase(const SaveContext& saveContext, int sectionID, bool fullSave) {
    SaveManager::Instance->SaveData("entranceIndex", saveContext.entranceIndex);
    SaveManager::Instance->SaveData("linkAge", saveContext.linkAge);
    SaveManager::Instance->SaveData("cutsceneIndex", saveContext.cutsceneIndex);
    SaveManager::Instance->SaveData("dayTime", saveContext.dayTime);
    SaveManager::Instance->SaveData("nightFlag", saveContext.nightFlag);
    SaveManager::Instance->SaveData("totalDays", saveContext.totalDays);
    SaveManager::Instance->SaveData("bgsDayCount", saveContext.bgsDayCount);
    SaveManager::Instance->SaveData("deaths", saveContext.deaths);
    SaveManager::Instance->SaveArray("playerName", ARRAY_COUNT(saveContext.playerName),
                                     [&](size_t i) { SaveManager::Instance->SaveData("", saveContext.playerName[i]); });
    SaveManager::Instance->SaveData("healthCapacity", saveContext.healthCapacity);
    SaveManager::Instance->SaveData("health", saveContext.health);
    SaveManager::Instance->SaveData("magicLevel", saveContext.magicLevel);
    SaveManager::Instance->SaveData("magic", saveContext.magic);
    SaveManager::Instance->SaveData("rupees", saveContext.rupees);
    SaveManager::Instance->SaveData("swordHealth", saveContext.swordHealth);
    SaveManager::Instance->SaveData("naviTimer", saveContext.naviTimer);
    SaveManager::Instance->SaveData("isMagicAcquired", saveContext.isMagicAcquired);
    SaveManager::Instance->SaveData("isDoubleMagicAcquired", saveContext.isDoubleMagicAcquired);
    SaveManager::Instance->SaveData("isDoubleDefenseAcquired", saveContext.isDoubleDefenseAcquired);
    SaveManager::Instance->SaveData("bgsFlag", saveContext.bgsFlag);
    SaveManager::Instance->SaveData("ocarinaGameRoundNum", saveContext.ocarinaGameRoundNum);
    SaveManager::Instance->SaveStruct("childEquips", [&]() {
        SaveManager::Instance->SaveArray(
            "buttonItems", ARRAY_COUNT(saveContext.childEquips.buttonItems),
            [&](size_t i) { SaveManager::Instance->SaveData("", saveContext.childEquips.buttonItems[i]); });
        SaveManager::Instance->SaveArray(
            "cButtonSlots", ARRAY_COUNT(saveContext.childEquips.cButtonSlots),
            [&](size_t i) { SaveManager::Instance->SaveData("", saveContext.childEquips.cButtonSlots[i]); });
        SaveManager::Instance->SaveData("equipment", saveContext.childEquips.equipment);
    });
    SaveManager::Instance->SaveStruct("adultEquips", [&]() {
        SaveManager::Instance->SaveArray(
            "buttonItems", ARRAY_COUNT(saveContext.adultEquips.buttonItems),
            [&](size_t i) { SaveManager::Instance->SaveData("", saveContext.adultEquips.buttonItems[i]); });
        SaveManager::Instance->SaveArray(
            "cButtonSlots", ARRAY_COUNT(saveContext.adultEquips.cButtonSlots),
            [&](size_t i) { SaveManager::Instance->SaveData("", saveContext.adultEquips.cButtonSlots[i]); });
        SaveManager::Instance->SaveData("equipment", saveContext.adultEquips.equipment);
    });
    SaveManager::Instance->SaveData("unk_54", saveContext.unk_54);
    SaveManager::Instance->SaveData("savedSceneNum", saveContext.savedSceneNum);
    SaveManager::Instance->SaveStruct("equips", [&]() {
        SaveManager::Instance->SaveArray("buttonItems", ARRAY_COUNT(saveContext.equips.buttonItems), [&](size_t i) {
            SaveManager::Instance->SaveData("", saveContext.equips.buttonItems[i]);
        });
        SaveManager::Instance->SaveArray("cButtonSlots", ARRAY_COUNT(saveContext.equips.cButtonSlots), [&](size_t i) {
            SaveManager::Instance->SaveData("", saveContext.equips.cButtonSlots[i]);
        });
        SaveManager::Instance->SaveData("equipment", saveContext.equips.equipment);
    });
    SaveManager::Instance->SaveStruct("inventory", [&]() {
        SaveManager::Instance->SaveArray("items", ARRAY_COUNT(saveContext.inventory.items), [&](size_t i) {
            SaveManager::Instance->SaveData("", saveContext.inventory.items[i]);
        });
        SaveManager::Instance->SaveArray("ammo", ARRAY_COUNT(saveContext.inventory.ammo), [&](size_t i) {
            SaveManager::Instance->SaveData("", saveContext.inventory.ammo[i]);
        });
        SaveManager::Instance->SaveData("equipment", saveContext.inventory.equipment);
        SaveManager::Instance->SaveData("upgrades", saveContext.inventory.upgrades);
        SaveManager::Instance->SaveData("questItems", saveContext.inventory.questItems);
        SaveManager::Instance->SaveArray(
            "dungeonItems", ARRAY_COUNT(saveContext.inventory.dungeonItems),
            [&](size_t i) { SaveManager::Instance->SaveData("", saveContext.inventory.dungeonItems[i]); });
        SaveManager::Instance->SaveArray("dungeonKeys", ARRAY_COUNT(saveContext.inventory.dungeonKeys), [&](size_t i) {
            SaveManager::Instance->SaveData("", saveContext.inventory.dungeonKeys[i]);
        });
        SaveManager::Instance->SaveData("defenseHearts", saveContext.inventory.defenseHearts);
        SaveManager::Instance->SaveData("gsTokens", saveContext.inventory.gsTokens);
    });
    SaveManager::Instance->SaveArray("sceneFlags", ARRAY_COUNT(saveContext.sceneFlags), [&](size_t i) {
        SaveManager::Instance->SaveStruct("", [&]() {
            SaveManager::Instance->SaveData("chest", saveContext.sceneFlags[i].chest);
            SaveManager::Instance->SaveData("swch", saveContext.sceneFlags[i].swch);
            SaveManager::Instance->SaveData("clear", saveContext.sceneFlags[i].clear);
            SaveManager::Instance->SaveData("collect", saveContext.sceneFlags[i].collect);
            SaveManager::Instance->SaveData("unk", saveContext.sceneFlags[i].unk);
            SaveManager::Instance->SaveData("rooms", saveContext.sceneFlags[i].rooms);
            SaveManager::Instance->SaveData("floors", saveContext.sceneFlags[i].floors);
        });
    });
    SaveManager::Instance->SaveStruct("fw", [&]() {
        SaveManager::Instance->SaveStruct("pos", [&]() {
            SaveManager::Instance->SaveData("x", saveContext.fw.pos.x);
            SaveManager::Instance->SaveData("y", saveContext.fw.pos.y);
            SaveManager::Instance->SaveData("z", saveContext.fw.pos.z);
        });
        SaveManager::Instance->SaveData("yaw", saveContext.fw.yaw);
        SaveManager::Instance->SaveData("playerParams", saveContext.fw.playerParams);
        SaveManager::Instance->SaveData("entranceIndex", saveContext.fw.entranceIndex);
        SaveManager::Instance->SaveData("roomIndex", saveContext.fw.roomIndex);
        SaveManager::Instance->SaveData("set", saveContext.fw.set);
        SaveManager::Instance->SaveData("tempSwchFlags", saveContext.fw.tempSwchFlags);
        SaveManager::Instance->SaveData("tempCollectFlags", saveContext.fw.tempCollectFlags);
    });
    SaveManager::Instance->SaveArray("gsFlags", ARRAY_COUNT(saveContext.gsFlags),
                                     [&](size_t i) { SaveManager::Instance->SaveData("", saveContext.gsFlags[i]); });
    SaveManager::Instance->SaveArray("highScores", ARRAY_COUNT(saveContext.highScores),
                                     [&](size_t i) { SaveManager::Instance->SaveData("", saveContext.highScores[i]); });
    SaveManager::Instance->SaveArray("eventChkInf", ARRAY_COUNT(saveContext.eventChkInf), [&](size_t i) {
        SaveManager::Instance->SaveData("", saveContext.eventChkInf[i]);
    });
    SaveManager::Instance->SaveArray("itemGetInf", ARRAY_COUNT(saveContext.itemGetInf),
                                     [&](size_t i) { SaveManager::Instance->SaveData("", saveContext.itemGetInf[i]); });
    SaveManager::Instance->SaveArray("infTable", ARRAY_COUNT(saveContext.infTable),
                                     [&](size_t i) { SaveManager::Instance->SaveData("", saveContext.infTable[i]); });
    SaveManager::Instance->SaveData("worldMapAreaData", saveContext.worldMapAreaData);
    SaveManager::Instance->SaveData("scarecrowLongSongSet", saveContext.scarecrowLongSongSet);
    SaveManager::Instance->SaveArray("scarecrowLongSong", ARRAY_COUNT(saveContext.scarecrowLongSong), [&](size_t i) {
        SaveManager::Instance->SaveStruct("", [&]() {
            SaveManager::Instance->SaveData("noteIdx", saveContext.scarecrowLongSong[i].pitch);
            SaveManager::Instance->SaveData("unk_02", saveContext.scarecrowLongSong[i].length);
            SaveManager::Instance->SaveData("volume", saveContext.scarecrowLongSong[i].volume);
            SaveManager::Instance->SaveData("vibrato", saveContext.scarecrowLongSong[i].vibrato);
            SaveManager::Instance->SaveData("tone", saveContext.scarecrowLongSong[i].bend);
            SaveManager::Instance->SaveData("semitone", saveContext.scarecrowLongSong[i].bFlat4Flag);
        });
    });
    SaveManager::Instance->SaveData("scarecrowSpawnSongSet", saveContext.scarecrowSpawnSongSet);
    SaveManager::Instance->SaveArray("scarecrowSpawnSong", ARRAY_COUNT(saveContext.scarecrowSpawnSong), [&](size_t i) {
        SaveManager::Instance->SaveStruct("", [&]() {
            SaveManager::Instance->SaveData("noteIdx", saveContext.scarecrowSpawnSong[i].pitch);
            SaveManager::Instance->SaveData("unk_02", saveContext.scarecrowSpawnSong[i].length);
            SaveManager::Instance->SaveData("volume", saveContext.scarecrowSpawnSong[i].volume);
            SaveManager::Instance->SaveData("vibrato", saveContext.scarecrowSpawnSong[i].vibrato);
            SaveManager::Instance->SaveData("tone", saveContext.scarecrowSpawnSong[i].bend);
            SaveManager::Instance->SaveData("semitone", saveContext.scarecrowSpawnSong[i].bFlat4Flag);
        });
    });
    SaveManager::Instance->SaveStruct("horseData", [&]() {
        SaveManager::Instance->SaveData("scene", saveContext.horseData.scene);
        SaveManager::Instance->SaveStruct("pos", [&]() {
            SaveManager::Instance->SaveData("x", saveContext.horseData.pos.x);
            SaveManager::Instance->SaveData("y", saveContext.horseData.pos.y);
            SaveManager::Instance->SaveData("z", saveContext.horseData.pos.z);
        });
        SaveManager::Instance->SaveData("angle", saveContext.horseData.angle);
    });

    SaveManager::Instance->SaveArray("randomizerInf", ARRAY_COUNT(saveContext.ship.randomizerInf), [&](size_t i) {
        SaveManager::Instance->SaveData("", saveContext.ship.randomizerInf[i]);
    });
    SaveManager::Instance->SaveData("isMasterQuest", saveContext.ship.quest.id == QUEST_MASTER ||
                                                         saveContext.ship.quest.id == QUEST_SPEEDRUN_MASTER);
    SaveManager::Instance->SaveStruct("backupFW", [&]() {
        SaveManager::Instance->SaveStruct("pos", [&]() {
            SaveManager::Instance->SaveData("x", saveContext.ship.backupFW.pos.x);
            SaveManager::Instance->SaveData("y", saveContext.ship.backupFW.pos.y);
            SaveManager::Instance->SaveData("z", saveContext.ship.backupFW.pos.z);
        });
        SaveManager::Instance->SaveData("yaw", saveContext.ship.backupFW.yaw);
        SaveManager::Instance->SaveData("playerParams", saveContext.ship.backupFW.playerParams);
        SaveManager::Instance->SaveData("entranceIndex", saveContext.ship.backupFW.entranceIndex);
        SaveManager::Instance->SaveData("roomIndex", saveContext.ship.backupFW.roomIndex);
        SaveManager::Instance->SaveData("set", saveContext.ship.backupFW.set);
        SaveManager::Instance->SaveData("tempSwchFlags", saveContext.ship.backupFW.tempSwchFlags);
        SaveManager::Instance->SaveData("tempCollectFlags", saveContext.ship.backupFW.tempCollectFlags);
    });
    SaveManager::Instance->SaveData("dogParams", saveContext.dogParams);
    SaveManager::Instance->SaveData("filenameLanguage", saveContext.ship.filenameLanguage);
    SaveManager::Instance->SaveData("maskMemory", saveContext.ship.maskMemory);
}

// Load a string into a char array based on size and ensuring it is null terminated when overflowed
void SaveManager::LoadCharArray(const std::string& name, char* destination, size_t size) {
    std::string temp;
    SaveManager::Instance->LoadData(name, temp);
    SohUtils::CopyStringToCharArray(destination, temp, size);
}

void SaveManager::SaveArray(const std::string& name, const size_t size, SaveArrayFunc func) {
    // Create an empty array and set it as the current save context, then call the function that saves an array entry.
    nlohmann::json* saveJsonContext = currentJsonContext;
    currentJsonContext = &(*currentJsonContext)[name.c_str()];
    *currentJsonContext = nlohmann::json::array();
    for (size_t i = 0; i < size; i++) {
        func(i);
    }
    currentJsonContext = saveJsonContext;
}

void SaveManager::SaveStruct(const std::string& name, SaveStructFunc func) {
    // Create an empty struct and set it as the current save context, then call the function that saves the struct.
    // If it is an array entry, save it to the array instead.
    if (name == "") {
        nlohmann::json* saveJsonContext = currentJsonContext;
        nlohmann::json object = nlohmann::json::object();
        currentJsonContext = &object;
        func();
        currentJsonContext = saveJsonContext;
        (*currentJsonContext).push_back(object);
    } else {
        nlohmann::json* saveJsonContext = currentJsonContext;
        currentJsonContext = &(*currentJsonContext)[name.c_str()];
        *currentJsonContext = nlohmann::json::object();
        func();
        currentJsonContext = saveJsonContext;
    }
}

void SaveManager::LoadArray(const std::string& name, const size_t size, LoadArrayFunc func) {
    // Create an empty array and set it as the current save context, then call the function that loads an array entry.
    nlohmann::json* saveJsonContext = currentJsonContext;
    currentJsonContext = &(*currentJsonContext)[name.c_str()];
    currentJsonArrayContext = currentJsonContext->begin();
    size_t i = 0;
    for (; (currentJsonArrayContext != currentJsonContext->end()) && (i < size); i++, currentJsonArrayContext++) {
        func(i);
    }
    // Handle remainer of items. Either this was data that was manually deleted, or a later version extended the size of
    // the array. The later members will be default constructed.
    for (; i < size; i++) {
        func(i);
    }
    currentJsonContext = saveJsonContext;
}

void SaveManager::LoadStruct(const std::string& name, LoadStructFunc func) {
    // Create an empty struct and set it as the current load context, then call the function that loads the struct.
    // If it is an array entry, load it from the array instead.
    if (name == "") {
        nlohmann::json* saveJsonContext = currentJsonContext;
        nlohmann::json emptyObject = nlohmann::json::object();
        if (currentJsonArrayContext != currentJsonContext->end()) {
            currentJsonContext = &currentJsonArrayContext.value();
        } else {
            // This array member is past the data in the json file. Therefore, default construct it.
            // By assigning an empty object here, all attempts to load data members of it will default construct them.
            currentJsonContext = &emptyObject;
        }
        func();
        currentJsonContext = saveJsonContext;
    } else {
        nlohmann::json* saveJsonContext = currentJsonContext;
        currentJsonContext = &(*currentJsonContext)[name.c_str()];
        func();
        currentJsonContext = saveJsonContext;
    }
}

void SaveManager::CopyZeldaFile(int from, int to) {
    if (from < 0 || from >= MaxFiles || to < 0 || to >= MaxFiles || from == to) {
        SPDLOG_ERROR("CopyZeldaFile: invalid source/destination slots {} -> {}", from, to);
        return;
    }

    auto barrier = saveWriteGate.BeginBarrier();
    ThreadPoolWait(); // Drain queued/in-flight writes before invalidating the destination generation.
    barrier.InvalidateSlot(to);

    bool copied = false;
    {
        std::lock_guard<std::mutex> guard(saveMtx);
        const std::filesystem::path sourcePath = GetFileName(from);
        const std::filesystem::path destinationPath = GetFileName(to);
        std::error_code sourceExistsError;
        const bool sourceExists = std::filesystem::exists(sourcePath, sourceExistsError);
        if (sourceExistsError) {
            SPDLOG_ERROR("CopyZeldaFile: could not inspect source slot {}: {}", from, sourceExistsError.message());
            return;
        }
        if (!sourceExists) {
            SPDLOG_ERROR("CopyZeldaFile: source slot {} does not exist", from);
            return;
        }

        try {
            std::ifstream input(sourcePath, std::ios::binary);
            if (!input) throw std::runtime_error("could not open source save");
            const std::string sourceBytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            if (input.bad()) throw std::runtime_error("could not read source save");

            nlohmann::json sourceJson = nlohmann::json::parse(sourceBytes);
            const ootsplit::SlotClassification classification = ootsplit::ClassifySlot(sourceJson);
            if (classification.cls != ootsplit::SlotClass::Legacy && classification.cls != ootsplit::SlotClass::Split) {
                SPDLOG_ERROR("CopyZeldaFile: refusing invalid source slot {} ({}): {}", from,
                             ootsplit::SlotClassName(classification.cls), classification.reason);
                return;
            }

            if (classification.cls == ootsplit::SlotClass::Legacy) {
                // Preserve the approved legacy-copy behavior (delete destination before a raw copy), but
                // now also clear the destination's known sidecars. This is intentionally not presented
                // as an atomic legacy-copy operation.
                if (!RemoveSaveSidecars(destinationPath)) {
                    throw std::runtime_error("could not remove one or more destination sidecars");
                }
                std::error_code removeError;
                std::filesystem::remove(destinationPath, removeError);
                if (removeError) throw std::runtime_error("could not remove the existing destination: " + removeError.message());
                // The destination is now genuinely empty. Do not leave its old file-select metadata
                // visible if the subsequent legacy copy fails.
                fileMetaInfo[to] = SaveFileMetaInfo{};
                fileMetaInfo[to].slotStatus = SAVE_LOAD_OK;
                fileMetaInfo[to].quest = QUEST_NORMAL;
                fileMetaInfo[to].splitFormat = false;
                if (saveBlockFileNum == to) {
                    saveBlock = nlohmann::json::object();
                    saveBlockFileNum = -1;
                }
#if defined(__WIIU__) || defined(__SWITCH__)
                if (copy_file(sourcePath.c_str(), destinationPath.c_str()) != 0)
                    throw std::runtime_error("legacy save copy failed");
#else
                std::filesystem::copy_file(sourcePath, destinationPath);
#endif
                copied = true;
            } else {
#if defined(__WIIU__) || defined(__SWITCH__)
                // D-006 leaves these platforms on their existing non-atomic filesystem path. Refuse
                // split-copy rather than risking destruction of the existing destination.
                SPDLOG_ERROR("CopyZeldaFile: split-format copy is not supported on Switch/Wii U in C5");
                return;
#else
                nlohmann::json candidate = sourceJson;
                const std::string previousPlayerId = candidate.at("sections").at("player").at("data").at("playerId").get<std::string>();
                std::string newPlayerId;
                do {
                    newPlayerId = GeneratePlayerId();
                } while (newPlayerId == previousPlayerId);
                candidate["sections"]["player"]["data"]["playerId"] = newPlayerId;

                // Validate the exact candidate before touching the destination. ClassifySlot performs
                // full split validation/recombination and preserves the campaign identity by construction.
                const ootsplit::SlotClassification candidateClass = ootsplit::ClassifySlot(candidate);
                if (candidateClass.cls != ootsplit::SlotClass::Split) {
                    throw std::runtime_error("copied split candidate failed validation: " + candidateClass.reason);
                }
                const std::string candidateBytes = candidate.dump(1);
                const ootsplit::CommitResult writeResult =
                    WriteVerifiedSaveFileAtomically(destinationPath, candidateBytes, true);
                if (writeResult.outcome == ootsplit::CommitOutcome::NOT_COMMITTED) {
                    throw std::runtime_error("destination replacement did not occur: " + writeResult.detail);
                }

                // Do not publish source metadata until the destination replacement is confirmed.
                // INDETERMINATE means the candidate may now be installed: protect the slot from
                // legacy writes, but keep its previous metadata unpublished and require reinspection.
                if (saveBlockFileNum == to) {
                    saveBlock = nlohmann::json::object();
                    saveBlockFileNum = -1;
                }
                if (writeResult.outcome == ootsplit::CommitOutcome::COMMITTED) {
                    fileMetaInfo[to] = fileMetaInfo[from];
                    fileMetaInfo[to].splitFormat = true;
                    if (!RemoveSaveSidecars(destinationPath)) {
                        fileMetaInfo[to].valid = false;
                        fileMetaInfo[to].slotStatus = SAVE_LOAD_DAMAGED;
                        SPDLOG_ERROR("CopyZeldaFile: copied save installed but destination sidecar cleanup failed for slot {}", to);
                        return;
                    }
                    copied = true; // source sidecars were never read/copied
                } else {
                    fileMetaInfo[to].splitFormat = true;
                    fileMetaInfo[to].valid = false;
                    fileMetaInfo[to].slotStatus = SAVE_LOAD_DAMAGED;
                    SPDLOG_ERROR("CopyZeldaFile: destination replacement is INDETERMINATE for slot {}: {}", to,
                                 writeResult.detail);
                    return;
                }
#endif
            }

            if (copied) {
                fileMetaInfo[to] = fileMetaInfo[from]; // copy the source's visible metadata/status
                fileMetaInfo[to].splitFormat = classification.cls == ootsplit::SlotClass::Split;
                if (saveBlockFileNum == to) {
                    saveBlock = nlohmann::json::object();
                    saveBlockFileNum = -1;
                }
            }
        } catch (const std::exception& e) {
            SPDLOG_ERROR("CopyZeldaFile: slot {} -> {} failed: {}", from, to, e.what());
            return;
        }
    }
}

void SaveManager::DeleteZeldaFile(int fileNum) {
    if (fileNum < 0 || fileNum >= MaxFiles) {
        SPDLOG_ERROR("DeleteZeldaFile: slot {} is out of range", fileNum);
        return;
    }

    auto barrier = saveWriteGate.BeginBarrier();
    ThreadPoolWait(); // Do not wait while saveMtx is held: the worker needs it to finish.
    barrier.InvalidateSlot(fileNum);

    bool deletedOrAbsent = false;
    {
        std::lock_guard<std::mutex> guard(saveMtx);
        const std::filesystem::path mainPath = GetFileName(fileNum);
        const bool sidecarsRemoved = RemoveSaveSidecars(mainPath);
        std::error_code removeError;
        if (sidecarsRemoved) {
            std::filesystem::remove(mainPath, removeError);
        } else {
            SPDLOG_ERROR("DeleteZeldaFile: one or more sidecars could not be removed for {}", mainPath.string());
        }
        std::error_code existsError;
        const bool mainExists = std::filesystem::exists(mainPath, existsError);
        deletedOrAbsent = sidecarsRemoved && !removeError && !existsError && !mainExists;
        if (removeError) {
            SPDLOG_ERROR("DeleteZeldaFile: could not remove {}: {}", mainPath.string(), removeError.message());
        }
        if (existsError) {
            SPDLOG_ERROR("DeleteZeldaFile: could not verify removal of {}: {}", mainPath.string(), existsError.message());
        }

        if (deletedOrAbsent) {
            fileMetaInfo[fileNum] = SaveFileMetaInfo{};
            fileMetaInfo[fileNum].slotStatus = SAVE_LOAD_OK;
            fileMetaInfo[fileNum].quest = QUEST_NORMAL;
            fileMetaInfo[fileNum].splitFormat = false;
            if (saveBlockFileNum == fileNum) {
                saveBlock = nlohmann::json::object();
                saveBlockFileNum = -1;
            }
        } else {
            fileMetaInfo[fileNum].valid = false;
            fileMetaInfo[fileNum].slotStatus = SAVE_LOAD_DAMAGED;
        }
    }
    barrier.Release(); // avoid deadlocking if a delete hook initiates a later save
    if (deletedOrAbsent) GameInteractor::Instance->ExecuteHooks<GameInteractor::OnDeleteFile>(fileNum);
}

bool SaveManager::IsRandoFile() {
    return IS_RANDO;
}

// Functionality required to convert old saves into versioned saves

// DO NOT EDIT ANY OF THE FOLLOWING STRUCTS
// They MUST remain unchanged to handle parsing the binary saves of old

typedef struct {
    /* 0x00 */ u8 buttonItems[4];
    /* 0x04 */ u8 cButtonSlots[3];
    /* 0x08 */ u16 equipment;
} ItemEquips_v0; // size = 0x0A

typedef struct {
    /* 0x00 */ u8 items[24];
    /* 0x18 */ s8 ammo[16];
    /* 0x28 */ u16 equipment;
    /* 0x2C */ u32 upgrades;
    /* 0x30 */ u32 questItems;
    /* 0x34 */ u8 dungeonItems[20];
    /* 0x48 */ s8 dungeonKeys[19];
    /* 0x5B */ s8 defenseHearts;
    /* 0x5C */ s16 gsTokens;
} Inventory_v0; // size = 0x5E

typedef struct {
    /* 0x00 */ u32 chest;
    /* 0x04 */ u32 swch;
    /* 0x08 */ u32 clear;
    /* 0x0C */ u32 collect;
    /* 0x10 */ u32 unk;
    /* 0x14 */ u32 rooms;
    /* 0x18 */ u32 floors;
} SavedSceneFlags_v0; // size = 0x1C

typedef struct {
    s32 x, y, z;
} Vec3i_v0; // size = 0x0C

typedef struct {
    /* 0x00 */ Vec3i_v0 pos;
    /* 0x0C */ s32 yaw;
    /* 0x10 */ s32 playerParams;
    /* 0x14 */ s32 entranceIndex;
    /* 0x18 */ s32 roomIndex;
    /* 0x1C */ s32 set;
    /* 0x20 */ s32 tempSwchFlags;
    /* 0x24 */ s32 tempCollectFlags;
} FaroresWindData_v0; // size = 0x28

typedef struct {
    s16 x, y, z;
} Vec3s_v0; // size = 0x06

typedef struct {
    /* 0x00 */ s16 scene;
    /* 0x02 */ Vec3s_v0 pos;
    /* 0x08 */ s16 angle;
} HorseData_v0; // size = 0x0A

typedef struct {
    f32 x, y, z;
} Vec3f_v0; // size = 0x0C

typedef struct {
    /* 0x00 */ Vec3f_v0 pos;
    /* 0x0C */ s16 yaw;
    /* 0x0E */ s16 playerParams;
    /* 0x10 */ s16 entranceIndex;
    /* 0x12 */ u8 roomIndex;
    /* 0x13 */ s8 data;
    /* 0x14 */ u32 tempSwchFlags;
    /* 0x18 */ u32 tempCollectFlags;
} RespawnData_v0; // size = 0x1C

typedef struct {
    /* 0x0000 */ s32 entranceIndex; // start of `save` substruct, originally called "memory"
    /* 0x0004 */ s32 linkAge;       // 0: Adult; 1: Child
    /* 0x0008 */ s32 cutsceneIndex;
    /* 0x000C */ u16 dayTime; // "zelda_time"
    /* 0x0010 */ s32 nightFlag;
    /* 0x0014 */ s32 totalDays;
    /* 0x0018 */ s32 bgsDayCount; // increments with totalDays, can be cleared with `Environment_ClearBgsDayCount`
    /* 0x001C */ char newf[6];    // string "ZELDAZ". start of `info` substruct, originally called "information"
    /* 0x0022 */ u16 deaths;
    /* 0x0024 */ char playerName[8];
    /* 0x002C */ s16 n64ddFlag;
    /* 0x002E */ s16 healthCapacity; // "max_life"
    /* 0x0030 */ s16 health;         // "now_life"
    /* 0x0032 */ s8 magicLevel;
    /* 0x0033 */ s8 magic;
    /* 0x0034 */ s16 rupees;
    /* 0x0036 */ u16 swordHealth;
    /* 0x0038 */ u16 naviTimer;
    /* 0x003A */ u8 magicAcquired;
    /* 0x003B */ char unk_3B[0x01];
    /* 0x003C */ u8 doubleMagic;
    /* 0x003D */ u8 doubleDefense;
    /* 0x003E */ u8 bgsFlag;
    /* 0x003F */ u8 ocarinaGameRoundNum;
    /* 0x0040 */ ItemEquips_v0 childEquips;
    /* 0x004A */ ItemEquips_v0 adultEquips;
    /* 0x0054 */ u32 unk_54; // this may be incorrect, currently used for alignement
    /* 0x0058 */ char unk_58[0x0E];
    /* 0x0066 */ s16 savedSceneNum;
    /* 0x0068 */ ItemEquips_v0 equips;
    /* 0x0074 */ Inventory_v0 inventory;
    /* 0x00D4 */ SavedSceneFlags_v0 sceneFlags[124];
    /* 0x0E64 */ FaroresWindData_v0 fw;
    /* 0x0E8C */ char unk_E8C[0x10];
    /* 0x0E9C */ s32 gsFlags[6];
    /* 0x0EB4 */ char unk_EB4[0x4];
    /* 0x0EB8 */ s32 highScores[7];
    /* 0x0ED4 */ u16 eventChkInf[14]; // "event_chk_inf"
    /* 0x0EF0 */ u16 itemGetInf[4];   // "item_get_inf"
    /* 0x0EF8 */ u16 infTable[30];    // "inf_table"
    /* 0x0F34 */ char unk_F34[0x04];
    /* 0x0F38 */ u32 worldMapAreaData; // "area_arrival"
    /* 0x0F3C */ char unk_F3C[0x4];
    /* 0x0F40 */ u8 scarecrowCustomSongSet;
    /* 0x0F41 */ u8 scarecrowCustomSong[0x360];
    /* 0x12A1 */ char unk_12A1[0x24];
    /* 0x12C5 */ u8 scarecrowSpawnSongSet;
    /* 0x12C6 */ u8 scarecrowSpawnSong[0x80];
    /* 0x1346 */ char unk_1346[0x02];
    /* 0x1348 */ HorseData_v0 horseData;
    /* 0x1352 */ u16 checksum; // "check_sum"
    /* 0x1354 */ s32 fileNum;  // "file_no"
    /* 0x1358 */ char unk_1358[0x0004];
    /* 0x135C */ s32 gameMode;
    /* 0x1360 */ s32 sceneLayer;
    /* 0x1364 */ s32 respawnFlag;           // "restart_flag"
    /* 0x1368 */ RespawnData_v0 respawn[3]; // "restart_data"
    /* 0x13BC */ f32 entranceSpeed;
    /* 0x13C0 */ u16 entranceSound;
    /* 0x13C2 */ char unk_13C2[0x0001];
    /* 0x13C3 */ u8 unk_13C3;
    /* 0x13C4 */ s16 dogParams;
    /* 0x13C6 */ u8 textTriggerFlags;
    /* 0x13C7 */ u8 showTitleCard;
    /* 0x13C8 */ s16 nayrusLoveTimer;
    /* 0x13CA */ char unk_13CA[0x0002];
    /* 0x13CC */ s16 rupeeAccumulator;
    /* 0x13CE */ s16 timerState;
    /* 0x13D0 */ s16 timerSeconds;
    /* 0x13D2 */ s16 subTimerState;
    /* 0x13D4 */ s16 subTimerSeconds;
    /* 0x13D6 */ s16 timerX[TIMER_ID_MAX];
    /* 0x13DA */ s16 timerY[TIMER_ID_MAX];
    /* 0x13DE */ char unk_13DE[0x0002];
    /* 0x13E0 */ u8 seqId;
    /* 0x13E1 */ u8 natureAmbienceId;
    /* 0x13E2 */ u8 buttonStatus[5];
    /* 0x13E7 */ u8 forceRisingButtonAlphas; // alpha related
    /* 0x13E8 */ u16 unk_13E8;               // alpha type?
    /* 0x13EA */ u16 unk_13EA;               // also alpha type?
    /* 0x13EC */ u16 unk_13EC;               // alpha type counter?
    /* 0x13EE */ u16 unk_13EE;               // previous alpha type?
    /* 0x13F0 */ s16 unk_13F0;               // magic related
    /* 0x13F2 */ s16 unk_13F2;               // magic related
    /* 0x13F4 */ s16 unk_13F4;               // magic related
    /* 0x13F6 */ s16 unk_13F6;               // magic related
    /* 0x13F8 */ s16 unk_13F8;               // magic related
    /* 0x13FA */ u16 eventInf[4];            // "event_inf"
    /* 0x1402 */ u16 mapIndex;               // intended for maps/minimaps but commonly used as the dungeon index
    /* 0x1404 */ u16 minigameState;
    /* 0x1406 */ u16 minigameScore; // "yabusame_total"
    /* 0x1408 */ char unk_1408[0x0001];
    /* 0x1409 */ u8 language; // NTSC 0: Japanese; 1: English | PAL 0: English; 1: German; 2: French
    /* 0x140A */ u8 audioSetting;
    /* 0x140B */ char unk_140B[0x0001];
    /* 0x140C */ u8 zTargetSetting; // 0: Switch; 1: Hold
    /* 0x140E */ u16 forcedSeqId;   // immediately start playing the sequence if set
    /* 0x1410 */ u8 unk_1410;       // transition related
    /* 0x1411 */ char unk_1411[0x0001];
    /* 0x1412 */ u16 nextCutsceneIndex;
    /* 0x1414 */ u8 cutsceneTrigger;
    /* 0x1415 */ u8 chamberCutsceneNum;
    /* 0x1416 */ u16 nextDayTime; // "next_zelda_time"
    /* 0x1418 */ u8 fadeDuration;
    /* 0x1419 */ u8 unk_1419; // transition related
    /* 0x141A */ u16 skyboxTime;
    /* 0x141C */ u8 dogIsLost;
    /* 0x141D */ u8 nextTransition;
    /* 0x141E */ char unk_141E[0x0002];
    /* 0x1420 */ s16 worldMapArea;
    /* 0x1422 */ s16 sunsSongState; // controls the effects of suns song
    /* 0x1424 */ s16 healthAccumulator;
} SaveContext_v0; // size = 0x1428

void CopyV0Save(SaveContext_v0& src, SaveContext& dst) {
    dst.entranceIndex = src.entranceIndex;
    dst.linkAge = src.linkAge;
    dst.cutsceneIndex = src.cutsceneIndex;
    dst.dayTime = src.dayTime;
    dst.nightFlag = src.nightFlag;
    dst.totalDays = src.totalDays;
    dst.bgsDayCount = src.bgsDayCount;
    dst.deaths = src.deaths;
    for (size_t i = 0; i < ARRAY_COUNT(src.playerName); i++) {
        dst.playerName[i] = src.playerName[i];
    }
    dst.n64ddFlag = src.n64ddFlag;
    dst.healthCapacity = src.healthCapacity;
    dst.health = src.health;
    dst.magicLevel = src.magicLevel;
    dst.magic = src.magic;
    dst.rupees = src.rupees;
    dst.swordHealth = src.swordHealth;
    dst.naviTimer = src.naviTimer;
    dst.isMagicAcquired = src.magicAcquired;
    dst.isDoubleMagicAcquired = src.doubleMagic;
    dst.isDoubleDefenseAcquired = src.doubleDefense;
    dst.bgsFlag = src.bgsFlag;
    dst.ocarinaGameRoundNum = src.ocarinaGameRoundNum;
    for (size_t i = 0; i < ARRAY_COUNT(src.childEquips.buttonItems); i++) {
        dst.childEquips.buttonItems[i] = src.childEquips.buttonItems[i];
    }
    for (size_t i = 0; i < ARRAY_COUNT(src.childEquips.cButtonSlots); i++) {
        dst.childEquips.cButtonSlots[i] = src.childEquips.cButtonSlots[i];
    }
    dst.childEquips.equipment = src.childEquips.equipment;
    for (size_t i = 0; i < ARRAY_COUNT(src.adultEquips.buttonItems); i++) {
        dst.adultEquips.buttonItems[i] = src.adultEquips.buttonItems[i];
    }
    for (size_t i = 0; i < ARRAY_COUNT(src.adultEquips.cButtonSlots); i++) {
        dst.adultEquips.cButtonSlots[i] = src.adultEquips.cButtonSlots[i];
    }
    dst.adultEquips.equipment = src.adultEquips.equipment;
    dst.unk_54 = src.unk_54;
    dst.savedSceneNum = src.savedSceneNum;
    for (size_t i = 0; i < ARRAY_COUNT(src.equips.buttonItems); i++) {
        dst.equips.buttonItems[i] = src.equips.buttonItems[i];
    }
    for (size_t i = 0; i < ARRAY_COUNT(src.equips.cButtonSlots); i++) {
        dst.equips.cButtonSlots[i] = src.equips.cButtonSlots[i];
    }
    dst.equips.equipment = src.equips.equipment;
    for (size_t i = 0; i < ARRAY_COUNT(src.inventory.items); i++) {
        dst.inventory.items[i] = src.inventory.items[i];
    }
    for (size_t i = 0; i < ARRAY_COUNT(src.inventory.ammo); i++) {
        dst.inventory.ammo[i] = src.inventory.ammo[i];
    }
    dst.inventory.equipment = src.inventory.equipment;
    dst.inventory.upgrades = src.inventory.upgrades;
    dst.inventory.questItems = src.inventory.questItems;
    for (size_t i = 0; i < ARRAY_COUNT(src.inventory.dungeonItems); i++) {
        dst.inventory.dungeonItems[i] = src.inventory.dungeonItems[i];
    }
    for (size_t i = 0; i < ARRAY_COUNT(src.inventory.dungeonKeys); i++) {
        dst.inventory.dungeonKeys[i] = src.inventory.dungeonKeys[i];
    }
    dst.inventory.defenseHearts = src.inventory.defenseHearts;
    dst.inventory.gsTokens = src.inventory.gsTokens;
    for (size_t i = 0; i < ARRAY_COUNT(src.sceneFlags); i++) {
        dst.sceneFlags[i].chest = src.sceneFlags[i].chest;
        dst.sceneFlags[i].swch = src.sceneFlags[i].swch;
        dst.sceneFlags[i].clear = src.sceneFlags[i].clear;
        dst.sceneFlags[i].collect = src.sceneFlags[i].collect;
        dst.sceneFlags[i].unk = src.sceneFlags[i].unk;
        dst.sceneFlags[i].rooms = src.sceneFlags[i].rooms;
        dst.sceneFlags[i].floors = src.sceneFlags[i].floors;
    }
    dst.fw.pos.x = src.fw.pos.x;
    dst.fw.pos.y = src.fw.pos.y;
    dst.fw.pos.z = src.fw.pos.z;
    dst.fw.yaw = src.fw.yaw;
    dst.fw.playerParams = src.fw.playerParams;
    dst.fw.entranceIndex = src.fw.entranceIndex;
    dst.fw.roomIndex = src.fw.roomIndex;
    dst.fw.set = src.fw.set;
    dst.fw.tempSwchFlags = src.fw.tempSwchFlags;
    dst.fw.tempCollectFlags = src.fw.tempCollectFlags;
    for (size_t i = 0; i < ARRAY_COUNT(src.gsFlags); i++) {
        dst.gsFlags[i] = src.gsFlags[i];
    }
    for (size_t i = 0; i < ARRAY_COUNT(src.highScores); i++) {
        dst.highScores[i] = src.highScores[i];
    }
    for (size_t i = 0; i < ARRAY_COUNT(src.eventChkInf); i++) {
        dst.eventChkInf[i] = src.eventChkInf[i];
    }
    for (size_t i = 0; i < ARRAY_COUNT(src.itemGetInf); i++) {
        dst.itemGetInf[i] = src.itemGetInf[i];
    }
    for (size_t i = 0; i < ARRAY_COUNT(src.infTable); i++) {
        dst.infTable[i] = src.infTable[i];
    }
    dst.worldMapAreaData = src.worldMapAreaData;
    dst.scarecrowLongSongSet = src.scarecrowCustomSongSet;
    memcpy(&dst.scarecrowLongSong[0], &src.scarecrowCustomSong[0], sizeof(src.scarecrowCustomSong));
    dst.scarecrowSpawnSongSet = src.scarecrowSpawnSongSet;
    memcpy(&dst.scarecrowSpawnSong[0], &src.scarecrowSpawnSong[0], sizeof(src.scarecrowSpawnSong));
    dst.horseData.scene = src.horseData.scene;
    dst.horseData.pos.x = src.horseData.pos.x;
    dst.horseData.pos.y = src.horseData.pos.y;
    dst.horseData.pos.z = src.horseData.pos.z;
    dst.horseData.angle = src.horseData.angle;
}

void SaveManager::ConvertFromUnversioned() {
    static char sZeldaMagic[] = { '\0', '\0', '\0', '\x98', '\x09', '\x10', '\x21', 'Z', 'E', 'L', 'D', 'A' };
#define SLOT_SIZE (sizeof(SaveContext_v0) + 0x28)
#define SLOT_OFFSET(index) (SRAM_HEADER_SIZE + 0x10 + (index * SLOT_SIZE))

    std::ifstream input(Ship::Context::GetPathRelativeToAppDirectory("oot_save.sav"), std::ios::binary);

    std::vector<char> data(std::istreambuf_iterator<char>(input), {});
    input.close();

    // Couldn't read the file, or it's too short to hold all three slots
    if (data.size() < SLOT_OFFSET(3)) {
        CreateDefaultGlobal();
        return;
    }

    for (size_t i = 0; i < ARRAY_COUNT(sZeldaMagic) - 3; i++) {
        if (sZeldaMagic[i + SRAM_HEADER_MAGIC] != data[i + SRAM_HEADER_MAGIC]) {
            CreateDefaultGlobal();
            return;
        }
    }

    gSaveContext.audioSetting = data[SRAM_HEADER_SOUND] & 3;
    gSaveContext.zTargetSetting = data[SRAM_HEADER_ZTARGET] & 1;
    gSaveContext.language = data[SRAM_HEADER_LANGUAGE];
    if (gSaveContext.language >= LANGUAGE_MAX) {
        gSaveContext.language = CVarGetInteger(CVAR_SETTING("Languages"), LANGUAGE_ENG);
    }
    SaveGlobal();

    for (int fileNum = 0; fileNum < 3; fileNum++) {
        SaveContext_v0* file = reinterpret_cast<SaveContext_v0*>(&data[SLOT_OFFSET(fileNum)]);
        if ((file->newf[0] == 'Z') && (file->newf[1] == 'E') && (file->newf[2] == 'L') && (file->newf[3] == 'D') &&
            (file->newf[4] == 'A') && (file->newf[5] == 'Z')) {
            // If a save is valid, convert the save by storing the current save context, converting the file, loading
            // it, saving it, then restoring the save context.
            static SaveContext saveContextSave = gSaveContext;
            InitFile(false);
            CopyV0Save(*file, gSaveContext);
            SaveSection(fileNum, SECTION_ID_BASE, false);
            InitMeta(fileNum);
            gSaveContext = saveContextSave;
        }
    }

#undef SLOT_SIZE
#undef SLOT_OFFSET
}

// C to C++ bridge

extern "C" void Save_Init(void) {
    SaveManager::Instance->Init();
}

extern "C" void Save_InitFile(int isDebug) {
    SaveManager::Instance->InitFile(isDebug != 0);
}

extern "C" void Save_SaveFile(void) {
    SaveManager::Instance->SaveFile(gSaveContext.fileNum);
}

extern "C" void Save_SaveSection(int sectionID) {
    SaveManager::Instance->SaveSection(gSaveContext.fileNum, sectionID, true);
}

extern "C" void Save_SaveGlobal(void) {
    SaveManager::Instance->SaveGlobal();
}

extern "C" SaveLoadStatus Save_LoadFile(void) {
    const int fileNum = gSaveContext.fileNum;
    // Validate FIRST, with no side effects. A refusal returns here before the rando context is reset or anything else is touched.
    SaveManager::LoadPlan plan = SaveManager::Instance->PrepareLoad(fileNum);
    if (!plan.fileExists) {
        return SAVE_LOAD_DAMAGED;
    }
    if (plan.status != SAVE_LOAD_OK) {
        // PrepareLoad published the non-OK status under saveMtx, before a worker can attempt a write.
        SPDLOG_ERROR("Load File - slot {} refused ({}): {}", fileNum, plan.classification, plan.detail);
        return plan.status;
    }
    // Handle vanilla context reset
    OTRGlobals::Instance->gRandoContext->GetLogic()->SetContext(nullptr);
    Rando::Settings::GetInstance()->ClearContext();
    OTRGlobals::Instance->gRandoContext.reset();
    OTRGlobals::Instance->gRandoContext = Rando::Context::CreateInstance();
    OTRGlobals::Instance->gRandoContext->GetLogic()->SetSaveContext(&gSaveContext);
    Rando::Settings::GetInstance()->AssignContext(OTRGlobals::Instance->gRandoContext);
    OTRGlobals::Instance->gRandoContext->AddExcludedOptions();
    return SaveManager::Instance->LoadFile(fileNum, plan);
}

extern "C" SaveFileMetaInfo* Save_GetSaveMetaInfo(int fileNum) {
    return &SaveManager::Instance->fileMetaInfo[fileNum];
}

extern "C" void Save_CopyFile(int from, int to) {
    SaveManager::Instance->CopyZeldaFile(from, to);
}

extern "C" void Save_DeleteFile(int fileNum) {
    SaveManager::Instance->DeleteZeldaFile(fileNum);
}

