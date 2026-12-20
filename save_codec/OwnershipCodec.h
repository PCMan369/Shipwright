// TASK-004 Checkpoint 3: pure ownership codec (RFC-001 s2, s4; planning repo tools/ootsplit/*.py is the reference).
//
// Pure functions over nlohmann::json. No file IO, no clock, no randomness, no gSaveContext, no SaveManager,
// no libultraship. Inputs are taken by const reference and never mutated; outputs never alias inputs.
// Errors are exceptions derived from SaveToolError; RefusalCode() gives the stable golden-vector names.
#ifndef OOTSPLIT_OWNERSHIP_CODEC_H
#define OOTSPLIT_OWNERSHIP_CODEC_H

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

namespace ootsplit {

using json = nlohmann::json;

// ---- errors (same hierarchy as splitlib.py / rfc_layout.py) -----------------------------------------
struct SaveToolError : std::runtime_error { using std::runtime_error::runtime_error; };
struct SplitError : SaveToolError { using SaveToolError::SaveToolError; };
struct QuestMismatchError : SplitError { using SplitError::SplitError; };
struct UnsupportedFileTypeError : SplitError { using SplitError::SplitError; };
struct VersionError : SaveToolError { using SaveToolError::SaveToolError; };
struct InconsistentError : VersionError { using VersionError::VersionError; };  // A5: base beside world/player
struct OwnershipError : SaveToolError { using SaveToolError::SaveToolError; };
struct DamagedError : SaveToolError { using SaveToolError::SaveToolError; };
struct JoinRequired : SaveToolError { using SaveToolError::SaveToolError; };
struct MapperError : SaveToolError { using SaveToolError::SaveToolError; };
struct InvalidIdError : MapperError { using MapperError::MapperError; };  // A3/A4

// Stable language-neutral refusal name: unsupported_file_type | quest_mismatch | inconsistent | version |
// damaged | invalid_id | ownership | split_error. Returns "" for an exception that is not a SaveToolError.
std::string RefusalCode(const std::exception& ex);

// ---- ownership table (built from the generated header ootsplit_mask_table_v1.h) -----------------------
class MaskTable {
  public:
    static const MaskTable& V1();  // immutable singleton
    int version() const;           // maskVersion
    int schemaVersion() const;
    struct Impl;
    const Impl& impl() const { return *impl_; }

  private:
    MaskTable();
    ~MaskTable();
    MaskTable(const MaskTable&) = delete;
    MaskTable& operator=(const MaskTable&) = delete;
    Impl* impl_;
};

// ---- Split / Recombine over the validator-form container (world.data = W tree, player.data = P tree,
//      player.local.{transient,unresolved} = T / U trees) ---------------------------------------------
struct SplitParams {
    std::string campaign_id;
    int64_t created_at = 0;
    std::string player_id;
    int64_t updated_at = 0;
    std::optional<std::string> source_player_id;  // default: player_id
    std::string skulltula_mode = "individual";    // "individual" | "shared"
    std::optional<std::string> quest;             // default: derived from the legacy file ("vanilla" | "mq")
    std::optional<std::string> last_campaign_id;  // null when absent
};

std::string SplitState(const json& container);  // legacy | split | damaged | inconsistent | unknown
json Split(const json& legacy, const MaskTable& mt, const SplitParams& p);
json Recombine(const json& split, const MaskTable& mt);

// ---- RFC-001 s2 physical layout mapper and the on-disk entry points ---------------------------------------
json ToRfc(const json& validatorForm);
json FromRfc(const json& rfc);
void CheckIds(const json& rfc);                                                    // A3/A4 (throws InvalidIdError)
json SplitRfc(const json& legacy, const MaskTable& mt, const SplitParams& p);      // legacy -> on-disk split
json RecombineRfc(const json& rfc, const MaskTable& mt);                           // on-disk split -> legacy

// ---- canonical JSON: sorted keys, compact separators, UTF-8 unescaped, no trailing newline ------------------
std::string CanonicalBytes(const json& j);
bool ContainsFloat(const json& j);

}  // namespace ootsplit

#endif
