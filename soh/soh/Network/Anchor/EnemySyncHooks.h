#ifndef SOH_ANCHOR_ENEMY_SYNC_HOOKS_H
#define SOH_ANCHOR_ENEMY_SYNC_HOOKS_H

#include "global.h"

#ifdef __cplusplus
extern "C" {
#endif

bool EnemySync_BeforeActorUpdate(Actor* actor, PlayState* play);
bool EnemySync_PrepareActorAITarget(Actor* actor, PlayState* play);
void EnemySync_AfterActorUpdate(Actor* actor, PlayState* play);
Player* EnemySync_GetSelectedPlayer(PlayState* play);
bool EnemySync_ShouldSkipSpawner(const Actor* spawner);
bool EnemySync_ShouldSkipTektiteSpawner(const Actor* spawner);

#ifdef __cplusplus
}
#endif

#endif
