// TASK-004 Checkpoint 3: host-only, assert-style tests for the pure ownership codec.
// usage: ootsplit_codec_test <golden-dir>      (the planning repo's tools/golden, consumed by path, never copied)
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "../OwnershipCodec.h"
#include "../ootsplit_mask_table_v1.h"

using namespace ootsplit;

static int g_checks = 0, g_failed = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        g_checks++;                                                                       \
        if (!(cond)) {                                                                    \
            g_failed++;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                                 \
    } while (0)
#define CHECK_MSG(cond, msg)                                                              \
    do {                                                                                  \
        g_checks++;                                                                       \
        if (!(cond)) {                                                                    \
            g_failed++;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s [%s]\n", __FILE__, __LINE__, #cond, std::string(msg).c_str()); \
        }                                                                                 \
    } while (0)

// ------------------------------------------------------------------------------------------- SHA-256
static std::string Sha256(const std::string& data) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
        0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
        0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
        0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::string m = data;
    uint64_t bits = (uint64_t)data.size() * 8;
    m.push_back((char)0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    for (int i = 7; i >= 0; i--) m.push_back((char)((bits >> (i * 8)) & 0xff));
    auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)(uint8_t)m[off + i * 4] << 24) | ((uint32_t)(uint8_t)m[off + i * 4 + 1] << 16) |
                   ((uint32_t)(uint8_t)m[off + i * 4 + 2] << 8) | (uint32_t)(uint8_t)m[off + i * 4 + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25), ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22), mj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + mj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    char out[65];
    for (int i = 0; i < 8; i++) std::snprintf(out + i * 8, 9, "%08x", h[i]);
    return std::string(out, 64);
}

static bool ReadFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// ------------------------------------------------------------------------------------------- helpers
static SplitParams ParamsOf(const json& p) {
    SplitParams s;
    s.campaign_id = p.at("campaign_id").get<std::string>();
    s.created_at = p.at("created_at").get<int64_t>();
    s.player_id = p.at("player_id").get<std::string>();
    s.updated_at = p.at("updated_at").get<int64_t>();
    if (p.contains("source_player_id") && !p["source_player_id"].is_null()) s.source_player_id = p["source_player_id"].get<std::string>();
    s.skulltula_mode = p.at("skulltula_mode").get<std::string>();
    if (p.contains("quest") && !p["quest"].is_null()) s.quest = p["quest"].get<std::string>();
    if (p.contains("last_campaign_id") && !p["last_campaign_id"].is_null()) s.last_campaign_id = p["last_campaign_id"].get<std::string>();
    return s;
}

// true: the call returned; false: a SaveToolError (refusal) was thrown. Anything else fails the test.
template <class F>
static bool Run(F f, std::string* code = nullptr) {
    try {
        f();
        return true;
    } catch (const SaveToolError& e) {
        if (code) *code = RefusalCode(e);
        return false;
    } catch (const std::exception& e) {
        CHECK_MSG(false, std::string("non-codec exception: ") + e.what());
        if (code) *code = "CRASH";
        return false;
    } catch (...) {
        CHECK_MSG(false, "unknown exception");
        if (code) *code = "CRASH";
        return false;
    }
}

static json Parse(const std::string& s) { return json::parse(s); }

static const char* const kApprovedLegacySha[2][2] = {
    {"real-a", "a21ac05217108c3d0e7baecaaa1c773107510e40abe49b2c3670fcbbf6422503"},
    {"real-b", "ca6e0c46dca8751e65193daaa288b822bcc9c148d215f32c7d7340bfbb975eb8"}};

// ----------------------------------------------------------------------------------------- golden suite
struct Coverage {
    int accepted = 0, refusal = 0, total = 0, real = 0, splitDir = 0, recombineDir = 0;
    std::set<std::string> codes;
};

static void GoldenSuite(const std::string& dir, Coverage& cov, std::vector<json>& acceptedLegacy, std::vector<json>& acceptedSplit,
                        std::vector<SplitParams>& acceptedParams) {
    const MaskTable& mt = MaskTable::V1();
    std::string raw;
    CHECK(ReadFile(dir + "/manifest.json", raw));
    json man = Parse(raw);
    CHECK(man["maskVersion"] == mt.version());
    CHECK(man["schemaVersion"] == mt.schemaVersion());
    // the generated header's table hashes must reproduce the manifest's tableSha256 (sha256 of the two hex digests)
    CHECK(Sha256(std::string(kMaskTableJsonSha256) + std::string(kClaimListJsonSha256)) == man["tableSha256"].get<std::string>());

    for (const json& v : man["vectors"]) {
        const std::string id = v["id"].get<std::string>();
        cov.total++;
        if (v["kind"] == "accepted") {
            cov.accepted++;
            if (v["origin"] == "sanitized-real") cov.real++;
            std::string lb, sb;
            CHECK_MSG(ReadFile(dir + "/" + v["legacy"]["file"].get<std::string>(), lb), id);
            CHECK_MSG(ReadFile(dir + "/" + v["split"]["file"].get<std::string>(), sb), id);
            CHECK_MSG(Sha256(lb) == v["legacy"]["sha256"].get<std::string>(), id + " legacy sha256");
            CHECK_MSG(Sha256(sb) == v["split"]["sha256"].get<std::string>(), id + " split sha256");
            json legacy = Parse(lb), split = Parse(sb);
            CHECK_MSG(!ContainsFloat(legacy) && !ContainsFloat(split), id + " float-free");
            CHECK_MSG(CanonicalBytes(legacy) == lb && CanonicalBytes(split) == sb, id + " inputs are canonical");
            SplitParams p = ParamsOf(v["params"]);
            const json legacyBefore = legacy, splitBefore = split;
            // legacy -> split: fresh output equals the committed split file byte for byte
            std::string got;
            CHECK_MSG(Run([&] { got = CanonicalBytes(SplitRfc(legacy, mt, p)); }), id);
            CHECK_MSG(got == sb, id + " split bytes differ from Python");
            cov.splitDir++;
            // split -> legacy: recombine reproduces the legacy file exactly
            std::string back;
            CHECK_MSG(Run([&] { back = CanonicalBytes(RecombineRfc(split, mt)); }), id);
            CHECK_MSG(back == lb, id + " recombine bytes differ from the legacy file");
            cov.recombineDir++;
            // inputs untouched; chained round trips are stable
            CHECK_MSG(legacy == legacyBefore && split == splitBefore, id + " inputs mutated");
            CHECK_MSG(CanonicalBytes(SplitRfc(RecombineRfc(split, mt), mt, p)) == sb, id + " split(recombine(split)) != split");
            CHECK_MSG(SplitState(legacy) == "legacy" && SplitState(split) == "split", id);
            acceptedLegacy.push_back(legacy);
            acceptedSplit.push_back(split);
            acceptedParams.push_back(p);
        } else if (v["kind"] == "refusal") {
            cov.refusal++;
            std::string ib;
            CHECK_MSG(ReadFile(dir + "/" + v["input"]["file"].get<std::string>(), ib), id);
            CHECK_MSG(Sha256(ib) == v["input"]["sha256"].get<std::string>(), id + " input sha256");
            json in = Parse(ib);
            const json before = in;
            std::string code;
            bool ok = Run(
                [&] {
                    if (v["operation"] == "split") SplitRfc(in, mt, ParamsOf(v["params"]));
                    else RecombineRfc(in, mt);
                },
                &code);
            CHECK_MSG(!ok, id + " expected a refusal but the operation succeeded");
            CHECK_MSG(code == v["expect"].get<std::string>(), id + ": refused as '" + code + "', expected '" + v["expect"].get<std::string>() + "'");
            CHECK_MSG(in == before, id + " refused input was mutated");
            cov.codes.insert(code);
            (v["operation"] == "split" ? cov.splitDir : cov.recombineDir)++;
        } else {
            CHECK_MSG(false, id + " unknown kind");
        }
    }
    // the two owner-approved real-derived fixtures keep their approved bytes
    for (const auto& r : kApprovedLegacySha) {
        std::string lb;
        CHECK(ReadFile(dir + "/" + r[0] + ".legacy.json", lb));
        CHECK_MSG(Sha256(lb) == r[1], std::string(r[0]) + " approved legacy bytes");
    }
}

// ------------------------------------------------------------------------------------- extra C++ tests
static void PreservationAndImmutability(const std::vector<json>& legacies, const std::vector<SplitParams>& params) {
    const MaskTable& mt = MaskTable::V1();
    int exercised = 0;
    for (size_t i = 0; i < legacies.size(); i++) {
        json l = legacies[i];
        if (!l["sections"]["base"]["data"].contains("eventChkInf")) continue;
        // unknown top-level key, unknown section, unknown base meta key, unknown nested base.data field, U bits in a word
        l["futureTopLevel"] = json::array({1, json::object({{"k", nullptr}})});
        l["sections"]["zzFutureSection"] = {{"version", 7}, {"data", {{"a", json::array({1, 2, 3})}, {"b", "é\x01"}}}};
        l["sections"]["aaaBeforeBase"] = {{"version", 1}, {"data", json::object()}};
        l["sections"]["base"]["extraMeta"] = "kept";
        l["sections"]["base"]["data"]["unknownField"] = {{"a", json::array({1, json::object({{"b", nullptr}})})}, {"z", false}};
        l["sections"]["base"]["data"]["eventChkInf"][7] = 0xFFFF;  // a word with no classified bit: pure U
        l["sections"]["base"]["data"]["eventChkInf"][0] = (uint64_t)l["sections"]["base"]["data"]["eventChkInf"][0].get<uint64_t>() | 0xFFC0u;  // U bits
        const json before = l;
        json split;
        CHECK(Run([&] { split = SplitRfc(l, mt, params[i]); }));
        CHECK(l == before);
        const json splitBefore = split;
        json back;
        CHECK(Run([&] { back = RecombineRfc(split, mt); }));
        CHECK(split == splitBefore);
        CHECK_MSG(CanonicalBytes(back) == CanonicalBytes(l), "unknown/U data lost in round trip");
        CHECK(split["sections"].contains("zzFutureSection") && split["sections"]["zzFutureSection"] == l["sections"]["zzFutureSection"]);
        CHECK(split["futureTopLevel"] == l["futureTopLevel"]);
        CHECK(split["sections"]["player"]["data"]["baseSection"]["meta"]["extraMeta"] == "kept");
        CHECK(split["sections"]["player"]["data"]["baseSection"]["index"] == 1);  // after aaaBeforeBase
        // the unknown base.data field lives in the verbatim U tree, never in W or P
        CHECK(split["sections"]["player"]["data"]["local"]["unresolved"].contains("unknownField"));
        CHECK(!split["sections"]["world"]["data"]["flags"].contains("unknownField"));
        exercised++;
    }
    CHECK(exercised >= 1);
}

// Dynamic JSON keys are exact strings: embedded NULs and shared prefixes must stay distinct through split/recombine.
static void EmbeddedNulAndPrefixKeys(const std::vector<json>& splits, const std::vector<json>& legacies, const std::vector<SplitParams>& params) {
    const MaskTable& mt = MaskTable::V1();
    const std::string nul(1, '\0');
    int exercised = 0, siblings = 0;
    for (size_t i = 0; i < legacies.size(); i++) {
        // keys that exist in the W/P trees: shared-prefix siblings in the verbatim U tree are the truncation hazard
        json vf = FromRfc(splits[i]);
        std::vector<std::pair<std::string, std::string>> targets;  // (top key, "" or child key)
        for (const char* sec : {"world", "player"}) {
            const json& tree = vf["sections"][sec]["data"]["data"];
            for (auto it = tree.begin(); it != tree.end(); ++it) {
                targets.push_back({it.key(), ""});
                if (it.value().is_object())
                    for (auto jt = it.value().begin(); jt != it.value().end(); ++jt) targets.push_back({it.key(), jt.key()});
            }
        }
        json l = legacies[i];
        json& data = l["sections"]["base"]["data"];
        int n = 0;
        for (const auto& tg : targets) {
            json* level = &data;
            if (!tg.second.empty()) {
                if (!data.contains(tg.first) || !data[tg.first].is_object()) continue;
                level = &data[tg.first];
            }
            const std::string k = tg.second.empty() ? tg.first : tg.second;
            if (!tg.second.empty() ? false : !data.contains(tg.first)) continue;
            for (const std::string& variant : {k + nul + "zz", k + nul, k + "zz", k + nul + k}) {
                if (level->contains(variant)) continue;
                (*level)[variant] = json::object({{"v", (int)(++n)}, {"k", variant}});
                siblings++;
            }
        }
        data[std::string()] = "empty-key";
        data[nul] = "just-nul";
        data[nul + nul] = "two-nuls";
        data[std::string("a\0b", 3)] = 1;
        data["a"] = 2;
        data[std::string("a\0", 2)] = 3;
        data[std::string("a\0c", 3)] = 4;
        const json before = l;
        json split, back;
        CHECK(Run([&] { split = SplitRfc(l, mt, params[i]); }));
        CHECK(l == before);
        CHECK(Run([&] { back = RecombineRfc(split, mt); }));
        CHECK_MSG(CanonicalBytes(back) == CanonicalBytes(l), "NUL/prefix key lost or merged in round trip");
        const json& bd = back["sections"]["base"]["data"];
        CHECK(bd.size() == data.size());
        for (auto it = data.begin(); it != data.end(); ++it) CHECK_MSG(bd.contains(it.key()) && bd[it.key()] == it.value(), "key " + json(it.key()).dump());
        for (const auto& kv : {std::make_pair(std::string("a\0b", 3), 1), std::make_pair(std::string("a"), 2), std::make_pair(std::string("a\0", 2), 3),
                               std::make_pair(std::string("a\0c", 3), 4)})
            CHECK(bd.contains(kv.first) && bd[kv.first] == kv.second);
        // the canonical bytes escape NUL as \u0000 exactly like Python
        CHECK(CanonicalBytes(json::object({{std::string("a\0b", 3), 1}})) == "{\"a\\u0000b\":1}");
        exercised++;
    }
    std::printf("  embedded-NUL/prefix key siblings added: %d across %d vectors\n", siblings, exercised);
    CHECK(exercised == (int)legacies.size() && siblings > 100);
}

static void CanonicalJsonAndIds(const std::vector<json>& splits, const std::vector<json>& legacies, const std::vector<SplitParams>& params) {
    const MaskTable& mt = MaskTable::V1();
    // canonical bytes: sorted keys, compact, UTF-8 unescaped, control characters \u00xx lowercase, no trailing newline
    json j = json::object({{"zz", 1}, {"a", json::object({{"d", 2}, {"c", json::array({true, nullptr, "é€\n\x1f\"\\/"})}})}});
    CHECK(CanonicalBytes(j) == "{\"a\":{\"c\":[true,null,\"é€\\n\\u001f\\\"\\\\/\"],\"d\":2},\"zz\":1}");
    CHECK(CanonicalBytes(json(18446744073709551615ull)) == "18446744073709551615");
    CHECK(CanonicalBytes(json(-9223372036854775807ll - 1)) == "-9223372036854775808");

    const json& good = splits[0];
    // A4 fullmatch regression: 32 hex followed by a newline (and other suffixes) is refused
    for (const char* suffix : {"\n", "\r\n", " ", "\0"}) {
        std::string suf = suffix[0] == '\0' ? std::string(1, '\0') : std::string(suffix);
        json x = good;
        x["sections"]["world"]["data"]["campaign"]["id"] = good["sections"]["world"]["data"]["campaign"]["id"].get<std::string>() + suf;
        std::string c;
        CHECK(!Run([&] { RecombineRfc(x, mt); }, &c) && c == "invalid_id");
        json y = good;
        y["sections"]["player"]["data"]["playerId"] = good["sections"]["player"]["data"]["playerId"].get<std::string>() + suf;
        CHECK(!Run([&] { RecombineRfc(y, mt); }, &c) && c == "invalid_id");
    }
    SplitParams bad = params[0];
    bad.campaign_id += "\n";
    std::string c;
    CHECK(!Run([&] { SplitRfc(legacies[0], mt, bad); }, &c) && c == "invalid_id");
    bad = params[0];
    bad.campaign_id = std::string(32, 'A');  // uppercase hex
    CHECK(!Run([&] { SplitRfc(legacies[0], mt, bad); }, &c) && c == "invalid_id");
    // sourcePlayerId must be a string, lastCampaignId a string or null; no 128-bit format required for either
    for (const json& okv : {json("player-A"), json(""), json(std::string(32, 'a') + "\n")}) {
        json x = good;
        x["sections"]["world"]["data"]["sourcePlayerId"] = okv;
        CHECK(Run([&] { RecombineRfc(x, mt); }));
    }
    for (const json& okv : {json(nullptr), json("camp-A"), json("")}) {
        json x = good;
        x["sections"]["player"]["data"]["lastCampaignId"] = okv;
        CHECK(Run([&] { RecombineRfc(x, mt); }));
    }
    for (const json& badv : {json(nullptr), json(5), json(true), json(1.5), json::array(), json::object()}) {
        json x = good;
        x["sections"]["world"]["data"]["sourcePlayerId"] = badv;
        CHECK(!Run([&] { RecombineRfc(x, mt); }, &c) && c == "invalid_id");
    }
    for (const json& badv : {json(5), json(true), json(1.5), json::array(), json::object()}) {
        json x = good;
        x["sections"]["player"]["data"]["lastCampaignId"] = badv;
        CHECK(!Run([&] { RecombineRfc(x, mt); }, &c) && c == "invalid_id");
    }
    // timestamps: non-negative integers only (bool is not an integer)
    for (const json& badv : {json(-1), json(1.5), json(true), json("1"), json(nullptr)}) {
        json x = good;
        x["sections"]["world"]["data"]["campaign"]["createdAt"] = badv;
        CHECK(!Run([&] { RecombineRfc(x, mt); }, &c) && c == "invalid_id");
        json y = good;
        y["sections"]["world"]["data"]["updatedAt"] = badv;
        CHECK(!Run([&] { RecombineRfc(y, mt); }, &c) && c == "invalid_id");
    }
    // fail-closed deviation from Python's ==: a boolean or float section version is refused
    for (const json& badv : {json(true), json(1.0)}) {
        json x = good;
        x["sections"]["world"]["version"] = badv;
        CHECK(!Run([&] { RecombineRfc(x, mt); }, &c) && c == "version");
    }
}

// Malformed objects must fail in a controlled way (SaveToolError), never crash or throw anything else.
static void MalformedRobustness(const std::vector<json>& splits, const std::vector<json>& legacies, const std::vector<SplitParams>& params) {
    const MaskTable& mt = MaskTable::V1();
    const std::vector<json> junk = {json(nullptr), json(true), json(5), json(-3), json(1.5), json("s"), json::array(), json::array({1}), json::object()};
    int attempts = 0;
    auto hammer = [&](const json& root, const std::vector<std::vector<std::string>>& paths, auto&& fn) {
        for (const auto& path : paths) {
            for (const json& jv : junk) {
                json x = root;
                json* n = &x;
                bool ok = true;
                for (size_t i = 0; i < path.size(); i++) {
                    if (!n->is_object() || !n->contains(path[i])) { ok = false; break; }
                    n = &(*n)[path[i]];
                }
                if (!ok) continue;
                *n = jv;
                attempts++;
                Run([&] { fn(x); });
            }
            json x = root;  // deletion
            json* n = &x;
            bool ok = true;
            for (size_t i = 0; i + 1 < path.size(); i++) {
                if (!n->is_object() || !n->contains(path[i])) { ok = false; break; }
                n = &(*n)[path[i]];
            }
            if (ok && n->is_object() && n->contains(path.back())) {
                n->erase(path.back());
                attempts++;
                Run([&] { fn(x); });
            }
        }
    };
    for (const json& s : splits) {
        std::vector<std::vector<std::string>> paths;
        for (const char* sec : {"world", "player"}) {
            paths.push_back({"sections", sec});
            paths.push_back({"sections", sec, "version"});
            paths.push_back({"sections", sec, "data"});
            for (auto it = s["sections"][sec]["data"].begin(); it != s["sections"][sec]["data"].end(); ++it) {
                paths.push_back({"sections", sec, "data", it.key()});
                if (it.value().is_object())
                    for (auto jt = it.value().begin(); jt != it.value().end(); ++jt) paths.push_back({"sections", sec, "data", it.key(), jt.key()});
            }
        }
        paths.push_back({"sections"});
        hammer(s, paths, [&](const json& x) { RecombineRfc(x, mt); });
    }
    for (size_t i = 0; i < legacies.size(); i++) {
        const json& l = legacies[i];
        std::vector<std::vector<std::string>> paths = {{"sections"}, {"sections", "base"}, {"sections", "base", "data"}, {"sections", "base", "version"}, {"fileType"}};
        for (auto it = l["sections"]["base"]["data"].begin(); it != l["sections"]["base"]["data"].end(); ++it) {
            paths.push_back({"sections", "base", "data", it.key()});
            if (it.value().is_object())
                for (auto jt = it.value().begin(); jt != it.value().end(); ++jt) paths.push_back({"sections", "base", "data", it.key(), jt.key()});
        }
        hammer(l, paths, [&](const json& x) { SplitRfc(x, mt, params[i]); });
    }
    // non-object top level inputs
    for (const json& jv : junk) {
        Run([&] { RecombineRfc(jv, mt); });
        Run([&] { SplitRfc(jv, mt, params[0]); });
        attempts += 2;
    }
    std::printf("  malformed-input attempts: %d (only controlled refusals or success allowed)\n", attempts);
    CHECK(attempts > 500);
}

// The validator-form entry points (Split/Recombine) enforce the same refusals without the mapper in front.
static void ValidatorFormDirect(const std::vector<json>& splits, const std::vector<json>& legacies, const std::vector<SplitParams>& params) {
    const MaskTable& mt = MaskTable::V1();
    std::string c;
    json vf = FromRfc(splits[0]);
    json back;
    CHECK(Run([&] { back = Recombine(vf, mt); }));
    CHECK(CanonicalBytes(back) == CanonicalBytes(RecombineRfc(splits[0], mt)));
    // A5: base beside world/player is refused as inconsistent by both Recombine and Split
    json x = vf;
    x["sections"]["base"] = json::object({{"version", 4}, {"data", json::object()}});
    CHECK(!Run([&] { Recombine(x, mt); }, &c) && c == "inconsistent");
    json y = legacies[0];
    y["sections"]["world"] = json::object();
    CHECK(!Run([&] { Split(y, mt, params[0]); }, &c) && c == "inconsistent");
    // exactly one of world/player: damaged
    json z = vf;
    z["sections"].erase("player");
    CHECK(!Run([&] { Recombine(z, mt); }, &c) && c == "damaged");
    // ownership: a classified bit inside the U tree, and a W-tree word with bits outside its mask
    json u = vf;
    u["sections"]["player"]["data"]["local"]["unresolved"]["eventChkInf"][0] = 0x0020;  // W bit smuggled into U
    CHECK(!Run([&] { Recombine(u, mt); }, &c) && c == "ownership");
    json w = vf;
    w["sections"]["world"]["data"]["data"]["eventChkInf"][0] = 0xFFFF;                  // bits outside the W mask
    CHECK(!Run([&] { Recombine(w, mt); }, &c) && c == "ownership");
    // two components claiming the same bit: P tree word overlapping the W mask
    json o = vf;
    o["sections"]["player"]["data"]["data"]["eventChkInf"] = json::array({0x0020});
    CHECK(!Run([&] { Recombine(o, mt); }, &c) && c == "ownership");
    // baseSection: index must match canonical order, meta.version must have a registered loader
    json b = vf;
    b["sections"]["player"]["data"]["baseSection"]["index"] = 5;
    CHECK(!Run([&] { Recombine(b, mt); }, &c) && c == "damaged");
    json v = vf;
    v["sections"]["player"]["data"]["baseSection"]["meta"]["version"] = 9;
    CHECK(!Run([&] { Recombine(v, mt); }, &c) && c == "version");
}

static void MalformedFlagsAndClaims(const std::vector<json>& splits) {
    const MaskTable& mt = MaskTable::V1();
    const json& good = splits[0];
    const std::vector<json> bads = {json(nullptr), json::array(), json::array({"x"}), json(0), json(1), json(true), json("flags"), json(1.5)};
    struct Target { const char* sec; std::vector<std::string> path; };
    std::vector<Target> targets = {{"world", {"flags"}}, {"world", {"clock"}}, {"player", {"claims"}}, {"player", {"claims", "flags"}},
                                   {"player", {"progress"}}, {"player", {"local"}}};
    for (const Target& t : targets) {
        for (const json& b : bads) {
            json x = good;
            json* n = &x["sections"][t.sec]["data"];
            for (const std::string& k : t.path) n = &(*n)[k];
            *n = b;
            std::string c;
            bool ok = Run([&] { RecombineRfc(x, mt); }, &c);
            CHECK_MSG(!ok && c == "damaged", std::string(t.sec) + "." + t.path.back() + " = " + b.dump());
        }
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <golden-dir>\n", argv[0]);
        return 2;
    }
    std::string dir = argv[1];
    Coverage cov;
    std::vector<json> acceptedLegacy, acceptedSplit;
    std::vector<SplitParams> acceptedParams;
    GoldenSuite(dir, cov, acceptedLegacy, acceptedSplit, acceptedParams);
    std::printf("golden vectors: total=%d accepted=%d (sanitized-real=%d) refusal=%d | split-direction runs=%d recombine-direction runs=%d\n",
                cov.total, cov.accepted, cov.real, cov.refusal, cov.splitDir, cov.recombineDir);
    std::printf("refusal codes exercised:");
    for (const std::string& c : cov.codes) std::printf(" %s", c.c_str());
    std::printf("\n");
    CHECK(cov.total == 57 && cov.accepted == 11 && cov.refusal == 46 && cov.real == 2);
    CHECK(cov.codes.size() == 7);
    if (!acceptedLegacy.empty()) {
        PreservationAndImmutability(acceptedLegacy, acceptedParams);
        EmbeddedNulAndPrefixKeys(acceptedSplit, acceptedLegacy, acceptedParams);
        CanonicalJsonAndIds(acceptedSplit, acceptedLegacy, acceptedParams);
        MalformedRobustness(acceptedSplit, acceptedLegacy, acceptedParams);
        MalformedFlagsAndClaims(acceptedSplit);
        ValidatorFormDirect(acceptedSplit, acceptedLegacy, acceptedParams);
    }
    std::printf("checks=%d failed=%d\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
