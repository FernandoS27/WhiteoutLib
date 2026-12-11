// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_mndx_fixture_test: MAR trie reader checked against synthetic marisa-trie fixtures.
///
/// tests/data/mndx/synthetic_t{1,3,5}.mar are plain marisa-trie 1.4.2 dictionaries (1, 3 and 5
/// trie levels, header swapped to "MAR\0") over 1500 synthetic lowercase paths; no game data.
/// synthetic_tN.keys.z is the zlib-compressed key list: line i is the key whose item id is i.
/// Every fixture must (1) parse, satisfy the invariants and re-serialize byte-exactly, (2) give
/// every key its own id on exact lookup and restore it from the id, and (3) answer masked
/// searches (including masks that end inside a fragment of a child trie) exactly like a prefix
/// filter over the keys. The multi-level fixtures guard the child-trie masked-search fix.
///
/// The reader classes (MarFile / FileNameDatabase) are internal to mndx_root.cpp, so this test
/// includes that file (its own copy of the translation unit; whiteout_casc supplies the rest).

#include "../src/whiteout/common/deflate.h"
#include "../src/whiteout/storages/casc/roots/mar_stream.h"
#include "../src/whiteout/storages/casc/roots/mndx_root.cpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

#ifndef WHITEOUT_MNDX_FIXTURE_DIR
#error "WHITEOUT_MNDX_FIXTURE_DIR must point at tests/data/mndx"
#endif

namespace {

std::vector<u8> readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<u8>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::vector<std::string> loadKeys(const std::string& name) {
    std::vector<u8> const packed =
        readFile(std::string(WHITEOUT_MNDX_FIXTURE_DIR) + "/" + name + ".keys.z");
    std::vector<u8> const text = zlib_decompress(packed);
    std::vector<std::string> keys;
    std::string cur;
    for (u8 c : text) {
        if (c == '\n') {
            keys.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(static_cast<char>(c));
        }
    }
    if (!cur.empty())
        keys.push_back(cur);
    return keys;
}

/// Masked search the way MndxRoot::searchFullNames drives it: (item id, path) of every hit.
std::vector<std::pair<u32, std::string>> maskedSearch(const MarFile& mar, const std::string& mask) {
    std::vector<std::pair<u32, std::string>> out;
    SearchState search;
    search.searchMask = mask.c_str();
    search.cchSearchMask = static_cast<u32>(mask.size());
    bool found = false;
    while (mar.doSearch(search, found) && found)
        out.emplace_back(search.nIndex, std::string(search.foundPath, search.cchFoundPath));
    return out;
}

/// Masks: every 5th key cut at assorted points (the package separator, a third, the middle,
/// all but the last character, the whole key), plus empty and non-matching masks.
std::set<std::string> buildMasks(const std::vector<std::string>& keys) {
    std::set<std::string> masks = {"",
                                   "z",
                                   "pkg",
                                   "pkg0",
                                   "pkg03.",
                                   "pkg03.testmod/",
                                   "PKG03",
                                   "pkg99.testmod/",
                                   "pkg03.testmod/zzzz",
                                   "nothing/here",
                                   "pkg03.testmod/alpha_bravo/"};
    for (size_t i = 0; i < keys.size(); i += 5) {
        std::string const& k = keys[i];
        size_t const slash = k.find('/');
        for (size_t cut : {slash, slash + 1, k.size() / 3, k.size() / 2, k.size() - 1, k.size()})
            masks.insert(k.substr(0, std::min(cut, k.size())));
        masks.insert(k + "x"); // longer than any key
    }
    return masks;
}

void checkFixture(const std::string& name, size_t expectedChildren) {
    std::string const marPath = std::string(WHITEOUT_MNDX_FIXTURE_DIR) + "/" + name + ".mar";
    std::vector<u8> const marBytes = readFile(marPath);
    std::vector<std::string> const keys = loadKeys(name);
    REQUIRE(!marBytes.empty());
    REQUIRE(keys.size() == 1500);

    // (1) Grammar: parse, invariants, byte-exact round trip, trie depth.
    {
        MarDatabase db;
        REQUIRE(parseMar(marBytes, db));
        std::string why;
        CHECK(checkMarInvariants(db, &why));
        CHECK(why.empty());
        size_t children = 0;
        for (const MarDatabase* c = db.child.get(); c; c = c->child.get())
            ++children;
        CHECK(children == expectedChildren);
        std::vector<u8> out;
        REQUIRE(serializeMar(db, out));
        CHECK(out == marBytes);
    }

    // MarFile::load initialises the select lookup table itself (no MndxRoot::parse involved).
    MarFile mar;
    REQUIRE(mar.load(marBytes.data(), marBytes.size()));
    CHECK(mar.fileNameCount() == keys.size());

    // (2) Exact lookup and id -> key restore (the empty-mask enumeration).
    size_t badLookup = 0;
    for (size_t i = 0; i < keys.size(); ++i) {
        SearchState search;
        search.searchMask = keys[i].c_str();
        search.cchSearchMask = static_cast<u32>(keys[i].size());
        if (!mar.searchFile(search) || search.nIndex != i)
            ++badLookup;
    }
    CHECK(badLookup == 0);

    size_t badMiss = 0;
    for (size_t i = 0; i < keys.size(); i += 7) {
        for (std::string const& miss : {keys[i] + "x", keys[i].substr(0, keys[i].size() - 1)}) {
            if (std::find(keys.begin(), keys.end(), miss) != keys.end())
                continue;
            SearchState search;
            search.searchMask = miss.c_str();
            search.cchSearchMask = static_cast<u32>(miss.size());
            if (mar.searchFile(search))
                ++badMiss;
        }
    }
    CHECK(badMiss == 0);

    auto const all = maskedSearch(mar, "");
    CHECK(all.size() == keys.size());
    size_t badRestore = 0;
    for (auto const& [id, path] : all) {
        if (id >= keys.size() || keys[id] != path)
            ++badRestore;
    }
    CHECK(badRestore == 0);

    // (3) Masked search equals a brute-force prefix filter over the keys.
    std::set<std::string> const masks = buildMasks(keys);
    CHECK(masks.size() >= 300);
    size_t badMasks = 0;
    size_t badCounts = 0;
    std::string firstBad;
    for (std::string const& mask : masks) {
        std::set<std::pair<u32, std::string>> expected;
        for (size_t i = 0; i < keys.size(); ++i) {
            if (keys[i].compare(0, mask.size(), mask) == 0 && keys[i].size() >= mask.size())
                expected.emplace(static_cast<u32>(i), keys[i]);
        }
        auto const got = maskedSearch(mar, mask);
        std::set<std::pair<u32, std::string>> const gotSet(got.begin(), got.end());
        if (got.size() != expected.size())
            ++badCounts;
        if (gotSet != expected) {
            if (badMasks++ == 0)
                firstBad = mask;
        }
    }
    // Before the fix, the child-trie walk emitted repeated text, so the hit COUNT stayed right and
    // only this set comparison fails; badCounts alone would not have caught it.
    INFO("masks=" << masks.size() << " first mismatching mask='" << firstBad << "'");
    CHECK(badCounts == 0);
    CHECK(badMasks == 0);
}

} // namespace

// Keep this case first: it runs before anything else has initialised the select table, so it
// fails if MarFile::load stops doing that itself.
TEST_CASE("MNDX fixture: MarFile::load alone is enough for lookups", "[casc][mndx][mar]") {
    std::vector<u8> const marBytes =
        readFile(std::string(WHITEOUT_MNDX_FIXTURE_DIR) + "/synthetic_t3.mar");
    std::vector<std::string> const keys = loadKeys("synthetic_t3");
    REQUIRE(!marBytes.empty());
    REQUIRE(keys.size() == 1500);

    MarFile mar;
    REQUIRE(mar.load(marBytes.data(), marBytes.size()));
    for (size_t i : {size_t(0), size_t(1), keys.size() / 2, keys.size() - 1}) {
        SearchState search;
        search.searchMask = keys[i].c_str();
        search.cchSearchMask = static_cast<u32>(keys[i].size());
        REQUIRE(mar.searchFile(search));
        CHECK(search.nIndex == i);
    }
}

TEST_CASE("MNDX fixture: single-level trie", "[casc][mndx][mar]") {
    checkFixture("synthetic_t1", 0);
}

TEST_CASE("MNDX fixture: three-level trie", "[casc][mndx][mar]") {
    checkFixture("synthetic_t3", 2);
}

TEST_CASE("MNDX fixture: five-level trie", "[casc][mndx][mar]") {
    checkFixture("synthetic_t5", 4);
}
