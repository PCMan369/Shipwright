// TASK-004 Checkpoint 3: pure ownership codec. See OwnershipCodec.h. Line-for-line port of
// planning repo tools/ootsplit/{masks,splitlib,rfc_layout}.py; the golden vectors are the contract.
#include "OwnershipCodec.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <tuple>
#include <vector>

#include "ootsplit_mask_table_v1.h"

namespace ootsplit {

namespace {

// -------------------------------------------------------------------------------- JSON helpers
using Obj = json::object_t;

bool IsInt(const json& j) { return j.is_number_integer(); }  // excludes booleans and floats
// Keys are always compared as exact std::string values: JSON object keys may contain embedded NUL bytes.
const json& Get(const json& o, const std::string& k) {
    static const json kNull;
    if (!o.is_object()) return kNull;
    auto it = o.find(k);
    return it == o.end() ? kNull : *it;
}

// Integer equality against a small constant (booleans and floats never match).
bool IntEq(const json& j, int64_t v) {
    if (!IsInt(j)) return false;
    if (j.is_number_unsigned()) return v >= 0 && j.get<uint64_t>() == (uint64_t)v;
    return j.get<int64_t>() == v;
}
bool ToI64(const json& j, int64_t& out) {
    if (!IsInt(j)) return false;
    if (j.is_number_unsigned()) {
        if (j.get<uint64_t>() > (uint64_t)INT64_MAX) return false;
        out = (int64_t)j.get<uint64_t>();
        return true;
    }
    out = j.get<int64_t>();
    return true;
}
bool NonNegInt(const json& j, uint64_t& out) {
    if (!IsInt(j)) return false;
    if (j.is_number_unsigned()) {
        out = j.get<uint64_t>();
        return true;
    }
    int64_t v = j.get<int64_t>();
    if (v < 0) return false;
    out = (uint64_t)v;
    return true;
}

// ---------------------------------------------------------------------------------------- addresses
struct Key {
    bool isInt;
    int64_t i;
    std::string s;
};
using Addr = std::vector<Key>;
Key KS(const std::string& s) { return Key{false, 0, s}; }
Key KI(int64_t i) { return Key{true, i, std::string()}; }

std::string AddrText(const Addr& a) {
    std::string r;
    for (const Key& k : a) {
        if (!r.empty()) r += ".";
        r += k.isInt ? std::to_string(k.i) : k.s;
    }
    return r.empty() ? "(root)" : r;
}

}  // namespace

// ----------------------------------------------------------------------------------- MaskTable
struct MaskTable::Impl {
    struct FieldInfo {
        Layout layout;
        int width;
        int words;
    };
    std::map<std::string, FieldInfo> fields;
    std::map<std::vector<std::string>, Owner> whole;
    std::map<std::tuple<std::string, int, int, int>, std::array<uint32_t, 3>> masks;
    std::map<std::string, int> sceneKeyIndex;
};

MaskTable::MaskTable() : impl_(new Impl) {
    for (size_t i = 0; i < kWordFieldCount; i++)
        impl_->fields[kWordFields[i].name] = {kWordFields[i].layout, kWordFields[i].width, kWordFields[i].words};
    for (size_t i = 0; i < kSceneKeyCount; i++) impl_->sceneKeyIndex[kSceneKeys[i]] = (int)i;
    for (size_t i = 0; i < kWholeFieldCount; i++) {
        std::vector<std::string> path;
        std::string cur;
        for (const char* c = kWholeFields[i].path;; c++) {
            if (*c == '.' || *c == '\0') {
                path.push_back(cur);
                cur.clear();
                if (*c == '\0') break;
            } else {
                cur += *c;
            }
        }
        impl_->whole[path] = kWholeFields[i].owner;
    }
    for (size_t i = 0; i < kWordMaskCount; i++) {
        const WordMask& m = kWordMasks[i];
        impl_->masks[std::make_tuple(std::string(m.field), m.scene, m.key, m.word)] = {m.w, m.p, m.t};
    }
}
MaskTable::~MaskTable() { delete impl_; }
const MaskTable& MaskTable::V1() {
    static const MaskTable* t = new MaskTable();
    return *t;
}
int MaskTable::version() const { return kMaskVersion; }
int MaskTable::schemaVersion() const { return kSchemaVersion; }

namespace {

struct Loc {
    bool ok = false;
    std::string field;
    int scene = -1;
    int key = -1;
    int word = 0;
};

// splitlib: MaskTable.locate
Loc Locate(const MaskTable& mt, const Addr& a) {
    const auto& im = mt.impl();
    Loc r;
    size_t n = a.size();
    if (n == 2 && !a[0].isInt && a[1].isInt) {
        auto it = im.fields.find(a[0].s);
        if (it != im.fields.end() && it->second.layout == Layout::List) {
            r.ok = true;
            r.field = a[0].s;
            r.word = (int)a[1].i;
            if (a[1].i < 0 || a[1].i > 0x7fffffff) r.word = -2;  // never present in the table: all-U
            return r;
        }
    }
    if (n == 2 && !a[0].isInt && !a[1].isInt && a[0].s == "inventory" && a[1].s == "questItems") {
        r.ok = true;
        r.field = "questItems";
        r.word = 0;
        return r;
    }
    if (n == 3 && !a[0].isInt && a[0].s == "sceneFlags" && a[1].isInt && !a[2].isInt) {
        auto k = im.sceneKeyIndex.find(a[2].s);
        if (k != im.sceneKeyIndex.end()) {
            r.ok = true;
            r.field = "sceneFlags";
            r.scene = (a[1].i < 0 || a[1].i > 0x7fffffff) ? -2 : (int)a[1].i;
            r.key = k->second;
            return r;
        }
    }
    return r;
}

void ClassMasks(const MaskTable& mt, const Loc& l, uint32_t& w, uint32_t& p, uint32_t& t) {
    auto it = mt.impl().masks.find(std::make_tuple(l.field, l.scene, l.key, l.word));
    if (it == mt.impl().masks.end()) {
        w = p = t = 0;
        return;
    }
    w = it->second[0];
    p = it->second[1];
    t = it->second[2];
}

// 'W' / 'P' or 0 (MaskTable.whole_class)
char WholeClass(const MaskTable& mt, const Addr& a) {
    std::vector<std::string> path;
    for (const Key& k : a) {
        if (k.isInt) return 0;
        path.push_back(k.s);
    }
    auto it = mt.impl().whole.find(path);
    return it == mt.impl().whole.end() ? 0 : (char)it->second;
}

// ------------------------------------------------------------------------------- tree building
json ContainerFor(const Key& next) { return next.isInt ? json::array() : json::object(); }

json* Step(json* node, const Key& key, const json& fresh) {
    if (key.isInt) {
        if (!node->is_array()) throw SplitError("tree shape conflict at index " + std::to_string(key.i));
        while ((int64_t)node->size() <= key.i) node->push_back(nullptr);
        json& e = (*node)[(size_t)key.i];
        if (e.is_null()) e = fresh;
        return &e;
    }
    if (!node->is_object()) throw SplitError("tree shape conflict at key " + key.s);
    auto it = node->find(key.s);
    if (it == node->end()) it = node->emplace(key.s, fresh).first;
    return &it.value();
}

void Put(json& root, const Addr& addr, const json& value) {
    json* node = &root;
    for (size_t i = 0; i + 1 < addr.size(); i++) node = Step(node, addr[i], ContainerFor(addr[i + 1]));
    const Key& last = addr.back();
    if (last.isInt) {
        if (!node->is_array()) throw SplitError("tree shape conflict at index " + std::to_string(last.i));
        while ((int64_t)node->size() <= last.i) node->push_back(nullptr);
        (*node)[(size_t)last.i] = value;
    } else {
        if (!node->is_object()) throw SplitError("tree shape conflict at key " + last.s);
        (*node)[last.s] = value;
    }
}

void Ensure(json& root, const Addr& addr, const json& empty) {
    if (addr.empty()) return;
    json* node = &root;
    for (size_t i = 0; i < addr.size(); i++) {
        json fresh = (i + 1 == addr.size()) ? empty : ContainerFor(addr[i + 1]);
        node = Step(node, addr[i], fresh);
    }
}

// splitlib._merge: None (JSON null / absent) = no contribution.
json Merge(const json& a, const json& b, bool strictLen) {
    if (a.is_null()) return b;
    if (b.is_null()) return a;
    if (a.is_object() && b.is_object()) {
        json out = json::object();
        for (auto it = a.begin(); it != a.end(); ++it) out[it.key()] = Merge(it.value(), Get(b, it.key()), strictLen);
        for (auto it = b.begin(); it != b.end(); ++it)
            if (!a.contains(it.key())) out[it.key()] = Merge(json(), it.value(), strictLen);
        return out;
    }
    if (a.is_array() && b.is_array()) {
        if (strictLen && b.size() > a.size()) throw OwnershipError("component list longer than the verbatim skeleton");
        size_t n = std::max(a.size(), b.size());
        json out = json::array();
        static const json kNull;
        for (size_t i = 0; i < n; i++) out.push_back(Merge(i < a.size() ? a[i] : kNull, i < b.size() ? b[i] : kNull, strictLen));
        return out;
    }
    if (IsInt(a) && IsInt(b)) {
        uint64_t ua, ub;
        if (NonNegInt(a, ua) && NonNegInt(b, ub)) {
            if (ua & ub) throw OwnershipError("components claim the same bits");
            return json((uint64_t)(ua | ub));
        }
        int64_t x, y;  // a negative word: two's complement over int64, as Python's & and | give for these ranges
        if (!ToI64(a, x) || !ToI64(b, y)) throw OwnershipError("word value out of the supported range");
        if (x & y) throw OwnershipError("components claim the same bits");
        return json((int64_t)(x | y));
    }
    throw OwnershipError("components conflict on a non-word value");
}

struct Trees {
    json W = json::object(), P = json::object(), T = json::object(), U = json::object();
};

void Walk(const MaskTable& mt, const json& node, Addr& addr, Trees& t) {
    Loc loc = Locate(mt, addr);
    uint64_t word = 0;
    if (loc.ok && NonNegInt(node, word)) {
        uint32_t w, p, tt;
        ClassMasks(mt, loc, w, p, tt);
        if (w) Put(t.W, addr, json((uint64_t)(word & w)));
        if (p) Put(t.P, addr, json((uint64_t)(word & p)));
        if (tt) Put(t.T, addr, json((uint64_t)(word & tt)));
        Put(t.U, addr, json((uint64_t)(word & ~(uint64_t)(w | p | tt))));
        return;
    }
    char wc = addr.empty() ? 0 : WholeClass(mt, addr);
    if (wc) {
        Put(wc == 'W' ? t.W : t.P, addr, node);
        return;
    }
    if (node.is_object()) {
        Ensure(t.U, addr, json::object());
        for (auto it = node.begin(); it != node.end(); ++it) {
            addr.push_back(KS(it.key()));
            Walk(mt, it.value(), addr, t);
            addr.pop_back();
        }
    } else if (node.is_array()) {
        Ensure(t.U, addr, json::array());
        for (size_t i = 0; i < node.size(); i++) {
            addr.push_back(KI((int64_t)i));
            Walk(mt, node[i], addr, t);
            addr.pop_back();
        }
    } else {
        Put(t.U, addr, node);
    }
}

Trees SplitData(const json& data, const MaskTable& mt) {
    if (!data.is_object()) throw SplitError("base.data must be a JSON object");
    Trees t;
    Addr a;
    Walk(mt, data, a, t);
    return t;
}

// splitlib.validate_component: ownership enforcement. cls in W/P/T/U.
void ValidateChk(const MaskTable& mt, const json& node, Addr& addr, char cls, bool inList, std::vector<std::string>& bad) {
    if (node.is_null() && inList) return;
    Loc loc = Locate(mt, addr);
    if (loc.ok) {
        uint32_t w, p, t;
        ClassMasks(mt, loc, w, p, t);
        uint64_t v = 0;
        bool word = NonNegInt(node, v);
        if (cls == 'U') {
            if (word && (v & (uint64_t)(w | p | t))) bad.push_back("U tree carries classified bits at " + AddrText(addr));
        } else if (!word) {
            bad.push_back(std::string(1, cls) + " tree has non-word value at " + AddrText(addr));
        } else {
            uint32_t own = cls == 'W' ? w : cls == 'P' ? p : t;
            if (v & ~(uint64_t)own) bad.push_back(std::string(1, cls) + " tree has bits outside its mask at " + AddrText(addr));
        }
        return;
    }
    char wc = addr.empty() ? 0 : WholeClass(mt, addr);
    if (wc) {
        if (wc != cls) bad.push_back(std::string(1, cls) + " tree holds class-" + std::string(1, wc) + " field " + AddrText(addr));
        return;
    }
    if (node.is_object()) {
        for (auto it = node.begin(); it != node.end(); ++it) {
            addr.push_back(KS(it.key()));
            ValidateChk(mt, it.value(), addr, cls, false, bad);
            addr.pop_back();
        }
    } else if (node.is_array()) {
        for (size_t i = 0; i < node.size(); i++) {
            addr.push_back(KI((int64_t)i));
            ValidateChk(mt, node[i], addr, cls, true, bad);
            addr.pop_back();
        }
    } else if (cls != 'U') {
        bad.push_back(std::string(1, cls) + " tree holds unclassified data at " + AddrText(addr));
    }
}

void ValidateComponent(const json& tree, char cls, const MaskTable& mt) {
    std::vector<std::string> bad;
    if (!tree.is_null() && !tree.is_object()) {
        bad.push_back("component payload is not an object");
    } else {
        Addr a;
        json empty = json::object();
        ValidateChk(mt, tree.is_null() ? empty : tree, a, cls, false, bad);
    }
    if (!bad.empty()) {
        std::string m;
        for (size_t i = 0; i < bad.size() && i < 8; i++) m += (i ? "; " : "") + bad[i];
        throw OwnershipError(m + (bad.size() > 8 ? " ..." : ""));
    }
}

json RecombineData(const json& W, const json& P, const json& T, const json& U) {
    json acc = U.is_null() ? json::object() : U;
    for (const json* tree : {&W, &P, &T}) acc = Merge(acc, *tree, true);
    return acc;
}

// ---------------------------------------------------------------------------------- container
const json& SectionsOf(const json& c) {
    if (!c.is_object() || !c.contains("sections") || !c["sections"].is_object())
        throw SplitError("not a save container (needs a 'sections' object)");
    return c["sections"];
}

std::string FileTypeName(int64_t ft) {
    switch (ft) {
        case 0: return "vanilla";
        case 1: return "rando";
        case 2: return "preset";
        case 3: return "spoiler";
        case 4: return "speedrun";
        default: return "unknown";
    }
}

// splitlib.unsupported_reason: empty string = splittable vanilla save.
std::string UnsupportedReason(const json& c) {
    const json& secs = Get(c, "sections");
    if (c.is_object() && c.contains("fileType")) {
        const json& ft = c["fileType"];
        if (!IsInt(ft)) return "fileType is not an integer (pinned loader expects the FileType enum)";
        if (!IntEq(ft, 0)) {
            int64_t v = 0;
            bool fits = ToI64(ft, v);
            return "fileType " + (fits ? std::to_string(v) : std::string("(out of range)")) + " (" + (fits ? FileTypeName(v) : "unknown") +
                   ") is not split; only vanilla (0) is supported";
        }
        return "";
    }
    if (secs.is_object() && secs.contains("randomizer"))
        return "fileType absent and a randomizer section is present (ambiguous legacy file)";
    return "";
}

std::string DeriveQuest(const json& c) {
    std::string reason = UnsupportedReason(c);
    if (!reason.empty()) throw UnsupportedFileTypeError(reason);
    const json& data = Get(Get(Get(c, "sections"), "base"), "data");
    const json& mq = Get(data, "isMasterQuest");
    return (data.is_object() && mq.is_boolean() && mq.get<bool>()) ? "mq" : "vanilla";
}

void CheckVersions(const json& c, const MaskTable& mt) {
    const json& secs = SectionsOf(c);
    for (const char* name : {"world", "player"}) {
        if (!secs.contains(name)) throw DamagedError(std::string("section ") + name + " missing");
        const json& sec = secs[name];
        if (!sec.is_object() || !Get(sec, "data").is_object()) throw DamagedError(std::string("section ") + name + " malformed");
        // Python compares with ==, which also accepts true and 1.0; the C++ codec fails closed (integer only).
        const json& v = Get(sec, "version");
        if (!IntEq(v, mt.schemaVersion())) throw VersionError(std::string("section ") + name + " version unsupported");
        const json& d = sec["data"];
        if (!IntEq(Get(d, "schemaVersion"), mt.schemaVersion()))
            throw VersionError(std::string(name) + ".schemaVersion unsupported");
        if (!IntEq(Get(d, "maskVersion"), mt.version()))
            throw VersionError(std::string(name) + ".maskVersion unsupported");
    }
    if (secs["world"]["data"]["maskVersion"] != secs["player"]["data"]["maskVersion"])
        throw VersionError("world/player maskVersion mismatch");
}

constexpr int64_t kBaseLoaderVersions[] = {1, 2, 3, 4};
constexpr int64_t kSplitBaseVersion = 4;

void CheckStateForRecombine(const json& c) {
    std::string st = SplitState(c);
    if (st == "inconsistent") throw InconsistentError("base present beside world/player (RFC-001 s4, A5): refused, file untouched");
    if (st == "damaged") throw DamagedError("exactly one of world/player present (damaged; recover per RFC s5)");
    if (st != "split") throw SplitError("container is not split (state " + st + ")");
}

}  // namespace

std::string SplitState(const json& c) {
    const json& secs = SectionsOf(c);
    bool hw = secs.contains("world"), hp = secs.contains("player"), hb = secs.contains("base");
    if (hb && (hw || hp)) return "inconsistent";
    if (hw && hp) return "split";
    if (hw != hp) return "damaged";
    return hb ? "legacy" : "unknown";
}

json Split(const json& container, const MaskTable& mt, const SplitParams& p) {
    std::string state = SplitState(container);
    if (state == "inconsistent") throw InconsistentError("base present beside world/player (RFC-001 s4, A5): refused, file untouched");
    if (state != "legacy") throw SplitError("cannot split a container in state " + state);
    std::string reason = UnsupportedReason(container);
    if (!reason.empty()) throw UnsupportedFileTypeError("not split: " + reason + " (D-021)");
    if (p.skulltula_mode != "individual" && p.skulltula_mode != "shared") throw SplitError("skulltula_mode must be 'individual' or 'shared'");
    const json& secs = container["sections"];
    const json& base = secs["base"];
    if (!base.is_object() || !base.contains("data")) throw SplitError("sections.base has no data");
    Trees t = SplitData(base["data"], mt);
    std::string quest = p.quest ? *p.quest : DeriveQuest(container);
    json gsConsumed = json::array();
    if (p.skulltula_mode == "shared") {
        const json& gs = Get(base["data"], "gsFlags");
        if (gs.is_array() && std::all_of(gs.begin(), gs.end(), IsInt)) gsConsumed = gs;
    }
    json campaign = {{"id", p.campaign_id}, {"createdAt", p.created_at}, {"quest", quest},
                     {"skulltulaMode", p.skulltula_mode}, {"skulltulaModeLockedAtRevision", nullptr}};
    json world = {{"schemaVersion", mt.schemaVersion()}, {"maskVersion", mt.version()}, {"campaign", campaign},
                  {"revision", 0}, {"sourcePlayerId", p.source_player_id ? *p.source_player_id : p.player_id},
                  {"updatedAt", p.updated_at}, {"gsConsumed", gsConsumed}, {"completion", json::object()},
                  {"data", t.W}};
    if (!IsInt(Get(base, "version"))) throw SplitError("sections.base.version missing or not an integer");
    if (!IntEq(base["version"], kSplitBaseVersion))
        throw VersionError("sections.base.version: only v" + std::to_string(kSplitBaseVersion) + " is split (migrate at a full save first)");
    int64_t index = 0;  // canonical sorted order (A1): position of "base" among the section keys
    for (auto it = secs.begin(); it != secs.end(); ++it)
        if (it.key() < "base") index++;
    json meta = json::object();
    for (auto it = base.begin(); it != base.end(); ++it)
        if (it.key() != "data") meta[it.key()] = it.value();
    json player = {{"schemaVersion", mt.schemaVersion()}, {"maskVersion", mt.version()}, {"playerId", p.player_id},
                   {"lastCampaignId", p.last_campaign_id ? json(*p.last_campaign_id) : json(nullptr)},
                   {"baseSection", {{"index", index}, {"meta", meta}}},
                   {"data", t.P}, {"local", {{"transient", t.T}, {"unresolved", t.U}}}};
    json out = container;  // deep copy: other sections and top-level keys are preserved verbatim
    json& os = out["sections"];
    os.erase("base");
    os["world"] = {{"version", mt.schemaVersion()}, {"data", world}};
    os["player"] = {{"version", mt.schemaVersion()}, {"data", player}};
    return out;
}

json Recombine(const json& container, const MaskTable& mt) {
    CheckStateForRecombine(container);
    CheckVersions(container, mt);
    const json& secs = container["sections"];
    const json& world = secs["world"]["data"];
    const json& player = secs["player"]["data"];
    const json& local = Get(player, "local");
    if (!local.is_object()) throw DamagedError("player.local missing");
    const json& W = Get(world, "data");
    const json& P = Get(player, "data");
    const json& T = Get(local, "transient");
    const json& U = Get(local, "unresolved");
    ValidateComponent(W, 'W', mt);
    ValidateComponent(P, 'P', mt);
    ValidateComponent(T, 'T', mt);
    ValidateComponent(U, 'U', mt);
    json data = RecombineData(W, P, T, U);
    const json& bs = Get(player, "baseSection");
    if (!bs.is_object() || !Get(bs, "meta").is_object() || !IsInt(Get(bs, "index"))) throw DamagedError("player.baseSection malformed");
    const json& meta = bs["meta"];
    if (meta.contains("data")) throw DamagedError("player.baseSection.meta must not contain 'data'");
    if (!IsInt(Get(meta, "version"))) throw DamagedError("player.baseSection.meta.version missing or not an integer");
    if (std::none_of(std::begin(kBaseLoaderVersions), std::end(kBaseLoaderVersions), [&](int64_t v) { return IntEq(meta["version"], v); }))
        throw VersionError("base section version has no registered loader");
    int64_t expect = 0;
    for (auto it = secs.begin(); it != secs.end(); ++it)
        if (it.key() != "world" && it.key() != "player" && it.key() < "base") expect++;
    if (!IntEq(bs["index"], expect)) throw DamagedError("player.baseSection.index does not match canonical sorted order");
    json base = meta;
    base["data"] = data;
    json out = container;
    json& os = out["sections"];
    os.erase("world");
    os.erase("player");
    os["base"] = base;
    return out;
}

// -------------------------------------------------------------------------------- RFC mapper
namespace {

using Names = std::vector<const char*>;
const Names kWorldClock = {"dayTime", "nightFlag", "totalDays", "linkAge"};
const Names kWorldFlags = {"eventChkInf", "itemGetInf", "infTable"};
const char* const kWorldScenes = "sceneFlags";
const char* const kWorldMap = "worldMapAreaData";
const Names kWorldHeader = {"schemaVersion", "maskVersion", "campaign", "revision", "sourcePlayerId", "updatedAt", "gsConsumed", "completion"};
const Names kClaimFlags = {"eventChkInf", "itemGetInf", "infTable"};
const char* const kClaimScenes = "sceneFlags";
const char* const kClaimGs = "gsFlags";
const Names kPlayerHeader = {"schemaVersion", "maskVersion", "playerId", "lastCampaignId", "baseSection"};

Names Plus(Names a, std::initializer_list<const char*> more) {
    a.insert(a.end(), more.begin(), more.end());
    return a;
}
bool In(const Names& n, const std::string& k) {
    return std::any_of(n.begin(), n.end(), [&](const char* x) { return k == x; });
}

void Need(const json& d, const Names& keys, const char* what) {
    if (!d.is_object()) throw MapperError(std::string(what) + " is not an object");
    for (const char* k : keys)
        if (!d.contains(k)) throw MapperError(std::string(what) + " lacks " + k);
}
void Only(const json& d, const Names& allowed, const char* what) {
    if (!d.is_object()) throw MapperError(std::string(what) + " is not an object");
    for (auto it = d.begin(); it != d.end(); ++it)
        if (!In(allowed, it.key())) throw MapperError(std::string(what) + " has unknown key: " + it.key());
}
void Copy(json& out, const json& from, const Names& keys, bool onlyIfPresent) {
    for (const char* k : keys) {
        if (from.contains(k)) out[k] = from[k];
        else if (!onlyIfPresent) out[k] = nullptr;
    }
}

json WorldToRfc(const json& w) {
    Names hd = Plus(kWorldHeader, {"data"});
    Need(w, hd, "world");
    Only(w, hd, "world");
    const json& tree = w["data"];
    if (!tree.is_object()) throw MapperError("world.data is not an object");
    Names known = Plus(kWorldClock, {});
    for (const char* k : kWorldFlags) known.push_back(k);
    known.push_back(kWorldScenes);
    known.push_back(kWorldMap);
    Only(tree, known, "world W tree");
    json out = json::object();
    Copy(out, w, kWorldHeader, false);
    out["clock"] = json::object();
    Copy(out["clock"], tree, kWorldClock, true);
    out["flags"] = json::object();
    Copy(out["flags"], tree, kWorldFlags, true);
    if (tree.contains(kWorldScenes)) out["scenes"] = tree[kWorldScenes];
    if (tree.contains(kWorldMap)) out["worldMapAreaData"] = tree[kWorldMap];
    return out;
}

json WorldFromRfc(const json& w) {
    Need(w, Plus(kWorldHeader, {"clock", "flags"}), "RFC world");
    Only(w, Plus(kWorldHeader, {"clock", "flags", "scenes", "worldMapAreaData"}), "RFC world");
    Only(w["clock"], kWorldClock, "world.clock");
    Only(w["flags"], kWorldFlags, "world.flags");
    json tree = json::object();
    for (auto it = w["clock"].begin(); it != w["clock"].end(); ++it) tree[it.key()] = it.value();
    for (auto it = w["flags"].begin(); it != w["flags"].end(); ++it) tree[it.key()] = it.value();
    if (w.contains("scenes")) tree[kWorldScenes] = w["scenes"];
    if (w.contains("worldMapAreaData")) tree[kWorldMap] = w["worldMapAreaData"];
    json out = json::object();
    Copy(out, w, kWorldHeader, false);
    out["data"] = tree;
    return out;
}

Names ClaimKeys() {
    Names k = kClaimFlags;
    k.push_back(kClaimScenes);
    k.push_back(kClaimGs);
    return k;
}

json PlayerToRfc(const json& p) {
    Names hd = Plus(kPlayerHeader, {"data", "local"});
    Need(p, hd, "player");
    Only(p, hd, "player");
    const json& tree = p["data"];
    if (!tree.is_object()) throw MapperError("player.data is not an object");
    Names claimKeys = ClaimKeys();
    json out = json::object();
    Copy(out, p, kPlayerHeader, false);
    out["progress"] = json::object();
    for (auto it = tree.begin(); it != tree.end(); ++it)
        if (!In(claimKeys, it.key())) out["progress"][it.key()] = it.value();
    json claims = {{"flags", json::object()}};
    Copy(claims["flags"], tree, kClaimFlags, true);
    if (tree.contains(kClaimScenes)) claims["scenes"] = tree[kClaimScenes];
    if (tree.contains(kClaimGs)) claims["gsFlags"] = tree[kClaimGs];
    out["claims"] = claims;
    const json& loc = p["local"];
    Need(loc, {"transient", "unresolved"}, "player.local");
    Only(loc, {"transient", "unresolved"}, "player.local");
    out["local"] = {{"unresolved", loc["unresolved"]}, {"transient", loc["transient"]}};
    return out;
}

json PlayerFromRfc(const json& p) {
    Need(p, Plus(kPlayerHeader, {"progress", "claims", "local"}), "RFC player");
    Only(p, Plus(kPlayerHeader, {"progress", "claims", "local"}), "RFC player");
    const json& claims = p["claims"];
    Need(claims, {"flags"}, "player.claims");
    Only(claims, {"flags", "scenes", "gsFlags"}, "player.claims");
    Only(claims["flags"], kClaimFlags, "player.claims.flags");
    if (!p["progress"].is_object()) throw MapperError("player.progress is not an object");
    Names claimKeys = ClaimKeys();
    for (auto it = p["progress"].begin(); it != p["progress"].end(); ++it)
        if (In(claimKeys, it.key())) throw MapperError("player.progress holds claim key: " + it.key());
    json tree = p["progress"];
    for (auto it = claims["flags"].begin(); it != claims["flags"].end(); ++it) tree[it.key()] = it.value();
    if (claims.contains("scenes")) tree[kClaimScenes] = claims["scenes"];
    if (claims.contains("gsFlags")) tree[kClaimGs] = claims["gsFlags"];
    const json& loc = p["local"];
    Need(loc, {"transient", "unresolved"}, "player.local");
    Only(loc, {"transient", "unresolved"}, "player.local");
    json out = json::object();
    Copy(out, p, kPlayerHeader, false);
    out["data"] = tree;
    out["local"] = {{"transient", loc["transient"]}, {"unresolved", loc["unresolved"]}};
    return out;
}

const json& Sec(const json& c, const char* name) {
    const json& secs = Get(c, "sections");
    if (!secs.is_object() || !secs.contains(name)) throw MapperError(std::string("container lacks sections.") + name);
    const json& sec = secs[name];
    if (!sec.is_object() || sec.size() != 2 || !sec.contains("version") || !sec.contains("data"))
        throw MapperError(std::string("sections.") + name + " must be exactly {version, data}");
    return sec;
}

void NeedSplit(const json& c, const char* what) {
    std::string st = SplitState(c);
    if (st == "inconsistent") throw InconsistentError("base present beside world/player (RFC-001 s4, A5): refused, file untouched");
    if (st == "damaged") throw DamagedError("exactly one of world/player present (damaged; recover per RFC s5)");
    if (st != "split") throw MapperError(std::string(what) + " needs a split container (state " + st + ")");
}

bool IsId(const json& v) {
    if (!v.is_string()) return false;
    const std::string& s = v.get_ref<const std::string&>();
    if (s.size() != 32) return false;  // whole-string match: no trailing newline allowance
    return std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
bool IsMs(const json& v) {
    uint64_t x;
    return NonNegInt(v, x);
}

}  // namespace

json ToRfc(const json& c) {
    NeedSplit(c, "to_rfc");
    const json& w = Sec(c, "world");
    const json& p = Sec(c, "player");
    json out = c;
    out["sections"]["world"] = {{"version", w["version"]}, {"data", WorldToRfc(w["data"])}};
    out["sections"]["player"] = {{"version", p["version"]}, {"data", PlayerToRfc(p["data"])}};
    return out;
}

json FromRfc(const json& c) {
    NeedSplit(c, "from_rfc");
    const json& w = Sec(c, "world");
    const json& p = Sec(c, "player");
    json out = c;
    out["sections"]["world"] = {{"version", w["version"]}, {"data", WorldFromRfc(w["data"])}};
    out["sections"]["player"] = {{"version", p["version"]}, {"data", PlayerFromRfc(p["data"])}};
    return out;
}

void CheckIds(const json& rfc) {
    const json& secs = Get(rfc, "sections");
    const json& ws = Get(secs, "world");
    const json& ps = Get(secs, "player");
    const json& w = secs.is_object() && ws.is_object() ? Get(ws, "data") : Get(json(), "x");
    const json& p = secs.is_object() && ps.is_object() ? Get(ps, "data") : Get(json(), "x");
    if (!w.is_object() || !p.is_object()) throw MapperError("check_ids needs world and player sections");
    const json& camp = Get(w, "campaign");
    if (!camp.is_object()) throw MapperError("world.campaign is not an object");
    std::string problems;
    auto add = [&](const char* m) { problems += (problems.empty() ? "" : "; "); problems += m; };
    if (!IsId(Get(camp, "id"))) add("campaign.id is not 128-bit lowercase hex");
    if (!IsId(Get(p, "playerId"))) add("playerId is not 128-bit lowercase hex");
    if (!Get(w, "sourcePlayerId").is_string()) add("sourcePlayerId is not a string");  // type only (RFC s2)
    if (!p.contains("lastCampaignId") || !(p["lastCampaignId"].is_null() || p["lastCampaignId"].is_string()))
        add("lastCampaignId is neither a string nor null");
    if (!IsMs(Get(camp, "createdAt"))) add("campaign.createdAt is not a non-negative integer (Unix ms)");
    if (!IsMs(Get(w, "updatedAt"))) add("updatedAt is not a non-negative integer (Unix ms)");
    if (!problems.empty()) throw InvalidIdError(problems);
}

json SplitRfc(const json& legacy, const MaskTable& mt, const SplitParams& p) {
    json rfc = ToRfc(Split(legacy, mt, p));
    CheckIds(rfc);
    return rfc;
}

json RecombineRfc(const json& rfc, const MaskTable& mt) {
    NeedSplit(rfc, "recombine_rfc");
    CheckIds(rfc);
    return Recombine(FromRfc(rfc), mt);
}

// ------------------------------------------------------------------------------ canonical JSON
std::string CanonicalBytes(const json& j) {
    // nlohmann::json keeps object keys sorted (std::map) and dump(-1) is compact; ensure_ascii=false.
    return j.dump(-1, ' ', false, json::error_handler_t::strict);
}

bool ContainsFloat(const json& j) {
    if (j.is_number_float()) return true;
    if (j.is_object() || j.is_array()) {
        for (const json& v : j)
            if (ContainsFloat(v)) return true;
    }
    return false;
}

std::string RefusalCode(const std::exception& ex) {
    if (dynamic_cast<const UnsupportedFileTypeError*>(&ex)) return "unsupported_file_type";
    if (dynamic_cast<const QuestMismatchError*>(&ex)) return "quest_mismatch";
    if (dynamic_cast<const InconsistentError*>(&ex)) return "inconsistent";
    if (dynamic_cast<const VersionError*>(&ex)) return "version";
    if (dynamic_cast<const DamagedError*>(&ex)) return "damaged";
    if (dynamic_cast<const InvalidIdError*>(&ex)) return "invalid_id";
    if (dynamic_cast<const MapperError*>(&ex)) return "damaged";
    if (dynamic_cast<const OwnershipError*>(&ex)) return "ownership";
    if (dynamic_cast<const SplitError*>(&ex)) return "split_error";
    return "";
}

}  // namespace ootsplit
