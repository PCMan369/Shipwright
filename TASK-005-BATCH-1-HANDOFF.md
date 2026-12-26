# TASK-005 Batch 1 — Implementation Handoff

## Status

Implementation is committed on `task-005-enemy-sync-adapters-batch-1`, based on `adb53a4c8695de10fe37fd25a39bbc8715a7d33f`.

**Not build-verified.** This work was applied through the GitHub repository connection. No local C/C++ build or two-machine runtime test has been run, and GitHub reports no workflow runs or status checks for the current branch head.

## Implemented

- Added a C-compatible hook header for actor update, selected-target, and Wolfos-spawner hooks.
- Added `meleeWeaponState` and `meleeWeaponAnimation` to `PLAYER_UPDATE`, with zero defaults for packets that omit them, and mirrored both to remote dummy Players.
- Added a shared enemy-family registry for Red Tektite, Normal/Big Deku Baba, and Normal/White Wolfos.
- Kept the existing Tektite capture/apply/update path as a compatibility path while routing family matching, active-attacker checks, and damage request dispatch through the adapter registry.
- Added Deku Baba stable action/animation IDs, state capture/restore, selected-player targeting, and a native damage bridge.
- Added Wolfos stable action/animation IDs, state capture/restore, selected-player targeting, body/tail/rear-hit and shield-bounce context, hit-derived drop flag handling, and native damage dispatch.
- Added Wolfos-only EnEncount1 spawn authority gating. Stalchild behavior is not gated.
- Added Wolfos child reconstruction/adoption by parent spawner identity, packed switch flag/variant, and parent counter reconciliation.
- Added family/variant validation and protocol tests. “Withered” Deku Baba remains the normal actor’s native pruned/death progression, not a third actor variant.
- Hardened malformed damage packet checks, snapshot record handling, sequence application, tombstone reconstruction, and follower spawner counter cleanup.

## Files in the cumulative diff

- `soh/soh/Network/Anchor/EnemySyncManager.cpp/.h`
- `soh/soh/Network/Anchor/EnemySyncHooks.h`
- `soh/soh/Network/Anchor/Anchor.h`
- `soh/soh/Network/Anchor/DummyPlayer.cpp`
- `soh/soh/Network/Anchor/Packets/PlayerUpdate.cpp`
- `soh/soh/Network/Anchor/EnemySyncProtocol.h`
- `soh/src/overlays/actors/ovl_En_Dekubaba/z_en_dekubaba.c/.h`
- `soh/src/overlays/actors/ovl_En_Wf/z_en_wf.c/.h`
- `soh/src/overlays/actors/ovl_En_Encount1/z_en_encount1.c`
- `enemy_sync_tests/tests/EnemySyncProtocolTest.cpp`
- Planning/source-survey docs.

## Review priorities

Please review the cumulative diff from the batch base commit, rather than reviewing its individual small commits.

1. Compile/link correctness: C/C++ linkage, actor helper declarations, animation/action symbols, field names and types.
2. Authority/follower update flow: follower hit capture, authoritative native damage dispatch, frozen AI, pose mirroring, and local native death progression.
3. Wolfos collision semantics: body/tail and rear-hit yaw, shield bounce, hit-derived drop flag, and no follower attack collision.
4. Dynamic Wolfos lifecycle: parent identity lookup, duplicate-child adoption prevention, switch flag packing, tombstones, and spawn counters.
5. Snapshot/update validation and legacy Tektite compatibility.
6. Confirm PvP collision handling and Stalchild spawning remain unchanged.

Avoid broad redesign suggestions. Report concrete compile blockers or reproducible correctness issues, with file/function and the reason each issue is real.

## Local build and smoke-test checklist

After updating the local checkout, build the existing host protocol tests and the normal project targets using the repository's established build configuration. Then do one consolidated two-machine smoke test:

1. **Tektite regression:** spawn, target selection, damage, defeat, re-entry, and authority handoff still behave as before.
2. **Deku Baba:** Normal and Big variants; selected-player targeting; hit/stun; lethal damage; pruned/death progression; no third “Withered” variant handling.
3. **Wolfos:** Normal and White variants; selected-player chase/attack; body and tail hits; rear-hit behavior; shield bounce; death and switch flag.
4. **Spawner reconciliation:** Wolfos child appears once on both clients; leaving/re-entering an area and authority transfer do not duplicate children or corrupt parent spawn counters. Confirm Stalchild behavior is unchanged.
5. **Session changes:** join/leave, area re-entry, pause/unpause, and authority transfer while supported enemies are active.
6. **Player collision:** only the selected target receives registered enemy attacks; PvP remains separate.

Do not treat the code as verified until the build and this runtime pass complete.
