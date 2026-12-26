# TASK-005 Batch 1 — Reusable Enemy Adapters

**Status:** Approved scope recorded; implementation not started  
**Branch:** `task-005-enemy-sync-adapters-batch-1`  
**Base commit:** `adb53a4c8695de10fe37fd25a39bbc8715a7d33f` — `Retry area snapshot before initial authority election`

## Goal

Turn the working Tektite multiplayer prototype into a reusable enemy synchronization system, then add the Deku Baba and Wolfos families in the same implementation batch. Preserve the current Tektite behavior and the existing Anchor authority, snapshot, damage-request, and lifecycle guarantees.

This is a bounded implementation task. Source changes must remain on this branch and build from the base commit above.

## Approved enemy scope

1. **Tektite** — retain the existing supported Tektite behavior as the first adapter, including its current static discovery and dynamic-spawn behavior.
2. **Deku Baba family** — standard Deku Baba, Big Deku Baba, and Withered Deku Baba.
3. **Wolfos family** — Wolfos and White Wolfos.

The Deku Baba and Wolfos selections are approved candidates, but exact actor IDs, parameter variants, and required state fields must be confirmed from their actor implementations before coding. Do not assume variants share an identical state layout or lifecycle.

## Architecture direction

### Shared manager responsibilities

Extract family-independent behavior into the common synchronization layer:

- Actor discovery and registration, with duplicate-registration protection.
- Stable entity identity and actor-to-entity lookup.
- Area membership, authority ownership/hand-off, epochs, and sequence validation.
- Snapshot and incremental-update transport.
- Shared health/damage request routing, acknowledgement/deduplication, and retry behavior where the actor family supports the same damage model.
- Shared defeated/removed lifecycle tracking and tombstone handling.
- Safe handling of unknown or unsupported actor types.

### Adapter responsibilities

Use a small actor-adapter interface or registry to isolate family-specific behavior. The final method surface must be based on inspection of the actual actor source, but adapters are expected to own:

- Actor and variant matching.
- Actor-specific state capture and restoration.
- Any required AI/targeting, collision, camera-culling, death-sequence, or local-update hooks.
- Actor-specific spawn/reconstruction behavior when the native actor family requires it.

The shared registry entry should identify its adapter/family and retain the common identity, epoch/sequence, lifecycle, actor pointer, and latest state envelope. Adapter payloads must be distinguishable so a snapshot cannot be applied to the wrong actor family or variant.

Do not force unrelated actor behavior into one generic implementation. Shared code should cover genuinely shared synchronization responsibilities; actor-specific behavior stays in adapters.

### Discovery and identity

- Prefer automatic discovery from the active area’s actor lists over adding one-off manual registration calls for every enemy.
- Static actor identity must remain deterministic across clients and include sufficient area/actor identity to avoid collisions between different actors and variants.
- Preserve Tektite dynamic-spawn parent identity and adoption/reconstruction behavior.
- Add dynamic-spawn handling for Deku Baba or Wolfos only if their source implementation demonstrates that it is necessary for the approved family scope. Do not build a speculative general-purpose spawner framework.

### Authority model

- Preserve the single-authority simulation model: one eligible client advances enemy AI and authoritative combat state.
- Followers must display/apply authoritative state without independently running conflicting enemy combat behavior.
- Keep damage requests routed through the current authority and preserve the existing epoch, sequence, and request-deduplication safeguards.
- Preserve solo play and existing authority takeover/re-entry behavior.

## Required source survey before implementation

Inspect the real actor implementations and record the findings before selecting the final adapter API:

1. Identify actor IDs, parameter encodings, and variant distinctions for all selected families.
2. Trace each actor’s update, draw, kill, and destroy paths, including any global hooks needed to suppress duplicate simulation.
3. Determine the minimum state needed to restore an actor coherently after a snapshot or authority hand-off. Consider position/rotation, health, action/state, timers, animation/joint state, collider flags, attack state, and death state only where actually relevant.
4. Identify native spawners, child relationships, room behavior, object dependencies, and whether actors can be created after initial area discovery.
5. Determine whether variants can share an adapter with variant-specific capture/apply logic or need separate adapters.
6. Map the existing Tektite hooks to the adapter layer and identify any behavior that must remain a Tektite-specific compatibility path.

No source implementation edits are authorized by this plan document until this survey is completed and the adapter contract is written down.

## Acceptance criteria

### Reusable system

- The manager no longer requires a new Tektite-named shared function for every future enemy family.
- All supported families are discovered and registered without duplicate entries.
- Stable identities are deterministic for static actors and correctly distinguish actor families/variants.
- State capture and restoration dispatch to the correct adapter.
- Snapshots and updates reject malformed, unknown-family, wrong-variant, stale-epoch, and stale-sequence data safely.
- Shared health, damage, acknowledgement, defeat, removal, and actor-destruction behavior remains correct for supported families.
- Authority hand-off reconstructs sufficient state for the next authority to continue the encounter without divergent AI.
- Unsupported enemies remain local and retain normal single-player behavior.

### Enemy coverage

- Tektite behavior remains intact, including existing dynamic-spawn handling.
- Standard, Big, and Withered Deku Baba are synchronized.
- Wolfos and White Wolfos are synchronized.
- Multiple supported families can be active in the same area at once.
- Both players can observe, damage, and defeat supported enemies without duplicate AI or conflicting combat state.

### Regression and verification

- Host tests cover identity/variant dispatch, duplicate registration, adapter state validation, snapshot/update sequencing, damage-request deduplication, and lifecycle/tombstone behavior.
- Preserve the existing authority, re-entry, and respawn guarantees.
- Run full builds on both CachyOS machines.
- Run one consolidated multiplayer smoke-test cycle covering:
  - Multiple enemy families active together.
  - Both players attacking and defeating enemies.
  - One player leaving while the remaining player retains the encounter.
  - Rejoining/respawning and reconstructing the current enemy state.
  - Original single-player Tektite behavior.
  - The outstanding Tektite collision-isolation check.
- Record every check as passed, failed, or unverified. Do not label a check verified unless it was actually run.

## Out of scope

- Bosses.
- Loot, drops, or rewards.
- Persistent enemy saves or cross-session enemy persistence.
- Broad Anchor/networking redesign.
- A speculative general-purpose dynamic-spawn framework.
- Unrelated enemy families or gameplay changes.
- Extensive gameplay testing beyond the consolidated smoke-test matrix above.

## Development and review workflow

1. Complete and record the actor-source survey and adapter contract.
2. Implement the common adapter layer and all three enemy families as one bounded batch. Run cheap host tests and targeted source checks during implementation; avoid a full two-machine gameplay cycle for every small feature.
3. Freeze the cumulative implementation and run the consolidated build/gameplay smoke tests on both machines.
4. Have Claude review the frozen cumulative diff once.
5. ChatGPT independently checks each finding against the source, fixes legitimate issues, and reruns affected checks.
6. Keep unresolved findings and unverified checks explicit. Do not expand scope during the review pass without recording a separate decision.
