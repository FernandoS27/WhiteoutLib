// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_encoding_test: Validates CASC ENCODING table parse/serialize round-trip.

#include "../src/whiteout/storages/casc/tables/encoding.h"
#include "casc_encoding_test_http.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstring>
#include <numeric>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

static EncodingEntry makeEntry(u8 seed) {
    EncodingEntry e;
    for (int i = 0; i < 16; ++i) e.cKey[i] = u8(seed + i);
    for (int i = 0; i < 16; ++i) e.eKey[i] = u8(seed + i + 0x80);
    e.fileSize = u64(seed) * 1000 + 42;
    return e;
}

TEST_CASE("Encoding insert and lookup by CKey", "[casc][encoding]") {
    EncodingTable table;

    auto e1 = makeEntry(0x10);
    auto e2 = makeEntry(0x20);
    auto e3 = makeEntry(0x30);
    table.insert(e1);
    table.insert(e2);
    table.insert(e3);

    CHECK(table.entryCount() == 3);

    auto found = table.findByCKey(e2.cKey);
    REQUIRE(found != nullptr);
    CHECK(found->fileSize == e2.fileSize);
    CHECK(found->eKey == e2.eKey);
}

TEST_CASE("Encoding insert and lookup by EKey", "[casc][encoding]") {
    EncodingTable table;

    auto e1 = makeEntry(0x40);
    table.insert(e1);

    auto found = table.findByEKey(e1.eKey);
    REQUIRE(found != nullptr);
    CHECK(found->cKey == e1.cKey);
}

TEST_CASE("Encoding lookup not found", "[casc][encoding]") {
    EncodingTable table;
    table.insert(makeEntry(0x50));

    std::array<u8, 16> fakeCKey{};
    fakeCKey.fill(0xFF);
    CHECK(table.findByCKey(fakeCKey) == nullptr);

    std::array<u8, 16> fakeEKey{};
    fakeEKey.fill(0xEE);
    CHECK(table.findByEKey(fakeEKey) == nullptr);
}

TEST_CASE("Encoding serialize round-trip", "[casc][encoding]") {
    EncodingTable original;

    for (u8 i = 0; i < 100; ++i)
        original.insert(makeEntry(i));

    CHECK(original.entryCount() == 100);

    auto serialized = original.serialize();
    REQUIRE_FALSE(serialized.empty());

    auto reparsed = EncodingTable::parse(serialized);
    CHECK(reparsed.entryCount() == 100);

    for (u8 i : {u8(0), u8(42), u8(99)}) {
        auto expected = makeEntry(i);
        auto found = reparsed.findByCKey(expected.cKey);
        REQUIRE(found != nullptr);
        CHECK(found->eKey == expected.eKey);
        CHECK(found->fileSize == expected.fileSize);
    }
}

TEST_CASE("Encoding scale with many entries", "[casc][encoding]") {
    EncodingTable table;

    for (u32 i = 0; i < 10000; ++i) {
        EncodingEntry e;
        std::memcpy(e.cKey.data(), &i, 4);
        e.cKey[4] = 0xCC;
        std::memcpy(e.eKey.data(), &i, 4);
        e.eKey[4] = 0xEE;
        e.fileSize = u64(i) * 137;
        table.insert(e);
    }

    CHECK(table.entryCount() == 10000);

    u32 testId = 5000;
    std::array<u8, 16> searchKey{};
    std::memcpy(searchKey.data(), &testId, 4);
    searchKey[4] = 0xCC;
    auto found = table.findByCKey(searchKey);
    REQUIRE(found != nullptr);
    CHECK(found->fileSize == 5000u * 137);
}

TEST_CASE("Encoding openLazyOnline reads a multi-frame BLTE blob", "[casc][encoding]") {
    EncodingTable original;
    constexpr u32 kCount = 4000; // ~38 CKey pages of 4 KB, well over one 64 KB BLTE frame
    for (u32 i = 0; i < kCount; ++i) {
        EncodingEntry e;
        std::memcpy(e.cKey.data(), &i, 4);
        e.cKey[15] = 0xC0;
        std::memcpy(e.eKey.data(), &i, 4);
        e.eKey[15] = 0xE0;
        e.fileSize = u64(i) * 31 + 7;
        original.insert(e);
    }
    auto const raw = original.serialize();

    auto const blte = blteEncode(raw);
    REQUIRE(blte.size() > 12);
    u32 const headerSize =
        (u32(blte[4]) << 24) | (u32(blte[5]) << 16) | (u32(blte[6]) << 8) | u32(blte[7]);
    u32 const frameCount = (u32(blte[9]) << 16) | (u32(blte[10]) << 8) | u32(blte[11]);
    REQUIRE(headerSize != 0);
    REQUIRE(frameCount > 1);

    auto const eager = EncodingTable::parse(raw);
    REQUIRE(eager.isValid());

    auto online = openOnline(raw);
    REQUIRE(online.isValid());

    for (u32 id : {0u, 1u, 106u, 107u, 1500u, 2999u, kCount - 1}) {
        std::array<u8, 16> key{};
        std::memcpy(key.data(), &id, 4);
        key[15] = 0xC0;
        auto const* want = eager.findByCKey(key);
        REQUIRE(want != nullptr);
        auto const* got = online.findByCKey(key);
        REQUIRE(got != nullptr);
        CHECK(got->eKey == want->eKey);
        CHECK(got->fileSize == want->fileSize);
    }
}

TEST_CASE("Encoding parse empty input", "[casc][encoding]") {
    auto table = EncodingTable::parse({});
    CHECK(table.entryCount() == 0);
}

TEST_CASE("Encoding parse rejects key sizes other than 16", "[casc][encoding]") {
    EncodingTable original;
    for (u8 i = 0; i < 5; ++i)
        original.insert(makeEntry(i));
    auto bytes = original.serialize();
    REQUIRE_FALSE(bytes.empty());

    // Sanity: the unmodified bytes parse in both eager and lazy modes.
    auto const probe = makeEntry(2);
    auto eager = EncodingTable::parse(bytes);
    auto lazy = EncodingTable::openLazy(bytes);
    REQUIRE(eager.isValid());
    REQUIRE(lazy.isValid());
    CHECK(eager.findByCKey(probe.cKey) != nullptr);
    CHECK(lazy.findByCKey(probe.cKey) != nullptr);

    // Header byte 3 = cKeySize, byte 4 = eKeySize.
    for (size_t index : {size_t(3), size_t(4)}) {
        for (u8 value : {u8(0), u8(15), u8(17), u8(255)}) {
            CAPTURE(index, int(value));
            auto copy = bytes;
            copy[index] = value;
            CHECK_FALSE(EncodingTable::parse(copy).isValid());
            CHECK_FALSE(EncodingTable::openLazy(copy).isValid());
        }
    }
}
