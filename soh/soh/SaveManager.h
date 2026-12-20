#pragma once

#include "z64save.h"


#define SECTION_PARENT_NONE -1

typedef struct {
    u8 valid;
    u16 deaths;
    u8 playerName[8];
    u16 healthCapacity;
    u32 questItems;
    s8 defense;
    u16 health;
    u32 requiresMasterQuest;
    u32 requiresOriginal;
    u8 seedHash[5];
    u8 quest;
    char buildVersion[50];
    s16 buildVersionMajor;
    s16 buildVersionMinor;
    s16 buildVersionPatch;

    u8 inventoryItems[24];
    u16 equipment;
    u32 upgrades;
    u8 isMagicAcquired;
    u8 isDoubleMagicAcquired;
    s16 rupees;
    s16 gsTokens;
    u8 isDoubleDefenseAcquired;
    s32 filenameLanguage;
    bool gregFound;
    bool hasWallet;
    u8 triforcePieces;
    u8 maxTriforcePieces;
    bool hasFishingRod;
    bool fishingPoleShuffled;
    // State of the file on disk for this slot. A slot with no file is SAVE_LOAD_OK (and !valid). valid == false together with
    // slotStatus != SAVE_LOAD_OK means "a file exists but cannot be loaded": it is not an empty slot.
    SaveLoadStatus slotStatus;
    // The physical file for this slot is in split form (world/player sections), including split-shaped files that were refused
    // as unsupported/inconsistent/damaged. Until Checkpoint 5 provides a split writer, the legacy writer must never touch such a
    // file, so SaveSection/SaveFileThreaded refuse to save while this is set. Set from PrepareLoad (startup scan and every load
    // attempt), cleared by a classified Legacy file, an absent file or deleting the file; preserved when a file cannot be
    // identified. Read/written under SaveManager::saveMtx. Follows the metadata on copy (fileMetaInfo[to] = fileMetaInfo[from]).
    bool splitFormat;
} SaveFileMetaInfo;

typedef enum {
    /* 0 */ NAME_LANGUAGE_PAL,
    /* 1 */ NAME_LANGUAGE_NTSC_JPN,
    /* 2 */ NAME_LANGUAGE_NTSC_ENG,
} FilenameLanguage;

#ifdef __cplusplus

#include "../../save_codec/AtomicSaveFile.h"
#include "../../save_codec/SaveWriteGate.h"

#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <functional>
#include <vector>
#include <filesystem>

#define BS_THREAD_POOL_ENABLE_PRIORITY
#define BS_THREAD_POOL_ENABLE_PAUSE
#include <BS_thread_pool.hpp>

#include <nlohmann/json.hpp>

class SaveManager {
  public:
    static SaveManager* Instance;

    static void WriteSaveFile(const std::filesystem::path& savePath, uintptr_t addr, void* dramAddr, size_t size);
    static void ReadSaveFile(std::filesystem::path savePath, uintptr_t addr, void* dramAddr, size_t size);
    // Write to fileName + ".temp" and only swap once fully on disk
    static bool WriteFileSafely(const std::filesystem::path& fileName, const std::string& contents);

    using InitFunc = void (*)(bool isDebug);
    using LoadFunc = void (*)();
    using SaveFunc = void (*)(const SaveContext& saveContext, int sectionID, bool fullSave);
    using PostFunc = void (*)(int version);

    typedef struct {
        std::string name;
        int version;
        SaveManager::SaveFunc func;
        bool saveWithBase;
        int parentSection;
    } SaveFuncInfo;

    SaveManager();

    void Init();
    void InitFile(bool isDebug);
    void SaveFile(int fileNum);
    void SaveSection(int fileNum, int sectionID, bool threaded);
    int GetSaveSectionID(std::string& name);
    void SaveGlobal();
    bool SaveFile_Exist(int fileNum);
    void ThreadPoolWait();
    ootsplit::CommitResult CommitSnapshotSync(int fileNum, int sectionID = SECTION_ID_BASE);

    // Adds a function that is called when we are intializing a save, including when we are loading a save.
    void AddInitFunction(InitFunc func);

    // Adds a function to handling loading a section
    void AddLoadFunction(const std::string& name, int version, LoadFunc func);

    // Adds a function that is called when saving. This should only be called once for each function, the version is
    // filled in automatically.
    int AddSaveFunction(const std::string& name, int version, SaveFunc func, bool saveWithBase, int parentSection);

    // Adds a function to be called after loading is complete. This is to handle any cleanup required from loading old
    // versions.
    void AddPostFunction(const std::string& name, PostFunc func);

    void CopyZeldaFile(int from, int to);
    void DeleteZeldaFile(int fileNum);
    bool IsRandoFile();

    // Use a name of "" to save to an array. You must be in a SaveArray callback.
    template <typename T> void SaveData(const std::string& name, const T& data) {
        if (name == "") {
            assert((*currentJsonContext).is_array());
            (*currentJsonContext).push_back(data);
        } else {
            (*currentJsonContext)[name.c_str()] = data;
        }
    }

    // In the SaveArrayFunc func, the name must be "" to save to the array.
    using SaveArrayFunc = std::function<void(size_t)>;
    void SaveArray(const std::string& name, const size_t size, SaveArrayFunc func);

    using SaveStructFunc = std::function<void()>;
    void SaveStruct(const std::string& name, SaveStructFunc func);

    // Use a name of "" to load from an array. You must be in a LoadArray callback.
    template <typename T> void LoadData(const std::string& name, T& data, const T& defaultValue = T{}) {
        if (name == "") {
            if (currentJsonArrayContext == currentJsonContext->end()) {
                // This array member is past the data in the json file. Therefore, default construct it
                data = defaultValue;
            } else {
                currentJsonArrayContext.value().get_to(data);
            }
        } else if (!currentJsonContext->contains(name.c_str())) {
            data = defaultValue;
        } else {
            (*currentJsonContext)[name.c_str()].get_to(data);
        }
    }

    void LoadCharArray(const std::string& name, char* destination, size_t size);

    // In the LoadArrayFunc func, the name must be "" to load from the array.
    using LoadArrayFunc = std::function<void(size_t)>;
    void LoadArray(const std::string& name, const size_t size, LoadArrayFunc func);

    using LoadStructFunc = std::function<void()>;
    void LoadStruct(const std::string& name, LoadStructFunc func);

    static const int MaxFiles = 3;
    std::array<SaveFileMetaInfo, MaxFiles> fileMetaInfo;

    // Result of PrepareLoad: the file read, parsed and classified, with NO side effects (no gSaveContext, no globals, no file
    // writes/renames, no popups). `legacy` is the recombined legacy-form container and is set only for split files; use
    // LegacyForm() to get the legacy-form container for either kind.
    struct LoadPlan {
        SaveLoadStatus status = SAVE_LOAD_DAMAGED;
        bool fileExists = false;
        bool parsed = false;          // the file was read and parsed as JSON
        bool splitForm = false;       // the file is in split form (never to be rewritten or renamed by the game)
        bool isSplit = false;         // classified as a loadable split save (status OK)
        std::string classification;   // "legacy" | "split" | "damaged" | ... (empty if not parsed)
        std::string detail;           // human-readable reason for logs/popups
        nlohmann::json file;          // the parsed file exactly as on disk
        nlohmann::json legacy;        // recombined legacy container, split files only
        const nlohmann::json& LegacyForm() const { return isSplit ? legacy : file; }
    };
    // Read, parse and classify slot `fileNum`. Does not change gSaveContext or on-disk bytes; it updates per-slot split-format and
    // write-refusal metadata under saveMtx. Callers must not already hold saveMtx.
    LoadPlan PrepareLoad(int fileNum);

    // Loads slot `fileNum` from the validated `plan` (from PrepareLoad, called BEFORE any load-side change). The plan is applied
    // as is: the file is not re-read. Returns SAVE_LOAD_OK, the plan's refusal status (nothing touched), or SAVE_LOAD_LOADER_FAILED
    // (gSaveContext restored to its pre-InitFile state, slot marked invalid). Never renames or quarantines a file.
    SaveLoadStatus LoadFile(int fileNum, const LoadPlan& plan);

  private:
    std::filesystem::path GetFileName(int fileNum);
    nlohmann::json saveBlock;
    int saveBlockFileNum = -1;

    struct SaveMetadataInput {
        SaveFileMetaInfo metadata{};
    };

    struct SaveRequest {
        int fileNum = -1;
        int sectionID = SECTION_ID_BASE;
        int fileType = 0;
        std::shared_ptr<const SaveContext> saveContext;
        SaveMetadataInput metadata;
        ootsplit::SaveWriteGate::Token token;
        bool splitFormat = false; // true only for the explicit developer-only legacy migration path in C5
        bool migrationBackupCreated = false;
        std::string legacySerialized; // fallback image committed before the split replacement is attempted
        std::string serialized;
    };

    void ConvertFromUnversioned();
    void CreateDefaultGlobal();

    void SaveFileThreaded(const SaveRequest& request);
    void EnsureSaveBlockForSlot(int fileNum);
    void BuildSaveBlock(int fileNum, int sectionID, const SaveContext& saveContext, int fileType);
    SaveMetadataInput CaptureSaveMetadata(const SaveContext& saveContext, const nlohmann::json& serializedBlock);
    bool TryPrepareLegacyMigration(int fileNum, const SaveContext& saveContext, int fileType,
                                   bool existingFileIsSupportedVanilla, std::string& serialized,
                                   bool* backupCreated = nullptr);
    void QueueOnSaveFileHook(int fileNum, int sectionID);
    void QueueSavePopup(std::string title, std::string message);
    void QueueUncertainSaveWarning(int fileNum);
    void QueueSplitSaveReadOnlyWarning(int fileNum, bool justMigrated);
    void ProcessPendingSaveFileHooks();

    void InitMeta(int slotNum);
    void StartupCheckAndInitMeta(int slotNum);
    static void InitFileImpl(bool isDebug);
    static void InitFileNormal();
    static void InitFileDebug();
    static void InitFileMaxed();

    static void LoadRandomizer();
    static void SaveRandomizer(const SaveContext& saveContext, int sectionID, bool fullSave);

    static void LoadBaseVersion1();
    static void LoadBaseVersion2();
    static void LoadBaseVersion3();
    static void LoadBaseVersion4();
    static void SaveBase(const SaveContext& saveContext, int sectionID, bool fullSave);

    std::vector<InitFunc> initFuncs;

    using SectionLoadHandler = std::map<int, LoadFunc>;
    std::map<std::string, SectionLoadHandler> sectionLoadHandlers;

    int sectionIndex = SECTION_ID_MAX;
    std::map<std::string, int> coreSectionIDsByName;
    std::map<int, SaveFuncInfo> sectionSaveHandlers;
    std::map<std::string, int> sectionRegistry;

    std::map<std::string, PostFunc> postHandlers;

    nlohmann::json* currentJsonContext = nullptr;
    nlohmann::json::iterator currentJsonArrayContext;
    std::shared_ptr<BS::thread_pool> smThreadPool;
    std::mutex saveHookMutex;
    std::vector<std::pair<int, int>> pendingSaveHooks;
    std::vector<std::pair<std::string, std::string>> pendingSavePopups;
    std::mutex saveMtx;
    ootsplit::SaveWriteGate saveWriteGate;
};

#else

void Save_Init(void);
void Save_InitFile(int isDebug);
void Save_SaveFile(void);
void Save_SaveSection(int sectionID);
void Save_SaveGlobal(void);
SaveFileMetaInfo* Save_GetSaveMetaInfo(int fileNum);
void Save_CopyFile(int from, int to);
void Save_DeleteFile(int fileNum);
#endif

