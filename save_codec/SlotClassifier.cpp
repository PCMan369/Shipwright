#include "SlotClassifier.h"

#include <exception>

namespace ootsplit {

const char* SlotClassName(SlotClass c) {
    switch (c) {
        case SlotClass::Legacy: return "legacy";
        case SlotClass::Split: return "split";
        case SlotClass::Damaged: return "damaged";
        case SlotClass::Incompatible: return "incompatible";
        case SlotClass::Inconsistent: return "inconsistent";
        case SlotClass::Unsupported: return "unsupported";
    }
    return "damaged";
}

namespace {

SlotClassification Refuse(SlotClass c, bool splitForm, std::string reason, std::string code = "") {
    SlotClassification r;
    r.cls = c;
    r.splitForm = splitForm;
    r.reason = std::move(reason);
    r.code = std::move(code);
    return r;
}

// fileType absent means vanilla (the pinned loader's default); anything else must be the integer 0.
bool FileTypeIsVanilla(const json& file) {
    auto it = file.find("fileType");
    if (it == file.end()) return true;
    return (it->is_number_integer() || it->is_number_unsigned()) && *it == 0;
}

SlotClassification FromError(const std::exception& ex) {
    std::string code = RefusalCode(ex);
    if (dynamic_cast<const InconsistentError*>(&ex)) return Refuse(SlotClass::Inconsistent, true, ex.what(), code);
    if (code == "version") return Refuse(SlotClass::Incompatible, true, ex.what(), code);
    if (code == "unsupported_file_type") return Refuse(SlotClass::Unsupported, true, ex.what(), code);
    // damaged / invalid_id / ownership / quest_mismatch / split_error, and any non-codec exception on hostile JSON
    return Refuse(SlotClass::Damaged, true, ex.what(), code);
}

}  // namespace

SlotClassification ClassifySlot(const json& file, const MaskTable& mt) {
    try {
        if (!file.is_object()) return Refuse(SlotClass::Damaged, false, "save file is not a JSON object");
        auto vit = file.find("version");
        auto sit = file.find("sections");
        const bool hasSections = sit != file.end() && sit->is_object();
        const bool splitForm = hasSections && (sit->contains("world") || sit->contains("player"));
        if (vit == file.end()) return Refuse(SlotClass::Damaged, splitForm, "save has no top-level version");
        if (!(vit->is_number_integer() || vit->is_number_unsigned()))
            return Refuse(SlotClass::Damaged, splitForm, "top-level version is not an integer");
        // D3: an unknown top-level version is refused untouched (the pinned code would assert(false) and load defaults).
        if (*vit != kSupportedTopLevelVersion)
            return Refuse(SlotClass::Incompatible, splitForm, "unsupported top-level save version (this build reads only version 1)", "version");
        if (!hasSections) return Refuse(SlotClass::Damaged, false, "save has no sections object");

        const std::string state = SplitState(file);
        if (state == "inconsistent")
            return Refuse(SlotClass::Inconsistent, true, "base present beside world/player (RFC-001 s4, A5)", "inconsistent");
        if (state == "damaged") return Refuse(SlotClass::Damaged, true, "exactly one of world/player present", "damaged");
        if (state == "unknown") return Refuse(SlotClass::Damaged, false, "no base, world or player section");
        if (state == "legacy") {
            const json& base = (*sit)["base"];
            if (!base.is_object() || !base.contains("data")) return Refuse(SlotClass::Damaged, false, "sections.base has no data");
            auto bv = base.find("version");
            if (bv == base.end() || !(bv->is_number_integer() || bv->is_number_unsigned()))
                return Refuse(SlotClass::Damaged, false, "sections.base.version missing or not an integer");
            if (*bv < kMinBaseLoaderVersion || *bv > kMaxBaseLoaderVersion)
                return Refuse(SlotClass::Incompatible, false, "unsupported base section version (this build reads 1-4)", "version");
            SlotClassification ok;
            ok.cls = SlotClass::Legacy;
            return ok;
        }
        // split form: D2 as amended by D-041, checked before any recombine work. An explicit integer fileType 0 is authoritative:
        // a randomizer or speedrun section beside it does NOT make the file Unsupported (those sections are preserved by the
        // recombine). A present fileType that is nonzero or not an integer is Unsupported. If fileType is absent, a randomizer
        // section is a conservative Unsupported refusal; otherwise the vanilla default applies. Section presence alone is not a
        // reliable discriminator (the pinned SaveManager documents old vanilla saves that contain randomizer sections).
        if (!FileTypeIsVanilla(file)) return Refuse(SlotClass::Unsupported, true, "split form with a non-vanilla fileType (D2)", "unsupported_file_type");
        if (!file.contains("fileType") && sit->contains("randomizer"))
            return Refuse(SlotClass::Unsupported, true, "split form, fileType absent and a randomizer section present (ambiguous, D2)", "unsupported_file_type");
        SlotClassification ok;
        ok.cls = SlotClass::Split;
        ok.splitForm = true;
        ok.legacy = RecombineRfc(file, mt);
        return ok;
    } catch (const std::exception& ex) {
        return FromError(ex);
    } catch (...) {
        return Refuse(SlotClass::Damaged, true, "unknown exception while classifying");
    }
}

}  // namespace ootsplit
