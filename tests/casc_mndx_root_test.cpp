// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_mndx_root_test: MNDX root reader checks against a real StarCraft II root.
///
/// Gated: set WHITEOUT_MNDX_ROOT to a BLTE-decoded MNDX root (e.g. SC2 build 98745). Optionally
/// set WHITEOUT_MNDX_LISTING to a CascLib JSON-lines listing (CKey / Fullname / ContentSize) for
/// cross-validation. Without the variable the tests skip; no Blizzard data is committed.

#include "../src/whiteout/storages/casc/roots/mndx_root.h"
#include "test_data.h"

#include <whiteout/storages/casc/storage.h>
#include <whiteout/storages/casc/storage_writable.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

namespace {

std::vector<u8> loadRoot() {
    const char* env = whiteout::test::pathFromEnv("WHITEOUT_MNDX_ROOT");
    if (!env)
        return {};
    std::ifstream f(env, std::ios::binary);
    return std::vector<u8>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string lower(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// MNDX header v2: MAR table at +0x14 (offset, count, entry size), 20-byte entries
// {kind, size lo/hi, offset lo/hi}.
constexpr size_t kMarTableOffsetPos = 0x14;

u32 rd32(const std::vector<u8>& d, size_t pos) {
    u32 v;
    std::memcpy(&v, d.data() + pos, 4);
    return v;
}

} // namespace

TEST_CASE("MNDX root: header, counts and side table", "[casc][mndx][corpus]") {
    auto data = loadRoot();
    if (data.empty())
        SKIP("WHITEOUT_MNDX_ROOT not set");

    auto root = MndxRoot::parse(data);
    REQUIRE(root);

    const auto& h = root->headerInfo();
    CHECK(h.headerVersion == 2);
    CHECK(h.formatVersion == 2);
    CHECK(h.buildId == h.buildId2);
    CHECK(h.buildId != 0);

    // Every record keeps its package, size and tier; none is dropped.
    const size_t n = root->recordCount();
    REQUIRE(n > 0);
    std::vector<bool> seen(n, false);
    u32 maxTier = 0;
    for (size_t i = 0; i < n; ++i) {
        const auto& info = root->recordInfo(i);
        REQUIRE(info.recordIndex < n);
        CHECK_FALSE(seen[info.recordIndex]);
        seen[info.recordIndex] = true;
        REQUIRE(info.packageIndex < root->packages().size());
        CHECK(info.contentSize != 0);
        CHECK(info.tier <= 63);
        maxTier = std::max<u32>(maxTier, info.tier);
        // Entry path is "<package>/<relative path>".
        const auto& e = root->entryAt(i);
        CHECK(e.path == root->packages()[info.packageIndex] + "/" + root->relativePath(i));
    }
    INFO("max tier " << maxTier);
}

TEST_CASE("MNDX root: MARs are placed by kind, not position", "[casc][mndx][corpus]") {
    auto data = loadRoot();
    if (data.empty())
        SKIP("WHITEOUT_MNDX_ROOT not set");

    auto baseline = MndxRoot::parse(data);
    REQUIRE(baseline);

    const u32 tableOff = rd32(data, kMarTableOffsetPos);
    REQUIRE(rd32(data, kMarTableOffsetPos + 4) == 3);
    REQUIRE(rd32(data, kMarTableOffsetPos + 8) == 20);

    SECTION("reversed table order parses identically") {
        auto perturbed = data;
        for (int k = 0; k < 20; ++k)
            std::swap(perturbed[tableOff + k], perturbed[tableOff + 40 + k]);
        auto root = MndxRoot::parse(perturbed);
        REQUIRE(root);
        REQUIRE(root->recordCount() == baseline->recordCount());
        CHECK(root->packages() == baseline->packages());
        for (size_t i = 0; i < root->recordCount(); i += 997)
            CHECK(root->entryAt(i).path == baseline->entryAt(i).path);
    }

    SECTION("unknown kind fails") {
        auto perturbed = data;
        perturbed[tableOff + 20] = 3; // kind of entry 1
        CHECK_FALSE(MndxRoot::parse(perturbed));
    }

    SECTION("missing kind fails") {
        auto perturbed = data;
        perturbed[tableOff] = 1; // entry 0 becomes kind 1 -> slot 0 never filled
        CHECK_FALSE(MndxRoot::parse(perturbed));
    }
}

TEST_CASE("MNDX root: nested packages collapse onto the full-name set", "[casc][mndx][corpus]") {
    auto data = loadRoot();
    if (data.empty())
        SKIP("WHITEOUT_MNDX_ROOT not set");

    auto root = MndxRoot::parse(data);
    REQUIRE(root);

    // Distinct case-insensitive full names (package + "/" + MAR1 path). Records of nested
    // packages (outer "a/b" + "c/d" vs inner "a/b/c" + "d") share one name, and so one MAR2 item.
    std::unordered_map<std::string, std::vector<u32>> byName;
    for (size_t i = 0; i < root->recordCount(); ++i)
        byName[lower(root->entryAt(i).path.str())].push_back(static_cast<u32>(i));
    INFO(root->recordCount() << " records, " << byName.size() << " distinct names");
    CHECK(byName.size() <= root->recordCount());

    // Records that share a name must carry the same content: same CKey and same size.
    for (const auto& [name, idx] : byName) {
        for (u32 j : idx) {
            REQUIRE(root->entryAt(j).cKey == root->entryAt(idx[0]).cKey);
            REQUIRE(root->recordInfo(j).contentSize == root->recordInfo(idx[0]).contentSize);
        }
    }

    if (const char* listingPath = std::getenv("WHITEOUT_MNDX_LISTING")) {
        std::ifstream list(listingPath);
        REQUIRE(list.good());
        size_t lines = 0, missing = 0, ckeyMismatch = 0, sizeMismatch = 0;
        std::string line;
        auto field = [&](const std::string& key) {
            // Minimal extraction of "<key>":"<value>" or "<key>":<number> from a JSON line.
            auto p = line.find("\"" + key + "\"");
            if (p == std::string::npos)
                return std::string();
            p = line.find(':', p) + 1;
            while (line[p] == ' ')
                ++p;
            if (line[p] == '"') {
                std::string out;
                for (++p; line[p] != '"'; ++p) {
                    if (line[p] == '\\')
                        ++p;
                    out.push_back(line[p]);
                }
                return out;
            }
            auto e = line.find_first_of(",}", p);
            return line.substr(p, e - p);
        };
        auto hex = [](const std::array<u8, 16>& k) {
            static const char* d = "0123456789abcdef";
            std::string s;
            for (u8 b : k) {
                s.push_back(d[b >> 4]);
                s.push_back(d[b & 15]);
            }
            return s;
        };
        std::unordered_set<std::string> listed;
        while (std::getline(list, line)) {
            ++lines;
            std::string name = lower(field("Fullname"));
            std::replace(name.begin(), name.end(), '\\', '/');
            listed.insert(name);
            auto it = byName.find(name);
            if (it == byName.end()) {
                ++missing;
                continue;
            }
            const auto& e = root->entryAt(it->second[0]);
            if (lower(field("CKey")) != hex(e.cKey))
                ++ckeyMismatch;
            if (std::stoull(field("ContentSize")) != root->recordInfo(it->second[0]).contentSize)
                ++sizeMismatch;
        }
        CHECK(missing == 0);
        CHECK(ckeyMismatch == 0);
        CHECK(sizeMismatch == 0);
        // The listing enumerates MAR2: exactly the distinct-name set, nothing more.
        CHECK(listed.size() == byName.size());
    }
}

// ---------------------------------------------------------------------------
// Game-parity normalization and package-scoped lookups
// ---------------------------------------------------------------------------

TEST_CASE("MNDX path normalization follows the client rules", "[casc][mndx]") {
    // Rules measured against the game client, see
    // https://github.com/sc2-arcade-watcher/sc2-file-format-docs/blob/7a825a66a9f09170971242a7b0f2066a91146d23/mndx-root.md#path-normalization-client.
    CHECK(MndxRoot::normalizeGamePath("Pkg\\Sub.Mod/Base.Data") == "pkg/sub.mod/base.data");
    // Exactly one trailing separator is dropped, either kind.
    CHECK(MndxRoot::normalizeGamePath("a/b/") == "a/b");
    CHECK(MndxRoot::normalizeGamePath("a/b\\") == "a/b");
    CHECK(MndxRoot::normalizeGamePath("a/b//") == "a/b/");
    CHECK(MndxRoot::normalizeGamePath("a/b///") == "a/b//");
    // Leading separators and "./" are kept.
    CHECK(MndxRoot::normalizeGamePath("/a") == "/a");
    CHECK(MndxRoot::normalizeGamePath("./a") == "./a");
    CHECK(MndxRoot::normalizeGamePath("").empty());
    CHECK(MndxRoot::normalizeGamePath("/").empty());
    // Non-ASCII bytes are untouched (no locale lowercasing).
    CHECK(MndxRoot::normalizeGamePath("\xC3\x89x") == "\xC3\x89x");
    // Input longer than 260 bytes is silently truncated to 260 bytes.
    CHECK(MndxRoot::normalizeGamePath(std::string(300, 'A')) == std::string(260, 'a'));
    CHECK(MndxRoot::normalizeGamePath(std::string(259, 'a') + "/xyz") == std::string(259, 'a'));
    CHECK(MndxRoot::normalizeGamePath(std::string(260, 'a')) == std::string(260, 'a'));
}

namespace {

// Minimal JSON-lines field access for the oracle file (flat objects, strings/numbers/null).
struct OracleLine {
    std::string text;

    std::optional<std::string> str(const std::string& key) const {
        auto p = text.find("\"" + key + "\": ");
        if (p == std::string::npos)
            return std::nullopt;
        p += key.size() + 4;
        if (text.compare(p, 4, "null") == 0)
            return std::nullopt;
        if (text[p] != '"') {
            auto e = text.find_first_of(",}", p);
            return text.substr(p, e - p);
        }
        std::string out;
        for (++p; text[p] != '"'; ++p) {
            if (text[p] != '\\') {
                out.push_back(text[p]);
                continue;
            }
            char c = text[++p];
            if (c == 'u') {
                unsigned cp = static_cast<unsigned>(std::stoul(text.substr(p + 1, 4), nullptr, 16));
                p += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && text.compare(p + 1, 2, "\\u") == 0) {
                    unsigned lo =
                        static_cast<unsigned>(std::stoul(text.substr(p + 3, 4), nullptr, 16));
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    p += 6;
                }
                if (cp < 0x80) {
                    out.push_back(static_cast<char>(cp));
                } else if (cp < 0x800) {
                    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                } else if (cp < 0x10000) {
                    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                } else {
                    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                }
            } else if (c == 'n') {
                out.push_back('\n');
            } else if (c == 't') {
                out.push_back('\t');
            } else {
                out.push_back(c); // \" \\ \/
            }
        }
        return out;
    }

    /// Elements of a flat string array `"key": ["a", "b"]`, decoded like str().
    std::vector<std::string> strArray(const std::string& key) const {
        std::vector<std::string> out;
        auto p = text.find("\"" + key + "\": [");
        if (p == std::string::npos)
            return out;
        p += key.size() + 5;
        while (p < text.size() && text[p] != ']') {
            if (text[p] != '"') {
                ++p;
                continue;
            }
            size_t e = p + 1;
            while (text[e] != '"')
                e += text[e] == '\\' ? 2 : 1;
            OracleLine one{"\"v\": " + text.substr(p, e - p + 1)};
            out.push_back(*one.str("v"));
            p = e + 1;
        }
        return out;
    }
};

} // namespace

TEST_CASE("MNDX lookups match a client oracle file", "[casc][mndx][corpus]") {
    auto data = loadRoot();
    const char* oraclePath = std::getenv("WHITEOUT_MNDX_ORACLE");
    if (data.empty() || !oraclePath)
        SKIP("WHITEOUT_MNDX_ROOT / WHITEOUT_MNDX_ORACLE not set");

    auto root = MndxRoot::parse(data);
    REQUIRE(root);

    std::ifstream in(oraclePath);
    REQUIRE(in.good());
    OracleLine l;
    size_t n = 0;
    while (std::getline(in, l.text)) {
        ++n;
        auto op = l.str("op");
        auto path = l.str("path");
        auto package = l.str("package");
        bool const ok = l.str("game_ok") == std::string("true");
        REQUIRE(op);
        REQUIRE(path);
        INFO("line " << n << " op=" << *op << " path=" << *path);

        if (*op == "lookup_package") {
            auto got = root->findPackage(*path);
            CHECK(got.has_value() == ok);
            if (ok && got)
                CHECK(*got == std::stoul(*l.str("package_index")));
        } else if (*op == "find_file") {
            auto got = root->findGroup(*path);
            CHECK(got.has_value() == ok);
            if (ok && got)
                CHECK(*got == std::stoul(*l.str("file_index")));
        } else if (*op == "content_by_package") {
            REQUIRE(package);
            const RootEntry* e = root->findInPackage(*package, *path);
            CHECK((e != nullptr) == ok);
            if (ok && e) {
                size_t idx = static_cast<size_t>(e - &root->entryAt(0));
                CHECK(root->recordInfo(idx).packageIndex == std::stoul(*l.str("package_index")));
                CHECK(root->recordInfo(idx).contentSize == std::stoul(*l.str("size")));
                CHECK(root->recordInfo(idx).tier == std::stoul(*l.str("tier")));
                static const char* d = "0123456789abcdef";
                std::string hex;
                for (u8 b : e->cKey) {
                    hex.push_back(d[b >> 4]);
                    hex.push_back(d[b & 15]);
                }
                CHECK(hex == *l.str("ckey"));
            }
        } else {
            FAIL("unknown op " << *op);
        }
    }
    CHECK(n == 84);
}

TEST_CASE("MNDX package list: first package in list order wins", "[casc][mndx][corpus]") {
    auto data = loadRoot();
    if (data.empty())
        SKIP("WHITEOUT_MNDX_ROOT not set");
    auto root = MndxRoot::parse(data);
    REQUIRE(root);

    // Find a file held by at least two packages.
    for (size_t i = 0; i < root->recordCount(); ++i) {
        auto const g = root->recordInfo(i).groupIndex;
        std::vector<u32> holders;
        for (size_t j = i; j < root->recordCount() && holders.size() < 2; ++j)
            if (root->recordInfo(j).groupIndex == g)
                holders.push_back(root->recordInfo(j).packageIndex);
        if (holders.size() < 2)
            continue;
        const std::string file = root->relativePath(i);
        std::vector<u32> ab = {holders[0], holders[1]};
        std::vector<u32> ba = {holders[1], holders[0]};
        const RootEntry* first = root->findByPackageList(ab, file);
        const RootEntry* second = root->findByPackageList(ba, file);
        REQUIRE(first);
        REQUIRE(second);
        CHECK(root->recordInfo(static_cast<size_t>(first - &root->entryAt(0))).packageIndex ==
              holders[0]);
        CHECK(root->recordInfo(static_cast<size_t>(second - &root->entryAt(0))).packageIndex ==
              holders[1]);
        // No fallback: a list of only packages that lack the file finds nothing.
        std::vector<u32> none;
        CHECK_FALSE(root->findByPackageList(none, file));
        return;
    }
    FAIL("no multi-package file found");
}

TEST_CASE("MNDX MAR2: original-case names", "[casc][mndx][corpus]") {
    auto data = loadRoot();
    if (data.empty())
        SKIP("WHITEOUT_MNDX_ROOT not set");
    auto root = MndxRoot::parse(data);
    REQUIRE(root);

    std::unordered_set<std::string> distinct;
    size_t withUpper = 0;
    for (size_t i = 0; i < root->recordCount(); ++i) {
        const std::string& name = root->originalName(i);
        REQUIRE_FALSE(name.empty());
        // The original-case name is the lowercase entry path with case restored.
        REQUIRE(lower(name) == root->entryAt(i).path);
        if (distinct.insert(name).second && name != lower(name))
            ++withUpper;
    }
    // One MAR2 name per distinct full name: nested packages share it.
    CHECK(distinct.size() <= root->recordCount());
    CHECK(withUpper > distinct.size() / 2); // most names carry upper case
}

TEST_CASE("MNDX MAR2: folder iteration is a raw prefix scan in names relative to the package",
          "[casc][mndx][corpus]") {
    auto data = loadRoot();
    if (data.empty())
        SKIP("WHITEOUT_MNDX_ROOT not set");
    auto root = MndxRoot::parse(data);
    REQUIRE(root);

    // Independent reference: every distinct MAR2 name, filtered by raw prefix.
    std::unordered_set<std::string> allNames;
    for (size_t i = 0; i < root->recordCount(); ++i)
        allNames.insert(root->originalName(i));

    for (const char* pkgPath :
         {"campaigns/swarm.sc2campaign/base.sc2maps/maps/campaign/swarm/zlab01.sc2map",
          "mods/core.sc2mod", "mods/core.sc2mod/base.sc2data"}) {
        INFO(pkgPath);
        auto pkg = root->findPackage(pkgPath);
        REQUIRE(pkg);
        const std::string& prefix = root->packages()[*pkg];

        std::vector<std::string> expectedRel, expectedFull;
        for (const std::string& n : allNames) {
            if (n.size() >= prefix.size() && n.compare(0, prefix.size(), prefix) == 0) {
                expectedFull.push_back(n);
                if (n.size() > prefix.size() + 1)
                    expectedRel.push_back(n.substr(prefix.size() + 1));
            }
        }
        auto rel = root->listFolder(*pkg);
        auto full = root->listFolder(*pkg, true);
        std::sort(expectedRel.begin(), expectedRel.end());
        std::sort(expectedFull.begin(), expectedFull.end());
        std::sort(rel.begin(), rel.end());
        std::sort(full.begin(), full.end());
        CHECK(rel == expectedRel);
        CHECK(full == expectedFull);
        CHECK_FALSE(rel.empty());
    }

    // A nested package's files also appear under the enclosing package (relative names).
    auto outer = root->findPackage(
        "campaigns/swarm.sc2campaign/base.sc2maps/maps/campaign/swarm/zlab01.sc2map");
    REQUIRE(outer);
    bool found = false;
    for (const std::string& n : root->listFolder(*outer))
        found = found || lower(n) == "frfr.sc2data/localizeddata/conversationstrings.txt";
    CHECK(found);
}

TEST_CASE("MNDX folder iteration matches an oracle file", "[casc][mndx][corpus]") {
    auto data = loadRoot();
    const char* oraclePath = std::getenv("WHITEOUT_MNDX_FOLDER_ORACLE");
    if (data.empty() || !oraclePath)
        SKIP("WHITEOUT_MNDX_ROOT / WHITEOUT_MNDX_FOLDER_ORACLE not set");
    auto root = MndxRoot::parse(data);
    REQUIRE(root);

    std::ifstream in(oraclePath);
    REQUIRE(in.good());
    OracleLine l;
    size_t packages = 0;
    while (std::getline(in, l.text)) {
        ++packages;
        auto package = l.str("package");
        REQUIRE(package);
        INFO("package " << *package);
        auto idx = root->findPackage(*package);
        REQUIRE(idx);
        CHECK(*idx == std::stoul(*l.str("package_index")));
        // Ordered compare: our trie order against the oracle file's order (oracle not shipped).
        CHECK(root->listFolder(*idx) == l.strArray("names"));
    }
    CHECK(packages == 3);
}

TEST_CASE("MNDX MAR2: exact lookup and masked search work through the child tries",
          "[casc][mndx][corpus]") {
    auto data = loadRoot();
    if (data.empty())
        SKIP("WHITEOUT_MNDX_ROOT not set");
    auto root = MndxRoot::parse(data);
    REQUIRE(root);

    // Every MAR2 name (lowercase package part + original-case rest, as stored): exact lookup
    // returns its own item, and the item maps back to the same name.
    std::unordered_set<std::string> names;
    for (size_t i = 0; i < root->recordCount(); ++i)
        names.insert(root->originalName(i));
    REQUIRE(names.size() <= root->recordCount());
    size_t wrong = 0;
    std::vector<bool> seenItem(names.size(), false);
    for (const std::string& n : names) {
        auto item = root->findFullName(n);
        if (!item || *item >= seenItem.size() || seenItem[*item] || root->fullNameAt(*item) != n) {
            ++wrong;
            continue;
        }
        seenItem[*item] = true;
    }
    CHECK(wrong == 0);
    // Distinct items below names.size() and nothing past it: MAR2 holds exactly these names.
    CHECK(root->fullNameAt(static_cast<u32>(names.size())).empty());

    // Lowercased names are not MAR2 keys (case is stored); a missing name stays missing.
    CHECK_FALSE(root->findFullName("mods/core.sc2mod/base.sc2data/does-not-exist.xml"));
    CHECK_FALSE(root->findFullName(""));

    // Masked search equals a prefix filter of the enumeration, including masks that end in the
    // middle of a path fragment of a child trie.
    std::vector<std::string> all = root->searchFullNames("");
    CHECK(all.size() == names.size());
    std::vector<std::string> masks = {"m", "mods/", "campaigns/swarm.sc2campaign/", "zzz"};
    for (size_t i = 0; i < all.size(); i += 4999)
        for (size_t cut : {size_t(1), all[i].size() / 3, all[i].size() / 2, all[i].size() - 1})
            if (cut > 0)
                masks.push_back(all[i].substr(0, cut));
    for (const std::string& mask : masks) {
        std::vector<std::string> expected;
        for (const std::string& n : all)
            if (n.compare(0, mask.size(), mask) == 0)
                expected.push_back(n);
        INFO("mask " << mask);
        CHECK(root->searchFullNames(mask) == expected);
    }
}

TEST_CASE("MNDX Storage accessors are empty for a non-MNDX root", "[casc][mndx]") {
    CreateOptions opts;
    opts.product = "test";
    auto storage = StorageWritable::create(opts);
    REQUIRE(storage);

    const MndxInfo info = storage.mndxInfo();
    CHECK(info.headerVersion == 0);
    CHECK(info.recordCount == 0);
    CHECK(info.packageCount == 0);
    CHECK(storage.mndxPackages().empty());
    CHECK(storage.mndxRecords().empty());
    CHECK(storage.mndxOriginalNames().empty());
    CHECK_FALSE(storage.mndxFindPackage("pkg/sub.mod").has_value());
    CHECK_FALSE(storage.mndxFindInPackage(0, "a.txt").has_value());
    const std::vector<u32> list = {0, 1};
    CHECK_FALSE(storage.mndxFindByPackageList(list, "a.txt").has_value());
}
