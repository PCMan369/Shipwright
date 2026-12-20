// TASK-004 Checkpoint 5: exception-safe save-block cache operations.
// This small helper is shared by SaveManager and host-only regression tests.
#ifndef OOTSPLIT_SAVE_BLOCK_CACHE_H
#define OOTSPLIT_SAVE_BLOCK_CACHE_H

#include <utility>

namespace ootsplit {

// Invalidate the old key before loading. A failed load leaves the old value unreachable by key,
// and the next request for that old slot must reload it rather than trusting a partially loaded block.
template <typename Json, typename Loader>
void EnsureCachedSaveBlockForSlot(int requestedSlot, int& cachedSlot, Json& cachedBlock, Loader&& loader) {
    if (cachedSlot == requestedSlot) return;
    cachedSlot = -1;
    try {
        Json candidate = std::forward<Loader>(loader)(requestedSlot);
        cachedBlock.swap(candidate);
        cachedSlot = requestedSlot;
    } catch (...) {
        cachedSlot = -1;
        throw;
    }
}

// Run a save-handler mutation against a working copy. Exceptions cannot leave half-written JSON
// in the shared cache (for example, when a section handler throws after changing an earlier field).
template <typename Json, typename Mutator>
void MutateSaveBlockTransactionally(Json& cachedBlock, Mutator&& mutator) {
    Json previous = cachedBlock;
    try {
        std::forward<Mutator>(mutator)();
    } catch (...) {
        cachedBlock.swap(previous);
        throw;
    }
}

}  // namespace ootsplit

#endif
