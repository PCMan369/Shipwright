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
#include "src/overlays/actors/ovl_En_Dekubaba/z_en_dekubaba.h"
#include "src/overlays/actors/ovl_En_Wf/z_en_wf.h"
#include "src/overlays/actors/ovl_En_Encount1/z_en_encount1.h"

extern "C" {
#include "functions.h"
#include "variables.h"
extern PlayState* gPlayState;
}

namespace {
constexpr int kStateUpdateFrameInterval = 1;
constexpr uint32_t kPlayerUpdateTimeoutFrames = 180;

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

struct EnemySyncAdapter {
    EnemySyncFamily family;
    bool (*matches)(const Actor*, int16_t* variant);
    json (*captureState)(const Actor*);
    bool (*applyState)(Actor*, const json&, bool rebuildUpdateFunc);
    bool (*isAttacking)(const Actor*);
    bool (*collectHit)(Actor*, PlayState*, json& hitContext);
    void (*clearHit)(Actor*);
    bool (*applyDamage)(Actor*, PlayState*, const json& payload);
};

bool MatchTektite(const Actor* actor, int16_t* variant) {
    if (actor == nullptr || actor->id != ACTOR_EN_TITE || actor->params != TEKTITE_RED) return false;
    if (variant != nullptr) *variant = TEKTITE_RED;
    return true;
}

bool MatchDekuBaba(const Actor* actor, int16_t* variant) {
    if (actor == nullptr || actor->id != ACTOR_EN_DEKUBABA ||
        (actor->params != DEKUBABA_NORMAL && actor->params != DEKUBABA_BIG)) return false;
    if (variant != nullptr) *variant = actor->params;
    return true;
}

bool MatchWolfos(const Actor* actor, int16_t* variant) {
    if (actor == nullptr || actor->id != ACTOR_EN_WF ||
        (actor->params != WOLFOS_NORMAL && actor->params != WOLFOS_WHITE)) return false;
    if (variant != nullptr) *variant = actor->params;
    return true;
}

bool TektiteIsAttacking(const Actor* actor) {
    return actor != nullptr && actor->id == ACTOR_EN_TITE && actor->colChkInfo.health > 0 &&
           reinterpret_cast<const EnTite*>(actor)->action >= 6;
}

bool DekuBabaIsAttacking(const Actor* actor) {
    return actor != nullptr && actor->id == ACTOR_EN_DEKUBABA &&
           reinterpret_cast<const EnDekubaba*>(actor)->actionFunc == EnDekubaba_Lunge &&
           actor->colChkInfo.health > 0;
}

bool WolfosIsAttacking(const Actor* actor) {
    return actor != nullptr && actor->id == ACTOR_EN_WF && actor->colChkInfo.health > 0 &&
           reinterpret_cast<const EnWf*>(actor)->slashStatus > 0;
}

bool TektiteCollectHit(Actor* actor, PlayState*, json&) {
    return actor != nullptr && actor->id == ACTOR_EN_TITE &&
           (reinterpret_cast<EnTite*>(actor)->collider.base.acFlags & AC_HIT) != 0;
}

void TektiteClearHit(Actor* actor) {
    if (actor == nullptr || actor->id != ACTOR_EN_TITE) return;
    EnTite* tektite = reinterpret_cast<EnTite*>(actor);
    tektite->collider.base.acFlags &= ~AC_HIT;
    actor->colChkInfo.damage = 0;
    actor->colChkInfo.damageEffect = 0;
}

bool TektiteApplyDamage(Actor* actor, PlayState* play, const json& payload) {
    const int damage = payload.value("damage", 0);
    const int effect = payload.value("damageEffect", -1);
    if (damage < 0 || damage > 8 || effect < 0 || effect > 255) return false;
    return EnTite_ApplyNetworkDamage(actor, play, static_cast<int16_t>(damage), static_cast<uint8_t>(effect));
}

bool DekuBabaCollectHit(Actor* actor, PlayState*, json& hitContext) {
    if (actor == nullptr || actor->id != ACTOR_EN_DEKUBABA) return false;
    EnDekubaba* baba = reinterpret_cast<EnDekubaba*>(actor);
    if ((baba->collider.base.acFlags & AC_HIT) == 0) return false;
    Actor_SetDropFlagJntSph(actor, &baba->collider, 1);
    hitContext["dropFlag"] = actor->dropFlag;
    return true;
}

void DekuBabaClearHit(Actor* actor) {
    if (actor == nullptr || actor->id != ACTOR_EN_DEKUBABA) return;
    EnDekubaba* baba = reinterpret_cast<EnDekubaba*>(actor);
    baba->collider.base.acFlags &= ~AC_HIT;
    actor->colChkInfo.damage = 0;
    actor->colChkInfo.damageEffect = 0;
}

bool DekuBabaApplyDamage(Actor* actor, PlayState* play, const json& payload) {
    const int damage = payload.value("damage", 0);
    const int effect = payload.value("damageEffect", -1);
    const json hit = payload.value("hitContext", json::object());
    const int dropFlag = hit.value("dropFlag", actor != nullptr ? actor->dropFlag : 0);
    if (damage < 0 || damage > 8 || effect < 0 || effect > 255 || dropFlag < 0 || dropFlag > 255) return false;
    return EnDekubaba_ApplyNetworkDamage(actor, play, static_cast<int16_t>(damage),
                                         static_cast<uint8_t>(effect), static_cast<uint8_t>(dropFlag));
}

bool WolfosCollectHit(Actor* actor, PlayState* play, json& hitContext) {
    if (actor == nullptr || actor->id != ACTOR_EN_WF) return false;
    EnWf* wolfos = reinterpret_cast<EnWf*>(actor);
    const bool bodyHit = (wolfos->colliderCylinderBody.base.acFlags & AC_HIT) != 0;
    const bool tailHit = (wolfos->colliderCylinderTail.base.acFlags & AC_HIT) != 0;
    const bool attackBounced = (wolfos->colliderSpheres.base.acFlags & AC_BOUNCED) != 0;
    if (!bodyHit && !tailHit && !attackBounced) return false;

    hitContext["bodyHit"] = bodyHit;
    hitContext["tailHit"] = tailHit;
    hitContext["attackBounced"] = attackBounced;
    if (bodyHit || tailHit) {
        Actor_SetDropFlag(actor, &wolfos->colliderCylinderBody.info, 1);
        hitContext["dropFlag"] = actor->dropFlag;
    }
    Player* localPlayer = play != nullptr ? GET_PLAYER(play) : nullptr;
    hitContext["hitYaw"] = localPlayer != nullptr
        ? Actor_WorldYawTowardPoint(actor, &localPlayer->actor.world.pos)
        : actor->yawTowardsPlayer;
    return true;
}

void WolfosClearHit(Actor* actor) {
    if (actor == nullptr || actor->id != ACTOR_EN_WF) return;
    EnWf* wolfos = reinterpret_cast<EnWf*>(actor);
    wolfos->colliderCylinderBody.base.acFlags &= ~AC_HIT;
    wolfos->colliderCylinderTail.base.acFlags &= ~AC_HIT;
    wolfos->colliderSpheres.base.acFlags &= ~AC_BOUNCED;
    wolfos->colliderSpheres.base.atFlags &= ~(AT_HIT | AT_BOUNCED);
    actor->colChkInfo.damage = 0;
    actor->colChkInfo.damageEffect = 0;
}

bool WolfosApplyDamage(Actor* actor, PlayState* play, const json& payload) {
    const int damage = payload.value("damage", 0);
    const int effect = payload.value("damageEffect", -1);
    const json hit = payload.value("hitContext", json::object());
    const bool bodyHit = hit.value("bodyHit", false);
    const bool tailHit = hit.value("tailHit", false);
    const bool attackBounced = hit.value("attackBounced", false);
    const int hitYaw = hit.value("hitYaw", actor != nullptr ? actor->yawTowardsPlayer : 0);
    const int dropFlag = hit.value("dropFlag", actor != nullptr ? actor->dropFlag : 0);
    if (damage < 0 || damage > 8 || effect < 0 || effect > 255 || hitYaw < -32768 || hitYaw > 32767 ||
        dropFlag < 0 || dropFlag > 255 || (!bodyHit && !tailHit && !attackBounced)) return false;
    return EnWf_ApplyNetworkDamage(actor, play, static_cast<int16_t>(damage), static_cast<uint8_t>(effect),
                                   bodyHit, tailHit, static_cast<int16_t>(hitYaw), attackBounced,
                                   static_cast<uint8_t>(dropFlag));
}

void CaptureSkelAnimationState(json& state, const SkelAnime& skelAnime) {
    state["animationMode"] = skelAnime.mode;
    state["animationStartFrame"] = skelAnime.startFrame;
    state["animationEndFrame"] = skelAnime.endFrame;
    state["animationCurFrame"] = skelAnime.curFrame;
    state["animationPlaySpeed"] = skelAnime.playSpeed;
    state["animationMorphWeight"] = skelAnime.morphWeight;
    state["animationMorphRate"] = skelAnime.morphRate;
    state["animationMovementFlags"] = skelAnime.movementFlags;
    state["animationPrevRot"] = skelAnime.prevRot;
    state["animationPrevTransl"] = WriteVec3s(skelAnime.prevTransl);
    state["animationBaseTransl"] = WriteVec3s(skelAnime.baseTransl);
}

bool ApplySkelAnimationState(Actor* actor, const json& state, int16_t actionId, int16_t animationId,
                             bool rebuildUpdateFunc, bool isDekuBaba) {
    Vec3s previousTranslation{};
    Vec3s baseTranslation{};
    if (state.contains("animationPrevTransl")) ReadVec3s(state["animationPrevTransl"], &previousTranslation);
    if (state.contains("animationBaseTransl")) ReadVec3s(state["animationBaseTransl"], &baseTranslation);
    const uint8_t mode = state.value("animationMode", static_cast<uint8_t>(ANIMMODE_LOOP));
    const float startFrame = state.value("animationStartFrame", 0.0f);
    const float endFrame = state.value("animationEndFrame", 0.0f);
    const float curFrame = state.value("animationCurFrame", 0.0f);
    const float playSpeed = state.value("animationPlaySpeed", 1.0f);
    const float morphWeight = state.value("animationMorphWeight", 0.0f);
    const float morphRate = state.value("animationMorphRate", 0.0f);
    const uint8_t movementFlags = state.value("animationMovementFlags", static_cast<uint8_t>(0));
    const int16_t prevRot = state.value("animationPrevRot", static_cast<int16_t>(0));
    if (isDekuBaba) {
        return EnDekubaba_ApplyNetworkAIState(actor, actionId, animationId, mode, startFrame, endFrame, curFrame,
                                              playSpeed, morphWeight, morphRate, movementFlags, prevRot,
                                              &previousTranslation, &baseTranslation, rebuildUpdateFunc);
    }
    const int32_t action = state.value("action", static_cast<int32_t>(0));
    return EnWf_ApplyNetworkAIState(actor, actionId, action, animationId, mode,
                                   startFrame, endFrame, curFrame, playSpeed, morphWeight, morphRate,
                                   movementFlags, prevRot, &previousTranslation, &baseTranslation,
                                   rebuildUpdateFunc);
}

json CaptureDekuBabaState(const Actor* actor) {
    json state;
    const EnDekubaba* baba = reinterpret_cast<const EnDekubaba*>(actor);
    state["actionFuncId"] = EnDekubaba_GetNetworkActionId(const_cast<Actor*>(actor));
    state["animationId"] = EnDekubaba_GetNetworkAnimationId(const_cast<Actor*>(actor));
    state["timer"] = baba->timer;
    state["targetSwayAngle"] = baba->targetSwayAngle;
    state["size"] = baba->size;
    state["stemSectionAngles"] = json::array();
    for (int i = 0; i < 3; ++i) state["stemSectionAngles"].push_back(baba->stemSectionAngle[i]);
    state["colliderAcFlags"] = baba->collider.base.acFlags & (AC_ON | AC_HARD);
    state["colliderColType"] = baba->collider.base.colType;
    CaptureSkelAnimationState(state, baba->skelAnime);
    json joints = json::array();
    json morphs = json::array();
    for (int i = 0; i < 8; ++i) {
        joints.push_back(WriteVec3s(baba->jointTable[i]));
        morphs.push_back(WriteVec3s(baba->morphTable[i]));
    }
    state["jointTable"] = std::move(joints);
    state["morphTable"] = std::move(morphs);
    return state;
}

bool ApplyDekuBabaState(Actor* actor, const json& state, bool rebuildUpdateFunc) {
    if (actor == nullptr || actor->id != ACTOR_EN_DEKUBABA) return false;
    const int actionId = state.value("actionFuncId", -1);
    const int animationId = state.value("animationId", -1);
    if (actionId < 0 || actionId >= 14 || animationId < 0 || animationId > 1) return false;
    if (!ApplySkelAnimationState(actor, state, static_cast<int16_t>(actionId),
                                 static_cast<int16_t>(animationId), rebuildUpdateFunc, true)) return false;
    EnDekubaba* baba = reinterpret_cast<EnDekubaba*>(actor);
    baba->timer = state.value("timer", baba->timer);
    baba->targetSwayAngle = state.value("targetSwayAngle", baba->targetSwayAngle);
    baba->size = state.value("size", baba->size);
    if (state.contains("stemSectionAngles") && state["stemSectionAngles"].is_array() &&
        state["stemSectionAngles"].size() == 3) {
        for (int i = 0; i < 3; ++i) baba->stemSectionAngle[i] = state["stemSectionAngles"][i].get<int16_t>();
    }
    baba->collider.base.acFlags =
        (baba->collider.base.acFlags & ~(AC_ON | AC_HARD | AC_HIT)) |
        (state.value("colliderAcFlags", static_cast<uint32_t>(baba->collider.base.acFlags)) & (AC_ON | AC_HARD));
    baba->collider.base.colType = state.value("colliderColType", baba->collider.base.colType);
    auto copyPose = [](const json& source, Vec3s* target) {
        if (!source.is_array() || source.size() != 8) return;
        for (int i = 0; i < 8; ++i) ReadVec3s(source[i], &target[i]);
    };
    if (state.contains("jointTable")) copyPose(state["jointTable"], baba->jointTable);
    if (state.contains("morphTable")) copyPose(state["morphTable"], baba->morphTable);
    return true;
}

json CaptureWolfosState(const Actor* actor) {
    json state;
    const EnWf* wolfos = reinterpret_cast<const EnWf*>(actor);
    state["actionFuncId"] = EnWf_GetNetworkActionId(const_cast<Actor*>(actor));
    state["animationId"] = EnWf_GetNetworkAnimationId(const_cast<Actor*>(actor));
    state["action"] = wolfos->action;
    state["unk2E0"] = wolfos->unk_2E0;
    state["unk2E2"] = wolfos->unk_2E2;
    state["fireTimer"] = wolfos->fireTimer;
    state["damageEffect"] = wolfos->damageEffect;
    state["actionTimer"] = wolfos->actionTimer;
    state["runSpeed"] = wolfos->runSpeed;
    state["unk2F4"] = wolfos->unk_2F4;
    state["slashStatus"] = wolfos->slashStatus;
    state["unk2FA"] = wolfos->unk_2FA;
    state["switchFlag"] = wolfos->switchFlag;
    state["runAngle"] = wolfos->runAngle;
    state["unk300"] = wolfos->unk_300;
    state["eyeIndex"] = wolfos->eyeIndex;
    state["unk4BC"] = WriteVec3f(wolfos->unk_4BC);
    state["unk4C8"] = WriteVec3f(wolfos->unk_4C8);
    state["unk4D4"] = WriteVec3s(wolfos->unk_4D4);
    CaptureSkelAnimationState(state, wolfos->skelAnime);
    json joints = json::array();
    json morphs = json::array();
    for (int i = 0; i < WOLFOS_LIMB_MAX; ++i) {
        joints.push_back(WriteVec3s(wolfos->jointTable[i]));
        morphs.push_back(WriteVec3s(wolfos->morphTable[i]));
    }
    state["jointTable"] = std::move(joints);
    state["morphTable"] = std::move(morphs);
    return state;
}

bool ApplyWolfosState(Actor* actor, const json& state, bool rebuildUpdateFunc) {
    if (actor == nullptr || actor->id != ACTOR_EN_WF) return false;
    const int actionId = state.value("actionFuncId", -1);
    const int animationId = state.value("animationId", -1);
    if (actionId < 0 || actionId >= 14 || animationId < 0 || animationId >= 8) return false;
    if (!ApplySkelAnimationState(actor, state, static_cast<int16_t>(actionId),
                                 static_cast<int16_t>(animationId), rebuildUpdateFunc, false)) return false;
    EnWf* wolfos = reinterpret_cast<EnWf*>(actor);
    wolfos->action = state.value("action", wolfos->action);
    wolfos->unk_2E0 = state.value("unk2E0", wolfos->unk_2E0);
    wolfos->unk_2E2 = state.value("unk2E2", wolfos->unk_2E2);
    wolfos->fireTimer = state.value("fireTimer", wolfos->fireTimer);
    wolfos->damageEffect = state.value("damageEffect", wolfos->damageEffect);
    wolfos->actionTimer = state.value("actionTimer", wolfos->actionTimer);
    wolfos->runSpeed = state.value("runSpeed", wolfos->runSpeed);
    wolfos->unk_2F4 = state.value("unk2F4", wolfos->unk_2F4);
    wolfos->slashStatus = state.value("slashStatus", wolfos->slashStatus);
    wolfos->unk_2FA = state.value("unk2FA", wolfos->unk_2FA);
    wolfos->switchFlag = state.value("switchFlag", wolfos->switchFlag);
    wolfos->runAngle = state.value("runAngle", wolfos->runAngle);
    wolfos->unk_300 = state.value("unk300", wolfos->unk_300);
    wolfos->eyeIndex = state.value("eyeIndex", wolfos->eyeIndex);
    if (state.contains("unk4BC")) ReadVec3f(state["unk4BC"], &wolfos->unk_4BC);
    if (state.contains("unk4C8")) ReadVec3f(state["unk4C8"], &wolfos->unk_4C8);
    if (state.contains("unk4D4")) ReadVec3s(state["unk4D4"], &wolfos->unk_4D4);
    auto copyPose = [](const json& source, Vec3s* target) {
        if (!source.is_array() || source.size() != WOLFOS_LIMB_MAX) return;
        for (int i = 0; i < WOLFOS_LIMB_MAX; ++i) ReadVec3s(source[i], &target[i]);
    };
    if (state.contains("jointTable")) copyPose(state["jointTable"], wolfos->jointTable);
    if (state.contains("morphTable")) copyPose(state["morphTable"], wolfos->morphTable);
    wolfos->colliderSpheres.base.acFlags &= ~(AC_HIT | AC_BOUNCED);
    wolfos->colliderCylinderBody.base.acFlags &= ~AC_HIT;
    wolfos->colliderCylinderTail.base.acFlags &= ~AC_HIT;
    wolfos->colliderSpheres.base.atFlags &= ~(AT_HIT | AT_BOUNCED);
    return true;
}

const EnemySyncAdapter kEnemyAdapters[] = {
    { EnemySyncFamily::Tektite, MatchTektite, nullptr, nullptr, TektiteIsAttacking, TektiteCollectHit,
      TektiteClearHit, TektiteApplyDamage },
    { EnemySyncFamily::DekuBaba, MatchDekuBaba, CaptureDekuBabaState, ApplyDekuBabaState, DekuBabaIsAttacking,
      DekuBabaCollectHit, DekuBabaClearHit, DekuBabaApplyDamage },
    { EnemySyncFamily::Wolfos, MatchWolfos, CaptureWolfosState, ApplyWolfosState, WolfosIsAttacking,
      WolfosCollectHit, WolfosClearHit, WolfosApplyDamage },
};

const EnemySyncAdapter* FindEnemyAdapter(const Actor* actor, int16_t* variant = nullptr) {
    for (const EnemySyncAdapter& adapter : kEnemyAdapters) {
        if (adapter.matches(actor, variant)) return &adapter;
    }
    return nullptr;
}

const EnemySyncAdapter* FindEnemyAdapter(EnemySyncFamily family) {
    for (const EnemySyncAdapter& adapter : kEnemyAdapters) {
        if (adapter.family == family) return &adapter;
    }
    return nullptr;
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
    mScene = -1;
    mRoom = -1;
    mAreaEpoch = 0;
    mAuthorityTerm = 0;
    mNextDynamicEntityId = 0;
    mAuthorityClientId = 0;
    mSelectedTargetClientId = 0;
    mSelectedTargetPlayer = nullptr;
    mTakeoverSnapshotPending = false;
    mSnapshotRequested = false;
    mSnapshotReceived = false;
    mSnapshotRequestFrame = 0;
    mAuthorityElectionStarted = false;
    mPeerRequestedAuthority = false;
    mAuthorityElectionStartFrame = 0;
    mInitialElectionSnapshotRetries = 0;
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
    mScene = scene;
    mRoom = room;
    mAreaEpoch = 0;
    mAuthorityTerm = 0;
    mNextDynamicEntityId = 0;
    mAuthorityClientId = 0;
    mSnapshotRequested = false;
    mSnapshotReceived = false;
    mSnapshotRequestFrame = 0;
}

uint32_t EnemySyncManager::FindAreaAuthority() const {
    if (Anchor::Instance == nullptr || Anchor::Instance->ownClientId == 0) return 0;

    const uint32_t ownId = Anchor::Instance->ownClientId;
    bool hasOtherEligibleMember = false;
    for (const auto& clientEntry : Anchor::Instance->clients) {
        if (clientEntry.first != ownId && IsSimulationCandidate(clientEntry.first)) {
            hasOtherEligibleMember = true;
            break;
        }
    }
    return EnemySyncProtocol::SelectInitialAuthority(ownId, hasOtherEligibleMember);
}

bool EnemySyncManager::IsAreaMember(uint32_t clientId) const {
    if (Anchor::Instance == nullptr) return false;
    auto it = Anchor::Instance->clients.find(clientId);
    if (it == Anchor::Instance->clients.end()) return false;
    const AnchorClient& client = it->second;
    return EnemySyncProtocol::MatchesArea(TeamId(), mScene, mRoom, client.teamId, client.sceneNum,
                                          client.curRoomNum, client.online, client.isSaveLoaded);
}

bool EnemySyncManager::IsSimulationCandidate(uint32_t clientId) const {
    if (Anchor::Instance == nullptr || clientId == 0) return false;
    if (clientId == Anchor::Instance->ownClientId) {
        return !Anchor::Instance->isPaused && Anchor::Instance->IsSaveLoaded() && gPlayState != nullptr &&
               gPlayState->sceneNum == mScene && gPlayState->roomCtx.curRoom.num == mRoom;
    }

    auto it = Anchor::Instance->clients.find(clientId);
    if (it == Anchor::Instance->clients.end() || !IsAreaMember(clientId) || it->second.isPaused) return false;
    return gPlayState == nullptr ||
           gPlayState->gameplayFrames - it->second.lastPlayerUpdateFrame <= kPlayerUpdateTimeoutFrames;
}

uint32_t EnemySyncManager::FindNextAuthority() const {
    std::vector<uint32_t> candidates;
    if (Anchor::Instance == nullptr) return 0;
    const uint32_t ownId = Anchor::Instance->ownClientId;
    if (IsSimulationCandidate(ownId)) candidates.push_back(ownId);
    for (const auto& clientEntry : Anchor::Instance->clients) {
        if (clientEntry.first != ownId && IsSimulationCandidate(clientEntry.first)) {
            candidates.push_back(clientEntry.first);
        }
    }
    return EnemySyncProtocol::SelectLowestEligibleAuthority(candidates);
}

bool EnemySyncManager::IsCurrentAuthority() const {
    return Anchor::Instance != nullptr && Anchor::Instance->isConnected && !Anchor::Instance->isPaused &&
           Anchor::Instance->ownClientId != 0 && mAuthorityClientId == Anchor::Instance->ownClientId;
}

std::string EnemySyncManager::GetSpawnerEntityId(const Actor* actor) const {
    if (actor == nullptr || actor->id != ACTOR_EN_ENCOUNT1 ||
        (actor->room != mRoom && actor->room != -1)) {
        return {};
    }
    const int16_t actorListIndex = GetActorListIndex(actor);
    if (actorListIndex < 0) return {};
    const EnEncount1* spawner = reinterpret_cast<const EnEncount1*>(actor);
    if (spawner->spawnType != SPAWNER_TEKTITE && spawner->spawnType != SPAWNER_WOLFOS) return {};
    return EnemySyncProtocol::MakeStaticEntityId(mScene, mRoom, actorListIndex, actor->id, actor->params);
}

bool EnemySyncManager::HasAuthoritativeSpawnerCounters(const std::string& parentEntityId) const {
    if (parentEntityId.empty()) return false;
    for (const auto& [entityId, entry] : mEntries) {
        if (!entry.dynamicSpawn || entry.parentEntityId != parentEntityId || entry.latestState.is_null() ||
            !entry.latestState.is_object()) {
            continue;
        }
        if (entry.latestState.contains("spawnerCurNumSpawn") &&
            entry.latestState.contains("spawnerTotalNumSpawn")) {
            return true;
        }
    }
    return false;
}

bool EnemySyncManager::RegisterTektite(Actor* actor, bool dynamicSpawn, const std::string& parentEntityId) {
    if (actor == nullptr || actor->id != ACTOR_EN_TITE || actor->params != TEKTITE_RED ||
        (actor->room != mRoom && actor->room != -1)) return false;

    const auto existingActor = mActorToEntity.find(actor);
    if (existingActor != mActorToEntity.end()) {
        const auto existingEntry = mEntries.find(existingActor->second);
        if (existingEntry == mEntries.end()) return false;
        if (!IsCurrentAuthority() && mSnapshotReceived && existingEntry->second.latestState.empty()) {
            existingEntry->second.removed = true;
            existingEntry->second.localDeathStarted = true;
            Actor_Kill(actor);
            return false;
        }
        return true;
    }

    std::string entityId;
    if (dynamicSpawn) {
        if (!IsCurrentAuthority() || mAreaEpoch == 0 || parentEntityId.empty()) return false;
        entityId = EnemySyncProtocol::MakeDynamicEntityId(mAreaEpoch, ++mNextDynamicEntityId);
    } else {
        const int16_t actorListIndex = GetActorListIndex(actor);
        if (actorListIndex < 0) return false;
        entityId = EnemySyncProtocol::MakeStaticEntityId(mScene, mRoom, actorListIndex, actor->id, actor->params);
    }

    auto it = mEntries.try_emplace(entityId).first;
    Entry& entry = it->second;
    entry.entityId = entityId;
    entry.family = EnemySyncFamily::Tektite;
    entry.variant = TEKTITE_RED;
    entry.dynamicSpawn = dynamicSpawn;
    if (dynamicSpawn) entry.parentEntityId = parentEntityId;
    entry.actor = actor;
    if (IsCurrentAuthority()) entry.epoch = mAreaEpoch;
    mActorToEntity[actor] = entityId;
    ObjectExtension::GetInstance().Set<EnemySyncActorData>(actor, EnemySyncActorData{ entityId });

    if (!IsCurrentAuthority() && mSnapshotReceived && entry.latestState.empty()) {
        entry.epoch = mAreaEpoch;
        entry.removed = true;
        entry.localDeathStarted = true;
        Actor_Kill(actor);
    } else if (!entry.latestState.empty()) {
        ApplyTektiteState(entry);
    }
    return true;
}

bool EnemySyncManager::SpawnDynamicTektite(Entry& entry, const json& state) {
    if (entry.actor != nullptr) return true;
    if (!entry.dynamicSpawn || entry.removed || gPlayState == nullptr) return false;

    const std::string parentId = state.value("parentEntityId", entry.parentEntityId);
    if (parentId.empty()) return false;

    Actor* parentActor = gPlayState->actorCtx.actorLists[ACTORCAT_PROP].head;
    EnEncount1* spawner = nullptr;
    while (parentActor != nullptr) {
        if (GetSpawnerEntityId(parentActor) == parentId) {
            spawner = reinterpret_cast<EnEncount1*>(parentActor);
            break;
        }
        parentActor = parentActor->next;
    }
    if (spawner == nullptr) return false;

    // Adopt an already-created local child when possible. The native spawner
    // has already incremented its counters for this child.
    Actor* child = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].head;
    while (child != nullptr) {
        if (child->id == ACTOR_EN_TITE && child->params == TEKTITE_RED && child->parent == &spawner->actor &&
            (child->room == mRoom || child->room == -1) && mActorToEntity.find(child) == mActorToEntity.end()) {
            break;
        }
        child = child->next;
    }

    if (child == nullptr) {
        Vec3f position = spawner->actor.world.pos;
        Vec3s rotation = { 0, 0, 0 };
        if (!state.contains("worldPos") || !ReadVec3f(state["worldPos"], &position)) return false;
        if (state.contains("worldRot")) ReadVec3s(state["worldRot"], &rotation);
        const int16_t params = state.value("params", static_cast<int16_t>(TEKTITE_RED));
        child = Actor_SpawnAsChild(&gPlayState->actorCtx, &spawner->actor, gPlayState, ACTOR_EN_TITE,
                                   position.x, position.y, position.z, rotation.x, rotation.y, rotation.z, params);
        if (child == nullptr) return false;
        spawner->curNumSpawn++;
        spawner->totalNumSpawn++;
    }

    entry.actor = child;
    entry.parentEntityId = parentId;
    mActorToEntity[child] = entry.entityId;
    ObjectExtension::GetInstance().Set<EnemySyncActorData>(child, EnemySyncActorData{ entry.entityId });
    return true;
}

void EnemySyncManager::BeginAuthorityTakeover(PlayState* play) {
    if (Anchor::Instance == nullptr || play == nullptr ||
        FindNextAuthority() != Anchor::Instance->ownClientId ||
        mAuthorityTerm == std::numeric_limits<uint64_t>::max()) return;

    mAuthorityClientId = Anchor::Instance->ownClientId;
    mAuthorityTerm = mAuthorityTerm == 0 ? 1 : mAuthorityTerm + 1;
    if (mAreaEpoch == 0) {
        ++mEpochCounter;
        mAreaEpoch = (static_cast<uint64_t>(Anchor::Instance->ownClientId) << 32) | mEpochCounter;
    }

    // Rebuild each process-local actor updater from stable family/action IDs.
    for (auto& [entityId, entry] : mEntries) {
        entry.epoch = mAreaEpoch;
        if (entry.dynamicSpawn && entry.actor == nullptr && !entry.latestState.empty()) {
            SpawnDynamicActor(entry, entry.latestState);
        }
        if (entry.actor != nullptr && !entry.latestState.empty()) ApplyState(entry);
        if (entry.actor != nullptr) {
            const EnemySyncAdapter* adapter = FindEnemyAdapter(entry.family);
            if (adapter != nullptr && adapter->clearHit != nullptr) adapter->clearHit(entry.actor);
        }
        for (auto& [requestId, pending] : entry.pendingRequests) {
            pending.payload["authorityTerm"] = mAuthorityTerm;
        }
    }

    mSnapshotReceived = true;
    mSnapshotRequested = false;
    mTakeoverSnapshotPending = true;
    SendAreaSnapshot(0);
}

bool EnemySyncManager::IsActiveRegisteredTektite(const Actor* actor) const {
    if (actor == nullptr || Anchor::Instance == nullptr || !Anchor::Instance->isConnected ||
        !IsCurrentAuthority() || mAreaEpoch == 0 || mRoom < 0) return false;

    // Validate the actor pointer against the registry before dereferencing it.
    const auto actorIt = mActorToEntity.find(actor);
    if (actorIt == mActorToEntity.end()) return false;
    const auto entryIt = mEntries.find(actorIt->second);
    if (entryIt == mEntries.end()) return false;

    const Entry& entry = entryIt->second;
    return entry.actor == actor && entry.epoch == mAreaEpoch && !entry.defeated && !entry.removed &&
           !entry.localDeathStarted;
}

bool EnemySyncManager::IsActiveSharedEnemyEncounter() const {
    if (!IsCurrentAuthority()) return false;
    for (const auto& [entityId, entry] : mEntries) {
        if (entry.actor != nullptr && entry.epoch == mAreaEpoch && !entry.defeated && !entry.removed &&
            !entry.localDeathStarted) return true;
    }
    return false;
}

bool EnemySyncManager::ShouldDummyAcceptEnemyCollision(uint32_t clientId) const {
    bool dummyAvailable = false;
    if (Anchor::Instance != nullptr) {
        const auto clientIt = Anchor::Instance->clients.find(clientId);
        dummyAvailable = clientIt != Anchor::Instance->clients.end() && clientIt->second.player != nullptr &&
                         clientIt->second.player->actor.update != nullptr &&
                         (clientIt->second.stateFlags1 & PLAYER_STATE1_DEAD) == 0 &&
                         !clientIt->second.isPaused && IsSimulationCandidate(clientId);
    }

    bool selectedForEncounter = false;
    for (const auto& [entityId, entry] : mEntries) {
        if (entry.actor != nullptr && entry.epoch == mAreaEpoch && !entry.defeated && !entry.removed &&
            !entry.localDeathStarted && entry.selectedTargetClientId == clientId) {
            selectedForEncounter = true;
            break;
        }
    }

    return EnemySyncProtocol::ShouldEnableEnemyDamageCollision(
        IsActiveSharedEnemyEncounter(), IsCurrentAuthority(), IsAreaMember(clientId), dummyAvailable,
        selectedForEncounter);
}

bool EnemySyncManager::ShouldSkipTektiteSpawner(const Actor* spawner) const {
    if (Anchor::Instance == nullptr || !Anchor::Instance->isConnected || !Anchor::Instance->IsSaveLoaded() ||
        GetSpawnerEntityId(spawner).empty()) return false;

    bool hasOtherAreaMember = false;
    const uint32_t ownId = Anchor::Instance->ownClientId;
    for (const auto& clientEntry : Anchor::Instance->clients) {
        if (clientEntry.first != ownId && IsAreaMember(clientEntry.first)) {
            hasOtherAreaMember = true;
            break;
        }
    }
    if (!hasOtherAreaMember) return false;

    if (mAuthorityClientId == 0) {
        const uint32_t initialCandidate = FindAreaAuthority();
        return initialCandidate != ownId;
    }
    return mAuthorityClientId != ownId || Anchor::Instance->isPaused;
}

bool EnemySyncManager::RegisterActor(Actor* actor, bool dynamicSpawn, const std::string& parentEntityId) {
    if (actor == nullptr || (actor->room != mRoom && actor->room != -1)) return false;
    const EnemySyncAdapter* adapter = FindEnemyAdapter(actor);
    if (adapter == nullptr || adapter->family == EnemySyncFamily::Tektite) return false;
    if (dynamicSpawn && (adapter->family != EnemySyncFamily::Wolfos || !IsCurrentAuthority() ||
                         mAreaEpoch == 0 || parentEntityId.empty())) return false;

    const auto existingActor = mActorToEntity.find(actor);
    if (existingActor != mActorToEntity.end()) {
        const auto existingEntry = mEntries.find(existingActor->second);
        if (existingEntry == mEntries.end()) return false;
        if (!IsCurrentAuthority() && mSnapshotReceived && existingEntry->second.latestState.empty()) {
            existingEntry->second.removed = true;
            existingEntry->second.localDeathStarted = true;
            Actor_Kill(actor);
            return false;
        }
        return true;
    }

    int16_t variant = 0;
    if (!adapter->matches(actor, &variant)) return false;

    std::string entityId;
    if (dynamicSpawn) {
        entityId = EnemySyncProtocol::MakeDynamicEntityId(mAreaEpoch, ++mNextDynamicEntityId);
    } else {
        const int16_t actorListIndex = GetActorListIndex(actor);
        if (actorListIndex < 0) return false;
        entityId = EnemySyncProtocol::MakeStaticEntityId(mScene, mRoom, actorListIndex, actor->id, actor->params);
    }

    Entry& entry = mEntries[entityId];
    entry.entityId = entityId;
    entry.family = adapter->family;
    entry.variant = variant;
    entry.dynamicSpawn = dynamicSpawn;
    if (dynamicSpawn) entry.parentEntityId = parentEntityId;
    entry.actor = actor;
    if (IsCurrentAuthority()) entry.epoch = mAreaEpoch;
    mActorToEntity[actor] = entityId;
    ObjectExtension::GetInstance().Set<EnemySyncActorData>(actor, EnemySyncActorData{ entityId });

    if (!IsCurrentAuthority() && mSnapshotReceived && entry.latestState.empty()) {
        entry.epoch = mAreaEpoch;
        entry.removed = true;
        entry.localDeathStarted = true;
        Actor_Kill(actor);
    } else if (!entry.latestState.empty()) {
        ApplyState(entry);
    }
    return true;
}

bool EnemySyncManager::SpawnDynamicActor(Entry& entry, const json& state) {
    if (entry.removed) return false;
    if (entry.family == EnemySyncFamily::Tektite) return SpawnDynamicTektite(entry, state);
    if (entry.family != EnemySyncFamily::Wolfos || (!IsCurrentAuthority() && !mSnapshotReceived) ||
        gPlayState == nullptr || entry.parentEntityId.empty()) return false;

    Actor* parentActor = nullptr;
    for (Actor* spawner = gPlayState->actorCtx.actorLists[ACTORCAT_PROP].head; spawner != nullptr;
         spawner = spawner->next) {
        if (GetSpawnerEntityId(spawner) == entry.parentEntityId) {
            parentActor = spawner;
            break;
        }
    }
    if (parentActor == nullptr) return false;

    EnEncount1* parent = reinterpret_cast<EnEncount1*>(parentActor);
    const int16_t switchFlag = state.value("switchFlag", static_cast<int16_t>(0xFF));
    const int16_t variant = state.value("variant", entry.variant);
    if (variant != WOLFOS_NORMAL && variant != WOLFOS_WHITE) return false;

    Actor* child = nullptr;
    for (Actor* candidate = gPlayState->actorCtx.actorLists[ACTORCAT_ENEMY].head; candidate != nullptr;
         candidate = candidate->next) {
        if (candidate->id != ACTOR_EN_WF || candidate->parent != parentActor || candidate->params != variant ||
            mActorToEntity.find(candidate) != mActorToEntity.end()) {
            continue;
        }
        EnWf* wolfos = reinterpret_cast<EnWf*>(candidate);
        if (wolfos->switchFlag == switchFlag) {
            child = candidate;
            break;
        }
    }

    if (child == nullptr) {
        const int16_t spawnParams = static_cast<int16_t>(((switchFlag & 0xFF) << 8) | (variant & 0xFF));
        child = Actor_SpawnAsChild(&gPlayState->actorCtx, parentActor, gPlayState, ACTOR_EN_WF,
                                   parentActor->world.pos.x, parentActor->world.pos.y, parentActor->world.pos.z,
                                   0, 0, 0, spawnParams);
    }
    if (child == nullptr) return false;

    entry.actor = child;
    entry.variant = variant;
    entry.epoch = mAreaEpoch;
    entry.dynamicSpawn = true;
    entry.parentEntityId = GetSpawnerEntityId(parentActor);
    mActorToEntity[child] = entry.entityId;
    ObjectExtension::GetInstance().Set<EnemySyncActorData>(child, EnemySyncActorData{ entry.entityId });
    // The subsequent shared-state apply restores the authority's exact counters.
    if (parent->curNumSpawn == 0) parent->curNumSpawn = 1;
    return true;
}

void EnemySyncManager::RegisterCurrentEnemies(PlayState* play) {
    if (play == nullptr) return;
    RegisterCurrentTektite(play);

    for (Actor* actor = play->actorCtx.actorLists[ACTORCAT_ENEMY].head; actor != nullptr;) {
        Actor* next = actor->next;
        int16_t variant = 0;
        const EnemySyncAdapter* adapter = FindEnemyAdapter(actor, &variant);
        if (adapter != nullptr && adapter->family != EnemySyncFamily::Tektite &&
            (actor->room == mRoom || actor->room == -1)) {
            if (adapter->family == EnemySyncFamily::DekuBaba) {
                if (actor->parent == nullptr) RegisterActor(actor, false, {});
            } else if (adapter->family == EnemySyncFamily::Wolfos) {
                const std::string parentId = actor->parent != nullptr ? GetSpawnerEntityId(actor->parent) : std::string();
                if (!parentId.empty()) {
                    if (IsCurrentAuthority()) RegisterActor(actor, true, parentId);
                } else if (actor->parent == nullptr) {
                    RegisterActor(actor, false, {});
                }
            }
        }
        actor = next;
    }

    for (auto& [entityId, entry] : mEntries) {
        if (entry.dynamicSpawn && entry.actor == nullptr && !entry.latestState.empty() && !entry.removed) {
            if (SpawnDynamicActor(entry, entry.latestState)) ApplyState(entry);
        }
    }

    if (!IsCurrentAuthority() && mSnapshotReceived) {
        for (Actor* child = play->actorCtx.actorLists[ACTORCAT_ENEMY].head; child != nullptr;) {
            Actor* next = child->next;
            if (child->id == ACTOR_EN_WF && child->parent != nullptr &&
                !GetSpawnerEntityId(child->parent).empty() && mActorToEntity.find(child) == mActorToEntity.end()) {
                EnEncount1* parent = reinterpret_cast<EnEncount1*>(child->parent);
                const bool countersAlreadySynchronized =
                    HasAuthoritativeSpawnerCounters(GetSpawnerEntityId(child->parent));
                child->parent = nullptr;
                if (!countersAlreadySynchronized) {
                    if (parent->curNumSpawn > 0) parent->curNumSpawn--;
                    if (parent->totalNumSpawn > 0 && play->sceneNum != SCENE_HYRULE_FIELD) {
                        parent->totalNumSpawn--;
                    }
                }
                Actor_Kill(child);
            }
            child = next;
        }
    }
}

void EnemySyncManager::RegisterCurrentTektite(PlayState* play) {
    if (play == nullptr) return;

    Actor* actor = play->actorCtx.actorLists[ACTORCAT_ENEMY].head;
    while (actor != nullptr) {
        Actor* next = actor->next;
        if (actor->id == ACTOR_EN_TITE && actor->params == TEKTITE_RED &&
            (actor->room == mRoom || actor->room == -1)) {
            if (actor->parent != nullptr) {
                const std::string parentId = GetSpawnerEntityId(actor->parent);
                if (!parentId.empty()) {
                    if (IsCurrentAuthority()) {
                        RegisterTektite(actor, true, parentId);
                    }
                }
            } else {
                RegisterTektite(actor, false, {});
            }
        }
        actor = next;
    }

    for (auto& [entityId, entry] : mEntries) {
        if (entry.family == EnemySyncFamily::Tektite && entry.dynamicSpawn && entry.actor == nullptr &&
            !entry.latestState.empty() && !entry.removed) {
            if (SpawnDynamicTektite(entry, entry.latestState)) ApplyTektiteState(entry);
        }
    }

    // Any extra local child not represented by the authority's snapshot was
    // spawned by a follower's independent random spawner roll. Remove it.
    if (!IsCurrentAuthority() && mSnapshotReceived) {
        Actor* child = play->actorCtx.actorLists[ACTORCAT_ENEMY].head;
        while (child != nullptr) {
            Actor* next = child->next;
            if (child->id == ACTOR_EN_TITE && child->params == TEKTITE_RED && child->parent != nullptr &&
                !GetSpawnerEntityId(child->parent).empty() && mActorToEntity.find(child) == mActorToEntity.end()) {
                EnEncount1* parent = reinterpret_cast<EnEncount1*>(child->parent);
                const bool countersAlreadySynchronized =
                    HasAuthoritativeSpawnerCounters(GetSpawnerEntityId(child->parent));
                child->parent = nullptr;
                if (!countersAlreadySynchronized) {
                    if (parent->curNumSpawn > 0) parent->curNumSpawn--;
                    if (parent->totalNumSpawn > 0) parent->totalNumSpawn--;
                }
                Actor_Kill(child);
            }
            child = next;
        }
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
    if (mResetRequested.exchange(false, std::memory_order_acq_rel)) Reset();
    if (play == nullptr || Anchor::Instance == nullptr || !Anchor::Instance->isConnected ||
        !Anchor::Instance->IsSaveLoaded() || Anchor::Instance->isPaused) return;

    RefreshArea(play);

    if (mAuthorityClientId == 0 && mAuthorityTerm == 0) {
        const uint32_t candidateAuthority = FindAreaAuthority();
        if (EnemySyncProtocol::ShouldRequestAreaSnapshot(mSnapshotReceived, mSnapshotRequested, false)) {
            RequestAreaSnapshot();
        }

        if (candidateAuthority == 0) {
            mAuthorityElectionStarted = false;
            mInitialElectionSnapshotRetries = 0;
        } else if (!mPeerRequestedAuthority && !mSnapshotReceived) {
            if (!mAuthorityElectionStarted) {
                mAuthorityElectionStarted = true;
                mAuthorityElectionStartFrame = play->gameplayFrames;
                mInitialElectionSnapshotRetries = 0;
            } else {
                const uint32_t elapsedFrames = play->gameplayFrames - mAuthorityElectionStartFrame;
                if (EnemySyncProtocol::ShouldRetryAreaSnapshotBeforeInitialElection(
                        mSnapshotReceived, mSnapshotRequested, mPeerRequestedAuthority,
                        mInitialElectionSnapshotRetries,
                        EnemySyncProtocol::kInitialAuthoritySnapshotRetries, elapsedFrames,
                        EnemySyncProtocol::kAuthorityDiscoveryFrames)) {
                    // The first request may have reached the server before the
                    // returning peer's area metadata was current. Retry once
                    // before promoting this client and fencing the existing authority.
                    mSnapshotRequested = false;
                    RequestAreaSnapshot();
                    ++mInitialElectionSnapshotRetries;
                    mAuthorityElectionStartFrame = play->gameplayFrames;
                } else if (elapsedFrames >= EnemySyncProtocol::kAuthorityDiscoveryFrames) {
                    mAuthorityClientId = candidateAuthority;
                    mAuthorityTerm = 1;
                    if (candidateAuthority == Anchor::Instance->ownClientId && mAreaEpoch == 0) {
                        ++mEpochCounter;
                        mAreaEpoch = (static_cast<uint64_t>(Anchor::Instance->ownClientId) << 32) | mEpochCounter;
                    }
                }
            }
        }
    } else {
        const bool currentAuthorityAvailable =
            mAuthorityClientId == Anchor::Instance->ownClientId
                ? IsSimulationCandidate(Anchor::Instance->ownClientId)
                : IsSimulationCandidate(mAuthorityClientId);
        if (!currentAuthorityAvailable) {
            const uint32_t nextAuthority = FindNextAuthority();
            if (nextAuthority == Anchor::Instance->ownClientId) BeginAuthorityTakeover(play);
        } else if (mAuthorityClientId == 0 && FindNextAuthority() == Anchor::Instance->ownClientId) {
            BeginAuthorityTakeover(play);
        }
    }

    if (mAuthorityClientId == 0 && mAuthorityTerm != 0 &&
        FindNextAuthority() == Anchor::Instance->ownClientId) BeginAuthorityTakeover(play);

    if (IsCurrentAuthority() && mAreaEpoch == 0) {
        ++mEpochCounter;
        mAreaEpoch = (static_cast<uint64_t>(Anchor::Instance->ownClientId) << 32) | mEpochCounter;
    }

    RegisterCurrentEnemies(play);

    if (IsCurrentAuthority()) {
        for (auto& [entityId, entry] : mEntries) entry.epoch = mAreaEpoch;
    } else if (!mSnapshotReceived) {
        const uint32_t elapsed = play->gameplayFrames - mSnapshotRequestFrame;
        if (!mSnapshotRequested || elapsed >= EnemySyncProtocol::kAuthorityDiscoveryFrames) {
            mSnapshotRequested = false;
            RequestAreaSnapshot();
        }
    }

    for (auto& [entityId, entry] : mEntries) RetryPendingDamageRequests(entry, play->gameplayFrames);
}

void EnemySyncManager::OnSceneSpawnActors() {
    if (gPlayState != nullptr) Update(gPlayState);
}

json EnemySyncManager::BuildCommonState(const Entry& entry) const {
    if (entry.actor == nullptr) {
        json state = entry.latestState.is_object() ? entry.latestState : json::object();
        state["entityId"] = entry.entityId;
        state["family"] = static_cast<uint8_t>(entry.family);
        state["variant"] = entry.variant;
        state["epoch"] = mAreaEpoch;
        state["sequence"] = entry.sequence;
        state["defeated"] = entry.defeated;
        state["removed"] = entry.removed;
        state["dynamicSpawn"] = entry.dynamicSpawn;
        state["parentEntityId"] = entry.parentEntityId;
        return state;
    }

    const Actor* actor = entry.actor;
    json state;
    state["entityId"] = entry.entityId;
    state["family"] = static_cast<uint8_t>(entry.family);
    state["variant"] = entry.variant;
    state["epoch"] = mAreaEpoch;
    state["sequence"] = entry.sequence;
    state["defeated"] = entry.defeated;
    state["removed"] = entry.removed;
    state["dynamicSpawn"] = entry.dynamicSpawn;
    state["parentEntityId"] = entry.parentEntityId;
    state["health"] = actor->colChkInfo.health;
    state["worldPos"] = WriteVec3f(actor->world.pos);
    state["worldRot"] = WriteVec3s(actor->world.rot);
    state["shapeRot"] = WriteVec3s(actor->shape.rot);
    state["homePos"] = WriteVec3f(actor->home.pos);
    state["homeRot"] = WriteVec3s(actor->home.rot);
    state["velocity"] = WriteVec3f(actor->velocity);
    state["scale"] = WriteVec3f(actor->scale);
    state["speedXZ"] = actor->speedXZ;
    state["gravity"] = actor->gravity;
    state["shapeYOffset"] = actor->shape.yOffset;
    state["yawTowardsPlayer"] = actor->yawTowardsPlayer;
    state["colorFilterTimer"] = actor->colorFilterTimer;
    state["colorFilterParams"] = actor->colorFilterParams;

    json outcomes = json::object();
    for (const auto& [requestId, accepted] : entry.seenRequests) outcomes[requestId] = accepted;
    state["requestOutcomes"] = std::move(outcomes);

    if (entry.dynamicSpawn && !entry.parentEntityId.empty() && gPlayState != nullptr) {
        for (Actor* spawner = gPlayState->actorCtx.actorLists[ACTORCAT_PROP].head; spawner != nullptr;
             spawner = spawner->next) {
            if (GetSpawnerEntityId(spawner) != entry.parentEntityId) continue;
            const EnEncount1* parent = reinterpret_cast<const EnEncount1*>(spawner);
            state["spawnerCurNumSpawn"] = parent->curNumSpawn;
            state["spawnerTotalNumSpawn"] = parent->totalNumSpawn;
            state["spawnerFieldSpawnTimer"] = parent->fieldSpawnTimer;
            break;
        }
    }
    return state;
}

json EnemySyncManager::BuildState(const Entry& entry) const {
    if (entry.family == EnemySyncFamily::Tektite) return BuildTektiteState(entry);

    json state = BuildCommonState(entry);
    if (entry.actor == nullptr) return state;
    const EnemySyncAdapter* adapter = FindEnemyAdapter(entry.family);
    if (adapter == nullptr || adapter->captureState == nullptr) return state;
    json actorState = adapter->captureState(entry.actor);
    if (actorState.is_object()) {
        for (auto it = actorState.begin(); it != actorState.end(); ++it) state[it.key()] = it.value();
    }
    return state;
}

bool EnemySyncManager::ApplyCommonState(Entry& entry, const json& state) {
    if (entry.actor == nullptr || !state.is_object() ||
        state.value("entityId", std::string()) != entry.entityId ||
        state.value("epoch", static_cast<uint64_t>(0)) != mAreaEpoch || entry.localDeathStarted) {
        return false;
    }

    EnemySyncProtocol::ApplyLifecycle(state.value("defeated", false), state.value("removed", false),
                                      entry.defeated, entry.removed);
    entry.dynamicSpawn = state.value("dynamicSpawn", entry.dynamicSpawn);
    entry.parentEntityId = state.value("parentEntityId", entry.parentEntityId);
    entry.variant = state.value("variant", entry.variant);

    if (entry.removed) {
        Actor* removedActor = entry.actor;
        Actor_Kill(removedActor);
        mActorToEntity.erase(removedActor);
        ObjectExtension::GetInstance().Remove<EnemySyncActorData>(removedActor);
        entry.actor = nullptr;
        return false;
    }

    if (state.contains("worldPos") && !ReadVec3f(state["worldPos"], &entry.actor->world.pos)) return false;
    if (state.contains("worldRot")) ReadVec3s(state["worldRot"], &entry.actor->world.rot);
    if (state.contains("shapeRot")) ReadVec3s(state["shapeRot"], &entry.actor->shape.rot);
    if (state.contains("homePos")) ReadVec3f(state["homePos"], &entry.actor->home.pos);
    if (state.contains("homeRot")) ReadVec3s(state["homeRot"], &entry.actor->home.rot);
    if (state.contains("velocity")) ReadVec3f(state["velocity"], &entry.actor->velocity);
    if (state.contains("scale")) ReadVec3f(state["scale"], &entry.actor->scale);
    entry.actor->colChkInfo.health = state.value("health", entry.actor->colChkInfo.health);
    entry.actor->speedXZ = state.value("speedXZ", entry.actor->speedXZ);
    entry.actor->gravity = state.value("gravity", entry.actor->gravity);
    entry.actor->shape.yOffset = state.value("shapeYOffset", entry.actor->shape.yOffset);
    entry.actor->yawTowardsPlayer = state.value("yawTowardsPlayer", entry.actor->yawTowardsPlayer);
    entry.actor->colorFilterTimer = state.value("colorFilterTimer", entry.actor->colorFilterTimer);
    entry.actor->colorFilterParams = state.value("colorFilterParams", entry.actor->colorFilterParams);

    if (state.contains("requestOutcomes") && state["requestOutcomes"].is_object()) {
        for (auto it = state["requestOutcomes"].begin(); it != state["requestOutcomes"].end(); ++it) {
            if (it.value().is_boolean()) entry.seenRequests[it.key()] = it.value().get<bool>();
        }
    }

    if (entry.dynamicSpawn && !entry.parentEntityId.empty() && gPlayState != nullptr) {
        for (Actor* spawner = gPlayState->actorCtx.actorLists[ACTORCAT_PROP].head; spawner != nullptr;
             spawner = spawner->next) {
            if (GetSpawnerEntityId(spawner) != entry.parentEntityId) continue;
            EnEncount1* parent = reinterpret_cast<EnEncount1*>(spawner);
            parent->curNumSpawn = state.value("spawnerCurNumSpawn", parent->curNumSpawn);
            parent->totalNumSpawn = state.value("spawnerTotalNumSpawn", parent->totalNumSpawn);
            parent->fieldSpawnTimer = state.value("spawnerFieldSpawnTimer", parent->fieldSpawnTimer);
            break;
        }
    }
    return true;
}

void EnemySyncManager::ApplyState(Entry& entry) {
    if (entry.family == EnemySyncFamily::Tektite) {
        ApplyTektiteState(entry);
        return;
    }
    if (entry.actor == nullptr || entry.localDeathStarted) return;
    const json& state = entry.latestState;
    if (!ApplyCommonState(entry, state)) return;

    const EnemySyncAdapter* adapter = FindEnemyAdapter(entry.family);
    // Followers keep the authoritative pose frozen during combat, but when a
    // defeat arrives they must rebuild the local animation updater before their
    // native death action is allowed to continue.
    const bool rebuildUpdateFunc = IsCurrentAuthority() || entry.defeated;
    if (adapter == nullptr || adapter->applyState == nullptr ||
        !adapter->applyState(entry.actor, state, rebuildUpdateFunc)) {
        return;
    }
    if (entry.defeated) entry.localDeathStarted = true;
}

json EnemySyncManager::BuildTektiteState(const Entry& entry) const {
    json state;
    if (entry.actor == nullptr) {
        state = entry.latestState;
        if (!state.is_object() || state.empty()) {
            return json::object();
        }
        state["entityId"] = entry.entityId;
        state["family"] = static_cast<uint8_t>(EnemySyncFamily::Tektite);
        state["variant"] = TEKTITE_RED;
        state["epoch"] = entry.epoch;
        state["sequence"] = entry.sequence;
        state["defeated"] = entry.defeated;
        state["removed"] = entry.removed;
        return state;
    }

    const EnTite* tektite = reinterpret_cast<const EnTite*>(entry.actor);
    state["entityId"] = entry.entityId;
    state["family"] = static_cast<uint8_t>(EnemySyncFamily::Tektite);
    state["variant"] = TEKTITE_RED;
    state["epoch"] = entry.epoch;
    state["sequence"] = entry.sequence;
    state["defeated"] = entry.defeated;
    state["removed"] = entry.removed;
    state["health"] = entry.actor->colChkInfo.health;
    state["worldPos"] = WriteVec3f(entry.actor->world.pos);
    state["worldRot"] = WriteVec3s(entry.actor->world.rot);
    state["shapeRot"] = WriteVec3s(entry.actor->shape.rot);
    state["homePos"] = WriteVec3f(entry.actor->home.pos);
    state["homeRot"] = WriteVec3s(entry.actor->home.rot);
    state["velocity"] = WriteVec3f(entry.actor->velocity);
    state["scale"] = WriteVec3f(entry.actor->scale);
    state["yawTowardsPlayer"] = entry.actor->yawTowardsPlayer;
    state["speedXZ"] = entry.actor->speedXZ;
    state["gravity"] = entry.actor->gravity;
    state["shapeYOffset"] = entry.actor->shape.yOffset;
    state["colorFilterTimer"] = entry.actor->colorFilterTimer;
    state["colorFilterParams"] = entry.actor->colorFilterParams;
    state["action"] = tektite->action;
    state["actionFuncId"] = EnTite_GetNetworkActionId(entry.actor);
    state["animationId"] = EnTite_GetNetworkAnimationId(entry.actor);
    state["animationMode"] = tektite->skelAnime.mode;
    state["animationStartFrame"] = tektite->skelAnime.startFrame;
    state["animationEndFrame"] = tektite->skelAnime.endFrame;
    state["animationCurFrame"] = tektite->skelAnime.curFrame;
    state["animationPlaySpeed"] = tektite->skelAnime.playSpeed;
    state["animationMorphWeight"] = tektite->skelAnime.morphWeight;
    state["animationMorphRate"] = tektite->skelAnime.morphRate;
    state["animationMovementFlags"] = tektite->skelAnime.movementFlags;
    state["animationPrevRot"] = tektite->skelAnime.prevRot;
    state["animationPrevTransl"] = WriteVec3s(tektite->skelAnime.prevTransl);
    state["animationBaseTransl"] = WriteVec3s(tektite->skelAnime.baseTransl);
    state["dynamicSpawn"] = entry.dynamicSpawn;
    state["parentEntityId"] = entry.parentEntityId;
    state["params"] = entry.actor->params;
    if (entry.dynamicSpawn && !entry.parentEntityId.empty() && gPlayState != nullptr) {
        Actor* parent = gPlayState->actorCtx.actorLists[ACTORCAT_PROP].head;
        while (parent != nullptr) {
            if (GetSpawnerEntityId(parent) == entry.parentEntityId) {
                const EnEncount1* spawner = reinterpret_cast<const EnEncount1*>(parent);
                state["spawnerCurNumSpawn"] = spawner->curNumSpawn;
                state["spawnerTotalNumSpawn"] = spawner->totalNumSpawn;
                break;
            }
            parent = parent->next;
        }
    }
    state["requestOutcomes"] = json::object();
    for (const auto& [requestId, accepted] : entry.seenRequests) {
        state["requestOutcomes"][requestId] = accepted;
    }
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

    entry.dynamicSpawn = state.value("dynamicSpawn", entry.dynamicSpawn);
    entry.parentEntityId = state.value("parentEntityId", entry.parentEntityId);
    if (state.contains("requestOutcomes") && state["requestOutcomes"].is_object()) {
        for (auto it = state["requestOutcomes"].begin(); it != state["requestOutcomes"].end(); ++it) {
            if (it.value().is_boolean()) entry.seenRequests[it.key()] = it.value().get<bool>();
        }
    }

    if (entry.dynamicSpawn && !entry.parentEntityId.empty() && gPlayState != nullptr) {
        Actor* parent = gPlayState->actorCtx.actorLists[ACTORCAT_PROP].head;
        while (parent != nullptr) {
            if (GetSpawnerEntityId(parent) == entry.parentEntityId) {
                EnEncount1* spawner = reinterpret_cast<EnEncount1*>(parent);
                spawner->curNumSpawn = state.value("spawnerCurNumSpawn", spawner->curNumSpawn);
                spawner->totalNumSpawn = state.value("spawnerTotalNumSpawn", spawner->totalNumSpawn);
                break;
            }
            parent = parent->next;
        }
    }

    if (state.contains("actionFuncId") && state.contains("animationId")) {
        Vec3s previousTranslation = tektite->skelAnime.prevTransl;
        Vec3s baseTranslation = tektite->skelAnime.baseTransl;
        if (state.contains("animationPrevTransl")) ReadVec3s(state["animationPrevTransl"], &previousTranslation);
        if (state.contains("animationBaseTransl")) ReadVec3s(state["animationBaseTransl"], &baseTranslation);
        EnTite_ApplyNetworkAIState(entry.actor, state.value("actionFuncId", -1), state.value("animationId", -1),
                                   state.value("animationMode", static_cast<uint8_t>(ANIMMODE_LOOP)),
                                   state.value("animationStartFrame", 0.0f), state.value("animationEndFrame", 0.0f),
                                   state.value("animationCurFrame", 0.0f), state.value("animationPlaySpeed", 1.0f),
                                   state.value("animationMorphWeight", 0.0f), state.value("animationMorphRate", 0.0f),
                                   state.value("animationMovementFlags", static_cast<uint8_t>(0)),
                                   state.value("animationPrevRot", static_cast<int16_t>(0)), &previousTranslation,
                                   &baseTranslation, IsCurrentAuthority());
    }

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

    json state = BuildState(entry);
    state.erase("ackRequestId");
    state.erase("ackAccepted");
    state["entityId"] = entry.entityId;
    state["requestOutcomes"] = json::object();
    for (const auto& [requestId, accepted] : entry.seenRequests) state["requestOutcomes"][requestId] = accepted;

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
    payload["authorityTerm"] = mAuthorityTerm;
    payload["dynamicEntityHighWater"] = mNextDynamicEntityId;
    payload["epoch"] = mAreaEpoch;
    payload["state"] = std::move(state);
    payload["quiet"] = true;
    Anchor::Instance->SendJsonToRemote(payload);
}

void EnemySyncManager::SendAreaSnapshot(uint32_t targetClientId) {
    if (Anchor::Instance == nullptr || !IsCurrentAuthority()) return;

    json records = json::array();
    uint64_t highWater = 0;
    for (auto& [entityId, entry] : mEntries) {
        entry.epoch = mAreaEpoch;
        if (entry.actor != nullptr && !entry.removed && entry.actor->colChkInfo.health == 0) entry.defeated = true;
        json state = BuildState(entry);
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

    json basePayload;
    basePayload["type"] = Anchor::ENEMY_STATE_SNAPSHOT;
    basePayload["scene"] = mScene;
    basePayload["room"] = mRoom;
    basePayload["authorityClientId"] = Anchor::Instance->ownClientId;
    basePayload["authorityTerm"] = mAuthorityTerm;
    basePayload["epoch"] = mAreaEpoch;
    basePayload["highWater"] = highWater;
    basePayload["dynamicEntityHighWater"] = mNextDynamicEntityId;
    basePayload["takeover"] = mTakeoverSnapshotPending;
    basePayload["records"] = std::move(records);
    basePayload["quiet"] = true;

    auto sendTo = [&](uint32_t clientId) {
        json payload = basePayload;
        payload["targetClientId"] = clientId;
        Anchor::Instance->SendJsonToRemote(std::move(payload));
    };

    if (targetClientId != 0) {
        sendTo(targetClientId);
    } else {
        for (const auto& [clientId, client] : Anchor::Instance->clients) {
            if (clientId != Anchor::Instance->ownClientId && client.online && client.isSaveLoaded &&
                client.teamId == TeamId() && client.sceneNum == mScene && client.curRoomNum == mRoom) {
                sendTo(clientId);
            }
        }
    }
    mTakeoverSnapshotPending = false;
}


void EnemySyncManager::ApplySnapshot(const json& payload) {
    if (!payload.is_object()) return;
    const uint32_t senderId = payload.value("clientId", static_cast<uint32_t>(0));
    const uint32_t claimedAuthority = payload.value("authorityClientId", static_cast<uint32_t>(0));
    const uint64_t incomingTerm = payload.value("authorityTerm", static_cast<uint64_t>(0));
    const uint64_t snapshotEpoch = payload.value("epoch", static_cast<uint64_t>(0));
    const bool takeover = payload.value("takeover", false);

    if (payload.value("scene", static_cast<int16_t>(-1)) != mScene ||
        payload.value("room", static_cast<int8_t>(-1)) != mRoom || senderId == 0 ||
        claimedAuthority != senderId || !IsAreaMember(senderId) || incomingTerm == 0 || snapshotEpoch == 0 ||
        !payload.contains("records") || !payload["records"].is_array()) {
        return;
    }

    const bool initialAuthority = mAuthorityClientId == 0 && mAuthorityTerm == 0 &&
                                  EnemySyncProtocol::CanAcceptAuthorityTerm(incomingTerm, mAuthorityTerm, true, false);
    const bool sameAuthority = senderId == mAuthorityClientId && incomingTerm == mAuthorityTerm;
    const bool validTakeover = takeover && snapshotEpoch == mAreaEpoch &&
                               EnemySyncProtocol::CanAcceptAuthorityTerm(incomingTerm, mAuthorityTerm, false, true) &&
                               IsSimulationCandidate(senderId);
    if (!initialAuthority && !sameAuthority && !validTakeover) return;
    if (mAreaEpoch != 0 && snapshotEpoch != mAreaEpoch && !initialAuthority) return;

    mAuthorityClientId = senderId;
    mAuthorityTerm = incomingTerm;
    mAuthorityElectionStarted = false;
    mPeerRequestedAuthority = false;
    mSnapshotRequested = true;
    mSnapshotReceived = true;
    mNextDynamicEntityId = std::max(mNextDynamicEntityId,
                                    payload.value("dynamicEntityHighWater", static_cast<uint64_t>(0)));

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
        mAreaEpoch = snapshotEpoch;
    }

    for (const auto& state : payload["records"]) {
        if (!state.is_object()) continue;
        const std::string entityId = state.value("entityId", std::string());
        if (entityId.empty() || state.value("epoch", static_cast<uint64_t>(0)) != mAreaEpoch) continue;

        Entry& entry = mEntries[entityId];
        entry.entityId = entityId;
        if (entry.epoch != mAreaEpoch) {
            entry.sequence = 0;
            entry.epoch = mAreaEpoch;
        }
        const uint8_t familyValue = state.value("family", static_cast<uint8_t>(EnemySyncFamily::Tektite));
        const int16_t defaultVariant = familyValue == static_cast<uint8_t>(EnemySyncFamily::Tektite)
            ? TEKTITE_RED : entry.variant;
        const int16_t variant = state.value("variant", defaultVariant);
        if (!EnemySyncProtocol::IsSupportedEnemyVariant(familyValue, variant)) continue;

        const uint64_t sequence = state.value("sequence", static_cast<uint64_t>(0));
        if (!EnemySyncProtocol::ApplySnapshotSequence(mAreaEpoch, sequence, entry.epoch, entry.sequence)) continue;

        entry.family = static_cast<EnemySyncFamily>(familyValue);
        entry.variant = variant;
        entry.dynamicSpawn = state.value("dynamicSpawn", entry.dynamicSpawn);
        entry.parentEntityId = state.value("parentEntityId", entry.parentEntityId);
        entry.latestState = state;
        EnemySyncProtocol::ApplyLifecycle(state.value("defeated", false), state.value("removed", false),
                                          entry.defeated, entry.removed);
        if (entry.dynamicSpawn && entry.actor == nullptr && !entry.removed) SpawnDynamicActor(entry, state);
        ApplyState(entry);

        // Existing pending hits are retried against the newly elected term.
        for (auto& [requestId, pending] : entry.pendingRequests) {
            pending.payload["authorityTerm"] = mAuthorityTerm;
        }
    }

    if (gPlayState != nullptr) RegisterCurrentEnemies(gPlayState);
}


void EnemySyncManager::ApplyUpdate(const json& payload) {
    if (!payload.is_object() || payload.value("scene", static_cast<int16_t>(-1)) != mScene ||
        payload.value("room", static_cast<int8_t>(-1)) != mRoom ||
        payload.value("authorityClientId", static_cast<uint32_t>(0)) != mAuthorityClientId ||
        payload.value("authorityTerm", static_cast<uint64_t>(0)) != mAuthorityTerm ||
        payload.value("epoch", static_cast<uint64_t>(0)) != mAreaEpoch || !payload.contains("state")) {
        return;
    }

    mNextDynamicEntityId = std::max(mNextDynamicEntityId,
                                    payload.value("dynamicEntityHighWater", static_cast<uint64_t>(0)));
    const json& state = payload["state"];
    if (!state.is_object()) return;
    if (state.value("epoch", static_cast<uint64_t>(0)) != mAreaEpoch) return;
    const std::string entityId = state.value("entityId", std::string());
    if (entityId.empty()) {
        return;
    }

    Entry& entry = mEntries[entityId];
    entry.entityId = entityId;
    const uint8_t familyValue = state.value("family", static_cast<uint8_t>(EnemySyncFamily::Tektite));
    const int16_t defaultVariant = familyValue == static_cast<uint8_t>(EnemySyncFamily::Tektite)
        ? TEKTITE_RED : entry.variant;
    const int16_t variant = state.value("variant", defaultVariant);
    if (!EnemySyncProtocol::IsSupportedEnemyVariant(familyValue, variant)) return;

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

    entry.family = static_cast<EnemySyncFamily>(familyValue);
    entry.variant = variant;
    entry.dynamicSpawn = state.value("dynamicSpawn", entry.dynamicSpawn);
    entry.parentEntityId = state.value("parentEntityId", entry.parentEntityId);
    const std::string ackRequestId = state.value("ackRequestId", std::string());
    if (!ackRequestId.empty()) entry.pendingRequests.erase(ackRequestId);

    entry.latestState = state;
    if (state.contains("requestOutcomes") && state["requestOutcomes"].is_object()) {
        for (auto it = state["requestOutcomes"].begin(); it != state["requestOutcomes"].end(); ++it) {
            if (it.value().is_boolean()) entry.seenRequests[it.key()] = it.value().get<bool>();
        }
    }
    mSnapshotReceived = true;
    EnemySyncProtocol::ApplyLifecycle(state.value("defeated", false), state.value("removed", false),
                                      entry.defeated, entry.removed);
    if (entry.dynamicSpawn && entry.actor == nullptr && !entry.removed) SpawnDynamicActor(entry, state);
    if (entry.actor == nullptr && gPlayState != nullptr) RegisterCurrentEnemies(gPlayState);
    ApplyState(entry);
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
    if (!payload.is_object() || !IsCurrentAuthority() || gPlayState == nullptr) return;

    auto integerInRange = [](const json& object, const char* key, int64_t minimum, int64_t maximum,
                             bool required) {
        const auto it = object.find(key);
        if (it == object.end()) return !required;
        if (!it->is_number_integer()) return false;
        if (it->is_number_unsigned()) {
            const uint64_t value = it->get<uint64_t>();
            return minimum >= 0 && value <= static_cast<uint64_t>(maximum);
        }
        const int64_t value = it->get<int64_t>();
        return value >= minimum && value <= maximum;
    };
    auto stringField = [](const json& object, const char* key) {
        const auto it = object.find(key);
        return it != object.end() && it->is_string();
    };

    // Reject malformed values before nlohmann::json::value() performs typed reads.
    if (!integerInRange(payload, "clientId", 1, std::numeric_limits<uint32_t>::max(), true) ||
        !integerInRange(payload, "scene", std::numeric_limits<int16_t>::min(),
                        std::numeric_limits<int16_t>::max(), true) ||
        !integerInRange(payload, "room", std::numeric_limits<int8_t>::min(),
                        std::numeric_limits<int8_t>::max(), true) ||
        !integerInRange(payload, "epoch", 1, std::numeric_limits<int64_t>::max(), true) ||
        !integerInRange(payload, "authorityTerm", 1, std::numeric_limits<int64_t>::max(), true) ||
        !stringField(payload, "entityId") || !stringField(payload, "requestId") ||
        !integerInRange(payload, "family", 1, 3, true) ||
        !integerInRange(payload, "variant", std::numeric_limits<int16_t>::min(),
                        std::numeric_limits<int16_t>::max(), true) ||
        !integerInRange(payload, "damage", 0, 8, true) ||
        !integerInRange(payload, "damageEffect", 0, 255, true) ||
        !payload.contains("hitContext") || !payload["hitContext"].is_object()) {
        return;
    }

    const uint32_t senderId = payload.value("clientId", static_cast<uint32_t>(0));
    if (senderId == 0 || senderId == Anchor::Instance->ownClientId || !IsSimulationCandidate(senderId) ||
        payload.value("scene", static_cast<int16_t>(-1)) != mScene ||
        payload.value("room", static_cast<int8_t>(-1)) != mRoom ||
        payload.value("epoch", static_cast<uint64_t>(0)) != mAreaEpoch ||
        payload.value("authorityTerm", static_cast<uint64_t>(0)) != mAuthorityTerm) {
        return;
    }

    const std::string entityId = payload.value("entityId", std::string());
    const std::string requestId = payload.value("requestId", std::string());
    if (entityId.empty() || entityId.size() > 160 || requestId.empty() || requestId.size() > 128) return;

    const uint8_t familyValue = payload.value("family", static_cast<uint8_t>(EnemySyncFamily::Tektite));
    const int16_t variant = payload.value("variant", static_cast<int16_t>(0));
    const int damage = payload.value("damage", 0);
    const int effect = payload.value("damageEffect", -1);
    const json& hitContext = payload["hitContext"];

    if (!EnemySyncProtocol::IsSupportedEnemyVariant(familyValue, variant)) return;
    if (familyValue == static_cast<uint8_t>(EnemySyncFamily::DekuBaba) &&
        !integerInRange(hitContext, "dropFlag", 0, 255, true)) return;
    if (familyValue == static_cast<uint8_t>(EnemySyncFamily::Wolfos)) {
        if (!integerInRange(hitContext, "hitYaw", std::numeric_limits<int16_t>::min(),
                            std::numeric_limits<int16_t>::max(), true)) return;
        const auto boolField = [&](const char* key) {
            const auto it = hitContext.find(key);
            return it != hitContext.end() && it->is_boolean();
        };
        if (!boolField("bodyHit") || !boolField("tailHit") || !boolField("attackBounced") ||
            !integerInRange(hitContext, "dropFlag", 0, 255,
                            hitContext.value("bodyHit", false) || hitContext.value("tailHit", false)) ||
            (!hitContext.value("bodyHit", false) && !hitContext.value("tailHit", false) &&
             !hitContext.value("attackBounced", false))) {
            return;
        }
    }

    auto it = mEntries.find(entityId);
    if (it == mEntries.end()) return;

    Entry& entry = it->second;
    bool previousAccepted = false;
    if (EnemySyncProtocol::TryGetRequestOutcome(entry.seenRequests, requestId, previousAccepted)) {
        SendStateUpdate(entry, requestId, previousAccepted);
        return;
    }

    const EnemySyncAdapter* adapter = FindEnemyAdapter(entry.family);
    if (entry.defeated || entry.removed || entry.epoch != mAreaEpoch || entry.actor == nullptr ||
        familyValue != static_cast<uint8_t>(entry.family) || variant != entry.variant || adapter == nullptr ||
        adapter->applyDamage == nullptr) {
        RememberRequest(entry, requestId, false);
        SendStateUpdate(entry, requestId, false);
        return;
    }

    const bool accepted = adapter->applyDamage(entry.actor, gPlayState, payload);
    RememberRequest(entry, requestId, accepted);

    if (accepted && entry.actor->colChkInfo.health == 0) entry.defeated = true;
    SendStateUpdate(entry, requestId, accepted);
}

void EnemySyncManager::HandlePacket(const std::string& type, const json& payload) {
    if (!payload.is_object()) return;
    const uint32_t senderId = payload.value("clientId", static_cast<uint32_t>(0));

    if (type == Anchor::ENEMY_STATE_REQUEST) {
        if (Anchor::Instance == nullptr || senderId == 0 || senderId == Anchor::Instance->ownClientId ||
            payload.value("scene", static_cast<int16_t>(-1)) != mScene ||
            payload.value("room", static_cast<int8_t>(-1)) != mRoom || !IsAreaMember(senderId)) {
            return;
        }

        // If both players entered simultaneously, use client ID only to break the
        // initial no-authority tie. Once an authority exists, this path never replaces it.
        if (mAuthorityClientId == 0) {
            mPeerRequestedAuthority = true;
        }
        if (mAuthorityClientId == 0 && mAuthorityTerm == 0 && Anchor::Instance != nullptr &&
            !Anchor::Instance->isPaused &&
            EnemySyncProtocol::ShouldWinInitialAuthorityTie(Anchor::Instance->ownClientId, senderId)) {
            mAuthorityClientId = Anchor::Instance->ownClientId;
            mAuthorityTerm = 1;
            mAuthorityElectionStarted = false;
            mPeerRequestedAuthority = false;
            if (mAreaEpoch == 0) {
                ++mEpochCounter;
                mAreaEpoch = (static_cast<uint64_t>(Anchor::Instance->ownClientId) << 32) | mEpochCounter;
            }
            if (gPlayState != nullptr) {
                RegisterCurrentEnemies(gPlayState);
            }
        }

        if (!IsCurrentAuthority()) return;
        RegisterCurrentEnemies(gPlayState);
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

void EnemySyncManager::SendDamageRequest(Entry& entry, Actor* actor, const json& hitContext) {
    if (Anchor::Instance == nullptr || !Anchor::Instance->isConnected || actor == nullptr || entry.epoch == 0 ||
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
    payload["authorityTerm"] = mAuthorityTerm;
    payload["entityId"] = entry.entityId;
    payload["requestId"] = requestId;
    payload["family"] = static_cast<uint8_t>(entry.family);
    payload["variant"] = entry.variant;
    payload["damage"] = actor->colChkInfo.damage;
    payload["damageEffect"] = actor->colChkInfo.damageEffect;
    payload["hitContext"] = hitContext.is_object() ? hitContext : json::object();
    payload["quiet"] = true;

    PendingDamageRequest pending;
    pending.payload = payload;
    pending.lastSentFrame = gPlayState != nullptr ? gPlayState->gameplayFrames : 0;
    pending.attempts = 1;
    entry.pendingRequests.emplace(requestId, std::move(pending));
    Anchor::Instance->SendJsonToRemote(payload);
}

bool EnemySyncManager::PrepareAITarget(Actor* actor, PlayState* play) {
    if (actor == nullptr || play == nullptr || Anchor::Instance == nullptr || !IsCurrentAuthority()) {
        mSelectedTargetPlayer = play != nullptr ? GET_PLAYER(play) : nullptr;
        return false;
    }

    const auto actorIt = mActorToEntity.find(actor);
    if (actorIt == mActorToEntity.end()) {
        mSelectedTargetPlayer = GET_PLAYER(play);
        return false;
    }
    auto entryIt = mEntries.find(actorIt->second);
    if (entryIt == mEntries.end()) {
        mSelectedTargetPlayer = GET_PLAYER(play);
        return false;
    }

    Player* localPlayer = GET_PLAYER(play);
    if (localPlayer == nullptr) {
        mSelectedTargetPlayer = nullptr;
        mSelectedTargetClientId = 0;
        return false;
    }

    std::vector<EnemySyncProtocol::TargetCandidate> candidates;
    std::unordered_map<uint32_t, Player*> targetPlayers;
    std::unordered_map<uint32_t, Vec3f> targetPositions;

    auto addCandidate = [&](uint32_t clientId, Player* target, const Vec3f& position) {
        if (clientId == 0 || target == nullptr || !std::isfinite(position.x) || !std::isfinite(position.y) ||
            !std::isfinite(position.z)) {
            return;
        }

        const Vec3f& selectionOrigin = entryIt->second.family == EnemySyncFamily::DekuBaba
                                               ? actor->home.pos
                                               : actor->world.pos;
        const f32 dx = position.x - selectionOrigin.x;
        const f32 dy = position.y - selectionOrigin.y;
        const f32 dz = position.z - selectionOrigin.z;
        const f32 distanceSquared = (dx * dx) + (dy * dy) + (dz * dz);
        if (!std::isfinite(distanceSquared)) return;

        candidates.push_back({ clientId, distanceSquared });
        targetPlayers.emplace(clientId, target);
        targetPositions.emplace(clientId, position);
    };

    const uint32_t ownClientId = Anchor::Instance->ownClientId;
    if ((localPlayer->stateFlags1 & PLAYER_STATE1_DEAD) == 0) {
        addCandidate(ownClientId, localPlayer, localPlayer->actor.world.pos);
    }

    bool hasRemotePlayerInArea = false;
    for (const auto& [clientId, client] : Anchor::Instance->clients) {
        if (clientId == ownClientId || !IsSimulationCandidate(clientId) || client.player == nullptr ||
            client.player->actor.update == nullptr || (client.stateFlags1 & PLAYER_STATE1_DEAD) != 0) {
            continue;
        }

        addCandidate(clientId, client.player, client.posRot.pos);
        hasRemotePlayerInArea = true;
    }

    // With no remote participant, retain native local-player metrics and behavior.
    if (!hasRemotePlayerInArea) {
        mSelectedTargetClientId = ownClientId;
        mSelectedTargetPlayer = localPlayer;
        entryIt->second.selectedTargetClientId = ownClientId;
        return false;
    }

    const bool retainDekuBabaTarget =
        entryIt->second.family == EnemySyncFamily::DekuBaba && EnDekubaba_GetNetworkActionId(actor) != 0;
    const uint32_t targetClientId = EnemySyncProtocol::SelectTargetCandidate(
        candidates, entryIt->second.selectedTargetClientId, retainDekuBabaTarget);
    const auto targetIt = targetPositions.find(targetClientId);
    const auto playerIt = targetPlayers.find(targetClientId);
    if (targetClientId == 0 || targetIt == targetPositions.end() || playerIt == targetPlayers.end()) {
        mSelectedTargetClientId = 0;
        mSelectedTargetPlayer = localPlayer;
        entryIt->second.selectedTargetClientId = 0;
        return false;
    }

    mSelectedTargetClientId = targetClientId;
    mSelectedTargetPlayer = playerIt->second;
    entryIt->second.selectedTargetClientId = targetClientId;

    if (targetClientId != ownClientId) {
        Vec3f targetPosition = targetIt->second;
        actor->xzDistToPlayer = Actor_WorldDistXZToPoint(actor, &targetPosition);
        actor->yDistToPlayer = targetPosition.y - actor->world.pos.y;
        actor->xyzDistToPlayerSq = SQ(actor->xzDistToPlayer) + SQ(actor->yDistToPlayer);
        actor->yawTowardsPlayer = Actor_WorldYawTowardPoint(actor, &targetPosition);
    }
    return targetClientId != ownClientId;
}

bool EnemySyncManager::PrepareTektiteAITarget(Actor* actor, PlayState* play) {
    return PrepareAITarget(actor, play);
}

Player* EnemySyncManager::GetSelectedPlayer(PlayState* play) const {
    return mSelectedTargetPlayer != nullptr ? mSelectedTargetPlayer : (play != nullptr ? GET_PLAYER(play) : nullptr);
}

bool EnemySyncManager::IsActiveRegisteredAttacker(const Actor* actor) const {
    if (actor == nullptr || Anchor::Instance == nullptr || !Anchor::Instance->isConnected ||
        !IsCurrentAuthority() || mAreaEpoch == 0 || mRoom < 0) return false;

    const auto actorIt = mActorToEntity.find(actor);
    if (actorIt == mActorToEntity.end()) return false;
    const auto entryIt = mEntries.find(actorIt->second);
    if (entryIt == mEntries.end()) return false;

    const Entry& entry = entryIt->second;
    if (entry.actor != actor || entry.epoch != mAreaEpoch || entry.defeated || entry.removed ||
        entry.localDeathStarted) return false;

    const EnemySyncAdapter* adapter = FindEnemyAdapter(entry.family);
    return adapter != nullptr && adapter->matches(actor, nullptr) && adapter->isAttacking != nullptr &&
           adapter->isAttacking(actor);
}

bool EnemySyncManager::ShouldDummyAcceptEnemyCollision(const Actor* actor, uint32_t clientId) const {
    bool dummyAvailable = false;
    if (Anchor::Instance != nullptr) {
        const auto clientIt = Anchor::Instance->clients.find(clientId);
        dummyAvailable = clientIt != Anchor::Instance->clients.end() && clientIt->second.player != nullptr &&
                         clientIt->second.player->actor.update != nullptr &&
                         (clientIt->second.stateFlags1 & PLAYER_STATE1_DEAD) == 0 &&
                         !clientIt->second.isPaused && IsSimulationCandidate(clientId);
    }

    uint32_t targetClientId = 0;
    const auto actorIt = mActorToEntity.find(actor);
    if (actorIt != mActorToEntity.end()) {
        const auto entryIt = mEntries.find(actorIt->second);
        if (entryIt != mEntries.end()) targetClientId = entryIt->second.selectedTargetClientId;
    }

    return EnemySyncProtocol::ShouldEnableEnemyDamageCollision(
        IsActiveRegisteredAttacker(actor), IsCurrentAuthority(), IsAreaMember(clientId), dummyAvailable,
        clientId == targetClientId);
}

bool EnemySyncManager::BeforeActorUpdate(Actor* actor, PlayState* play) {
    return BeforeActorUpdateInternal(actor, play);
}

void EnemySyncManager::AfterActorUpdate(Actor* actor, PlayState* play) {
    AfterActorUpdateInternal(actor, play);
}

bool EnemySyncManager::PrepareActorAITarget(Actor* actor, PlayState* play) {
    return PrepareAITarget(actor, play);
}

bool EnemySyncManager::ShouldSkipSpawner(const Actor* spawner) const {
    if (Anchor::Instance == nullptr || !Anchor::Instance->isConnected || !Anchor::Instance->IsSaveLoaded() ||
        GetSpawnerEntityId(spawner).empty()) return false;

    bool hasOtherAreaMember = false;
    const uint32_t ownId = Anchor::Instance->ownClientId;
    for (const auto& clientEntry : Anchor::Instance->clients) {
        if (clientEntry.first != ownId && IsAreaMember(clientEntry.first)) {
            hasOtherAreaMember = true;
            break;
        }
    }
    if (!hasOtherAreaMember) return false;

    if (mAuthorityClientId == 0) return FindAreaAuthority() != ownId;
    return mAuthorityClientId != ownId || Anchor::Instance->isPaused;
}

bool EnemySyncManager::BeforeActorUpdateInternal(Actor* actor, PlayState* play) {
    if (mResetRequested.exchange(false, std::memory_order_acq_rel) || Anchor::Instance == nullptr ||
        !Anchor::Instance->isConnected) {
        Reset();
        return false;
    }
    if (actor == nullptr || play == nullptr) return false;

    auto actorIt = mActorToEntity.find(actor);
    if (actorIt == mActorToEntity.end()) {
        int16_t variant = 0;
        const EnemySyncAdapter* adapter = FindEnemyAdapter(actor, &variant);
        if (adapter != nullptr && adapter->family == EnemySyncFamily::DekuBaba && actor->parent == nullptr) {
            RegisterActor(actor, false, {});
        } else if (adapter != nullptr && adapter->family == EnemySyncFamily::Wolfos) {
            const std::string parentId = actor->parent != nullptr ? GetSpawnerEntityId(actor->parent) : std::string();
            if (!parentId.empty() && IsCurrentAuthority()) RegisterActor(actor, true, parentId);
            else if (actor->parent == nullptr) RegisterActor(actor, false, {});
        }
        actorIt = mActorToEntity.find(actor);
    }
    if (actorIt == mActorToEntity.end()) return false;

    const auto entryIt = mEntries.find(actorIt->second);
    if (entryIt == mEntries.end()) return false;
    Entry& entry = entryIt->second;

    if (entry.family == EnemySyncFamily::Tektite) return BeforeTektiteUpdate(actor, play);
    if (IsCurrentAuthority()) return false;

    // A follower waits for the first authoritative record before freezing its
    // local simulation. This avoids making actors disappear during discovery.
    if (entry.latestState.is_null() || entry.latestState.empty()) return mSnapshotReceived;

    const EnemySyncAdapter* adapter = FindEnemyAdapter(entry.family);
    if (adapter == nullptr || !adapter->matches(actor, nullptr)) return false;

    if (entry.defeated || entry.removed || entry.localDeathStarted) {
        if (adapter->clearHit != nullptr) adapter->clearHit(actor);
    } else if (adapter->collectHit != nullptr) {
        json hitContext = json::object();
        if (adapter->collectHit(actor, play, hitContext)) {
            SendDamageRequest(entry, actor, hitContext);
        }
        if (adapter->clearHit != nullptr) adapter->clearHit(actor);
    }

    if (entry.removed) {
        if (!entry.localDeathStarted) {
            entry.localDeathStarted = true;
            Actor_Kill(actor);
        }
        return true;
    }

    // Once the authority marks an enemy defeated, its native death action must
    // continue locally so the normal animation/effects/cleanup can complete.
    if (entry.defeated && !entry.localDeathStarted) {
        ApplyState(entry);
        if (!entry.localDeathStarted) return true;
    }
    if (entry.localDeathStarted) return false;

    // The authority owns AI/movement/attack collision; followers retain their
    // local AC/OC registration in the actor's Update wrapper so players can hit it.
    return true;
}

void EnemySyncManager::AfterActorUpdateInternal(Actor* actor, PlayState* play) {
    const auto actorIt = mActorToEntity.find(actor);
    if (actorIt == mActorToEntity.end()) return;
    const auto entryIt = mEntries.find(actorIt->second);
    if (entryIt == mEntries.end()) return;

    Entry& entry = entryIt->second;
    if (entry.family == EnemySyncFamily::Tektite) {
        AfterTektiteUpdate(actor, play);
        return;
    }
    if (!IsCurrentAuthority() || actor == nullptr || play == nullptr ||
        (play->gameplayFrames % kStateUpdateFrameInterval) != 0 || entry.removed) return;

    if (actor->colChkInfo.health == 0) entry.defeated = true;
    SendStateUpdate(entry);
}

bool EnemySyncManager::BeforeTektiteUpdate(Actor* actor, PlayState* play) {
    if (mResetRequested.exchange(false, std::memory_order_acq_rel) || Anchor::Instance == nullptr ||
        !Anchor::Instance->isConnected) {
        Reset();
        return false;
    }

    auto actorIt = mActorToEntity.find(actor);
    if (actorIt == mActorToEntity.end() && IsCurrentAuthority() && actor != nullptr && actor->parent != nullptr) {
        const std::string parentId = GetSpawnerEntityId(actor->parent);
        if (!parentId.empty()) RegisterTektite(actor, true, parentId);
        actorIt = mActorToEntity.find(actor);
    }
    if (actorIt == mActorToEntity.end() || IsCurrentAuthority()) return false;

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
            const bool defeated = actor->colChkInfo.health == 0;
            if (EnemySyncProtocol::ShouldTombstoneOnActorDestroy(defeated)) {
                entry.defeated = true;
                entry.removed = true;
                json tombstone = BuildState(entry);
                tombstone["defeated"] = true;
                tombstone["removed"] = true;
                entry.latestState = std::move(tombstone);
                entry.actor = nullptr;
                if (IsCurrentAuthority()) SendStateUpdate(entry);
            } else {
                // A live supported enemy can be destroyed during a local actor-context
                // rebuild, including a death/respawn in the same scene and room.
                // That is not an enemy defeat. Keep the latest authoritative state
                // and let RegisterCurrentEnemies rebuild or reattach the local actor.
                if (IsCurrentAuthority() || entry.latestState.empty()) {
                    entry.latestState = BuildState(entry);
                }
                entry.actor = nullptr;
                if (IsCurrentAuthority()) SendStateUpdate(entry);
            }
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

extern "C" bool EnemySync_ShouldSkipTektiteSpawner(const Actor* spawner) {
    return EnemySyncManager::Instance().ShouldSkipTektiteSpawner(spawner);
}

extern "C" bool EnemySync_ShouldSkipSpawner(const Actor* spawner) {
    return EnemySyncManager::Instance().ShouldSkipSpawner(spawner);
}

extern "C" bool EnemySync_BeforeActorUpdate(Actor* actor, PlayState* play) {
    return EnemySyncManager::Instance().BeforeActorUpdate(actor, play);
}

extern "C" bool EnemySync_PrepareActorAITarget(Actor* actor, PlayState* play) {
    return EnemySyncManager::Instance().PrepareActorAITarget(actor, play);
}

extern "C" void EnemySync_AfterActorUpdate(Actor* actor, PlayState* play) {
    EnemySyncManager::Instance().AfterActorUpdate(actor, play);
}

extern "C" Player* EnemySync_GetSelectedPlayer(PlayState* play) {
    return EnemySyncManager::Instance().GetSelectedPlayer(play);
}
