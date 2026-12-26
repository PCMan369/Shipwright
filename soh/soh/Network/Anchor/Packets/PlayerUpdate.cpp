#include "soh/Network/Anchor/Anchor.h"
#include "soh/Network/Anchor/JsonConversions.hpp"
#include <nlohmann/json.hpp>

extern "C" {
#include "macros.h"
#include "variables.h"
extern PlayState* gPlayState;
}

/**
 * PLAYER_UPDATE
 *
 * Contains real-time data necessary to update other clients in the same scene as the player
 *
 * Sent every frame to other clients within the same scene
 *
 * Note: This packet is sent _a lot_, so please do not include any unnecessary data in it
 */

void Anchor::SendPacket_PlayerUpdate() {
    if (!IsSaveLoaded()) {
        return;
    }

    // A normal update is the resume transition, even when no peers are nearby.
    const bool wasPaused = isPaused;
    isPaused = false;
    mLocalPauseStatusSent = false;
    if (wasPaused) SendPacket_UpdateClientState();

    uint32_t currentPlayerCount = 0;
    for (auto& [clientId, client] : clients) {
        if (client.sceneNum == gPlayState->sceneNum && client.online && client.isSaveLoaded && !client.self) {
            currentPlayerCount++;
        }
    }
    if (currentPlayerCount == 0) {
        return;
    }

    Player* player = GET_PLAYER(gPlayState);
    nlohmann::json payload;

    payload["type"] = PLAYER_UPDATE;
    payload["sceneNum"] = gPlayState->sceneNum;
    payload["curRoomNum"] = gPlayState->roomCtx.curRoom.num;
    payload["isPaused"] = false;
    payload["entranceIndex"] = gSaveContext.entranceIndex;
    payload["linkAge"] = gSaveContext.linkAge;
    payload["posRot"]["pos"] = player->actor.world.pos;
    payload["posRot"]["rot"] = player->actor.shape.rot;
    std::vector<int> jointArray;
    for (size_t i = 0; i < 24; i++) {
        Vec3s joint = player->skelAnime.jointTable[i];
        jointArray.push_back(joint.x);
        jointArray.push_back(joint.y);
        jointArray.push_back(joint.z);
    }
    payload["prevTransl"] = player->skelAnime.prevTransl;
    payload["movementFlags"] = player->skelAnime.movementFlags;
    payload["jointTable"] = jointArray;
    payload["upperLimbRot"] = player->upperLimbRot;
    payload["currentBoots"] = player->currentBoots;
    payload["currentShield"] = player->currentShield;
    payload["currentTunic"] = player->currentTunic;
    payload["stateFlags1"] = player->stateFlags1;
    payload["stateFlags2"] = player->stateFlags2 & ~PLAYER_STATE2_DISABLE_DRAW;
    payload["buttonItem0"] = gSaveContext.equips.buttonItems[0];
    payload["itemAction"] = player->itemAction;
    payload["heldItemAction"] = player->heldItemAction;
    payload["meleeWeaponState"] = player->meleeWeaponState;
    payload["meleeWeaponAnimation"] = player->meleeWeaponAnimation;
    payload["modelGroup"] = player->modelGroup;
    payload["invincibilityTimer"] = player->invincibilityTimer;
    payload["unk_862"] = player->unk_862;
    payload["unk_85C"] = player->unk_85C;
    payload["actionVar1"] = player->av1.actionVar1;
    payload["quiet"] = true;

    for (auto& [clientId, client] : clients) {
        if (client.sceneNum == gPlayState->sceneNum && client.online && client.isSaveLoaded && !client.self) {
            payload["targetClientId"] = clientId;
            SendJsonToRemote(payload);
        }
    }
}

void Anchor::SendPacket_PlayerPauseStatus(bool paused) {
    if (!IsSaveLoaded() || gPlayState == nullptr || !isConnected) return;
    if (paused == isPaused && (!paused || mLocalPauseStatusSent)) return;

    isPaused = paused;
    mLocalPauseStatusSent = paused;
    SendPacket_UpdateClientState();

    nlohmann::json payload;
    payload["type"] = PLAYER_UPDATE;
    payload["pauseStatusOnly"] = true;
    payload["isPaused"] = paused;
    payload["sceneNum"] = gPlayState->sceneNum;
    payload["curRoomNum"] = gPlayState->roomCtx.curRoom.num;
    payload["quiet"] = true;

    for (const auto& [clientId, client] : clients) {
        if (clientId == ownClientId || !client.online || !client.isSaveLoaded ||
            client.teamId != CVarGetString(CVAR_REMOTE_ANCHOR("TeamId"), "default") ||
            client.sceneNum != gPlayState->sceneNum) continue;
        payload["targetClientId"] = clientId;
        SendJsonToRemote(payload);
    }
}

void Anchor::HandlePacket_PlayerUpdate(nlohmann::json payload) {
    uint32_t clientId = payload["clientId"].get<uint32_t>();

    if (clients.contains(clientId)) {
        auto& client = clients[clientId];

        // Pause-only heartbeats must not replace pose or combat state.
        if (payload.value("pauseStatusOnly", false)) {
            client.isPaused = payload.value("isPaused", false);
            client.sceneNum = payload.value("sceneNum", client.sceneNum);
            client.curRoomNum = payload.value("curRoomNum", client.curRoomNum);
            client.lastPlayerUpdateFrame = gPlayState != nullptr ? gPlayState->gameplayFrames : 0;
            return;
        }

        client.isPaused = payload.value("isPaused", false);
        client.lastPlayerUpdateFrame = gPlayState != nullptr ? gPlayState->gameplayFrames : 0;

        if (client.linkAge != payload.value("linkAge", (s32)LINK_AGE_ADULT)) {
            shouldRefreshActors = true;
        }

        client.sceneNum = payload.value("sceneNum", (s16)SCENE_ID_MAX);
        client.curRoomNum = payload.value("curRoomNum", client.curRoomNum);
        client.entranceIndex = payload.value("entranceIndex", (s32)0);
        client.linkAge = payload.value("linkAge", (s32)LINK_AGE_ADULT);
        client.posRot = payload.value("posRot", PosRot{ 0 });
        std::vector<int> jointArray = payload.value("jointTable", std::vector<int>{});
        jointArray.resize(24 * 3); // Ensure it has enough elements, in case of missing data
        for (int i = 0; i < 24; i++) {
            client.jointTable[i].x = jointArray[i * 3];
            client.jointTable[i].y = jointArray[i * 3 + 1];
            client.jointTable[i].z = jointArray[i * 3 + 2];
        }
        client.movementFlags = payload.value("movementFlags", (u8)0);
        client.prevTransl = payload.value("prevTransl", Vec3s{ 0 });
        client.upperLimbRot = payload.value("upperLimbRot", Vec3s{ 0 });
        client.currentBoots = payload.value("currentBoots", (s8)0);
        client.currentShield = payload.value("currentShield", (s8)0);
        client.currentTunic = payload.value("currentTunic", (s8)0);
        client.stateFlags1 = payload.value("stateFlags1", (u32)0);
        client.stateFlags2 = payload.value("stateFlags2", (u32)0);
        client.buttonItem0 = payload.value("buttonItem0", (u8)0);
        client.itemAction = payload.value("itemAction", (s8)0);
        client.heldItemAction = payload.value("heldItemAction", (s8)0);
        client.meleeWeaponState = payload.value("meleeWeaponState", (s8)0);
        client.meleeWeaponAnimation = payload.value("meleeWeaponAnimation", (s8)0);
        client.modelGroup = payload.value("modelGroup", (u8)0);
        client.invincibilityTimer = payload.value("invincibilityTimer", (s8)0);
        client.unk_862 = payload.value("unk_862", (s16)0);
        client.unk_85C = payload.value("unk_85C", (f32)0);
        client.actionVar1 = payload.value("actionVar1", (s8)0);
    }
}
