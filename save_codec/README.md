# save_codec (top level) — TASK-004 Checkpoint 3: pure ownership codec

Authorized by planning-repo decision D-037 (`PCMan369/oot-coop-planning`, `DECISIONS.md`). Branch `task-004-split-save`,
cut from exactly `ad4168a4e46be941e51965c6b9ad7ad891310030`. **Not wired into the game**: nothing here is referenced by
`SaveManager.cpp` or any game code, and this is a top-level directory, outside `soh/` altogether, so no `soh/` source glob (`soh/CMakeLists.txt` line 137 globs `soh/*.cpp` relative to `soh/`) can pick it up, and it is not `add_subdirectory`'d. It was previously at `soh/save_codec`; that path was also not matched by the glob (verified with a configure probe), but it was moved out of `soh/` so the separation does not depend on how that glob is read.

## What it is
`OwnershipCodec.{h,cpp}` is a line-for-line C++ port of the planning repo's Python reference
(`tools/ootsplit/{masks,splitlib,rfc_layout}.py`): `Split` / `Recombine` over a legacy `sections.base` container,
the RFC-001 s2 layout mapper (`ToRfc` / `FromRfc`), `CheckIds` (A3/A4), the on-disk entry points `SplitRfc` /
`RecombineRfc`, `SplitState`, ownership validation, `RefusalCode`, and `CanonicalBytes` (sorted keys, compact,
UTF-8 unescaped, no trailing newline). Pure functions over `nlohmann::json`; inputs are `const&` and never mutated; unknown
JSON, U and T data are preserved verbatim; no file IO, clock, randomness, `gSaveContext`, `SaveManager` or libultraship.

`ootsplit_mask_table_v1.h` is the **generated** ownership table, copied byte-for-byte from the planning repo
(`tools/generated/ootsplit_mask_table_v1.h`, sha256 `c4986540957b2f601ca88891243b9e9097ae89d9deb146a5fb12b0833949d85b`). Do not
edit it; regenerate it there (`tools/gen_mask_header.py`) and re-copy. The test checks that the table hashes it embeds reproduce
the golden manifest's `tableSha256`.

## Checkpoint 4 Step 1: slot classification, startup metadata, staged load (pure, still not wired into the game)
- `SlotClassifier.h/.cpp`: `ClassifySlot(json) -> {cls, splitForm, reason, code, legacy}` with classes Legacy / Split / Damaged /
  Incompatible / Inconsistent / Unsupported. Never throws, never mutates, no IO. Split files are recombined in memory only.
  Top-level `version` other than 1 is Incompatible (D3). A legacy file's `sections.base.version` must be an integer 1-4 (the pinned loader's registered base versions): missing or non-integer is Damaged, any other integer is Incompatible. `Unsupported` follows D-041 (amending D-040's D2): a present `fileType`
  that is nonzero or not an integer; or `fileType` absent beside a `randomizer` section (conservative). An explicit integer
  `fileType` 0 is authoritative for vanilla: a `randomizer` or `speedrun` section beside it does not make the file Unsupported and is
  preserved. Legacy Randomizer and speedrun saves stay Legacy.
- `SlotMeta.h/.cpp`: `ExtractSlotMeta` / `ExtractSlotMetaFromContainer`, the 23-key `META_KEYS` read set (vanilla only), mirroring
  `splitlib.meta_from_blocks` except `isMasterQuest`, which follows the pinned C++ `value("isMasterQuest", false)` (absent -> false, boolean as is, anything else unreadable; no truthiness); unreadable input returns `nullopt` with the same reason string the manifest's `expectedMeta.invalid` uses.
- `StagedLoad.h`: header-only `StagedLoad(live, snapshotFn, restoreFn, steps)`; snapshot before step 0, restore on the first
  throwing step, no exception escapes. State outside the snapshot is not restored (documented limit).
- Tests: `tests/SlotClassifierTest.cpp` (`ootsplit_slot_test <golden-dir>`).

## Not included (out of scope so far)
`ReplaceWorld`, `derive_created_at`, migration, format-aware load/write, copy/erase, durability, SaveManager integration, and
D-039's multi-participant WorldState merge (a separate future feature).

## Build and run (host-only, Linux x86_64)
```
cmake -S save_codec -B /tmp/save_codec_build -DOOT_GOLDEN_DIR=<oot-coop-planning>/tools/golden -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/save_codec_build && ctest --test-dir /tmp/save_codec_build --output-on-failure
# sanitizers: add -DOOT_SANITIZE=ON
```
Requires a C++17 compiler and nlohmann-json (the dependency `SaveManager.h` already uses; tested with 3.11.3). The test
consumes the planning repo's golden files **by path**; they are not copied here.

## Known differences from the Python reference
- Section `version`, `schemaVersion`, `maskVersion`: Python compares with `==` (so `true` and `1.0` pass); the C++ codec requires
  an exact integer (fail-closed). Covered by a C++-only test; no golden vector depends on it.
- JSON numbers beyond 64 bits become floating point in nlohmann (Python keeps arbitrary ints); golden vectors are float-free and
  floats are not byte-matched against Python's number formatting.
- Non-codec exceptions (nlohmann parse/type errors) are never expected from the entry points; the malformed-input test checks that
  only `SaveToolError` refusals or success occur.
