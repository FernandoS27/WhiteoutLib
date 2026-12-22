// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_mndx_writer_test: MAR builder and MNDX container writer, checked through the readers.
///
/// Synthetic cases always run. Real-data cases are gated on WHITEOUT_MNDX_ROOT (a decoded SC2
/// MNDX root): the bit-vector index must reproduce the stored arrays, and a root rebuilt from a
/// parsed one must keep every (package, file) -> (CKey, size, tier) record.

#include "../src/whiteout/storages/casc/roots/mar_builder.h"
#include "../src/whiteout/storages/casc/roots/mar_stream.h"
#include "../src/whiteout/storages/casc/roots/mndx_root.h"
#include "../src/whiteout/storages/casc/roots/mndx_writer.h"
#include "test_data.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

namespace {

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::array<u8, 16> keyFor(u32 n) {
    std::array<u8, 16> k{};
    std::memcpy(k.data(), &n, 4);
    k[15] = 0xA5;
    return k;
}

/// Everything MndxRoot says about a (package, file) pair, for comparing two roots.
using RecordKey = std::tuple<std::string, std::string>;     // package path, file path
using RecordVal = std::tuple<std::array<u8, 16>, u32, u32>; // cKey, size, tier

std::map<RecordKey, RecordVal> recordSet(const MndxRoot& r) {
    std::map<RecordKey, RecordVal> out;
    for (size_t i = 0; i < r.recordCount(); ++i) {
        const auto& info = r.recordInfo(i);
        out[{r.packages()[info.packageIndex], r.relativePath(i)}] = {r.entryAt(i).cKey,
                                                                     info.contentSize, info.tier};
    }
    return out;
}

/// Read the gated root and check it is big enough for the header and MAR table and that every
/// MAR span lies inside it, so a bad path fails cleanly instead of reading out of bounds.
void loadGatedRoot(const char* path, std::vector<u8>& root, bool checkMarSpans) {
    std::ifstream f(path, std::ios::binary);
    REQUIRE(f.is_open());
    root.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    REQUIRE_FALSE(root.empty());
    if (!checkMarSpans)
        return;
    auto rd32 = [&](size_t p) {
        u32 v;
        std::memcpy(&v, root.data() + p, 4);
        return v;
    };
    REQUIRE(root.size() >= 0x18); // the header fields below must be readable
    u32 const headerVersion = rd32(4);
    REQUIRE((headerVersion == 1 || headerVersion == 2));
    // The MAR table offset follows the build ids in v2, the format version in v1.
    u64 const tableOff = rd32(headerVersion == 2 ? 0x14 : 0x0C);
    REQUIRE(root.size() >= tableOff + 3 * 20);
    for (u32 i = 0; i < 3; ++i) {
        size_t const e = static_cast<size_t>(tableOff) + 20u * i;
        u64 const size = rd32(e + 4);
        u64 const off = rd32(e + 12);
        REQUIRE(off <= root.size());
        REQUIRE(size <= root.size() - off);
    }
}

} // namespace

TEST_CASE("MNDX writer: a small nested-package root reads back", "[casc][mndx][writer]") {
    MndxBuildInput in;
    in.buildId = 12345;
    in.buildId2 = 12345;
    in.packages = {"pkg/sub.mod", "pkg/sub.mod/base.data", "pkg/other.mod"};
    auto rec = [](u32 pkg, u32 tier, u32 size, u32 key) {
        MndxBuildFile::Record r;
        r.package = pkg;
        r.tier = tier;
        r.size = size;
        r.cKey = keyFor(key);
        return r;
    };
    // "assets/a.xml" lives in the inner package and, as "base.data/assets/a.xml", also in
    // the outer one: the nested-package shape of the real root.
    in.files = {
        {"assets/a.xml", {rec(1, 3, 100, 1)}},
        {"base.data/assets/a.xml", {rec(0, 3, 100, 1)}},
        {"readme.txt", {rec(0, 0, 7, 2), rec(2, 63, 8, 3)}},
        {"x", {rec(2, 1, 1, 4)}},
        {"xy", {rec(2, 1, 2, 5)}},
        {"xyz/long/path/with/many/parts.bin", {rec(0, 2, 999, 6)}},
    };
    in.fullNames = {"pkg/sub.mod/base.data/Assets/A.xml",
                    "pkg/sub.mod/base.data/assets/a.xml",
                    "pkg/sub.mod/ReadMe.TXT",
                    "pkg/other.mod/ReadMe.TXT",
                    "pkg/other.mod/x",
                    "pkg/other.mod/xy",
                    "pkg/sub.mod/xyz/long/path/with/many/parts.bin"};

    std::vector<u8> bytes;
    REQUIRE(buildMndxRoot(in, bytes));
    auto root = MndxRoot::parse(bytes);
    REQUIRE(root);

    CHECK(root->headerInfo().headerVersion == 2);
    CHECK(root->headerInfo().buildId == 12345);
    CHECK(root->recordCount() == 7);
    CHECK(root->packages().size() == 3);

    // Package-scoped lookups, by name and by index, case-insensitive.
    auto inner = root->findPackage("PKG\\Sub.Mod/base.data");
    auto outer = root->findPackage("pkg/sub.mod");
    auto other = root->findPackage("pkg/other.mod");
    REQUIRE(inner);
    REQUIRE(outer);
    REQUIRE(other);
    CHECK_FALSE(root->findPackage("pkg/nope.mod"));
    const RootEntry* a = root->findInPackage(*inner, "Assets/A.xml");
    REQUIRE(a);
    CHECK(a->cKey == keyFor(1));
    // Strictly by package: the outer package holds it under a longer name only.
    CHECK_FALSE(root->findInPackage(*outer, "assets/a.xml"));
    CHECK(root->findInPackage(*outer, "base.data/assets/a.xml"));
    CHECK(root->findInPackage(*outer, "readme.txt")->cKey == keyFor(2));
    CHECK(root->findInPackage(*other, "readme.txt")->cKey == keyFor(3));
    CHECK_FALSE(root->findInPackage(*inner, "readme.txt"));
    // Prefix-of-another-name files stay distinct.
    CHECK(root->findInPackage(*other, "x")->cKey == keyFor(4));
    CHECK(root->findInPackage(*other, "xy")->cKey == keyFor(5));
    CHECK_FALSE(root->findInPackage(*other, "xyz"));

    // Tier and size survive the renumbering.
    const RootEntry* r = root->findInPackage(*other, "readme.txt");
    REQUIRE(r);
    size_t const idx = static_cast<size_t>(r - &root->entryAt(0));
    CHECK(root->recordInfo(idx).tier == 63);
    CHECK(root->recordInfo(idx).contentSize == 8);

    // MAR2: original case, folder listing of the outer package includes the nested files.
    CHECK(root->originalName(idx) == "pkg/other.mod/ReadMe.TXT");
    auto folder = root->listFolder(*outer);
    std::sort(folder.begin(), folder.end());
    CHECK(folder == std::vector<std::string>{"ReadMe.TXT", "base.data/Assets/A.xml",
                                             "base.data/assets/a.xml",
                                             "xyz/long/path/with/many/parts.bin"});
}

TEST_CASE("MNDX writer: random name sets survive the trie builder", "[casc][mndx][writer]") {
    std::mt19937 rng(98745);
    for (int round = 0; round < 12; ++round) {
        // Names built to stress the trie: shared prefixes, names that are prefixes of others,
        // single bytes, bytes above 0x7F, and enough long labels to push tail offsets past 255.
        std::set<std::string> names;
        size_t const target = round < 3 ? 5 : 40 + round * 400;
        while (names.size() < target) {
            std::string s;
            size_t const len = 1 + rng() % (round % 2 ? 60 : 12);
            for (size_t i = 0; i < len; ++i) {
                static const char alphabet[] = "abc/._-xyz0123\xC3\xA9";
                s.push_back(alphabet[rng() % (sizeof(alphabet) - 1)]);
            }
            // The game strips one trailing '/' from every queried path, so no name can end in one.
            if (s.back() != '/')
                names.insert(s);
        }
        std::vector<std::string> keys(names.begin(), names.end());
        std::shuffle(keys.begin(), keys.end(), rng);

        MarDatabase mar;
        std::vector<u32> item;
        REQUIRE(buildMar(keys, mar, &item));
        std::string why;
        CHECK(checkMarInvariants(mar, &why));

        // Item ids are a permutation of 0..n-1.
        std::vector<u32> sorted = item;
        std::sort(sorted.begin(), sorted.end());
        for (u32 i = 0; i < sorted.size(); ++i)
            REQUIRE(sorted[i] == i);

        // The stream round-trips byte-exactly through the parser and writer.
        std::vector<u8> bytes, again;
        REQUIRE(serializeMar(mar, bytes));
        MarDatabase parsed;
        REQUIRE(parseMar(bytes, parsed));
        REQUIRE(serializeMar(parsed, again));
        CHECK(again == bytes);

        // And the full readers agree: use the names as package paths of a tiny root, one file
        // per package.
        MndxBuildInput in;
        in.packages = keys;
        for (size_t i = 0; i < keys.size(); ++i) {
            MndxBuildFile f;
            f.path = "f" + keys[i];
            MndxBuildFile::Record r;
            r.package = static_cast<u32>(i);
            r.size = static_cast<u32>(i + 1);
            r.cKey = keyFor(static_cast<u32>(i));
            f.records.push_back(r);
            in.files.push_back(f);
            in.fullNames.push_back(keys[i] + "/f" + keys[i]);
        }
        std::vector<u8> rootBytes;
        REQUIRE(buildMndxRoot(in, rootBytes));
        auto root = MndxRoot::parse(rootBytes);
        REQUIRE(root);
        REQUIRE(root->recordCount() == keys.size());
        for (size_t i = 0; i < keys.size(); ++i) {
            INFO("round " << round << " key " << keys[i]);
            auto pkg = root->findPackage(keys[i]);
            REQUIRE(pkg);
            // MAR0 item ids are what the mar builder reported.
            CHECK(*pkg == item[i]);
            const RootEntry* e = root->findInPackage(*pkg, "f" + keys[i]);
            REQUIRE(e);
            CHECK(e->cKey == keyFor(static_cast<u32>(i)));
        }
        CHECK_FALSE(root->findPackage("not-there"));
        CHECK(root->searchFullNames("").size() == keys.size());
    }
}

TEST_CASE("MNDX root: thousands of numbered names in one folder read back",
          "[casc][mndx][writer]") {
    // Names that differ only in digits make a trie whose collision table holds long runs of set
    // bits. Its select index then spans ten or more groups, which the reader searches by halves.
    MndxBuildInput in;
    in.packages = {"mods/a.sc2mod/base.sc2data"};
    for (u32 i = 0; i < 20000; ++i) {
        MndxBuildFile f;
        f.path = "file" + std::to_string(i);
        MndxBuildFile::Record r;
        r.size = i + 1;
        r.cKey = keyFor(i);
        f.records.push_back(r);
        in.files.push_back(f);
        in.fullNames.push_back(in.packages[0] + "/" + f.path);
    }
    std::vector<u8> bytes;
    REQUIRE(buildMndxRoot(in, bytes));
    auto root = MndxRoot::parse(bytes);
    REQUIRE(root);
    REQUIRE(root->recordCount() == in.files.size());
    auto const package = root->findPackage(in.packages[0]);
    REQUIRE(package);
    size_t wrong = 0;
    for (u32 i = 0; i < in.files.size(); ++i) {
        const RootEntry* e = root->findInPackage(*package, in.files[i].path);
        wrong += !e || e->cKey != keyFor(i);
    }
    CHECK(wrong == 0);
    CHECK(root->searchFullNames("").size() == in.files.size());
}

TEST_CASE("MNDX writer: bad input is rejected", "[casc][mndx][writer]") {
    std::vector<u8> out;
    MarDatabase mar;
    CHECK_FALSE(buildMar(std::vector<std::string>{""}, mar, nullptr));
    CHECK_FALSE(buildMar(std::vector<std::string>{std::string("a\0b", 3)}, mar, nullptr));
    CHECK_FALSE(buildMar(std::vector<std::string>{"a", "b", "a"}, mar, nullptr));

    MndxBuildInput good;
    good.packages = {"p"};
    MndxBuildFile f;
    f.path = "f";
    MndxBuildFile::Record r;
    r.size = 1;
    f.records = {r};
    good.files = {f};
    good.fullNames = {"p/f"};
    CHECK(buildMndxRoot(good, out));

    auto bad = good;
    bad.files[0].records[0].tier = 64;
    CHECK_FALSE(buildMndxRoot(bad, out));
    bad = good;
    bad.files[0].records[0].package = 1;
    CHECK_FALSE(buildMndxRoot(bad, out));
    bad = good;
    bad.files[0].records.clear();
    CHECK_FALSE(buildMndxRoot(bad, out));
    bad = good;
    bad.headerVersion = 3;
    CHECK_FALSE(buildMndxRoot(bad, out));
}

TEST_CASE("MNDX writer: names the lookups could not reach are rejected",
          "[casc][mndx][writer]") {
    MndxBuildInput good;
    good.packages = {"p"};
    MndxBuildFile f;
    f.path = "f";
    MndxBuildFile::Record r;
    r.size = 1;
    f.records = {r};
    good.files = {f};
    good.fullNames = {"p/f"};
    std::vector<u8> out;
    REQUIRE(buildMndxRoot(good, out)); // control: the same shape with valid names

    for (const std::string& path :
         {std::string("F"), std::string("a\\b"), std::string("f/"), std::string(261, 'a')}) {
        INFO("path of " << path.size() << " bytes");
        auto bad = good;
        bad.files[0].path = path;
        CHECK_FALSE(buildMndxRoot(bad, out));
    }
    auto bad = good;
    bad.packages = {"P"};
    CHECK_FALSE(buildMndxRoot(bad, out));

    // A 260-byte lowercase path is the longest that survives normalization.
    auto longest = good;
    longest.files[0].path = std::string(260, 'a');
    CHECK(buildMndxRoot(longest, out));
}

TEST_CASE("MNDX writer: a file with two records for one package is rejected",
          "[casc][mndx][writer]") {
    MndxBuildInput in;
    in.packages = {"p", "q"};
    MndxBuildFile f;
    f.path = "f";
    MndxBuildFile::Record r;
    r.size = 1;
    f.records = {r, r}; // both for package 0
    in.files = {f};
    in.fullNames = {"p/f"};
    std::vector<u8> out;
    CHECK_FALSE(buildMndxRoot(in, out));

    in.files[0].records[1].package = 1; // control: one record per package
    CHECK(buildMndxRoot(in, out));
}

TEST_CASE("MNDX writer: header version 1 has no build ids", "[casc][mndx][writer]") {
    MndxBuildInput in;
    in.headerVersion = 1;
    in.buildId = 99; // ignored for version 1
    in.packages = {"p"};
    MndxBuildFile f;
    f.path = "f";
    MndxBuildFile::Record r;
    r.size = 1;
    f.records = {r};
    in.files = {f};
    in.fullNames = {"p/F"};
    std::vector<u8> bytes;
    REQUIRE(buildMndxRoot(in, bytes));
    auto root = MndxRoot::parse(bytes);
    REQUIRE(root);
    CHECK(root->headerInfo().headerVersion == 1);
    CHECK(root->headerInfo().buildId == 0);
    CHECK(root->originalName(0) == "p/F");
}

TEST_CASE("MNDX writer: the bit-vector index reproduces a real root's arrays",
          "[casc][mndx][writer][corpus]") {
    const char* env = whiteout::test::pathFromEnv("WHITEOUT_MNDX_ROOT");
    if (!env)
        SKIP("WHITEOUT_MNDX_ROOT not set");
    std::vector<u8> root;
    loadGatedRoot(env, root, true);
    auto rd32 = [&](size_t p) {
        u32 v;
        std::memcpy(&v, root.data() + p, 4);
        return v;
    };
    u32 const tableOff = rd32(0x14);
    size_t checked = 0;
    for (u32 i = 0; i < 3; ++i) {
        size_t const e = tableOff + 20u * i;
        MarDatabase mar;
        REQUIRE(parseMar(std::span<const u8>(root.data() + rd32(e + 12), rd32(e + 4)), mar));
        for (const MarDatabase* d = &mar; d; d = d->child.get()) {
            for (const MarSparseArray* s : {&d->collisionTable, &d->fileNameIndexes,
                                            &d->collisionHibitsIndexes, &d->pathMarks}) {
                MarSparseArray rebuilt =
                    buildMarBitVector(s->itemBits, s->totalItemCount, !s->selectIndex0.empty(),
                                      !s->selectIndex1.empty());
                CHECK(rebuilt.itemBits == s->itemBits);
                CHECK(rebuilt.totalItemCount == s->totalItemCount);
                CHECK(rebuilt.validItemCount == s->validItemCount);
                CHECK(rebuilt.selectIndex0 == s->selectIndex0);
                CHECK(rebuilt.selectIndex1 == s->selectIndex1);
                REQUIRE(rebuilt.baseValues.size() == s->baseValues.size());
                bool bases = true;
                for (size_t b = 0; b < s->baseValues.size(); ++b)
                    bases = bases && rebuilt.baseValues[b].base == s->baseValues[b].base &&
                            rebuilt.baseValues[b].packed[0] == s->baseValues[b].packed[0] &&
                            rebuilt.baseValues[b].packed[1] == s->baseValues[b].packed[1];
                CHECK(bases);
                ++checked;
            }
        }
    }
    CHECK(checked == 28);
}

TEST_CASE("MNDX writer: a rebuilt real root keeps every record", "[casc][mndx][writer][corpus]") {
    const char* env = whiteout::test::pathFromEnv("WHITEOUT_MNDX_ROOT");
    if (!env)
        SKIP("WHITEOUT_MNDX_ROOT not set");
    std::vector<u8> original;
    loadGatedRoot(env, original, false);
    auto src = MndxRoot::parse(original);
    REQUIRE(src);

    // Rebuild the input from the parsed root: its package list, its groups, its distinct names.
    MndxBuildInput in;
    in.headerVersion = src->headerInfo().headerVersion;
    in.formatVersion = src->headerInfo().formatVersion;
    in.buildId = src->headerInfo().buildId;
    in.buildId2 = src->headerInfo().buildId2;
    in.packages = src->packages();
    u32 groups = 0;
    for (size_t i = 0; i < src->recordCount(); ++i)
        groups = std::max(groups, src->recordInfo(i).groupIndex + 1);
    in.files.resize(groups);
    std::vector<size_t> byRecord(src->recordCount());
    for (size_t i = 0; i < src->recordCount(); ++i)
        byRecord[src->recordInfo(i).recordIndex] = i;
    std::set<std::string> distinctNames;
    for (size_t rIdx : byRecord) { // record-table order keeps each group's record order
        const auto& info = src->recordInfo(rIdx);
        auto& file = in.files[info.groupIndex];
        file.path = src->relativePath(rIdx);
        MndxBuildFile::Record rec;
        rec.package = info.packageIndex;
        rec.tier = info.tier;
        rec.size = info.contentSize;
        rec.cKey = src->entryAt(rIdx).cKey;
        file.records.push_back(rec);
        distinctNames.insert(src->originalName(rIdx));
    }
    in.fullNames.assign(distinctNames.begin(), distinctNames.end());

    std::vector<u8> rebuilt;
    REQUIRE(buildMndxRoot(in, rebuilt));
    auto dst = MndxRoot::parse(rebuilt);
    REQUIRE(dst);

    CHECK(dst->recordCount() == src->recordCount());
    CHECK(dst->headerInfo().buildId == src->headerInfo().buildId);
    // The package list is the same set (item ids, hence indexes, may differ).
    std::set<std::string> a(src->packages().begin(), src->packages().end());
    std::set<std::string> b(dst->packages().begin(), dst->packages().end());
    CHECK(a == b);
    // Every (package, file) -> (CKey, size, tier) record is unchanged.
    CHECK(recordSet(*dst) == recordSet(*src));

    // Names: same distinct set, original case.
    std::set<std::string> dstNames;
    for (size_t i = 0; i < dst->recordCount(); ++i)
        dstNames.insert(dst->originalName(i));
    CHECK(dstNames == distinctNames);

    // Package-scoped lookups agree for a sample of records.
    for (size_t i = 0; i < src->recordCount(); i += 997) {
        const auto& info = src->recordInfo(i);
        auto pkg = dst->findPackage(src->packages()[info.packageIndex]);
        REQUIRE(pkg);
        const RootEntry* e = dst->findInPackage(*pkg, src->relativePath(i));
        REQUIRE(e);
        CHECK(e->cKey == src->entryAt(i).cKey);
    }
    // The rebuilt MARs satisfy the observed invariants.
    u32 const tableOff = [&] {
        u32 v;
        std::memcpy(&v, rebuilt.data() + (in.headerVersion == 2 ? 0x14 : 0x0C), 4);
        return v;
    }();
    for (u32 k = 0; k < 3; ++k) {
        u32 size, off;
        std::memcpy(&size, rebuilt.data() + tableOff + 20 * k + 4, 4);
        std::memcpy(&off, rebuilt.data() + tableOff + 20 * k + 12, 4);
        MarDatabase mar;
        REQUIRE(parseMar(std::span<const u8>(rebuilt.data() + off, size), mar));
        std::string why;
        CHECK(checkMarInvariants(mar, &why));
        CHECK(off % 8 == 4); // blocks land on 8-byte boundaries
    }
}
