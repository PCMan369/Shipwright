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
    void AfterTektiteUpdate(Actor* actor, PlayState* play);

  private:
    struct PendingDamageRequest {
        nlohmann::json payload;
        uint32_t lastSentFrame = 0;
        uint8_t attempts = 0;
    };

    struct Entry {
        Actor* actor = nullptr;
        std::string entityId;
        uint64_t epoch = 0;
        uint64_t sequence = 0;
        bool defeated = false;
        bool removed = false;
        bool localDeathStarted = false;
        nlohmann::json latestState;
        std::unordered_map<std::string, bool> seenRequests;
        std::unordered_map<std::string, PendingDamageRequest> pendingRequests;
    };

    EnemySyncManager() = default;

    void RefreshArea(PlayState* play);
    void RegisterCurrentTektite(PlayState* play);
    uint32_t FindAreaAuthority() const;
    bool IsAreaMember(uint32_t clientId) const;
    bool IsCurrentAuthority() const;
    bool IsActivePinnedTektiteEncounter() const;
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
    void SendDamageRequest(Entry& entry, Actor* actor);
    std::string TeamId() const;

    std::unordered_map<std::string, Entry> mEntries;
    std::unordered_map<const Actor*, std::string> mActorToEntity;
    std::string mAreaKey;
    std::string mSelectedEntityId;
    int16_t mScene = -1;
    int8_t mRoom = -1;
    uint64_t mEpochCounter = 0;
    uint64_t mAreaEpoch = 0;
    uint64_t mNextRequestId = 0;
    uint32_t mAuthorityClientId = 0;
    uint32_t mSelectedTargetClientId = 0;
    bool mSnapshotRequested = false;
    bool mSnapshotReceived = false;
    uint32_t mSnapshotRequestFrame = 0;
    bool mAuthorityElectionStarted = false;
    bool mPeerRequestedAuthority = false;
    uint32_t mAuthorityElectionStartFrame = 0;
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

#ifdef __cplusplus
}
#endif
