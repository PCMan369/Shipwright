// TASK-004 Checkpoint 4, Step 1: host-only tests for ClassifySlot, ExtractSlotMeta and StagedLoad.
// usage: ootsplit_slot_test <golden-dir>   (the planning repo's tools/golden, consumed by path, never copied)
#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "../SlotClassifier.h"
#include "../SlotMeta.h"
#include "../StagedLoad.h"

using namespace ootsplit;

static int g_checks = 0, g_failed = 0;
#define CHECK_MSG(cond, msg)                                                                                         \
    do {                                                                                                             \
        g_checks++;                                                                                                  \
        if (!(cond)) {                                                                                               \
            g_failed++;                                                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s [%s]\n", __FILE__, __LINE__, #cond, std::string(msg).c_str());      \
        }                                                                                                            \
    } while (0)
#define CHECK(cond) CHECK_MSG(cond, "")

static bool ReadFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}
static json LoadJson(const std::string& path) {
    std::string s;
    bool ok = ReadFile(path, s);
    CHECK_MSG(ok, path);
    return ok ? json::parse(s) : json();
}
static const char* N(SlotClass c) { return SlotClassName(c); }

struct Pair { std::string id; bool real; json legacy, split, meta; };
static std::vector<Pair> g_pairs;
static std::vector<std::pair<std::string, json>> g_refusalIn;  // id, input
static std::vector<std::string> g_refusalOp, g_refusalExpect;

// ------------------------------------------------------------------------------ golden vectors
static void Golden(const std::string& dir) {
    json man = LoadJson(dir + "/manifest.json");
    std::map<std::string, int> dist;
    for (const json& v : man["vectors"]) {
        const std::string id = v["id"].get<std::string>();
        if (v["kind"] == "accepted") {
            Pair p{id, v["origin"] == "sanitized-real", LoadJson(dir + "/" + v["legacy"]["file"].get<std::string>()),
                   LoadJson(dir + "/" + v["split"]["file"].get<std::string>()), v["expectedMeta"]};
            g_pairs.push_back(p);
            const json lb = p.legacy, sb = p.split;
            SlotClassification a = ClassifySlot(p.legacy), b = ClassifySlot(p.split);
            CHECK_MSG(a.cls == SlotClass::Legacy && !a.splitForm && a.reason.empty(), id + " legacy -> " + N(a.cls));
            CHECK_MSG(b.cls == SlotClass::Split && b.splitForm && b.reason.empty(), id + " split -> " + N(b.cls) + " " + b.reason);
            CHECK_MSG(CanonicalBytes(b.legacy) == CanonicalBytes(p.legacy), id + " recombined != legacy file");
            CHECK_MSG(p.legacy == lb && p.split == sb, id + " input mutated");
            // metadata: legacy form, recombined split form, and the manifest all agree, with exactly the 23 keys
            std::string e1, e2;
            auto ma = ExtractSlotMetaFromContainer(p.legacy, &e1);
            auto mb = ExtractSlotMetaFromContainer(b.legacy, &e2);
            if (p.meta.contains("invalid")) {  // manifest: the pinned scan would throw -> slot invalid, same reason on both paths
                CHECK_MSG(!ma && !mb && e1 == p.meta["invalid"].get<std::string>() && e2 == e1, id + " expected invalid: " + e1 + " / " + e2);
            } else {
                CHECK_MSG(ma && mb, id + " meta extract " + e1 + e2);
            }
            if (ma && mb) {
                CHECK_MSG(*ma == p.meta, id + " legacy meta != manifest expectedMeta");
                CHECK_MSG(*mb == p.meta, id + " split meta != manifest expectedMeta");
                CHECK_MSG(ma->size() == 23, id + " 23 keys");
                for (const char* k : kMetaKeys) CHECK_MSG(ma->contains(k), id + " has " + k);
                CHECK_MSG(CanonicalBytes(*ma) == CanonicalBytes(*mb), id + " legacy vs split meta bytes");
            }
        } else {
            g_refusalIn.push_back({id, LoadJson(dir + "/" + v["input"]["file"].get<std::string>())});
            g_refusalOp.push_back(v["operation"]);
            g_refusalExpect.push_back(v["expect"]);
        }
    }
    CHECK(g_pairs.size() == 11 && g_refusalIn.size() == 46);
    int reals = 0;
    for (auto& p : g_pairs) reals += p.real;
    CHECK(reals == 2);
    // all 46 refusal inputs: classification never throws, never mutates, never yields a loadable Split with a refusal legacy
    for (size_t i = 0; i < g_refusalIn.size(); i++) {
        const json before = g_refusalIn[i].second;
        SlotClassification c = ClassifySlot(g_refusalIn[i].second);
        CHECK_MSG(g_refusalIn[i].second == before, g_refusalIn[i].first + " mutated");
        const std::string key = g_refusalOp[i] + ":" + g_refusalExpect[i] + " -> " + N(c.cls);
        dist[key]++;
        // no refusal vector may classify as loadable Split, and refusals carry no recombined payload
        CHECK_MSG(c.cls != SlotClass::Split, g_refusalIn[i].first + " classified Split");
        CHECK_MSG(c.legacy.is_null(), g_refusalIn[i].first + " refusal carries a legacy payload");
        const std::string& ex = g_refusalExpect[i];
        SlotClass want = ex == "inconsistent" ? SlotClass::Inconsistent : ex == "version" ? SlotClass::Incompatible
                       : ex == "unsupported_file_type" ? SlotClass::Unsupported : SlotClass::Damaged;
        if (g_refusalOp[i] == "recombine") {
            CHECK_MSG(c.cls == want || c.cls == SlotClass::Legacy, g_refusalIn[i].first + " expect " + ex + " got " + N(c.cls));
        } else {
            // split-direction refusals are legacy-form inputs the splitter declines: they either still load as Legacy (as today)
            // or, when the input itself is a bad container (e.g. base beside world), classify as that refusal
            CHECK_MSG(c.cls == SlotClass::Legacy || c.cls == want, g_refusalIn[i].first + " split-refusal input -> " + N(c.cls));
        }
    }
    for (auto& kv : dist) std::printf("  refusal vectors %-55s x%d\n", kv.first.c_str(), kv.second);
}

// ------------------------------------------------------------------------------ synthetic classes
static const Pair& Plain() { for (auto& p : g_pairs) if (!p.real) return p; return g_pairs[0]; }

static void Classes() {
    const Pair& p = Plain();
    auto cls = [](const json& j) { return ClassifySlot(j); };
    auto expect = [&](const json& j, SlotClass c, bool splitForm, const char* what) {
        const json before = j;
        SlotClassification r = cls(j);
        CHECK_MSG(r.cls == c, std::string(what) + ": want " + N(c) + " got " + N(r.cls) + " (" + r.reason + ")");
        CHECK_MSG(r.splitForm == splitForm, std::string(what) + ": splitForm");
        CHECK_MSG(j == before, std::string(what) + ": mutated");
        if (c != SlotClass::Split) CHECK_MSG(r.legacy.is_null(), std::string(what) + ": legacy payload on non-split");
        if (c != SlotClass::Legacy && c != SlotClass::Split) CHECK_MSG(!r.reason.empty(), std::string(what) + ": no reason");
    };
    // shape
    for (const json& j : {json(nullptr), json(5), json("x"), json::array(), json(true)}) expect(j, SlotClass::Damaged, false, "non-object");
    expect(json::object(), SlotClass::Damaged, false, "empty object");
    { json j = p.legacy; j.erase("version"); expect(j, SlotClass::Damaged, false, "legacy no version"); }
    { json j = p.legacy; j["version"] = "1"; expect(j, SlotClass::Damaged, false, "string version"); }
    { json j = p.legacy; j["version"] = 1.0; expect(j, SlotClass::Damaged, false, "float version"); }
    { json j = p.legacy; j.erase("sections"); expect(j, SlotClass::Damaged, false, "no sections"); }
    { json j = p.legacy; j["sections"] = json::array(); expect(j, SlotClass::Damaged, false, "sections not object"); }
    { json j = p.legacy; j["sections"] = json::object(); expect(j, SlotClass::Damaged, false, "no base/world/player"); }
    { json j = p.legacy; j["sections"]["base"] = 3; expect(j, SlotClass::Damaged, false, "base not object"); }
    { json j = p.legacy; j["sections"]["base"].erase("data"); expect(j, SlotClass::Damaged, false, "base no data"); }
    // base section loader version (legacy form): 1-4 stay Legacy, missing/malformed is Damaged, other integers Incompatible
    for (int v : {1, 2, 3, 4}) { json l = p.legacy; l["sections"]["base"]["version"] = v; expect(l, SlotClass::Legacy, false, "base version 1-4"); }
    for (int ft : {0, 1, 4}) for (int v : {1, 4}) { json l = p.legacy; l["fileType"] = ft; l["sections"]["base"]["version"] = v; expect(l, SlotClass::Legacy, false, "rando/speedrun/vanilla legacy base 1-4"); }
    { json l = p.legacy; l["sections"]["base"].erase("version"); expect(l, SlotClass::Damaged, false, "base version missing"); }
    for (const json& v : {json(nullptr), json("4"), json(4.0), json(true), json::array(), json::object(), json(2.5)}) {
        json l = p.legacy; l["sections"]["base"]["version"] = v; expect(l, SlotClass::Damaged, false, "base version malformed");
    }
    for (int64_t v : {(int64_t)0, (int64_t)5, (int64_t)-1, (int64_t)100, (int64_t)9223372036854775807LL}) {
        json l = p.legacy; l["sections"]["base"]["version"] = v; expect(l, SlotClass::Incompatible, false, "base version unsupported"); CHECK(cls(l).code == "version");
        for (int ft : {1, 4}) { json r = l; r["fileType"] = ft; expect(r, SlotClass::Incompatible, false, "rando/speedrun legacy unsupported base version is refused too"); }
    }
    // the randomizer section's own version is not part of this rule (the pinned loader coerces it to 1)
    { json l = p.legacy; l["fileType"] = 1; l["sections"]["randomizer"] = {{"version", 7}, {"data", json::object()}}; expect(l, SlotClass::Legacy, false, "randomizer section version untouched"); }
    // D3: top-level versions
    for (int64_t v : {(int64_t)0, (int64_t)2, (int64_t)-1, (int64_t)1000000, (int64_t)9223372036854775807LL}) {
        json l = p.legacy; l["version"] = v; expect(l, SlotClass::Incompatible, false, "legacy unknown version");
        json s = p.split; s["version"] = v; expect(s, SlotClass::Incompatible, true, "split unknown version");
        CHECK(cls(s).code == "version");
    }
    // legacy of every fileType and with randomizer/speedrun sections stays Legacy (D2/D-041: only split form can be Unsupported)
    for (int ft : {0, 1, 4, 5, 99}) { json l = p.legacy; l["fileType"] = ft; expect(l, SlotClass::Legacy, false, "legacy fileType"); }
    { json l = p.legacy; l["sections"]["randomizer"] = {{"version", 1}, {"data", json::object()}}; expect(l, SlotClass::Legacy, false, "legacy+randomizer"); }
    { json l = p.legacy; l["sections"]["speedrun"] = {{"version", 1}, {"data", json::object()}}; expect(l, SlotClass::Legacy, false, "legacy+speedrun"); }
    { json l = p.legacy; l["fileType"] = "weird"; expect(l, SlotClass::Legacy, false, "legacy odd fileType is the loader's business"); }
    // A5 and one-of-two
    { json j = p.split; j["sections"]["base"] = p.legacy["sections"]["base"]; expect(j, SlotClass::Inconsistent, true, "base beside split"); CHECK(cls(j).code == "inconsistent"); }
    { json j = p.split; j["sections"].erase("world"); expect(j, SlotClass::Damaged, true, "player only"); }
    { json j = p.split; j["sections"].erase("player"); expect(j, SlotClass::Damaged, true, "world only"); }
    { json j = p.split; j["sections"].erase("world"); j["sections"]["base"] = p.legacy["sections"]["base"]; expect(j, SlotClass::Inconsistent, true, "base + player"); }
    // D2: split form unsupported
    for (int ft : {1, 4, 5, 99}) { json j = p.split; j["fileType"] = ft; expect(j, SlotClass::Unsupported, true, "split fileType"); CHECK(cls(j).code == "unsupported_file_type"); }
    { json j = p.split; j["fileType"] = 0.0; expect(j, SlotClass::Unsupported, true, "split fileType 0.0 (float, not an integer)"); CHECK(cls(j).code == "unsupported_file_type"); }
    { json j = json::parse(CanonicalBytes(p.split)); std::string s = CanonicalBytes(j); size_t at = s.find("\"fileType\":0"); CHECK(at != std::string::npos);
      if (at != std::string::npos) { s.replace(at, 12, "\"fileType\":0.0"); json f = json::parse(s); CHECK(f["fileType"].is_number_float()); expect(f, SlotClass::Unsupported, true, "parsed fileType 0.0"); } }
    for (const json& ft : {json("0"), json(0.5), json(nullptr), json(true), json::array()}) { json j = p.split; j["fileType"] = ft; expect(j, SlotClass::Unsupported, true, "split odd fileType"); }
    { json j = p.split; j["fileType"] = 0; expect(j, SlotClass::Split, true, "split explicit fileType 0"); }
    // D-041: an explicit integer fileType 0 is authoritative; section names alone do not make a split file Unsupported (the sections are preserved)
    { json j = p.split; j["sections"]["randomizer"] = {{"version", 1}, {"data", json::object()}}; expect(j, SlotClass::Split, true, "split+randomizer, fileType 0"); }
    { json j = p.split; j["sections"]["speedrun"] = {{"version", 1}, {"data", json::object()}}; expect(j, SlotClass::Split, true, "split+speedrun, fileType 0"); }
    // the sections survive recombination unchanged (non-trivial data) when fileType is integer 0, alongside the unchanged remainder
    for (const char* name : {"randomizer", "speedrun"}) {
        for (bool both : {false, true}) {
            json j = p.split;
            const json extra = {{"version", 1}, {"data", {{"marker", json::array({1, 2, json::object({{"k", "v"}})})}, {"n", 7}}}};
            j["sections"][name] = extra;
            if (both) j["sections"][std::string(name) == "randomizer" ? "speedrun" : "randomizer"] = extra;
            CHECK(j["fileType"] == 0 && j["fileType"].is_number_integer());
            SlotClassification r = cls(j);
            CHECK_MSG(r.cls == SlotClass::Split, std::string("preserve ") + name);
            if (r.cls == SlotClass::Split) {
                CHECK_MSG(r.legacy["sections"][name] == extra, std::string(name) + " section changed by recombine");
                if (both) CHECK(r.legacy["sections"][std::string(name) == "randomizer" ? "speedrun" : "randomizer"] == extra);
                CHECK(CanonicalBytes(r.legacy["sections"][name]) == CanonicalBytes(extra));
                // everything else is exactly the plain recombine (nothing dropped, nothing added)
                json want = cls(p.split).legacy, got = r.legacy;
                for (const char* k : {"randomizer", "speedrun"}) { want["sections"].erase(k); got["sections"].erase(k); }
                CHECK(want == got);
                CHECK(r.legacy["fileType"] == 0);
            }
        }
    }
    // a section already present in a golden split vector (e.g. synthetic `speedrun`) comes back identical to its legacy file
    for (auto& q : g_pairs) for (const char* name : {"randomizer", "speedrun"}) {
        SlotClassification r = cls(q.split);
        if (q.split["sections"].contains(name) && r.cls == SlotClass::Split) CHECK_MSG(r.legacy["sections"][name] == q.legacy["sections"][name], q.id + " " + name);
    }
    { json j = p.split; j.erase("fileType"); expect(j, SlotClass::Split, true, "split fileType absent"); }
    { json j = p.split; j.erase("fileType"); j["sections"]["randomizer"] = {{"version", 1}, {"data", json::object()}}; expect(j, SlotClass::Unsupported, true, "split absent fileType + randomizer"); }
    // version skew inside split sections / metadata -> Incompatible (mask/schema), damage -> Damaged
    { json j = p.split; j["sections"]["world"]["data"]["maskVersion"] = 999; expect(j, SlotClass::Incompatible, true, "mask version skew"); }
    { json j = p.split; j["sections"]["world"]["data"]["schemaVersion"] = 999; expect(j, SlotClass::Incompatible, true, "schema version skew"); }
    { json j = p.split; j["sections"]["world"]["data"] = 5; expect(j, SlotClass::Damaged, true, "world data not object"); }
    { json j = p.split; j["sections"]["player"] = nullptr; expect(j, SlotClass::Damaged, true, "player null"); }
    { json j = p.split; j["sections"]["player"]["data"]["playerId"] = "ABCDEF"; expect(j, SlotClass::Damaged, true, "bad player id"); CHECK(cls(j).code == "invalid_id"); }
    // sections.* present only as non-object garbage still counts as split form (never quarantined)
    { json j = p.legacy; j["sections"]["world"] = 1; expect(j, SlotClass::Inconsistent, true, "legacy base beside junk world"); }
    // every classification is deterministic
    CHECK(CanonicalBytes(cls(p.split).legacy) == CanonicalBytes(cls(p.split).legacy));
    CHECK(std::string(SlotClassName(SlotClass::Legacy)) == "legacy" && std::string(SlotClassName(SlotClass::Unsupported)) == "unsupported");
}

// Deterministic structural fuzz: delete / retype every node of the split files one at a time (and a few pairs). Classification must never
// throw, never mutate, never produce Split with a payload that differs from RecombineRfc, and never classify an altered file as Legacy.
static void Mutations() {
    long n = 0, splits = 0;
    std::function<void(json&, const std::function<void()>&)> visit = [&](json& node, const std::function<void()>& check) {
        if (node.is_object() || node.is_array()) {
            std::vector<std::string> keys;
            if (node.is_object()) for (auto it = node.begin(); it != node.end(); ++it) keys.push_back(it.key());
            if (node.is_object()) {
                for (const auto& k : keys) {
                    json saved = node[k];
                    node.erase(k);
                    check();
                    node[k] = saved;
                    for (const json& r : {json(nullptr), json("x"), json(json::array()), json(json::object())}) {
                        node[k] = r;
                        check();
                    }
                    node[k] = saved;
                    visit(node[k], check);
                }
            } else {
                for (size_t i = 0; i < node.size(); i++) {
                    if (i >= 6 && i + 1 != node.size()) continue;  // first six and the last element of long arrays
                    json saved = node[i];
                    node[i] = nullptr;
                    check();
                    node[i] = "x";
                    check();
                    node[i] = saved;
                    if (i < 4) visit(node[i], check);
                }
            }
        }
    };
    for (auto& p : g_pairs) {
        if (p.id != "synthetic-new-file" && p.id != "synthetic-mq" && p.id != "real-b") continue;  // bounded runtime: one plain, one MQ, one sanitized-real
        json work = p.split;
        auto check = [&]() {
            n++;
            SlotClassification c;
            try { c = ClassifySlot(work); } catch (...) { CHECK_MSG(false, "ClassifySlot threw"); return; }
            if (c.cls == SlotClass::Split) {
                splits++;
                CHECK(CanonicalBytes(c.legacy).size() > 0);
                try { CHECK(CanonicalBytes(RecombineRfc(work, MaskTable::V1())) == CanonicalBytes(c.legacy)); } catch (...) { CHECK_MSG(false, "Split but RecombineRfc throws"); }
            } else {
                CHECK(c.legacy.is_null());
            }
            CHECK(c.cls != SlotClass::Legacy);
        };
        const json before = p.split;
        visit(work, check);
        CHECK_MSG(work == before, p.id + " mutation walk did not restore");
    }
    std::printf("mutation walk: %ld classifications, %ld still loadable Split\n", n, splits);
    CHECK(n > 1000);
}

// ------------------------------------------------------------------------------ metadata
static void Meta() {
    const Pair& p = Plain();
    const json& base = p.legacy["sections"]["base"]["data"];
    json stats = json::object();
    if (p.legacy["sections"].contains("sohStats")) stats = p.legacy["sections"]["sohStats"]["data"];
    std::string err;
    auto m = ExtractSlotMeta(base, stats, json(nullptr), &err);
    CHECK_MSG(m && *m == p.meta, err);
    CHECK(ExtractSlotMeta(base, stats, json(0)).has_value());
    // fileType other than 0 / null is not modelled
    for (const json& ft : {json(1), json(4), json(5), json("0"), json(0.0), json(false)}) {
        std::string e;
        CHECK_MSG(!ExtractSlotMeta(base, stats, ft, &e).has_value() && !e.empty(), "fileType " + ft.dump());
    }
    // required keys missing / malformed -> nullopt with a reason, never a throw
    for (const char* k : {"deaths", "playerName", "healthCapacity", "health", "rupees", "isMagicAcquired", "isDoubleMagicAcquired", "inventory"}) {
        json b = base; b.erase(k);
        std::string e;
        CHECK_MSG(!ExtractSlotMeta(b, stats, json(nullptr), &e).has_value() && !e.empty(), std::string("missing ") + k);
    }
    for (const char* k : {"questItems", "items", "equipment", "upgrades", "gsTokens", "defenseHearts"}) {
        json b = base; b["inventory"].erase(k);
        CHECK_MSG(!ExtractSlotMeta(b, stats, json(nullptr)).has_value(), std::string("missing inventory.") + k);
    }
    { json b = base; b["playerName"] = json::array({1, 2, 3}); CHECK(!ExtractSlotMeta(b, stats, json(nullptr)).has_value()); }
    { json b = base; b["playerName"] = "abc"; CHECK(!ExtractSlotMeta(b, stats, json(nullptr)).has_value()); }
    { json b = base; b["inventory"]["items"] = json::array({1}); CHECK(!ExtractSlotMeta(b, stats, json(nullptr)).has_value()); }
    { json b = base; b["inventory"] = 3; CHECK(!ExtractSlotMeta(b, stats, json(nullptr)).has_value()); }
    for (const json& bad : {json(nullptr), json(3), json::array(), json("x")}) CHECK(!ExtractSlotMeta(bad, stats, json(nullptr)).has_value());
    // longer arrays: the pinned scan already read only the first 8 playerName and 24 inventory.items entries
    { json b = base; for (int i = 0; i < 5; i++) { b["playerName"].push_back(i); b["inventory"]["items"].push_back(i); }
      auto r = ExtractSlotMeta(b, stats, json(nullptr)); CHECK(r && (*r)["playerName"].size() == 8 && (*r)["inventoryItems"].size() == 24 && *r == p.meta); }
    // defaults and fallbacks
    { json b = base; b.erase("isDoubleDefenseAcquired"); b["doubleDefense"] = 1; auto r = ExtractSlotMeta(b, stats, json(nullptr)); CHECK(r && (*r)["isDoubleDefenseAcquired"] == 1); }
    { json b = base; b.erase("isDoubleDefenseAcquired"); b.erase("doubleDefense"); auto r = ExtractSlotMeta(b, stats, json(nullptr)); CHECK(r && (*r)["isDoubleDefenseAcquired"] == 0); }
    { json b = base; b.erase("filenameLanguage"); auto r = ExtractSlotMeta(b, stats, json(nullptr)); CHECK(r && (*r)["filenameLanguage"] == 0); }
    // an empty (but valid) stats object keeps the per-field defaults
    {
        auto r = ExtractSlotMeta(base, json::object(), json(nullptr));
        CHECK(r && (*r)["buildVersion"] == "" && (*r)["buildVersionMajor"] == 0 && (*r)["buildVersionMinor"] == 0 && (*r)["buildVersionPatch"] == 0);
    }
    { json s = {{"buildVersionMajor", 3}}; auto r = ExtractSlotMeta(base, s, json(nullptr));
      CHECK(r && (*r)["buildVersionMajor"] == 3 && (*r)["buildVersionMinor"] == 0 && (*r)["buildVersionPatch"] == 0 && (*r)["buildVersion"] == ""); }
    // missing or non-object stats data is an unreadable slot (the pinned scan indexes sections["sohStats"]["data"] unconditionally)
    for (const json& s : {json(nullptr), json(7), json("x"), json(true), json::array(), json::array({1})}) {
        std::string e;
        CHECK_MSG(!ExtractSlotMeta(base, s, json(nullptr), &e).has_value() && !e.empty(), "stats " + s.dump());
    }
    { json s = {{"buildVersionMajor", 8}, {"buildVersionMinor", 1}, {"buildVersionPatch", 2}, {"buildVersion", "x"}};
      auto r = ExtractSlotMeta(base, s, json(nullptr)); CHECK(r && (*r)["buildVersionMajor"] == 8 && (*r)["buildVersion"] == "x"); }
    // isMasterQuest follows the pinned `value("isMasterQuest", false)`: absent -> false, a JSON boolean is taken as is, anything
    // else is an unreadable slot (no Python-style truthiness)
    {
        json b = base; b.erase("isMasterQuest");
        auto r = ExtractSlotMeta(b, stats, json(nullptr));
        CHECK(r && (*r)["requiresMasterQuest"] == false && (*r)["requiresOriginal"] == true && (*r)["quest"] == 0);
    }
    for (bool mq : {true, false}) {  // old scan: requiresOriginal = !mq, requiresMasterQuest = mq, quest = mq ? QUEST_MASTER(1) : QUEST_NORMAL(0)
        json b = base; b["isMasterQuest"] = mq;
        auto r = ExtractSlotMeta(b, stats, json(nullptr));
        CHECK(r && (*r)["requiresMasterQuest"] == mq && (*r)["requiresOriginal"] == !mq && (*r)["quest"] == (mq ? 1 : 0));
        CHECK(r && (*r)["requiresMasterQuest"].is_boolean() && (*r)["requiresOriginal"].is_boolean());
    }
    for (const json& bad : {json(nullptr), json(0), json(1), json(2), json(-1), json(1.0), json(0.0), json(""), json("true"), json("a"),
                            json::array(), json::array({0}), json::object(), json::object({{"a", 1}})}) {
        json b = base; b["isMasterQuest"] = bad;
        std::string e;
        CHECK_MSG(!ExtractSlotMeta(b, stats, json(nullptr), &e).has_value() && !e.empty(), "malformed isMasterQuest " + bad.dump());
        json c = p.legacy; c["sections"]["base"]["data"]["isMasterQuest"] = bad;
        CHECK_MSG(!ExtractSlotMetaFromContainer(c).has_value(), "container malformed isMasterQuest " + bad.dump());
    }
    // container wrapper: sohStats and its data are required; absent base/data is an error; a non-object container is an error
    { json c = p.legacy; CHECK(ExtractSlotMetaFromContainer(c).has_value()); }
    { json c = p.legacy; c["sections"].erase("sohStats"); std::string e; CHECK_MSG(!ExtractSlotMetaFromContainer(c, &e).has_value() && !e.empty(), "missing sohStats: " + e); }
    { json c = p.legacy; c["sections"]["sohStats"].erase("data"); std::string e; CHECK_MSG(!ExtractSlotMetaFromContainer(c, &e).has_value() && !e.empty(), "missing sohStats.data: " + e); }
    for (const json& s : {json(nullptr), json(7), json("x"), json(false), json::array(), json::array({1})}) {
        json c = p.legacy; c["sections"]["sohStats"]["data"] = s;
        std::string e; CHECK_MSG(!ExtractSlotMetaFromContainer(c, &e).has_value() && !e.empty(), "sohStats.data " + s.dump());
    }
    for (const json& s : {json(nullptr), json(3), json("x"), json::array()}) {  // sohStats itself not an object
        json c = p.legacy; c["sections"]["sohStats"] = s;
        CHECK_MSG(!ExtractSlotMetaFromContainer(c).has_value(), "sohStats " + s.dump());
    }
    { json c = p.legacy; c["sections"]["sohStats"]["data"] = json::object(); auto r = ExtractSlotMetaFromContainer(c);
      CHECK(r && (*r)["buildVersionMajor"] == 0 && (*r)["buildVersion"] == ""); }
    { json c = p.legacy; c["sections"].erase("base"); std::string e; CHECK(!ExtractSlotMetaFromContainer(c, &e).has_value() && !e.empty()); }
    { json c = p.legacy; c["fileType"] = 4; CHECK(!ExtractSlotMetaFromContainer(c).has_value()); }
    for (const json& c : {json(nullptr), json(1), json::array()}) CHECK(!ExtractSlotMetaFromContainer(c).has_value());
    // inputs are never mutated
    { const json b0 = base, s0 = stats; ExtractSlotMeta(base, stats, json(nullptr)); CHECK(base == b0 && stats == s0); }
}

// ------------------------------------------------------------------------------ StagedLoad
struct Ctx { int a = 0; std::vector<int> v; std::string s; bool operator==(const Ctx& o) const { return a == o.a && v == o.v && s == o.s; } };
static Ctx g_global;  // stands in for "other globals" the steps may touch: not covered by the snapshot, by design

static void Staged() {
    auto snap = [](Ctx& c) { return c; };
    auto restore = [](Ctx& c, const Ctx& s) { c = s; };
    const Ctx original{7, {1, 2, 3}, "orig"};
    using Step = std::function<void(Ctx&)>;
    std::vector<Step> steps = {
        [](Ctx& c) { c = Ctx{}; },                                  // models InitFile
        [](Ctx& c) { c.a = 42; c.v.push_back(9); },
        [](Ctx& c) { c.s = "loaded"; },
        [](Ctx& c) { c.a += 1; c.v.clear(); },
    };
    { Ctx live = original; StagedLoadResult r = StagedLoad(live, snap, restore, steps);
      CHECK(r.ok && r.failedStep == -1 && !r.restored && !r.restoreFailed && !r.snapshotFailed && r.error.empty());
      CHECK(live.a == 43 && live.v.empty() && live.s == "loaded"); }
    // failure at each step restores the pre-step state exactly (including undoing the InitFile-like step 0)
    for (size_t k = 0; k < steps.size(); k++) {
        std::vector<Step> s = steps;
        s[k] = [&steps, k](Ctx& c) { steps[k](c); throw std::runtime_error("boom " + std::to_string(k)); };  // mutate, then fail
        Ctx live = original;
        StagedLoadResult r = StagedLoad(live, snap, restore, s);
        CHECK_MSG(!r.ok && r.failedStep == (int)k && r.restored && !r.restoreFailed && !r.snapshotFailed, "step " + std::to_string(k));
        CHECK_MSG(r.error == "boom " + std::to_string(k), r.error);
        CHECK_MSG(live == original, "step " + std::to_string(k) + " not restored");
        // a throwing step that did not mutate first
        std::vector<Step> t = steps;
        t[k] = [k](Ctx&) { throw std::runtime_error("early " + std::to_string(k)); };
        Ctx live2 = original;
        StagedLoadResult r2 = StagedLoad(live2, snap, restore, t);
        CHECK(!r2.ok && r2.failedStep == (int)k && live2 == original);
    }
    // later steps do not run after a failure
    { int ran = 0; std::vector<Step> s = {[&](Ctx&) { ran++; }, [](Ctx&) { throw std::runtime_error("x"); }, [&](Ctx&) { ran += 100; }};
      Ctx live = original; StagedLoad(live, snap, restore, s); CHECK(ran == 1); }
    // non-std exception is caught and reported
    { std::vector<Step> s = {[](Ctx& c) { c.a = 1; throw 5; }}; Ctx live = original; auto r = StagedLoad(live, snap, restore, s);
      CHECK(!r.ok && r.restored && live == original && r.error == "unknown exception"); }
    // empty step list succeeds and changes nothing
    { std::vector<Step> none; Ctx live = original; auto r = StagedLoad(live, snap, restore, none); CHECK(r.ok && live == original); }
    // snapshot failure: no step runs, live untouched
    { int ran = 0; std::vector<Step> s = {[&](Ctx&) { ran++; }}; Ctx live = original;
      auto r = StagedLoad(live, [](Ctx&) -> Ctx { throw std::runtime_error("nosnap"); }, restore, s);
      CHECK(!r.ok && r.snapshotFailed && r.failedStep == -1 && ran == 0 && live == original && r.error == "nosnap"); }
    // restore failure is reported, never thrown
    { std::vector<Step> s = {[](Ctx& c) { c.a = 5; throw std::runtime_error("step"); }}; Ctx live = original;
      auto r = StagedLoad(live, snap, [](Ctx&, const Ctx&) { throw std::runtime_error("norestore"); }, s);
      CHECK(!r.ok && !r.restored && r.restoreFailed && r.restoreError == "norestore" && r.error == "step"); }
    // works with a raw array of function pointers and a non-copyable context via custom snapshot (int copy)
    { struct NC { int x = 3; NC() = default; NC(const NC&) = delete; NC& operator=(const NC&) = delete; };
      NC live; void (*arr[2])(NC&) = {[](NC& c) { c.x = 9; }, [](NC&) { throw std::runtime_error("e"); }};
      auto r = StagedLoad(live, [](NC& c) { return c.x; }, [](NC& c, int s) { c.x = s; }, arr);
      CHECK(!r.ok && r.failedStep == 1 && live.x == 3); }
    // documented limit: state outside the snapshot is NOT restored
    { g_global = Ctx{1, {}, "g"}; std::vector<Step> s = {[](Ctx&) { g_global.a = 99; throw std::runtime_error("x"); }}; Ctx live = original;
      StagedLoad(live, snap, restore, s); CHECK(live == original && g_global.a == 99); }
}

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: %s <golden-dir>\n", argv[0]); return 2; }
    Golden(argv[1]);
    if (g_pairs.empty()) { std::printf("no golden pairs loaded\n"); return 1; }
    Classes();
    Mutations();
    Meta();
    Staged();
    std::printf("slot checks=%d failed=%d\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
