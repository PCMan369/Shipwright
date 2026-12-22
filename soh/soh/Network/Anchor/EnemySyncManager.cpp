#include "EnemySyncManager.h"
#include "EnemySyncProtocol.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

#include "Anchor.h"
#include "soh/ObjectExtension/ActorListIndex.h"
#include "soh/ObjectExtension/ObjectExtension.h"
#include "src/overlays/actors/ovl_En_Tite/z_en_tite.h"

extern "C" {
#include "functions.h"
#include "variables.h"
extern PlayState* gPlayState;
}

namespace {
constexpr int16_t kTektiteTestScene = 96;
constexpr int kStateUpdateFrameInterval = 1;

struct EnemySyncActorData {
    std::string entityId;
};
static ObjectExtension::Register<EnemySyncActorData> EnemySyncActorDataRegister;

using json = nlohmann::json;

bool ReadVec3f(const json& value, Vec3f* out) {
    if (!value.is_array() || value.size() != 3) {
        return false;
    }
    out->x = value[0].get<float>();
    out->y = value[1].get<float>();
    out->z = value[2].get<float>();
    return true;
}

bool ReadVec3s(const json& value, Vec3s* out) {
    if (!value.is_array() || value.size() != 3) {
        return false;
    }
    out->x = value[0].get<int16_t>();
    out->y = value[1].get<int16_t>();
    out->z = value[2].get<int16_t>();
    return true;
}

json WriteVec3f(const Vec3f& value) {
    return json::array({ value.x, value.y, value.z });
}

json WriteVec3s(const Vec3s& value) {
    return json::array({ value.x, value.y, value.z });
}

bool IsSupportedTektite(const Actor* actor, int8_t room) {
    return actor != nullptr && actor->id == ACTOR_EN_TITE && actor->params == TEKTITE_RED &&
           (actor->room == room || actor->room == -1) && GetActorListIndex(actor) >= 0;
}
} // namespace

EnemySyncManager& EnemySyncManager::Instance() {
    static EnemySyncManager instance;
    return instance;
}

std::string EnemySyncManager::TeamId() const {
    return CVarGetString(CVAR_REMOTE_ANCHOR("TeamId"), "default");
}


void EnemySyncManager::RequestReset() {
    mResetRequested.store(true, std::memory_order_release);
}

void EnemySyncManager::Reset() {
    for (const auto& [actor, entityId] : mActorToEntity) {
        if (actor != nullptr && gPlayState != nullptr) {
            Actor* liveActor = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].head;
            while (liveActor != nullptr && liveActor != actor) {
                liveActor = liveActor->next;
            }
            if (liveActor == actor && liveActor->id == ACTOR_EN_TITE && liveActor->params == TEKTITE_RED &&
                liveActor->update != nullptr && liveActor->draw != nullptr) {
                EnTite_ResumeLocalBehavior(liveActor);
            }
        }
        ObjectExtension::GetInstance().Remove<EnemySyncActorData>(actor);
    }
    mEntries.clear();
    mActorToEntity.clear();
    mAreaKey.clear();
    mSelectedEntityId.clear();
    mScene = -1;
    mRoom = -1;
    mAreaEpoch = 0;
    mAuthorityClientId = 0;
    mSelectedTargetClientId = 0;
    mSnapshotRequested = false;
    mSnapshotReceived = false;
    mSnapshotRequestFrame = 0;
    mAuthorityElectionStarted = false;
    mPeerRequestedAuthority = false;
    mAuthorityElectionStartFrame = 0;
    mResetRequested.store(false, std::memory_order_release);
}

void EnemySyncManager::RefreshArea(PlayState* play) {
    const int16_t scene = play->sceneNum;
    const int8_t room = play->roomCtx.curRoom.num;
    const std::string key = std::to_string(scene) + ":" + std::to_string(room);

    if (key == mAreaKey) {
        return;
    }

    Reset();
    mAreaKey = key;
    mSelectedEntityId.clear();
    mScene = scene;
    mRoom = room;
    mAreaEpoch = 0;
    mAuthorityClientId = 0;
    mSnapshotRequested = false;
    mSnapshotReceived = false;
    mSnapshotRequestFrame = 0;
}

uint32_t EnemySyncManager::FindAreaAuthority() const {
    if (Anchor::Instance == nullptr || Anchor::Instance->ownClientId == 0) {
        return 0;
    }

    const uint32_t ownId = Anchor::Instance->ownClientId;
    bool hasOtherAreaMember = false;
    const std::string teamId = TeamId();

    for (const auto& [clientId, client] : Anchor::Instance->clients) {
        if (clientId != ownId && client.online && client.isSaveLoaded && client.teamId == teamId &&
            client.sceneNum == mScene && client.curRoomNum == mRoom) {
            hasOtherAreaMember = true;
            break;
        }
    }

    return EnemySyncProtocol::SelectInitialAuthority(ownId, hasOtherAreaMember);
}

bool EnemySyncManager::IsAreaMember(uint32_t clientId) const {
    if (Anchor::Instance == nullptr) {
        return false;
    }

    auto it = Anchor::Instance->clients.find(clientId);
    if (it == Anchor::Instance->clients.end()) {
        return false;
    }

    const AnchorClient& client = it->second;
    return EnemySyncProtocol::MatchesArea(TeamId(), mScene, mRoom, client.teamId, client.sceneNum,
                                          client.curRoomNum, client.online, client.isSaveLoaded);
}

bool EnemySyncManager::IsCurrentAuthority() const {
    return Anchor::Instance != nullptr && Anchor::Instance->ownClientId != 0 &&
           mAuthorityClientId == Anchor::Instance->ownClientId;
}

bool EnemySyncManager::IsActiveRegisteredTektite(const Actor* actor) const {
    if (actor == nullptr || Anchor::Instance == nullptr || !Anchor::Instance->isConnected ||
        !IsCurrentAuthority() || mAreaEpoch == 0 || mScene != kTektiteTestScene || mRoom < 0) {
        return false;
    }

    // Check the registry before dereferencing the collision's actor pointer. A
    // collider may still reference an actor that was destroyed after collision.
    const auto actorIt = mActorToEntity.find(actor);
    if (actorIt == mActorToEntity.end() || actorIt->second != mSelectedEntityId) {
        return false;
    }

    const auto entryIt = mEntries.find(actorIt->second);
    if (entryIt == mEntries.end()) {
        return false;
    }

    const Entry& entry = entryIt->second;
    if (entry.actor != actor || entry.epoch != mAreaEpoch || entry.defeated || entry.removed ||
        entry.localDeathStarted) {
        return false;
    }

    const int8_t expectedRoom =
        static_cast<int8_t>(CVarGetInteger(CVAR_REMOTE_ANCHOR("TestTektiteRoom"), -1));
    const int16_t expectedActorListIndex =
        static_cast<int16_t>(CVarGetInteger(CVAR_REMOTE_ANCHOR("TestTektiteActorListIndex"), -1));
    return expectedRoom == mRoom && expectedActorListIndex >= 0 && actor->id == ACTOR_EN_TITE &&
           actor->params == TEKTITE_RED && (actor->room == mRoom || actor->room == -1) &&
           GetActorListIndex(actor) == expectedActorListIndex;
}

bool EnemySyncManager::IsActivePinnedTektiteEncounter() const {
    if (!IsCurrentAuthority()) {
        return false;
    }

    for (const auto& entryPair : mEntries) {
        const Entry& entry = entryPair.second;
        if (entry.actor != nullptr && IsActiveRegisteredTektite(entry.actor)) {
            return true;
        }
    }
    return false;
}

bool EnemySyncManager::ShouldDummyAcceptEnemyCollision(uint32_t clientId) const {
    bool dummyAvailable = false;
    if (Anchor::Instance != nullptr) {
        const auto clientIt = Anchor::Instance->clients.find(clientId);
        dummyAvailable = clientIt != Anchor::Instance->clients.end() && clientIt->second.player != nullptr &&
                         clientIt->second.player->actor.update != nullptr &&
                         (clientIt->second.stateFlags1 & PLAYER_STATE1_DEAD) == 0;
    }

    return EnemySyncProtocol::ShouldEnableEnemyDamageCollision(
        IsActivePinnedTektiteEncounter(), IsCurrentAuthority(), IsAreaMember(clientId), dummyAvailable,
        clientId == mSelectedTargetClientId);
}

void EnemySyncManager::RegisterCurrentTektite(PlayState* play) {
    const int16_t expectedActorListIndex =
        static_cast<int16_t>(CVarGetInteger(CVAR_REMOTE_ANCHOR("TestTektiteActorListIndex"), -1));
    const int8_t expectedRoom =
        static_cast<int8_t>(CVarGetInteger(CVAR_REMOTE_ANCHOR("TestTektiteRoom"), -1));
    if (mScene != kTektiteTestScene || mRoom < 0 || expectedRoom < 0 || mRoom != expectedRoom ||
        expectedActorListIndex < 0) {
        return;
    }

    Actor* selected = nullptr;
    int16_t selectedIndex = expectedActorListIndex;

    Actor* actor = play->actorCtx.actorLists[ACTORCAT_ENEMY].head;
    while (actor != nullptr) {
        if (IsSupportedTektite(actor, mRoom)) {
            const int16_t index = GetActorListIndex(actor);
            const std::string candidateId = EnemySyncProtocol::MakeStaticEntityId(
                mScene, mRoom, index, actor->id, actor->params);
            if (EnemySyncProtocol::MatchesPinnedTektite(expectedRoom, expectedActorListIndex, actor->room,
                                                                   index) &&
                (mSelectedEntityId.empty() || candidateId == mSelectedEntityId)) {
                selected = actor;
                selectedIndex = index;
                break;
            }
        }
        actor = actor->next;
    }

    if (selected == nullptr) {
        return;
    }

    const std::string entityId = EnemySyncProtocol::MakeStaticEntityId(
        mScene, mRoom, selectedIndex, selected->id, selected->params);
    if (mSelectedEntityId.empty()) {
        mSelectedEntityId = entityId;
    }

    auto [it, inserted] = mEntries.try_emplace(entityId);
    Entry& entry = it->second;
    entry.entityId = entityId;

    if (entry.actor != selected) {
        if (entry.actor != nullptr) {
            mActorToEntity.erase(entry.actor);
            ObjectExtension::GetInstance().Remove<EnemySyncActorData>(entry.actor);
        }
        entry.actor = selected;
        mActorToEntity[selected] = entityId;
        ObjectExtension::GetInstance().Set<EnemySyncActorData>(selected, EnemySyncActorData{ entityId });
        if (!entry.latestState.is_null() && !entry.latestState.empty()) {
            ApplyTektiteState(entry);
        }
    }

    if (inserted && IsCurrentAuthority()) {
        entry.epoch = mAreaEpoch;
    }

    // A completed empty snapshot is authoritative too: do not let a local spawn
    // continue as an independent enemy when the area authority has no such record.
    if (!IsCurrentAuthority() && mSnapshotReceived && entry.latestState.empty()) {
        entry.epoch = mAreaEpoch;
        entry.removed = true;
        entry.localDeathStarted = true;
        Actor_Kill(selected);
    }
}

void EnemySyncManager::RequestAreaSnapshot() {
    if (Anchor::Instance == nullptr || !Anchor::Instance->isConnected || mSnapshotRequested || IsCurrentAuthority()) {
        return;
    }

    json payload;
    payload["type"] = Anchor::ENEMY_STATE_REQUEST;
    payload["targetTeamId"] = TeamId();
    payload["scene"] = mScene;
    payload["room"] = mRoom;
    payload["quiet"] = true;
    Anchor::Instance->SendJsonToRemote(payload);
    mSnapshotRequested = true;
    mSnapshotRequestFrame = gPlayState != nullptr ? gPlayState->gameplayFrames : 0;
}

void EnemySyncManager::Update(PlayState* play) {
    if (mResetRequested.exchange(false, std::memory_order_acq_rel)) {
        Reset();
    }

    if (play == nullptr || Anchor::Instance == nullptr || !Anchor::Instance->isConnected ||
        !Anchor::Instance->IsSaveLoaded()) {
        return;
    }

    RefreshArea(play);
    const int8_t expectedRoom =
        static_cast<int8_t>(CVarGetInteger(CVAR_REMOTE_ANCHOR("TestTektiteRoom"), -1));
    if (mScene != kTektiteTestScene || expectedRoom < 0 || mRoom != expectedRoom ||
        CVarGetInteger(CVAR_REMOTE_ANCHOR("TestTektiteActorListIndex"), -1) < 0) {
        return;
    }

    // Before claiming a new area, ask the team whether an authority is already
    // active. This also gives simultaneous entrants a deterministic tie-break.
    if (mAuthorityClientId == 0) {
        const uint32_t candidateAuthority = FindAreaAuthority();
        if (EnemySyncProtocol::ShouldRequestAreaSnapshot(mSnapshotReceived, mSnapshotRequested,
                                                         IsCurrentAuthority())) {
            RequestAreaSnapshot();
        }

        if (candidateAuthority == 0) {
            mAuthorityElectionStarted = false;
        } else if (!mPeerRequestedAuthority && !mSnapshotReceived) {
            if (!mAuthorityElectionStarted) {
                mAuthorityElectionStarted = true;
                mAuthorityElectionStartFrame = play->gameplayFrames;
            } else if (play->gameplayFrames - mAuthorityElectionStartFrame >=
                       EnemySyncProtocol::kAuthorityDiscoveryFrames) {
                mAuthorityClientId =
                    EnemySyncProtocol::RetainAreaAuthority(mAuthorityClientId, candidateAuthority);
            }
        }
    }

    if (IsCurrentAuthority() && mAreaEpoch == 0) {
        ++mEpochCounter;
        mAreaEpoch = (static_cast<uint64_t>(Anchor::Instance->ownClientId) << 32) | mEpochCounter;
    }

    RegisterCurrentTektite(play);

    if (IsCurrentAuthority()) {
        for (auto& [entityId, entry] : mEntries) {
            entry.epoch = mAreaEpoch;
        }
    } else if (!mSnapshotReceived && !IsCurrentAuthority()) {
        const uint32_t elapsed = play->gameplayFrames - mSnapshotRequestFrame;
        if (!mSnapshotRequested || elapsed >= EnemySyncProtocol::kAuthorityDiscoveryFrames) {
            mSnapshotRequested = false;
            RequestAreaSnapshot();
        }
    }

    for (auto& [entityId, entry] : mEntries) {
        RetryPendingDamageRequests(entry, play->gameplayFrames);
    }
}

void EnemySyncManager::OnSceneSpawnActors() {
    if (gPlayState != nullptr) {
        Update(gPlayState);
    }
}

json EnemySyncManager::BuildTektiteState(const Entry& entry) const {
    json state;
    if (entry.actor == nullptr) {
        state = entry.latestState;
        if (!state.is_object() || state.empty()) {
            return json::object();
        }
        state["entityId"] = entry.entityId;
        state["epoch"] = entry.epoch;
        state["sequence"] = entry.sequence;
        state["defeated"] = entry.defeated;
        state["removed"] = entry.removed;
        return state;
    }

    const EnTite* tektite = reinterpret_cast<const EnTite*>(entry.actor);
    state["entityId"] = entry.entityId;
    state["epoch"] = entry.epoch;
    state["sequence"] = entry.sequence;
    state["defeated"] = entry.defeated;
    state["removed"] = entry.removed;
    state["health"] = entry.actor->colChkInfo.health;
    state["worldPos"] = WriteVec3f(entry.actor->world.pos);
    state["worldRot"] = WriteVec3s(entry.actor->world.rot);
    state["shapeRot"] = WriteVec3s(entry.actor->shape.rot);
    state["velocity"] = WriteVec3f(entry.actor->velocity);
    state["speedXZ"] = entry.actor->speedXZ;
    state["gravity"] = entry.actor->gravity;
    state["shapeYOffset"] = entry.actor->shape.yOffset;
    state["colorFilterTimer"] = entry.actor->colorFilterTimer;
    state["colorFilterParams"] = entry.actor->colorFilterParams;
    state["action"] = tektite->action;
    state["flipState"] = tektite->flipState;
    state["actionVar1"] = tektite->actionVar1;
    state["actionVar2"] = tektite->actionVar2;
    state["spawnIceTimer"] = tektite->spawnIceTimer;
    state["damageEffect"] = tektite->damageEffect;

    json joints = json::array();
    json morphs = json::array();
    for (int i = 0; i < 25; ++i) {
        joints.push_back(WriteVec3s(tektite->jointTable[i]));
        morphs.push_back(WriteVec3s(tektite->morphTable[i]));
    }
    state["jointTable"] = std::move(joints);
    state["morphTable"] = std::move(morphs);
    return state;
}

void EnemySyncManager::ApplyTektiteState(Entry& entry) {
    if (entry.actor == nullptr || entry.latestState.is_null() || entry.latestState.empty()) {
        return;
    }

    const json& state = entry.latestState;
    if (state.value("entityId", std::string()) != entry.entityId ||
        state.value("epoch", static_cast<uint64_t>(0)) != mAreaEpoch) {
        return;
    }

    entry.defeated = state.value("defeated", entry.defeated);
    entry.removed = state.value("removed", entry.removed);
    if (entry.localDeathStarted) {
        return;
    }

    EnTite* tektite = reinterpret_cast<EnTite*>(entry.actor);
    Vec3f worldPos = entry.actor->world.pos;
    Vec3f velocity = entry.actor->velocity;
    Vec3s worldRot = entry.actor->world.rot;
    Vec3s shapeRot = entry.actor->shape.rot;

    if (state.contains("worldPos") && ReadVec3f(state["worldPos"], &worldPos)) {
        entry.actor->world.pos = worldPos;
    }
    if (state.contains("velocity") && ReadVec3f(state["velocity"], &velocity)) {
        entry.actor->velocity = velocity;
    }
    if (state.contains("worldRot") && ReadVec3s(state["worldRot"], &worldRot)) {
        entry.actor->world.rot = worldRot;
    }
    if (state.contains("shapeRot") && ReadVec3s(state["shapeRot"], &shapeRot)) {
        entry.actor->shape.rot = shapeRot;
    }

    entry.actor->colChkInfo.health = state.value("health", entry.actor->colChkInfo.health);
    entry.actor->speedXZ = state.value("speedXZ", entry.actor->speedXZ);
    entry.actor->gravity = state.value("gravity", entry.actor->gravity);
    entry.actor->shape.yOffset = state.value("shapeYOffset", entry.actor->shape.yOffset);
    entry.actor->colorFilterTimer = state.value("colorFilterTimer", entry.actor->colorFilterTimer);
    entry.actor->colorFilterParams = state.value("colorFilterParams", entry.actor->colorFilterParams);
    tektite->action = state.value("action", tektite->action);
    tektite->flipState = state.value("flipState", tektite->flipState);
    tektite->actionVar1 = state.value("actionVar1", tektite->actionVar1);
    tektite->actionVar2 = state.value("actionVar2", tektite->actionVar2);
    tektite->spawnIceTimer = state.value("spawnIceTimer", tektite->spawnIceTimer);
    tektite->damageEffect = state.value("damageEffect", tektite->damageEffect);

    auto copyPose = [](const json& source, Vec3s* target) {
        if (!source.is_array() || source.size() != 25) {
            return;
        }
        for (int i = 0; i < 25; ++i) {
            ReadVec3s(source[i], &target[i]);
        }
    };

    if (state.contains("jointTable")) {
        copyPose(state["jointTable"], tektite->jointTable);
    }
    if (state.contains("morphTable")) {
        copyPose(state["morphTable"], tektite->morphTable);
    }

    if (EnemySyncProtocol::ShouldRemoveImmediately(entry.removed)) {
        entry.localDeathStarted = true;
        Actor_Kill(entry.actor);
    } else if (EnemySyncProtocol::ShouldPlayDeathSequence(entry.defeated, entry.removed)) {
        EnTite_TriggerNetworkDeath(entry.actor);
        entry.localDeathStarted = true;
    }
}

void EnemySyncManager::SendStateUpdate(Entry& entry, const std::string& ackRequestId, bool damageAccepted) {
    if (Anchor::Instance == nullptr || !Anchor::Instance->isConnected || !IsCurrentAuthority()) {
        return;
    }

    json state = BuildTektiteState(entry);
    state.erase("ackRequestId");
    state.erase("ackAccepted");
    state["entityId"] = entry.entityId;

    if (ackRequestId.empty() && !entry.latestState.empty()) {
        json previousState = entry.latestState;
        previousState.erase("ackRequestId");
        previousState.erase("ackAccepted");
        if (state == previousState) {
            return;
        }
    }
    state["sequence"] = ++entry.sequence;
    state["epoch"] = mAreaEpoch;
    state["defeated"] = entry.defeated;
    state["removed"] = entry.removed;
    if (!ackRequestId.empty()) {
        state["ackRequestId"] = ackRequestId;
        state["ackAccepted"] = damageAccepted;
    }
    entry.latestState = state;

    bool hasOtherAreaMembers = false;
    for (const auto& [clientId, client] : Anchor::Instance->clients) {
        if (clientId != Anchor::Instance->ownClientId && client.online && client.isSaveLoaded &&
            client.teamId == TeamId() && client.sceneNum == mScene && client.curRoomNum == mRoom) {
            hasOtherAreaMembers = true;
            break;
        }
    }
    if (!hasOtherAreaMembers) {
        return;
    }

    json payload;
    payload["type"] = Anchor::ENEMY_STATE_UPDATE;
    payload["targetTeamId"] = TeamId();
    payload["scene"] = mScene;
    payload["room"] = mRoom;
    payload["authorityClientId"] = Anchor::Instance->ownClientId;
    payload["epoch"] = mAreaEpoch;
    payload["state"] = std::move(state);
    payload["quiet"] = true;
    Anchor::Instance->SendJsonToRemote(payload);
}

void EnemySyncManager::SendAreaSnapshot(uint32_t targetClientId) {
    if (Anchor::Instance == nullptr || !IsCurrentAuthority()) {
        return;
    }

    json records = json::array();
    uint64_t highWater = 0;
    for (auto& [entityId, entry] : mEntries) {
        entry.epoch = mAreaEpoch;
        if (entry.actor != nullptr && !entry.removed && entry.actor->colChkInfo.health == 0) {
            entry.defeated = true;
        }
        json state = BuildTektiteState(entry);
        state.erase("ackRequestId");
        state.erase("ackAccepted");
        if (!state.empty()) {
            state["epoch"] = mAreaEpoch;
            state["sequence"] = entry.sequence;
            state["defeated"] = entry.defeated;
            state["removed"] = entry.removed;
            records.push_back(state);
            highWater = std::max(highWater, entry.sequence);
        }
    }

    json payload;
    payload["type"] = Anchor::ENEMY_STATE_SNAPSHOT;
    payload["targetClientId"] = targetClientId;
    payload["scene"] = mScene;
    payload["room"] = mRoom;
    payload["authorityClientId"] = Anchor::Instance->ownClientId;
    payload["epoch"] = mAreaEpoch;
    payload["highWater"] = highWater;
    payload["records"] = std::move(records);
    payload["quiet"] = true;
    Anchor::Instance->SendJsonToRemote(payload);
}

void EnemySyncManager::ApplySnapshot(const json& payload) {
    const uint32_t senderId = payload.value("clientId", static_cast<uint32_t>(0));
    const uint32_t claimedAuthority = payload.value("authorityClientId", static_cast<uint32_t>(0));
    if (payload.value("scene", static_cast<int16_t>(-1)) != mScene ||
        payload.value("room", static_cast<int8_t>(-1)) != mRoom || senderId == 0 ||
        claimedAuthority != senderId || !IsAreaMember(senderId) ||
        (mAuthorityClientId != 0 && mAuthorityClientId != senderId)) {
        return;
    }

    if (mAuthorityClientId == 0) {
        mAuthorityClientId = senderId;
        mAuthorityElectionStarted = false;
        mPeerRequestedAuthority = false;
    }

    const uint64_t snapshotEpoch = payload.value("epoch", static_cast<uint64_t>(0));
    if (snapshotEpoch == 0) {
        return;
    }
    if (mAreaEpoch != snapshotEpoch) {
        for (auto& [entityId, entry] : mEntries) {
            entry.epoch = snapshotEpoch;
            entry.sequence = 0;
            entry.seenRequests.clear();
            entry.pendingRequests.clear();
            entry.defeated = false;
            entry.removed = false;
            entry.localDeathStarted = false;
            entry.latestState = json::object();
        }
    }

    mAreaEpoch = snapshotEpoch;
    mSnapshotRequested = true;
    mSnapshotReceived = true;

    if (!payload.contains("records") || !payload["records"].is_array()) {
        return;
    }

    for (const auto& state : payload["records"]) {
        const std::string entityId = state.value("entityId", std::string());
        if (entityId.empty() || state.value("epoch", static_cast<uint64_t>(0)) != mAreaEpoch) {
            continue;
        }

        Entry& entry = mEntries[entityId];
        entry.entityId = entityId;
        if (entry.epoch != mAreaEpoch) {
            entry.sequence = 0;
            entry.seenRequests.clear();
            entry.pendingRequests.clear();
            entry.defeated = false;
            entry.removed = false;
            entry.localDeathStarted = false;
            entry.latestState = json::object();
        }
        entry.epoch = mAreaEpoch;
        if (mSelectedEntityId.empty()) {
            mSelectedEntityId = entityId;
        }
        const uint64_t sequence = state.value("sequence", static_cast<uint64_t>(0));
        if (!EnemySyncProtocol::ApplySnapshotSequence(mAreaEpoch, sequence, entry.epoch, entry.sequence)) {
            continue;
        }
        entry.latestState = state;
        EnemySyncProtocol::ApplyLifecycle(state.value("defeated", false), state.value("removed", false),
                                          entry.defeated, entry.removed);
        ApplyTektiteState(entry);
    }
}

void EnemySyncManager::ApplyUpdate(const json& payload) {
    if (payload.value("scene", static_cast<int16_t>(-1)) != mScene ||
        payload.value("room", static_cast<int8_t>(-1)) != mRoom ||
        payload.value("authorityClientId", static_cast<uint32_t>(0)) != mAuthorityClientId ||
        payload.value("epoch", static_cast<uint64_t>(0)) != mAreaEpoch || !payload.contains("state")) {
        return;
    }

    const json& state = payload["state"];
    const std::string entityId = state.value("entityId", std::string());
    if (entityId.empty()) {
        return;
    }

    Entry& entry = mEntries[entityId];
    entry.entityId = entityId;

    const std::string ackRequestId = state.value("ackRequestId", std::string());
    if (!ackRequestId.empty()) {
        entry.pendingRequests.erase(ackRequestId);
    }

    if (entry.epoch != mAreaEpoch) {
        entry.sequence = 0;
        entry.seenRequests.clear();
        entry.pendingRequests.clear();
        entry.defeated = false;
        entry.removed = false;
        entry.localDeathStarted = false;
        entry.latestState = json::object();
        entry.epoch = mAreaEpoch;
    }

    const uint64_t sequence = state.value("sequence", static_cast<uint64_t>(0));
    if (!EnemySyncProtocol::ApplyUpdateSequence(mAreaEpoch, sequence, entry.epoch, entry.sequence)) {
        return;
    }
    entry.latestState = state;
    mSnapshotReceived = true;
    EnemySyncProtocol::ApplyLifecycle(state.value("defeated", false), state.value("removed", false),
                                      entry.defeated, entry.removed);
    ApplyTektiteState(entry);
}

void EnemySyncManager::RememberRequest(Entry& entry, const std::string& requestId, bool accepted) {
    // This first slice tracks one enemy per area; retain outcomes so retries can
    // receive the same acknowledgement without applying damage a second time.
    EnemySyncProtocol::RememberRequest(entry.seenRequests, requestId, accepted);
}

void EnemySyncManager::RetryPendingDamageRequests(Entry& entry, uint32_t currentFrame) {
    if (Anchor::Instance == nullptr || !Anchor::Instance->isConnected) {
        return;
    }

    for (auto it = entry.pendingRequests.begin(); it != entry.pendingRequests.end();) {
        PendingDamageRequest& pending = it->second;
        if (currentFrame - pending.lastSentFrame < 20) {
            ++it;
            continue;
        }

        if (pending.attempts >= 4) {
            SPDLOG_WARN("[Anchor] Enemy hit request {} timed out without acknowledgement", it->first);
            it = entry.pendingRequests.erase(it);
            continue;
        }

        Anchor::Instance->SendJsonToRemote(pending.payload);
        pending.lastSentFrame = currentFrame;
        ++pending.attempts;
        ++it;
    }
}

void EnemySyncManager::HandleDamageRequest(const json& payload) {
    if (!IsCurrentAuthority() || payload.value("scene", static_cast<int16_t>(-1)) != mScene ||
        payload.value("room", static_cast<int8_t>(-1)) != mRoom ||
        payload.value("epoch", static_cast<uint64_t>(0)) != mAreaEpoch) {
        return;
    }

    const uint32_t senderId = payload.value("clientId", static_cast<uint32_t>(0));
    if (senderId == 0 || senderId == Anchor::Instance->ownClientId || !IsAreaMember(senderId)) {
        return;
    }

    const std::string entityId = payload.value("entityId", std::string());
    const std::string requestId = payload.value("requestId", std::string());
    auto it = mEntries.find(entityId);
    if (it == mEntries.end() || requestId.empty()) {
        return;
    }

    Entry& entry = it->second;
    bool previousAccepted = false;
    if (EnemySyncProtocol::TryGetRequestOutcome(entry.seenRequests, requestId, previousAccepted)) {
        SendStateUpdate(entry, requestId, previousAccepted);
        return;
    }

    if (entry.defeated || entry.removed || entry.epoch != mAreaEpoch || entry.actor == nullptr) {
        RememberRequest(entry, requestId, false);
        SendStateUpdate(entry, requestId, false);
        return;
    }

    const int damage = payload.value("damage", 0);
    const int effect = payload.value("damageEffect", -1);
    if (damage < 0 || damage > 8 || effect < 0 || effect > 255) {
        RememberRequest(entry, requestId, false);
        SendStateUpdate(entry, requestId, false);
        return;
    }

    const bool accepted =
        EnTite_ApplyNetworkDamage(entry.actor, gPlayState, static_cast<int16_t>(damage), static_cast<uint8_t>(effect));
    RememberRequest(entry, requestId, accepted);

    if (accepted && entry.actor->colChkInfo.health == 0) {
        entry.defeated = true;
    }
    SendStateUpdate(entry, requestId, accepted);
}

void EnemySyncManager::HandlePacket(const std::string& type, const json& payload) {
    const uint32_t senderId = payload.value("clientId", static_cast<uint32_t>(0));

    if (type == Anchor::ENEMY_STATE_REQUEST) {
        if (Anchor::Instance == nullptr || senderId == 0 || senderId == Anchor::Instance->ownClientId ||
            payload.value("scene", static_cast<int16_t>(-1)) != mScene ||
            payload.value("room", static_cast<int8_t>(-1)) != mRoom || !IsAreaMember(senderId) ||
            CVarGetInteger(CVAR_REMOTE_ANCHOR("TestTektiteActorListIndex"), -1) < 0 ||
            CVarGetInteger(CVAR_REMOTE_ANCHOR("TestTektiteRoom"), -1) != mRoom) {
            return;
        }

        // If both players entered simultaneously, use client ID only to break the
        // initial no-authority tie. Once an authority exists, this path never replaces it.
        if (mAuthorityClientId == 0) {
            mPeerRequestedAuthority = true;
        }
        if (mAuthorityClientId == 0 && Anchor::Instance != nullptr &&
            EnemySyncProtocol::ShouldWinInitialAuthorityTie(Anchor::Instance->ownClientId, senderId)) {
            mAuthorityClientId = Anchor::Instance->ownClientId;
            mAuthorityElectionStarted = false;
            mPeerRequestedAuthority = false;
            if (mAreaEpoch == 0) {
                ++mEpochCounter;
                mAreaEpoch = (static_cast<uint64_t>(Anchor::Instance->ownClientId) << 32) | mEpochCounter;
            }
            if (gPlayState != nullptr) {
                RegisterCurrentTektite(gPlayState);
            }
        }

        if (!IsCurrentAuthority()) {
            return;
        }
        SendAreaSnapshot(senderId);
    } else if (type == Anchor::ENEMY_STATE_SNAPSHOT) {
        ApplySnapshot(payload);
    } else if (type == Anchor::ENEMY_STATE_UPDATE) {
        if (senderId == mAuthorityClientId && senderId != 0 && Anchor::Instance != nullptr &&
            senderId != Anchor::Instance->ownClientId) {
            ApplyUpdate(payload);
        }
    } else if (type == Anchor::ENEMY_DAMAGE_REQUEST) {
        HandleDamageRequest(payload);
    }
}

void EnemySyncManager::SendDamageRequest(Entry& entry, Actor* actor) {
    if (Anchor::Instance == nullptr || !Anchor::Instance->isConnected || entry.epoch == 0 ||
        entry.pendingRequests.size() >= 4) {
        return;
    }

    const std::string requestId = std::to_string(Anchor::Instance->ownClientId) + ":" +
                                  std::to_string(++mNextRequestId);
    json payload;
    payload["type"] = Anchor::ENEMY_DAMAGE_REQUEST;
    payload["targetTeamId"] = TeamId();
    payload["scene"] = mScene;
    payload["room"] = mRoom;
    payload["epoch"] = entry.epoch;
    payload["entityId"] = entry.entityId;
    payload["requestId"] = requestId;
    payload["damage"] = actor->colChkInfo.damage;
    payload["damageEffect"] = actor->colChkInfo.damageEffect;
    payload["quiet"] = true;

    PendingDamageRequest pending;
    pending.payload = payload;
    pending.lastSentFrame = gPlayState != nullptr ? gPlayState->gameplayFrames : 0;
    pending.attempts = 1;
    entry.pendingRequests.emplace(requestId, std::move(pending));
    Anchor::Instance->SendJsonToRemote(payload);
}

bool EnemySyncManager::PrepareTektiteAITarget(Actor* actor, PlayState* play) {
    if (actor == nullptr || play == nullptr || Anchor::Instance == nullptr || !IsCurrentAuthority() ||
        mActorToEntity.find(actor) == mActorToEntity.end()) {
        return false;
    }

    Player* localPlayer = GET_PLAYER(play);
    if (localPlayer == nullptr) {
        return false;
    }

    std::vector<EnemySyncProtocol::TargetCandidate> candidates;
    std::unordered_map<uint32_t, Vec3f> targetPositions;

    auto addCandidate = [&](uint32_t clientId, const Vec3f& position) {
        if (clientId == 0 || !std::isfinite(position.x) || !std::isfinite(position.y) ||
            !std::isfinite(position.z)) {
            return;
        }

        const f32 dx = position.x - actor->world.pos.x;
        const f32 dy = position.y - actor->world.pos.y;
        const f32 dz = position.z - actor->world.pos.z;
        const f32 distanceSquared = (dx * dx) + (dy * dy) + (dz * dz);
        if (!std::isfinite(distanceSquared)) {
            return;
        }

        candidates.push_back({ clientId, distanceSquared });
        targetPositions.emplace(clientId, position);
    };

    const uint32_t ownClientId = Anchor::Instance->ownClientId;
    if ((localPlayer->stateFlags1 & PLAYER_STATE1_DEAD) == 0) {
        addCandidate(ownClientId, localPlayer->actor.world.pos);
    }

    bool hasRemotePlayerInArea = false;
    // Remote PLAYER_UPDATE positions are already maintained on the game thread.
    // Only include players with a live dummy actor in this exact team/scene/room.
    for (const auto& [clientId, client] : Anchor::Instance->clients) {
        if (clientId == ownClientId || !IsAreaMember(clientId) || client.player == nullptr ||
            client.player->actor.update == nullptr || (client.stateFlags1 & PLAYER_STATE1_DEAD) != 0) {
            continue;
        }

        addCandidate(clientId, client.posRot.pos);
        hasRemotePlayerInArea = true;
    }

    // No teammate is participating in this area's shared encounter. Keep the
    // engine's native local-player metrics untouched for exact single-player
    // behavior, including an Anchor session with only one player in the room.
    // A single remote teammate is sufficient; nobody else must join the fight.
    if (!hasRemotePlayerInArea) {
        mSelectedTargetClientId = ownClientId;
        return false;
    }

    const uint32_t targetClientId = EnemySyncProtocol::SelectNearestTarget(candidates);
    const auto targetIt = targetPositions.find(targetClientId);
    if (targetClientId == 0 || targetIt == targetPositions.end()) {
        mSelectedTargetClientId = 0;
        return false;
    }

    mSelectedTargetClientId = targetClientId;
    Vec3f targetPosition = targetIt->second;
    actor->xzDistToPlayer = Actor_WorldDistXZToPoint(actor, &targetPosition);
    actor->yDistToPlayer = targetPosition.y - actor->world.pos.y;
    actor->xyzDistToPlayerSq = SQ(actor->xzDistToPlayer) + SQ(actor->yDistToPlayer);
    actor->yawTowardsPlayer = Actor_WorldYawTowardPoint(actor, &targetPosition);
    return true;
}

bool EnemySyncManager::BeforeTektiteUpdate(Actor* actor, PlayState* play) {
    if (mResetRequested.exchange(false, std::memory_order_acq_rel) || Anchor::Instance == nullptr ||
        !Anchor::Instance->isConnected) {
        Reset();
        return false;
    }

    auto actorIt = mActorToEntity.find(actor);
    if (actorIt == mActorToEntity.end() || IsCurrentAuthority()) {
        return false;
    }

    auto entryIt = mEntries.find(actorIt->second);
    if (entryIt == mEntries.end()) {
        return false;
    }

    Entry& entry = entryIt->second;
    EnTite* tektite = reinterpret_cast<EnTite*>(actor);

    // Until an authority snapshot arrives, keep the local enemy playable;
    // the accepted snapshot will replace its temporary state.
    if (entry.latestState.is_null() || entry.latestState.empty()) {
        return mSnapshotReceived;
    }

    if ((tektite->collider.base.acFlags & AC_HIT) != 0) {
        if (!entry.defeated && !entry.removed && !entry.localDeathStarted && tektite->action >= 6) {
            SendDamageRequest(entry, actor);
        }
        tektite->collider.base.acFlags &= ~AC_HIT;
        actor->colChkInfo.damage = 0;
        actor->colChkInfo.damageEffect = 0;
    }

    if (entry.removed && !entry.localDeathStarted) {
        entry.localDeathStarted = true;
        Actor_Kill(actor);
        return true;
    }

    if (entry.defeated && !entry.localDeathStarted) {
        EnTite_TriggerNetworkDeath(actor);
        entry.localDeathStarted = true;
    }

    // The authority runs the encounter AI and attack collision. Followers see
    // the shared enemy and can hit it, but it does not independently target them.
    // Each client still runs its own local death effects and collectible.
    return !entry.localDeathStarted;
}

void EnemySyncManager::AfterTektiteUpdate(Actor* actor, PlayState* play) {
    if (!IsCurrentAuthority() || play == nullptr || (play->gameplayFrames % kStateUpdateFrameInterval) != 0) {
        return;
    }

    auto actorIt = mActorToEntity.find(actor);
    if (actorIt == mActorToEntity.end()) {
        return;
    }

    auto entryIt = mEntries.find(actorIt->second);
    if (entryIt == mEntries.end() || entryIt->second.removed) {
        return;
    }

    Entry& entry = entryIt->second;
    if (actor->colChkInfo.health == 0) {
        entry.defeated = true;
    }
    SendStateUpdate(entry);
}

void EnemySyncManager::OnActorKill(Actor* actor) {
    auto actorIt = mActorToEntity.find(actor);
    if (actorIt == mActorToEntity.end() || !IsCurrentAuthority()) {
        return;
    }

    auto entryIt = mEntries.find(actorIt->second);
    if (entryIt == mEntries.end()) {
        return;
    }

    Entry& entry = entryIt->second;
    if (actor->colChkInfo.health == 0 && !entry.defeated) {
        // Death can complete between periodic state frames. Publish defeat here,
        // while the actor is still alive and can be serialized.
        entry.defeated = true;
        SendStateUpdate(entry);
    }
}

void EnemySyncManager::OnActorDestroy(Actor* actor) {
    auto actorIt = mActorToEntity.find(actor);
    if (actorIt == mActorToEntity.end()) {
        ObjectExtension::GetInstance().Remove<EnemySyncActorData>(actor);
        return;
    }

    mActorToEntity.erase(actorIt);
    ObjectExtension::GetInstance().Remove<EnemySyncActorData>(actor);

    for (auto& [entityId, entry] : mEntries) {
        if (entry.actor == actor) {
            if (actor->colChkInfo.health == 0) {
                entry.defeated = true;
                entry.removed = true;
                json tombstone = BuildTektiteState(entry);
                tombstone["defeated"] = true;
                tombstone["removed"] = true;
                entry.latestState = std::move(tombstone);
            }
            entry.actor = nullptr;
            break;
        }
    }
}

extern "C" bool EnemySync_TektitePrepareAITarget(Actor* actor, PlayState* play) {
    return EnemySyncManager::Instance().PrepareTektiteAITarget(actor, play);
}

extern "C" bool EnemySync_TektiteBeforeUpdate(Actor* actor, PlayState* play) {
    return EnemySyncManager::Instance().BeforeTektiteUpdate(actor, play);
}

extern "C" bool EnemySync_TektiteShouldBypassCameraCulling(Actor* actor) {
    return EnemySyncManager::Instance().IsActiveRegisteredTektite(actor);
}

extern "C" void EnemySync_TektiteAfterUpdate(Actor* actor, PlayState* play) {
    EnemySyncManager::Instance().AfterTektiteUpdate(actor, play);
}

extern "C" void EnemySync_OnActorKill(Actor* actor) {
    EnemySyncManager::Instance().OnActorKill(actor);
}

extern "C" void EnemySync_OnActorDestroy(Actor* actor) {
    EnemySyncManager::Instance().OnActorDestroy(actor);
}
