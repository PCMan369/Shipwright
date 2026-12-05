// TASK-004 Checkpoint 4, Step 1: pure save-slot classification (plan TASK-004_CHECKPOINT4_PLAN.md s2, D-040).
//
// ClassifySlot looks at one already-parsed save file and says how the game must treat it. It is pure: the input is
// taken by const reference and never mutated, and there is no file IO, no gSaveContext, no SaveManager and no
// libultraship. A refusal therefore always leaves nothing to undo. The recombined legacy form of a split file is
// produced in memory only (RecombineRfc); nothing is ever written.
//
// This does NOT implement D-039's multi-participant WorldState merge: it classifies and recombines ONE file.
#ifndef OOTSPLIT_SLOT_CLASSIFIER_H
#define OOTSPLIT_SLOT_CLASSIFIER_H

#include <string>

#include "OwnershipCodec.h"

namespace ootsplit {

enum class SlotClass {
    Legacy,        // `base` section, no world/player: loaded exactly as the pinned loader does today (any fileType)
    Split,         // valid world+player: recombined in memory into `legacy`; the file on disk is never touched
    Damaged,       // unreadable container, exactly one of world/player, or ownership/id/baseSection failure
    Incompatible,  // unknown top-level save version, or a mask/schema/section version this build cannot read (D3)
    Inconsistent,  // A5: `base` beside `world`/`player`
    Unsupported    // split form with a non-vanilla fileType, or fileType absent beside a randomizer section (D2, see .cpp)
};

const char* SlotClassName(SlotClass c);  // "legacy" | "split" | "damaged" | "incompatible" | "inconsistent" | "unsupported"

// The only top-level `version` the pinned SaveManager::LoadFile accepts (`case 1`); anything else is Incompatible.
constexpr int64_t kSupportedTopLevelVersion = 1;

// Base section loader versions the pinned SaveManager registers (LoadBaseVersion1..4). A legacy file whose base.version is
// another integer is Incompatible (the pinned loader would assert(false) and silently skip the section); a missing or
// non-integer base.version is Damaged (the pinned loader would throw on it).
constexpr int64_t kMinBaseLoaderVersion = 1;
constexpr int64_t kMaxBaseLoaderVersion = 4;

struct SlotClassification {
    SlotClass cls = SlotClass::Damaged;
    // True when the file is in split form (world and/or player present, or base beside them). Such a file must never be
    // renamed, quarantined or rewritten by the game (D6): refusals leave it untouched. False for plain legacy and for
    // unstructured garbage (the game keeps its legacy handling for those; that wiring is Step 2/3).
    bool splitForm = false;
    std::string reason;  // human-readable, for logs; empty for Legacy and Split
    std::string code;    // RefusalCode of the underlying error where there was one; empty otherwise
    json legacy;         // Split only: the recombined legacy container (byte-identical to the pre-split file)
};

// Never throws for any JSON input (including non-objects and hostile shapes); every problem becomes a class.
// Check order: container shape -> top-level version -> section layout (A5 inconsistent / one-of-two damaged) ->
// Legacy | (Unsupported pre-check -> RecombineRfc, whose errors map by RefusalCode).
SlotClassification ClassifySlot(const json& file, const MaskTable& mt = MaskTable::V1());

}  // namespace ootsplit

#endif
