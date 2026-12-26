#pragma once

#ifdef __cplusplus

#include <nlohmann/json.hpp>
#include <atomic>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>

extern "C" {
#include "z64.h"
}

enum class EnemySyncFamily : uint8_t {
    Unknown = 0,
    Tektite = 1,
    DekuBaba = 2,
    Wolfos = 3,
};

class EnemySyncManager {
  public:
    static EnemySyncManager& Instance();

    void Update(PlayState* play);
    void Reset();
    void RequestReset();
    void OnSceneSpawnActors();
    void HandlePacket(const std::string& type, const nlohmann::json& payload);
    void OnActorKill(Actor* actor);
    void OnActorDestroy(Actor* actor);
    bool BeforeTektiteUpdate(Actor* actor, PlayState* play);
    bool PrepareTektiteAITarget(Actor* actor, PlayState* play);
    bool IsActiveRegisteredTektite(const Actor* actor) const;
    bool ShouldDummyAcceptEnemyCollision(uint32_t clientId) const;
    bool ShouldSkipTektiteSpawner(const Actor* spawner) const;
    void AfterTektiteUpdate(Actor* actor, PlayState* play);
    bool BeforeActorUpdate(Actor* actor, PlayState* play);
    bool PrepareActorAITarget(Actor* actor, PlayState* play);
    void AfterActorUpdate(Actor* actor, PlayState* play);
    bool IsActiveRegisteredAttacker(const Actor* actor) const;
    bool ShouldDummyAcceptEnemyCollision(const Actor* actor, uint32_t clientId) const;
    bool ShouldSkipSpawner(const Actor* spawner) const;
    Player* GetSelectedPlayer(PlayState* play) const;

  private:
    struct PendingDamageRequest {
        nlohmann::json payload;
        uint32_t lastSentFrame = 0;
        uint8_t attempts = 0;
    };

    struct Entry {
        Actor* actor = nullptr;
        EnemySyncFamily family = EnemySyncFamily::Unknown;
        int16_t variant = 0;
        uint32_t selectedTargetClientId = 0;
        std::string entityId;
        uint64_t epoch = 0;
        uint64_t sequence = 0;
        bool defeated = false;
        bool removed = false;
        bool localDeathStarted = false;
        bool dynamicSpawn = false;
        std::string parentEntityId;
        nlohmann::json latestState;
        std::unordered_map<std::string, bool> seenRequests;
        std::unordered_map<std::string, PendingDamageRequest> pendingRequests;
    };

    EnemySyncManager() = default;

    void RefreshArea(PlayState* play);
    void RegisterCurrentTektite(PlayState* play);
    void RegisterCurrentEnemies(PlayState* play);
    bool RegisterActor(Actor* actor, bool dynamicSpawn, const std::string& parentEntityId);
    bool SpawnDynamicActor(Entry& entry, const nlohmann::json& state);
    nlohmann::json BuildState(const Entry& entry) const;
    nlohmann::json BuildCommonState(const Entry& entry) const;
    void ApplyState(Entry& entry);
    bool ApplyCommonState(Entry& entry, const nlohmann::json& state);
    bool PrepareAITarget(Actor* actor, PlayState* play);
    bool BeforeActorUpdateInternal(Actor* actor, PlayState* play);
    void AfterActorUpdateInternal(Actor* actor, PlayState* play);
    uint32_t FindAreaAuthority() const;
    uint32_t FindNextAuthority() const;
    bool IsSimulationCandidate(uint32_t clientId) const;
    bool IsAreaMember(uint32_t clientId) const;
    bool IsCurrentAuthority() const;
    bool IsActiveSharedEnemyEncounter() const;
    std::string GetSpawnerEntityId(const Actor* actor) const;
    bool HasAuthoritativeSpawnerCounters(const std::string& parentEntityId) const;
    bool RegisterTektite(Actor* actor, bool dynamicSpawn, const std::string& parentEntityId);
    bool SpawnDynamicTektite(Entry& entry, const nlohmann::json& state);
    void BeginAuthorityTakeover(PlayState* play);
    void RequestAreaSnapshot();
    void SendAreaSnapshot(uint32_t targetClientId);
    void SendStateUpdate(Entry& entry, const std::string& ackRequestId = {}, bool damageAccepted = true);
    nlohmann::json BuildTektiteState(const Entry& entry) const;
    void ApplyTektiteState(Entry& entry);
    void ApplySnapshot(const nlohmann::json& payload);
    void ApplyUpdate(const nlohmann::json& payload);
    void HandleDamageRequest(const nlohmann::json& payload);
    void RememberRequest(Entry& entry, const std::string& requestId, bool accepted);
    void RetryPendingDamageRequests(Entry& entry, uint32_t currentFrame);
    void SendDamageRequest(Entry& entry, Actor* actor,
                           const nlohmann::json& hitContext = nlohmann::json::object());
    std::string TeamId() const;

    std::unordered_map<std::string, Entry> mEntries;
    std::unordered_map<const Actor*, std::string> mActorToEntity;
    std::string mAreaKey;
    int16_t mScene = -1;
    int8_t mRoom = -1;
    uint64_t mEpochCounter = 0;
    uint64_t mAreaEpoch = 0;
    uint64_t mNextRequestId = 0;
    uint64_t mAuthorityTerm = 0;
    uint64_t mNextDynamicEntityId = 0;
    uint32_t mAuthorityClientId = 0;
    uint32_t mSelectedTargetClientId = 0;
    Player* mSelectedTargetPlayer = nullptr;
    bool mSnapshotRequested = false;
    bool mSnapshotReceived = false;
    uint32_t mSnapshotRequestFrame = 0;
    bool mAuthorityElectionStarted = false;
    bool mPeerRequestedAuthority = false;
    bool mTakeoverSnapshotPending = false;
    uint32_t mAuthorityElectionStartFrame = 0;
    uint8_t mInitialElectionSnapshotRetries = 0;
    std::atomic_bool mResetRequested = false;
};

extern "C" {
#endif

bool EnemySync_TektitePrepareAITarget(Actor* actor, PlayState* play);
bool EnemySync_TektiteBeforeUpdate(Actor* actor, PlayState* play);
bool EnemySync_TektiteShouldBypassCameraCulling(Actor* actor);
void EnemySync_TektiteAfterUpdate(Actor* actor, PlayState* play);
void EnemySync_OnActorKill(Actor* actor);
void EnemySync_OnActorDestroy(Actor* actor);
bool EnemySync_ShouldSkipTektiteSpawner(const Actor* spawner);
bool EnemySync_ShouldSkipSpawner(const Actor* spawner);
bool EnemySync_BeforeActorUpdate(Actor* actor, PlayState* play);
bool EnemySync_PrepareActorAITarget(Actor* actor, PlayState* play);
void EnemySync_AfterActorUpdate(Actor* actor, PlayState* play);
Player* EnemySync_GetSelectedPlayer(PlayState* play);

#ifdef __cplusplus
}
#endif
