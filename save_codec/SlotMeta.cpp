#include "SlotMeta.h"

namespace ootsplit {

const char* const kMetaKeys[23] = {"deaths", "playerName", "healthCapacity", "health", "questItems", "inventoryItems",
                                   "equipment", "upgrades", "isMagicAcquired", "isDoubleMagicAcquired", "rupees", "gsTokens",
                                   "isDoubleDefenseAcquired", "filenameLanguage", "defense", "requiresOriginal",
                                   "requiresMasterQuest", "quest", "fileType", "buildVersionMajor", "buildVersionMinor",
                                   "buildVersionPatch", "buildVersion"};

namespace {

constexpr size_t kPlayerNameLen = 8;
constexpr size_t kInventoryItemsLen = 24;

struct MetaFail {
    std::string what;
};

const json& Req(const json& o, const char* key, const char* what) {
    if (!o.is_object()) throw MetaFail{std::string(what) + " is not an object"};
    auto it = o.find(key);
    if (it == o.end()) throw MetaFail{std::string(what) + "." + key + " missing"};
    return *it;
}

json IntPrefix(const json& v, size_t n, const char* what) {
    if (!v.is_array() || v.size() < n) throw MetaFail{std::string(what) + " is not an array of at least " + std::to_string(n)};
    return json(std::vector<json>(v.begin(), v.begin() + (std::ptrdiff_t)n));
}

json Get(const json& o, const char* key, json dflt) {
    if (!o.is_object()) return dflt;
    auto it = o.find(key);
    return it == o.end() ? dflt : *it;
}

}  // namespace

std::optional<json> ExtractSlotMeta(const json& b, const json& statsData, const json& fileType, std::string* error) {
    try {
        if (!(fileType.is_null() || ((fileType.is_number_integer() || fileType.is_number_unsigned()) && fileType == 0)))
            throw MetaFail{"metadata for this fileType is not modelled (only vanilla is split)"};
        if (!b.is_object()) throw MetaFail{"base.data is not an object"};
        json m = json::object();
        for (const char* k : {"deaths", "healthCapacity", "health", "rupees", "isMagicAcquired", "isDoubleMagicAcquired"})
            m[k] = Req(b, k, "base");
        m["playerName"] = IntPrefix(Req(b, "playerName", "base"), kPlayerNameLen, "base.playerName");
        const json& inv = Req(b, "inventory", "base");
        m["questItems"] = Req(inv, "questItems", "base.inventory");
        m["inventoryItems"] = IntPrefix(Req(inv, "items", "base.inventory"), kInventoryItemsLen, "base.inventory.items");
        m["equipment"] = Req(inv, "equipment", "base.inventory");
        m["upgrades"] = Req(inv, "upgrades", "base.inventory");
        m["gsTokens"] = Req(inv, "gsTokens", "base.inventory");
        m["defense"] = Req(inv, "defenseHearts", "base.inventory");
        m["isDoubleDefenseAcquired"] = Get(b, "isDoubleDefenseAcquired", Get(b, "doubleDefense", json(0)));
        m["filenameLanguage"] = Get(b, "filenameLanguage", json(0));
        // The pinned scan is `baseBlock.value("isMasterQuest", false)`: absent -> false; present must be a JSON boolean (null, numbers,
        // strings, arrays and objects make nlohmann throw, i.e. the slot is unreadable). No truthiness coercion.
        const json mqv = Get(b, "isMasterQuest", json(false));
        if (!mqv.is_boolean()) throw MetaFail{"base.isMasterQuest is not a boolean"};
        const bool mq = mqv.get<bool>();
        m["requiresOriginal"] = !mq;
        m["requiresMasterQuest"] = mq;
        m["quest"] = mq ? 1 : 0;  // QUEST_MASTER : QUEST_NORMAL
        m["fileType"] = 0;
        // The pinned scan reads sections["sohStats"]["data"] unconditionally and calls .value() on it, so missing or non-object
        // stats data makes it reject the slot. Individual missing build-version fields inside a valid stats object keep their defaults.
        if (!statsData.is_object()) throw MetaFail{"sohStats.data is missing or not an object"};
        const json& st = statsData;
        for (const char* k : {"buildVersionMajor", "buildVersionMinor", "buildVersionPatch"}) m[k] = Get(st, k, json(0));
        m["buildVersion"] = Get(st, "buildVersion", json(""));
        return m;
    } catch (const MetaFail& f) {
        if (error) *error = f.what;
        return std::nullopt;
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return std::nullopt;
    }
}

std::optional<json> ExtractSlotMetaFromContainer(const json& c, std::string* error) {
    try {
        if (!c.is_object()) throw MetaFail{"container is not an object"};
        const json& secs = Req(c, "sections", "container");
        const json& base = Req(secs, "base", "sections");
        const json& data = Req(base, "data", "sections.base");
        // Missing sohStats / data is passed on as null so ExtractSlotMeta reports base-section problems first, in the pinned scan's
        // order (base is read before stats), and then rejects the non-object stats data.
        json stats = nullptr;
        auto sit = secs.find("sohStats");
        if (sit != secs.end() && sit->is_object()) {
            auto dit = sit->find("data");
            if (dit != sit->end()) stats = *dit;
        }
        return ExtractSlotMeta(data, stats, Get(c, "fileType", json(nullptr)), error);
    } catch (const MetaFail& f) {
        if (error) *error = f.what;
        return std::nullopt;
    }
}

}  // namespace ootsplit
