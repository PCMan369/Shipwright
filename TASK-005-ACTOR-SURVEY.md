# TASK-005 Batch 1 — Actor Source Survey and Adapter Contract

**Status:** Source survey recorded; ready for implementation planning  
**Implementation branch:** `task-005-enemy-sync-adapters-batch-1`  
**Base:** `adb53a4c8695de10fe37fd25a39bbc8715a7d33f`

This document records findings from the actual actor and Anchor source. It is a planning artifact, not an implementation or a claim that runtime behavior has been tested.

## 1. Confirmed actor identities and variants

### Tektite — existing first adapter

- Actor: `ACTOR_EN_TITE`, header `soh/src/overlays/actors/ovl_En_Tite/z_en_tite.h`.
- Current implementation deliberately synchronizes Red Tektites (`TEKTITE_RED`) and supports the `EnEncount1` Tektite spawner.
- The existing manager has Tektite-specific registration, state capture/apply, dynamic spawn reconstruction, target preparation, follower update suppression, and collision gating. These are the first adapter to preserve, not behavior to redesign.
- Dynamic Red Tektites are children of `ACTOR_EN_ENCOUNT1`; the manager already adopts local children, reconstructs missing children, and mirrors spawner counters.

### Deku Baba family

- Actor: `ACTOR_EN_DEKUBABA`, header `soh/src/overlays/actors/ovl_En_Dekubaba/z_en_dekubaba.h`.
- Actual spawn variants are `DEKUBABA_NORMAL = 0` and `DEKUBABA_BIG = 1`.
- There is **no separate Withered Deku Baba actor parameter or actor ID** in this implementation. The withered/pruned look is part of the normal actor's lethal-damage path: `PrunedSomersault` can transition to `DeadStickDrop`. Normal and Big share one adapter; size, health, collider dimensions, and a few damage rules vary by parameter.
- These are rooted actors: their core position is repeatedly derived from `actor.home.pos`; they do not use an `EnEncount1` parent spawner.
- The actor uses one seven-element joint-sphere collider. Its damage logic is custom and depends on current action, collider type, damage amount, and damage effect. Lethal hits can select distinct native transitions (`PrunedSomersault` or `ShrinkDie`), and the stick-drop branch changes actor category to `ACTORCAT_MISC`.
- The actor reads `GET_PLAYER(play)` directly in `Grow`, `DecideLunge`, and `PrepareLunge` to turn/aim at the player. Updating only Actor distance/yaw metrics is therefore insufficient for true shared targeting.
- Candidate adapter state includes: family/variant, current action ID (never a raw function pointer), timer, target sway angle, three stem-section angles, core transform/velocity/rotation and health, animation identity/mode/frame/playback/morph state, eight-entry joint/morph tables, color-filter state, and the collider's relevant attack/acceptance flags. Re-derive local pointers such as `boundFloor`; never serialize engine pointers.
- Draw-derived body-part positions should be restored only if implementation testing proves they cannot be recomputed safely from the pose/draw path.

### Wolfos family

- Actor: `ACTOR_EN_WF`, header `soh/src/overlays/actors/ovl_En_Wf/z_en_wf.h`.
- Actual variants are `WOLFOS_NORMAL = 0` and `WOLFOS_WHITE = 1`. Both share the same actor implementation and can share one adapter with variant-aware state/profile handling.
- During init, Wolfos extracts the switch flag from the high parameter byte, then masks `actor.params` to the low-byte variant. Preserve the switch flag separately in snapshots and reconstruct the packed spawn params when recreating the actor.
- Wolfos uses a joint-sphere collider plus separate body and tail cylinder colliders. Its damage path distinguishes body/tail hits, rear hits, bounced/blocked hits, stun effects, and ice-magic behavior. A generic damage call that only forwards health damage/effect is not enough to guarantee native behavior.
- The actor reads `GET_PLAYER(play)` directly across multiple AI actions. It uses target position/facing and also `meleeWeaponState` / `meleeWeaponAnimation` when choosing movement, blocking, and attack behavior. A selected-target Actor distance/yaw override alone is insufficient.
- Candidate adapter state includes: variant and switch flag, current action enum plus an allowlisted action-function ID, action timer, run speed/angle, slash status, fire timer, damage effect, head/pose state, base transform/velocity/health/filter state, animation identity and timing, and the 22-entry joint/morph tables. Collider attack/blocking state must be rebuilt or restored through validated adapter logic; do not serialize pointers or raw function addresses.
- The native death path calls the enemy-defeat hook, runs a death animation, applies the configured switch flag, drops the native collectible, and kills the actor. Preserve native defeat behavior without introducing shared loot/reward synchronization.

## 2. Spawner and identity findings

- `ACTOR_EN_ENCOUNT1` defines both `SPAWNER_TEKTITE` and `SPAWNER_WOLFOS`.
- Tektites are spawned through `EnEncount1_SpawnTektites`; that path already calls `EnemySync_ShouldSkipTektiteSpawner`.
- Wolfos are spawned through `EnEncount1_SpawnStalchildOrWolfos` when the spawner type is `SPAWNER_WOLFOS`. It currently has no Anchor authority/skip guard, so both clients can independently spawn Wolfos. Add the narrow matching guard for Wolfos without changing Stalchild spawning.
- A spawned Wolfos is a child of the `EnEncount1` actor. `EnWf_Destroy` decrements its live parent's `curNumSpawn`. A dynamic Wolfos adapter therefore must preserve parent identity and keep the follower's local `curNumSpawn` / `totalNumSpawn` bookkeeping coherent.
- The shared spawner identity helper currently accepts only `SPAWNER_TEKTITE`. Extend that existing helper to recognize `SPAWNER_WOLFOS`; do not create a broad, speculative spawning framework.
- The existing Tektite reconstruction pattern is the right starting point: adopt an already-created local child when possible; otherwise spawn from the known parent using authoritative transform/variant data; update local spawner counters consistently; restore authoritative counters from the snapshot.
- Static identities should include scene, room, actor-list index, actor ID, and normalized variant. Dynamic identities should use the area epoch plus a monotonically assigned spawn serial and preserve the parent-spawner entity ID.

## 3. Selected AI target data

The existing Tektite target helper selects the nearest eligible player and rewrites the actor's distance/yaw metrics. That is not a complete adapter-level target abstraction for the two new families:

- Deku Baba directly reads the selected player's world position.
- Wolfos directly reads the selected player's world position, facing rotation, `meleeWeaponState`, and `meleeWeaponAnimation`.
- `AnchorClient` currently stores remote position/rotation and general player state, and `DummyPlayer_Update` copies those values to the remote dummy `Player`.
- The current `AnchorClient` data model and `DummyPlayer_Update` copy path do not include or populate `meleeWeaponState` or `meleeWeaponAnimation`. Therefore Wolfos would make some AI decisions using the local player's melee state even when the chosen target is remote.

**Required narrow addition:** add a selected-target player accessor for supported enemy adapters and extend the existing `PLAYER_UPDATE` data path with the two Wolfos-read melee fields. Populate them from the sending local player, parse/store them in `AnchorClient`, and copy them to the dummy `Player`. Treat absent fields as safe defaults so peers with older payloads do not crash. This is a small targeted extension to the existing player-update path, not an Anchor protocol redesign. The exact packet serialization/handler source locations still need to be located when implementation begins.

## 4. Adapter boundary

Keep these responsibilities in the shared manager:

- Actor-list discovery, area/room filtering, stable identity generation, duplicate protection, actor-to-entry lookup.
- Authority election/hand-off, epochs, sequence fencing, snapshots and incremental transport.
- Request IDs, deduplication, acknowledgements, retry bookkeeping, and common lifecycle/tombstone policy.
- Common state envelope validation and adapter/family/variant dispatch.
- Shared target selection and selected-client identity.

Keep these responsibilities in each adapter:

- Actor/variant matching and family ID.
- Capture/apply of that actor's native state.
- Safe action-function ID mapping and local action-function reconstruction.
- Family-specific update suppression/follower hit handling.
- Network damage application that preserves the family's native damage semantics.
- Whether/how that actor can damage the selected remote dummy.
- Replicated defeat transition and any actor-family-specific spawn/adopt behavior.
- Family-specific AI target access where direct `Player*` reads are needed.

The wire state envelope should identify at least the entity, family, variant, area epoch, sequence, lifecycle flags, and an adapter-owned state payload. Validate the family and variant before touching actor memory. Raw function pointers, engine pointers, collider pointers, and floor polygon pointers must never be sent over the network.

### Family-specific cautions

- **Deku Baba:** action pointers are not serializable; map known action functions to stable IDs. Reconstruct collider enablement from validated action/state, and preserve the pruned/withered lethal transition. Its rooted home transform must not be replaced with an arbitrary free-moving actor model.
- **Wolfos:** preserve the packed switch flag; body/tail/rear damage behavior; block/bounce handling; and parent-spawner counter behavior. Include enough hit context in a damage request for the authority to reproduce the intended native result. Do not run two local copies of its AI or attack collision.
- **Tektite:** retain its existing state/animation capture, selected-target metrics, dynamic child adoption, and collision-isolation behavior while routing it through the adapter boundary.

## 5. Shared enemy collision and damage path

The current remote-dummy collision gate explicitly calls `IsActiveRegisteredTektite`. It must become family-aware without allowing unrelated enemy collisions to damage remote dummies.

- Add an adapter check for whether a registered actor is currently in a valid attack state.
- Enable the remote dummy's enemy collision channel only for the selected eligible target and a currently authoritative, registered, active attacker.
- Route follower hit requests to the authority. Each adapter must translate the actual collision context into the native damage behavior. Wolfos needs body/tail/rear/block context; Deku Baba needs the native collider/action-sensitive damage result.
- Keep existing player-vs-player behavior independent of the new enemy path.
- Do not broaden collision activation to all enemies or all remote players.

## 6. Lifecycle, rewards, and category changes

- Common defeat/removal/tombstone bookkeeping remains in the manager.
- Each adapter owns its local defeated animation/transition. The existing global actor-kill/destroy callbacks should be reused where safe, with tests confirming category changes and actor destruction do not cause duplicate tombstones.
- Deku Baba's `DeadStickDrop` changes category to `ACTORCAT_MISC`; registry identity must survive that category transition until its normal destroy path.
- Wolfos applies its native switch flag during its death sequence; retain that behavior.
- No new shared reward/loot synchronization, boss support, or persistent enemy save state is added. Preserve native actor-side effects rather than creating a separate reward system.

## 7. Implementation-ready work order

1. Locate the existing `PLAYER_UPDATE` encode/decode methods and add the two narrow melee-state fields with safe defaults.
2. Define the adapter interface and validated common state envelope; move Tektite behind it first without changing behavior.
3. Generalize actor-list discovery, stable static IDs, spawner identity, and the authority guard for only Tektite and Wolfos `EnEncount1` spawners.
4. Add Deku Baba adapter: Normal/Big variants, selected target, validated action/animation state, network damage, native defeat progression.
5. Add Wolfos adapter: Normal/White variants, selected target and melee state, family-specific damage/hit context, dynamic parent-spawn adoption/reconstruction and counter tracking.
6. Generalize active-attacker/dummy collision gating and actor lifecycle dispatch.
7. Add host tests and proceed to the previously approved two-machine consolidated build/gameplay smoke-test cycle.

## 8. Still to verify during implementation

These are bounded source-level tasks, not reasons to expand the scope:

- Exact `PLAYER_UPDATE` serialization/handler file locations and the current packet fields.
- Whether all relevant engine actor-kill/destroy callbacks cover the Deku Baba category transition and Wolfos parent destruction in the expected order.
- The smallest exact Deku Baba/Wolfos state payloads after compile-time inspection and a live snapshot/authority-handoff test.
- The Wolfos damage request schema needed to preserve body/tail/rear/block semantics.
- Whether selected-target `Player*` access is safe during dummy-player refresh, pause, death, and out-of-area transitions.

No runtime behavior, two-device build, multiplayer combat, or collision-isolation test is claimed as verified by this survey.
