// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_mndx_builder_test: MndxBuilder, checked through MndxCatalog.
///
/// Synthetic cases run on tests/data/mndx/synthetic_mndx.mndx (see casc_mndx_synthetic_test).
/// The real-data case is gated on WHITEOUT_MNDX_ROOT (a decoded SC2 MNDX root).

#include "../src/whiteout/storages/casc/roots/mndx_root.h"

#include <whiteout/storages/casc/mndx_builder.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <tuple>
#include <unordered_set>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

namespace {

using Key = std::array<u8, 16>;
using Reason = MndxRefusal::Reason;

/// (package path, file path, CKey, size, tier, original-case full name) of one record.
using Row = std::tuple<std::string, std::string, Key, u32, u32, std::string>;

/// The fixture generator's keys: byte i = k * 17 + i.
Key fixtureKey(u32 k) {
    Key out{};
    for (u32 i = 0; i < 16; ++i)
        out[i] = static_cast<u8>(k * 17 + i);
    return out;
}

Key keyFor(u32 n) {
    Key k{};
    std::memcpy(k.data(), &n, 4);
    k[15] = 0xA5;
    return k;
}

std::vector<u8> readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

std::vector<u8> fixture() {
    return readFile(std::string(WHITEOUT_MNDX_FIXTURE_DIR) + "/synthetic_mndx.mndx");
}

/// Every record, sorted, so that roots whose tries number things differently compare equal.
std::vector<Row> rows(const MndxCatalog& cat) {
    auto const packages = cat.packages();
    auto const records = cat.records();
    auto names = cat.originalNames();
    std::vector<Row> out;
    out.reserve(records.size());
    for (size_t i = 0; i < records.size(); ++i) {
        const MndxRecord& r = records[i];
        out.emplace_back(packages[r.packageIndex], r.path.substr(r.nameOffset), r.cKey, r.size,
                         r.tier, std::move(names[i]));
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> sortedPackages(const MndxCatalog& cat) {
    auto p = cat.packages();
    std::sort(p.begin(), p.end());
    return p;
}

MndxCatalog open(const std::vector<u8>& bytes) {
    auto cat = MndxCatalog::open(bytes, {});
    REQUIRE(cat);
    return std::move(*cat);
}

MndxBuilder builderFor(const std::vector<u8>& bytes) {
    auto b = MndxBuilder::from(open(bytes));
    REQUIRE(b);
    return std::move(*b);
}

std::vector<u8> built(const MndxBuilder& b) {
    auto out = b.build();
    REQUIRE(out);
    return std::move(*out);
}

std::vector<Row> with(std::vector<Row> base, std::vector<Row> extra) {
    base.insert(base.end(), extra.begin(), extra.end());
    std::sort(base.begin(), base.end());
    return base;
}

const std::string kCore = "pkg/core.mod";
const std::string kBase = "pkg/core.mod/base.data";
const std::string kNameA = "pkg/core.mod/base.data/GameData/A.xml";

/// The fixture's a.xml as the enclosing package would hold it: the other half of a nested pair.
MndxNewFile outerA() {
    return {kCore, "base.data/GameData/A.xml", fixtureKey(1), 100, 3};
}

/// The CKey and size of the fixture's a.xml.
Row fixtureA(const std::vector<Row>& all) {
    auto it = std::find_if(all.begin(), all.end(),
                           [](const Row& r) { return std::get<1>(r) == "gamedata/a.xml"; });
    REQUIRE(it != all.end());
    return *it;
}

Reason refusalOf(MndxBuilder& b, const MndxNewFile& f) {
    MndxRefusal why;
    REQUIRE_FALSE(b.add(f, &why));
    CHECK_FALSE(b.add(f)); // the reason is optional
    return why.reason;
}

} // namespace

TEST_CASE("MndxBuilder: no edits keeps every package, record, name and header id",
          "[casc][mndx][builder]") {
    auto const source = fixture();
    auto const before = open(source);
    auto const bytes = built(builderFor(source));
    auto const after = open(bytes);

    CHECK(after.info().headerVersion == before.info().headerVersion);
    CHECK(after.info().formatVersion == before.info().formatVersion);
    CHECK(after.info().buildId == before.info().buildId);
    CHECK(after.info().buildId2 == before.info().buildId2);
    CHECK(sortedPackages(after) == sortedPackages(before));
    CHECK(rows(after) == rows(before));
}

TEST_CASE("MndxBuilder: adds", "[casc][mndx][builder]") {
    auto const source = fixture();
    auto const before = open(source);
    auto const base = rows(before);
    auto b = builderFor(source);

    SECTION("a new file in an existing package, given in any case") {
        MndxRefusal why;
        REQUIRE(b.add({"PKG\\Core.Mod", "UI\\Layout/Frame.SC2Layout", keyFor(10), 5, 7}, &why));
        auto const after = open(built(b));
        CHECK(sortedPackages(after) == sortedPackages(before));
        CHECK(rows(after) == with(base, {{kCore, "ui/layout/frame.sc2layout", keyFor(10), 5, 7,
                                          "pkg/core.mod/UI/Layout/Frame.SC2Layout"}}));
    }
    SECTION("a new package") {
        REQUIRE(b.add({"Mods/New.SC2Mod", "New.txt", keyFor(11), 1, 63}));
        REQUIRE(b.add({"mods/new.sc2mod", "Other.txt", keyFor(12), 2, 0}));
        auto const after = open(built(b));
        CHECK(after.info().packageCount == 3);
        CHECK(after.findPackage("mods/new.sc2mod"));
        CHECK(rows(after) == with(base, {{"mods/new.sc2mod", "new.txt", keyFor(11), 1, 63,
                                          "mods/new.sc2mod/New.txt"},
                                         {"mods/new.sc2mod", "other.txt", keyFor(12), 2, 0,
                                          "mods/new.sc2mod/Other.txt"}}));
    }
    SECTION("a new record of a relative path the root already has") {
        REQUIRE(b.add({kBase, "ReadMe.TXT", keyFor(13), 9, 1}));
        auto const after = open(built(b));
        CHECK(rows(after) == with(base, {{kBase, "readme.txt", keyFor(13), 9, 1,
                                          "pkg/core.mod/base.data/ReadMe.TXT"}}));
    }
    SECTION("the second record of a nested pair") {
        REQUIRE(b.add(outerA()));
        auto const after = open(built(b));
        CHECK(after.info().recordCount == 3);
        CHECK(rows(after) ==
              with(base, {{kCore, "base.data/gamedata/a.xml", fixtureKey(1), 100, 3, kNameA}}));
    }
    SECTION("a nested package's part of a full name is lowercased") {
        REQUIRE(b.add({kCore, "Base.Data/GameData/A.xml", fixtureKey(1), 100, 3}));
        auto const after = open(built(b));
        CHECK(rows(after) ==
              with(base, {{kCore, "base.data/gamedata/a.xml", fixtureKey(1), 100, 3, kNameA}}));
    }
    SECTION("names of exactly 260 bytes") {
        std::string const package(260, 'p');
        std::string const file(260, 'f');
        REQUIRE(b.add({package, file, keyFor(14), 1, 0}));
        auto const after = open(built(b));
        CHECK(rows(after) == with(base, {{package, file, keyFor(14), 1, 0, package + "/" + file}}));
    }
}

TEST_CASE("MndxBuilder: repoint changes every record of a path and nothing else",
          "[casc][mndx][builder]") {
    auto setup = builderFor(fixture());
    REQUIRE(setup.add(outerA()));
    REQUIRE(setup.add({kCore, "GameData/A.xml", keyFor(20), 4, 2})); // another file, same tail
    auto const source = built(setup);
    auto const before = rows(open(source));

    auto b = builderFor(source);
    CHECK(b.repoint("PKG\\Core.Mod\\base.data/gamedata/A.XML", keyFor(21), 555) == 2);

    std::vector<Row> expected = before;
    size_t changed = 0;
    for (Row& r : expected) {
        if (std::get<5>(r) == kNameA) {
            std::get<2>(r) = keyFor(21);
            std::get<3>(r) = 555;
            ++changed;
        }
    }
    REQUIRE(changed == 2);
    std::sort(expected.begin(), expected.end());
    CHECK(rows(open(built(b))) == expected);

    CHECK(b.repoint("pkg/core.mod/readme.txt", keyFor(22), 8) == 1);
    CHECK(b.repoint("pkg/core.mod/readme.txt/", keyFor(22), 8) == 1); // one '/' is dropped
}

TEST_CASE("MndxBuilder: each refusal gives its reason and changes nothing",
          "[casc][mndx][builder]") {
    auto b = builderFor(fixture());
    auto const untouched = built(b);
    Key const k = keyFor(30);
    auto file = [&](std::string package, std::string name) {
        return MndxNewFile{std::move(package), std::move(name), k, 1, 0};
    };

    CHECK(refusalOf(b, file("", "f")) == Reason::EmptyName);
    CHECK(refusalOf(b, file("p", "")) == Reason::EmptyName);
    CHECK(refusalOf(b, file(std::string("p\0q", 3), "f")) == Reason::NulByte);
    CHECK(refusalOf(b, file("p", std::string("f\0g", 3))) == Reason::NulByte);
    CHECK(refusalOf(b, file(std::string(261, 'p'), "f")) == Reason::NameTooLong);
    CHECK(refusalOf(b, file("p", std::string(261, 'f'))) == Reason::NameTooLong);
    for (const char* bad : {"/x", "\\x", "x/", "x\\"}) {
        INFO(bad);
        CHECK(refusalOf(b, file("p", bad)) == Reason::BadSeparator);
        CHECK(refusalOf(b, file(bad, "f")) == Reason::BadSeparator);
    }
    CHECK(refusalOf(b, {"p", "f", k, 0, 0}) == Reason::ZeroSize);
    CHECK(refusalOf(b, {"p", "f", Key{}, 1, 0}) == Reason::ZeroCKey);
    CHECK(refusalOf(b, {"p", "f", k, 1, 64}) == Reason::TierOutOfRange);
    CHECK(refusalOf(b, file(kCore, "ReadMe.TXT")) == Reason::FileExists);
    CHECK(refusalOf(b, file(kCore, "readme.txt")) == Reason::FileExists);
    CHECK(refusalOf(b, file("PKG\\Core.mod", "README.txt")) == Reason::FileExists);
    // The other half of a nested pair, spelled differently from the name the root has.
    CHECK(refusalOf(b, file(kCore, "base.data/gamedata/a.xml")) == Reason::CaseMismatch);

    MndxRefusal why;
    CHECK(b.repoint("pkg/core.mod/missing.txt", k, 1, &why) == 0);
    CHECK(why.reason == Reason::NotFound);
    CHECK(b.repoint("gamedata/a.xml", k, 1, &why) == 0); // relative paths do not match
    CHECK(why.reason == Reason::NotFound);
    CHECK(b.repoint("pkg/core.mod/readme.txt", k, 0, &why) == 0);
    CHECK(why.reason == Reason::ZeroSize);
    CHECK(b.repoint("pkg/core.mod/readme.txt", Key{}, 1, &why) == 0);
    CHECK(why.reason == Reason::ZeroCKey);
    CHECK(b.repoint("pkg/core.mod/missing.txt", k, 1) == 0); // the reason is optional

    CHECK(built(b) == untouched);
}

TEST_CASE("MndxBuilder: the same edits give the same bytes, and editing goes on after build()",
          "[casc][mndx][builder]") {
    auto const source = fixture();
    auto b = builderFor(source);
    REQUIRE(b.add(outerA()));
    auto const first = built(b);
    CHECK(built(b) == first);

    auto again = builderFor(source);
    REQUIRE(again.add(outerA()));
    CHECK(built(again) == first);

    REQUIRE(b.add({"mods/late.sc2mod", "Late.txt", keyFor(40), 3, 0}));
    CHECK(b.repoint("mods/late.sc2mod/late.txt", keyFor(41), 4) == 1);
    auto const second = open(built(b));
    CHECK(rows(second) == with(rows(open(first)), {{"mods/late.sc2mod", "late.txt", keyFor(41), 4,
                                                    0, "mods/late.sc2mod/Late.txt"}}));
    CHECK(std::get<2>(fixtureA(rows(second))) == fixtureKey(1));
}

TEST_CASE("MndxBuilder: moved-from objects", "[casc][mndx][builder]") {
    auto cat = open(fixture());
    auto const kept = std::move(cat);
    CHECK_FALSE(MndxBuilder::from(cat)); // NOLINT(bugprone-use-after-move)

    auto b = builderFor(fixture());
    auto const moved = std::move(b);
    CHECK(moved.build());
    CHECK_FALSE(b.build()); // NOLINT(bugprone-use-after-move)
    MndxRefusal why;
    CHECK_FALSE(b.add({"p", "f", keyFor(1), 1, 0}, &why));
    CHECK(why.reason == Reason::NoRoot);
    why.reason = Reason::NotFound;
    CHECK(b.repoint("pkg/core.mod/readme.txt", keyFor(1), 1, &why) == 0);
    CHECK(why.reason == Reason::NoRoot);
}

TEST_CASE("MndxBuilder: a real root with 1000 added and some repointed files",
          "[casc][mndx][builder]") {
    const char* env = std::getenv("WHITEOUT_MNDX_ROOT");
    if (!env)
        SKIP("WHITEOUT_MNDX_ROOT not set");
    auto const source = readFile(env);
    REQUIRE_FALSE(source.empty());

    // records() keeps a file's records next to each other and in record-table order, which is
    // the only place the builder can learn that order from.
    {
        auto root = MndxRoot::parse(source);
        REQUIRE(root);
        std::vector<bool> seen;
        size_t outOfOrder = 0;
        for (size_t i = 0; i < root->recordCount(); ++i) {
            const auto& info = root->recordInfo(i);
            if (info.groupIndex >= seen.size())
                seen.resize(size_t(info.groupIndex) + 1);
            if (i > 0 && root->recordInfo(i - 1).groupIndex == info.groupIndex)
                outOfOrder += info.recordIndex != root->recordInfo(i - 1).recordIndex + 1;
            else
                outOfOrder += seen[info.groupIndex];
            seen[info.groupIndex] = true;
        }
        CHECK(outOfOrder == 0);
    }

    auto const start = std::chrono::steady_clock::now();
    auto const before = open(source);
    auto b = MndxBuilder::from(before);
    REQUIRE(b);

    // Repoint 50 full names spread over the root, among them files with several records.
    auto expected = rows(before);
    std::unordered_set<std::string> targets;
    for (size_t i = 0; i < expected.size() && targets.size() < 50; i += expected.size() / 50)
        targets.insert(std::get<0>(expected[i]) + "/" + std::get<1>(expected[i]));
    size_t repointed = 0, expectedRepointed = 0;
    u32 n = 0;
    for (const std::string& target : targets) {
        ++n;
        repointed += b->repoint(target, keyFor(n), n);
        for (Row& r : expected) {
            if (std::get<0>(r) + "/" + std::get<1>(r) == target) {
                std::get<2>(r) = keyFor(n);
                std::get<3>(r) = n;
                ++expectedRepointed;
            }
        }
    }
    CHECK(repointed == expectedRepointed);

    // 1000 new records: 500 files as nested pairs in a new mod.
    std::string const outer = "mods/whiteouttest.sc2mod";
    std::string const inner = outer + "/base.sc2data";
    for (u32 i = 0; i < 500; ++i) {
        std::string const file = "Assets/Textures/New_" + std::to_string(i) + ".dds";
        std::string const lowered = "assets/textures/new_" + std::to_string(i) + ".dds";
        std::string const full = inner + "/" + file;
        Key const k = keyFor(1000 + i);
        REQUIRE(b->add({inner, file, k, 100 + i, 0}));
        REQUIRE(b->add({outer, "base.sc2data/" + file, k, 100 + i, 0}));
        expected.emplace_back(inner, lowered, k, 100 + i, 0, full);
        expected.emplace_back(outer, "base.sc2data/" + lowered, k, 100 + i, 0, full);
    }
    std::sort(expected.begin(), expected.end());

    auto const bytes = built(*b);
    auto const after = open(bytes);
    CHECK(after.info().headerVersion == before.info().headerVersion);
    CHECK(after.info().formatVersion == before.info().formatVersion);
    CHECK(after.info().buildId == before.info().buildId);
    CHECK(after.info().buildId2 == before.info().buildId2);
    auto packages = sortedPackages(before);
    packages.push_back(outer);
    packages.push_back(inner);
    std::sort(packages.begin(), packages.end());
    CHECK(sortedPackages(after) == packages);
    // Not CHECK(a == b): a failure would print two lists of 700,000 rows.
    auto const got = rows(after);
    CHECK(got.size() == expected.size());
    CHECK((got == expected));

    std::printf("real root: %zu records, %zu repointed, %zu -> %zu bytes, %.1f s\n",
                expected.size(), repointed, source.size(), bytes.size(),
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
}
