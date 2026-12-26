# TASK-005 Batch 1 — Reusable Enemy Adapters

**Status:** Approved scope and actor-source survey recorded; implementation not started  
**Branch:** `task-005-enemy-sync-adapters-batch-1`  
**Base commit:** `adb53a4c8695de10fe37fd25a39bbc8715a7d33f` — `Retry area snapshot before initial authority election`  
**Source survey:** [TASK-005-ACTOR-SURVEY.md](TASK-005-ACTOR-SURVEY.md)

## Goal

Turn the working Tektite multiplayer prototype into a reusable enemy synchronization system, then add the Deku Baba and Wolfos families in the same implementation batch. Preserve current Tektite behavior and the existing Anchor authority, snapshot, damage-request, and lifecycle guarantees.

This is a bounded implementation task. Source changes must remain on this branch and build from the base commit above.

## Approved enemy scope

1. **Tektite** — retain the existing supported Red Tektite behavior as the first adapter, including its current static discovery, dynamic-spawn behavior, and collision-isolation path.
2. **Deku Baba family** — Normal and Big variants of `ACTOR_EN_DEKUBABA`. The requested Withered appearance is a native pruned/death progression of this same actor, not a third actor parameter; preserve and synchronize that progression rather than inventing a separate variant.
3. **Wolfos family** — Wolfos and White Wolfos variants of `ACTOR_EN_WF`.

Both new families use one adapter each with validated variant-aware state handling. Do not assume their behavior, hit handling, spawn paths, or state layouts are interchangeable.

## Architecture direction

### Shared manager responsibilities

Extract family-independent behavior into the common synchronization layer:

- Actor-list discovery and area/room filtering, with duplicate-registration protection.
- Stable entity identity and actor-to-entity lookup.
- Area membership, authority ownership/hand-off, epochs, and sequence validation.
- Snapshot and incremental-update transport.
- Shared damage-request routing, acknowledgement/deduplication, retry behavior, and common lifecycle/tombstone tracking.
- Common state-envelope validation and adapter/family/variant dispatch.
- Shared selected-player target selection and selected-client identity.
- Safe handling of unknown or unsupported actor types.

### Adapter responsibilities

Use a small actor-adapter interface or registry to isolate family-specific behavior. The detailed contract and source findings are recorded in [TASK-005-ACTOR-SURVEY.md](TASK-005-ACTOR-SURVEY.md). Each adapter owns:

- Actor and variant matching plus stable family identification.
- Actor-specific state capture and restoration, using stable action IDs rather than raw function pointers.
- Required AI/targeting, collision, local-update, and death-sequence hooks.
- Network damage application that preserves the actor family's native hit semantics.
- Whether an actor is currently allowed to attack the selected remote dummy.
- Actor-specific spawn/adoption/reconstruction where the native actor family requires it.

The shared registry entry should identify its adapter/family and retain common identity, epoch/sequence, lifecycle, actor pointer, and latest state envelope. Payloads must identify family and variant so a snapshot cannot be applied to the wrong actor type.

Do not force unrelated actor behavior into one generic implementation. Shared code should cover genuinely shared synchronization responsibilities; actor-specific behavior stays in adapters.

### Discovery, identity, and spawners

- Prefer automatic discovery from the active area's actor lists over adding one-off manual registration calls for every enemy.
- Static actor identity must be deterministic across clients and include scene, room, actor-list index, actor ID, and normalized variant.
- Preserve Tektite dynamic-spawn parent identity and adoption/reconstruction behavior.
- Generalize the existing `EnEncount1` spawner identity/authority guard narrowly to `SPAWNER_TEKTITE` and `SPAWNER_WOLFOS`. Do not change Stalchild spawning or build a speculative general-purpose spawning framework.
- Wolfos dynamic children must preserve parent identity and local spawner counters. Adopt an already-created child where possible; otherwise reconstruct it from authoritative state and reconcile counters.

### Authority, targeting, and collision

- Preserve the single-authority simulation model: one eligible client advances enemy AI and authoritative combat state.
- Followers apply authoritative state without independently running conflicting enemy combat behavior.
- Keep damage requests routed through the current authority and preserve epoch, sequence, acknowledgement, deduplication, and retry safeguards.
- Use a shared selected-target abstraction. Tektite's Actor distance/yaw override is not sufficient for Deku Baba or Wolfos because those actors directly read a `Player*` during their AI.
- Add the narrow selected-target fields `meleeWeaponState` and `meleeWeaponAnimation` to the existing `PLAYER_UPDATE` mirror path for Wolfos. This includes the sending player's existing update payload, `AnchorClient` storage, and `DummyPlayer_Update` assignment, with safe defaults for absent fields. This is explicitly allowed and is not a broad Anchor/network redesign.
- Generalize remote-dummy enemy collision gating to registered supported adapters and only enable it for the current authority's active attacker and selected eligible target. Keep PvP collision behavior independent.

## Actor-specific constraints

### Deku Baba

- Synchronize Normal and Big variants through one adapter.
- Preserve rooted/home-position behavior, native damage/action branches, and the pruned/withered lethal transition.
- Never serialize raw action-function, collider, floor-polygon, or other engine pointers. Rebuild safe local pointers and collider state on each peer.
- The native `DeadStickDrop` category change to `ACTORCAT_MISC` must not orphan the registered entry before normal destruction.

### Wolfos

- Synchronize Wolfos and White Wolfos through one variant-aware adapter.
- Preserve the switch flag separately because init extracts it from the high parameter byte and normalizes `actor.params` to the variant.
- Preserve body/tail/rear hit differences, block/bounce and stun behavior, and the relevant native damage effects.
- Preserve the `SPAWNER_WOLFOS` child relationship and parent `curNumSpawn` / `totalNumSpawn` bookkeeping.
- Ensure the AI reads the chosen target's position, facing, and mirrored melee-state fields rather than silently falling back to the authority player's local state.

### Tektite

- Retain current capture/apply behavior, selected-target metrics, dynamic child adoption, spawner-counter reconciliation, and collision-isolation behavior while routing it through the new adapter boundary.

## Acceptance criteria

### Reusable system

- The manager no longer requires a new Tektite-named shared function for every future enemy family.
- All supported families are discovered and registered without duplicate entries.
- Static identities are deterministic and distinguish actor families/variants; dynamic identities include epoch and parent-spawner relationship where applicable.
- State capture and restoration dispatch to the correct adapter.
- Snapshots and updates reject malformed, unknown-family, wrong-variant, stale-epoch, and stale-sequence data safely.
- Shared damage acknowledgement/deduplication, defeat, removal, and actor-destruction behavior remains correct for supported families.
- Authority hand-off reconstructs sufficient state for the next authority to continue encounters without divergent AI.
- Unsupported enemies remain local and retain normal single-player behavior.
- Selected AI targeting works for local and remote players, including the two Wolfos melee-state fields.

### Enemy coverage

- Existing Red Tektite behavior remains intact, including dynamic spawning.
- Normal and Big Deku Baba synchronize, including the native pruned/withered death progression.
- Wolfos and White Wolfos synchronize, including dynamic Wolfos spawned by `SPAWNER_WOLFOS`.
- Multiple supported families can be active in the same area at once.
- Both players can observe, attack, and defeat supported enemies without duplicate AI or conflicting damage/lifecycle state.
- Unsupported or unrelated EnEncount1 families (including Stalchildren) are not affected.

### Regression and verification

- Host tests cover identity/variant dispatch, duplicate registration, state-envelope validation, snapshot/update sequencing, damage-request deduplication, lifecycle/tombstone behavior, and family-specific damage decisions.
- Preserve existing authority, re-entry, and respawn guarantees.
- Run full builds on both CachyOS machines.
- Run one consolidated multiplayer smoke-test cycle covering:
  - Multiple supported enemy families active together.
  - Both players attacking and defeating each supported family.
  - Wolfos spawning under the single-authority spawner path.
  - One player leaving while the remaining player retains the encounter.
  - Rejoining/respawning and reconstructing current enemy state.
  - Original single-player Tektite behavior.
  - The outstanding Tektite collision-isolation check.
- Record every check as passed, failed, or unverified. Do not label a check verified unless it was actually run.

## Out of scope

- Bosses.
- New shared loot/drop/reward synchronization.
- Persistent enemy saves or cross-session enemy persistence.
- Broad Anchor/networking redesign beyond the explicitly approved two-field `PLAYER_UPDATE` extension.
- A speculative general-purpose dynamic-spawn framework.
- Stalchild, other enemy families, or unrelated gameplay changes.
- Extensive gameplay testing beyond the consolidated smoke-test matrix above.

## Development and review workflow

1. Use the recorded actor-source survey and adapter contract; finish the bounded `PLAYER_UPDATE` encode/decode path trace before editing that part.
2. Implement the common adapter layer and all three supported families as one bounded batch. Run cheap host tests and targeted source checks during implementation; avoid a full two-machine gameplay cycle for every small feature.
3. Freeze the cumulative implementation and run the consolidated build/gameplay smoke tests on both machines.
4. Have Claude review the frozen cumulative diff once.
5. ChatGPT independently checks each finding against the source, fixes legitimate issues, and reruns affected checks.
6. Keep unresolved findings and unverified checks explicit. Do not expand scope during the review pass without recording a separate decision.
