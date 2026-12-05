// TASK-004 Checkpoint 4, Step 1: pure startup-scan metadata (the 23 META_KEYS read set; planning repo
// tools/ootsplit/splitlib.py meta_from_blocks is the reference, P9 the property). Vanilla (fileType 0) only: the
// randomizer/speedrun slots keep the game's existing inline extraction. Used by BOTH the legacy-vanilla and the split
// startup scan, on the legacy-form base block, so the two paths are identical by construction.
#ifndef OOTSPLIT_SLOT_META_H
#define OOTSPLIT_SLOT_META_H

#include <optional>
#include <string>

#include "OwnershipCodec.h"

namespace ootsplit {

// The 23 metadata field names, in the Python META_KEYS order.
extern const char* const kMetaKeys[23];

// (base.data, sohStats.data, fileType) -> metadata object with exactly the 23 keys. fileType: null/absent -> 0; any
// other value (including non-integers) yields nullopt. Also nullopt when the pinned scan would throw (a required key
// missing, a present isMasterQuest that is not a boolean, base.data/inventory not an object, playerName/inventory.items shorter than 8/24). `error` (optional) gets
// the reason. statsData must be a JSON object (the pinned scan reads sections["sohStats"]["data"] unconditionally): anything else, including
// null, is nullopt. Individual missing buildVersion* fields inside a valid stats object default to 0 / "".
std::optional<json> ExtractSlotMeta(const json& baseData, const json& statsData, const json& fileType, std::string* error = nullptr);

// Convenience over a legacy-form container (a Legacy file, or ClassifySlot(...).legacy of a Split file): reads
// sections.base.data, sections.sohStats.data (required, must exist) and the top-level fileType.
std::optional<json> ExtractSlotMetaFromContainer(const json& legacyContainer, std::string* error = nullptr);

}  // namespace ootsplit

#endif
