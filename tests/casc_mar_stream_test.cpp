// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_mar_stream_test: MAR stream grammar parser / byte-exact writer.
///
/// Synthetic cases always run. The real-data case is gated: set WHITEOUT_MNDX_ROOT to a
/// BLTE-decoded SC2 MNDX root and every MAR in it must round-trip byte-identically.

#include "../src/whiteout/storages/casc/roots/mar_stream.h"
#include "test_data.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

namespace {

MarSparseArray makeSparse(u32 total, u32 valid) {
    MarSparseArray s;
    s.itemBits = {0xA5A5A5A5u, 0x0000FFFFu, 7u}; // odd length: exercises block padding
    s.totalItemCount = total;
    s.validItemCount = valid;
    s.baseValues = {{1, {2, 3}}, {4, {5, 6}}, {7, {8, 9}}}; // 36 bytes: needs 4 pad bytes
    s.selectIndex0 = {11, 12};
    s.selectIndex1 = {13};
    return s;
}

/// A database that satisfies the observed invariants. With @p withFragments false and a valid
/// hibits index it must carry a child.
MarDatabase makeDb(bool withFragments) {
    MarDatabase db;
    db.collisionTable = makeSparse(5, 3);
    db.fileNameIndexes = makeSparse(2, 1);
    db.collisionHibitsIndexes = makeSparse(1, 1);   // total == lobits bytes
    db.lobitsTable = {0x42};                        // total - 1 == 1
    db.hibitsData = {0xDEADBEEFu, 0x01020304u, 5u}; // odd dword count
    db.hibitsBitsPerEntry = 12;
    db.hibitsMask = 0xFFF;
    db.hibitsEntryCount = 1; // == collisionHibitsIndexes.valid
    if (withFragments)
        db.pathFragments = {'a', 'b', 'c'};
    db.pathMarks = makeSparse(6, 2);
    db.hashTable = {{1, 2, 0xFFFFFF61u}, {3, 4, 5}}; // 2 entries: power of two
    db.field214 = 0x1234;
    db.configWord = 135169;
    return db;
}

/// A chain of @p depth databases; only the innermost one stores its fragments inline.
MarDatabase makeChain(size_t depth) {
    MarDatabase root = makeDb(depth == 0);
    MarDatabase* cur = &root;
    for (size_t i = 1; i <= depth; ++i) {
        cur->child = std::make_unique<MarDatabase>(makeDb(i == depth));
        cur = cur->child.get();
    }
    return root;
}

} // namespace

TEST_CASE("MAR stream: synthetic databases round-trip byte-exactly", "[casc][mndx][mar]") {
    for (size_t depth : {size_t(0), size_t(1), size_t(4)}) {
        INFO("depth " << depth);
        MarDatabase mar = makeChain(depth);
        std::string why;
        CHECK(checkMarInvariants(mar, &why));

        std::vector<u8> bytes;
        REQUIRE(serializeMar(mar, bytes));
        CHECK(bytes.size() % 8 == 4); // "MAR\0" + 8-byte aligned blocks

        MarDatabase parsed;
        REQUIRE(parseMar(bytes, parsed));
        std::vector<u8> again;
        REQUIRE(serializeMar(parsed, again));
        CHECK(again == bytes);

        size_t levels = 0;
        for (const MarDatabase* d = &parsed; d; d = d->child.get())
            ++levels;
        CHECK(levels == depth + 1);
        CHECK(parsed.hashTable[0].fragmentOffset == 0xFFFFFF61u);
        CHECK(parsed.configWord == 135169);
    }
}

TEST_CASE("MAR stream: nesting depth is unbounded", "[casc][mndx][mar]") {
    // Parsing, writing and destroying must not recurse per level.
    MarDatabase mar = makeChain(20000);
    std::vector<u8> bytes;
    REQUIRE(serializeMar(mar, bytes));
    MarDatabase parsed;
    REQUIRE(parseMar(bytes, parsed));
    std::vector<u8> again;
    REQUIRE(serializeMar(parsed, again));
    CHECK(again == bytes);
}

TEST_CASE("MAR stream: grammar violations are rejected", "[casc][mndx][mar]") {
    MarDatabase good = makeChain(1);
    std::vector<u8> bytes;
    REQUIRE(serializeMar(good, bytes));
    MarDatabase scratch;

    SECTION("bad signature") {
        auto b = bytes;
        b[3] = 1;
        CHECK_FALSE(parseMar(b, scratch));
    }
    SECTION("truncated at every length") {
        for (size_t n = 0; n < bytes.size(); n += 7)
            CHECK_FALSE(parseMar(std::span<const u8>(bytes.data(), n), scratch));
    }
    SECTION("trailing byte") {
        auto b = bytes;
        b.push_back(0);
        CHECK_FALSE(parseMar(b, scratch));
    }
    SECTION("config word the game rejects") {
        auto bad = makeChain(1);
        bad.child->configWord = 0x00100000u; // reserved bits
        std::vector<u8> out;
        CHECK_FALSE(serializeMar(bad, out));
        CHECK(out.empty());
    }
    SECTION("child where the rule forbids one") {
        auto bad = makeChain(0);
        bad.child = std::make_unique<MarDatabase>(makeDb(true));
        std::vector<u8> out;
        CHECK_FALSE(serializeMar(bad, out));
    }
    SECTION("missing child where the rule requires one") {
        auto bad = makeDb(false); // valid hibits index, no fragments, no child
        std::vector<u8> out;
        CHECK_FALSE(serializeMar(bad, out));
    }
    SECTION("hibits bits per entry above 32") {
        auto bad = makeDb(true);
        bad.hibitsBitsPerEntry = 33;
        std::vector<u8> out;
        CHECK_FALSE(serializeMar(bad, out));
    }
    SECTION("valid count above total count") {
        auto bad = makeDb(true);
        bad.fileNameIndexes.validItemCount = bad.fileNameIndexes.totalItemCount + 1;
        std::vector<u8> out;
        CHECK_FALSE(serializeMar(bad, out));
    }
}

TEST_CASE("MAR stream: invariant check flags broken databases", "[casc][mndx][mar]") {
    std::string why;
    auto db = makeDb(true);
    CHECK(checkMarInvariants(db, &why));

    db.lobitsTable.push_back(0);
    CHECK_FALSE(checkMarInvariants(db, &why));
    CHECK(why.find("lobits") != std::string::npos);
    db.lobitsTable.pop_back();

    // A child database has no file-name index: only the hibits-index relation applies.
    db.fileNameIndexes = MarSparseArray();
    CHECK(checkMarInvariants(db, &why));
    db.fileNameIndexes = makeSparse(2, 1);

    db.hibitsEntryCount = 9;
    CHECK_FALSE(checkMarInvariants(db, &why));
    db.hibitsEntryCount = 1;

    db.hashTable.push_back({0, 0, 0}); // 3 entries: not a power of two
    CHECK_FALSE(checkMarInvariants(db, &why));
    CHECK(why.find("power of two") != std::string::npos);
}

TEST_CASE("MAR stream: every MAR of a real MNDX root round-trips", "[casc][mndx][mar][corpus]") {
    const char* env = whiteout::test::pathFromEnv("WHITEOUT_MNDX_ROOT");
    if (!env)
        SKIP("WHITEOUT_MNDX_ROOT not set");
    std::ifstream f(env, std::ios::binary);
    REQUIRE(f.is_open());
    std::vector<u8> root((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    REQUIRE_FALSE(root.empty());
    REQUIRE(root.size() > 0x30);

    auto rd32 = [&](size_t p) {
        u32 v;
        std::memcpy(&v, root.data() + p, 4);
        return v;
    };
    // v2 header: MAR table at +0x14 (offset, count, entry size); entries {kind, size64, offset64}.
    REQUIRE(rd32(4) == 2);
    u32 const tableOff = rd32(0x14);
    u32 const count = rd32(0x18);
    REQUIRE(rd32(0x1C) == 20);
    REQUIRE(count == 3);
    REQUIRE(root.size() >= u64(tableOff) + 20u * count);

    for (u32 i = 0; i < count; ++i) {
        size_t const e = tableOff + 20u * i;
        u32 const kind = rd32(e);
        u64 const size = u64(rd32(e + 4)) | (u64(rd32(e + 8)) << 32);
        u64 const off = u64(rd32(e + 12)) | (u64(rd32(e + 16)) << 32);
        INFO("MAR kind " << kind << " size " << size);
        REQUIRE(off <= root.size());
        REQUIRE(size <= root.size() - off);
        std::span<const u8> original(root.data() + off, static_cast<size_t>(size));

        MarDatabase mar;
        REQUIRE(parseMar(original, mar));
        std::string why;
        bool const invariantsOk = checkMarInvariants(mar, &why);
        INFO("invariant: " << why);
        CHECK(invariantsOk);

        std::vector<u8> written;
        REQUIRE(serializeMar(mar, written));
        REQUIRE(written.size() == original.size());
        CHECK(std::equal(written.begin(), written.end(), original.begin()));

        // Item counts of the gated 98745 root's MARs (spec: "Measured (98745, D)").
        static const u32 kValid[3] = {5561, 199767, 666850};
        REQUIRE(kind < 3);
        CHECK(mar.fileNameIndexes.validItemCount == kValid[kind]);
        CHECK((kind == 2) == static_cast<bool>(mar.child));
    }
}
