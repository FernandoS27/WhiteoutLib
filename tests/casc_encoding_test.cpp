// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_encoding_test: Validates CASC ENCODING table parse/serialize round-trip.

#include "../src/whiteout/storages/casc/tables/encoding.h"
#include "../src/whiteout/storages/common/md5.h"
#include "casc_encoding_test_http.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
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

namespace {

void appendBE32(std::vector<u8>& out, u32 value) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(u8(value >> shift));
}

} // namespace

TEST_CASE("Encoding openLazyOnline rejects a frame claiming 4 GiB", "[casc][encoding]") {
    EncodingTable source;
    for (u8 i = 0; i < 4; ++i)
        source.insert(makeEntry(i));
    auto const raw = source.serialize();

    // Frame 0 holds the ENCODING raw; frame 1 is two raw bytes claiming
    // 0xFFFFFFFF decoded bytes. headerSize counts magic through frame table and
    // the frames follow it, so the table spans the blob exactly and only the
    // claim is wrong.
    std::vector<u8> frame0 = {'N'};
    frame0.insert(frame0.end(), raw.begin(), raw.end());
    std::vector<u8> const frame1 = {'N', 0};
    constexpr u32 kHeaderSize = 12 + 2 * 24;

    std::vector<u8> blte = {'B', 'L', 'T', 'E'};
    appendBE32(blte, kHeaderSize);
    appendBE32(blte, 0x0F000002u);
    appendBE32(blte, u32(frame0.size()));
    appendBE32(blte, u32(raw.size()));
    blte.resize(blte.size() + 16, 0);
    appendBE32(blte, u32(frame1.size()));
    appendBE32(blte, 0xFFFFFFFFu);
    blte.resize(blte.size() + 16, 0);
    REQUIRE(blte.size() == kHeaderSize);
    blte.insert(blte.end(), frame0.begin(), frame0.end());
    blte.insert(blte.end(), frame1.begin(), frame1.end());

    // Hand-built blob, so construct the handler directly rather than via openOnline().
    InMemoryHttpHandler http(blte);
    CdnFetcher fetcher(&http, {{"cdn.invalid", "tpr/test", ""}}, nullptr);
    auto const table = EncodingTable::openLazyOnline(&fetcher, "00112233445566778899aabbccddeeff",
                                                     0, u32(blte.size()));
    CHECK_FALSE(table.isValid());

    // Refused from the frame table alone: no request reached the frame data.
    // A failure in reading a frame (where it starts, what it decodes to) can
    // only come after that frame has been fetched.
    REQUIRE_FALSE(http.rangeStarts.empty());
    for (u64 const start : http.rangeStarts)
        CHECK(start < kHeaderSize);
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

namespace {

u64 readBE(const u8* p, int n) {
    u64 v = 0;
    for (int i = 0; i < n; ++i)
        v = (v << 8) | p[i];
    return v;
}

/// Checks a serialized table against the rules Blizzard's clients apply when loading ENCODING, plus
/// Blizzard's page layout. Returns an empty string if every rule holds, else the first violation.
/// Client rules: page indexes sorted with first keys matching their pages, page MD5s, CKey entries
/// sorted; EKey pages read as 25-byte slots while one fits, a slot with ESpec index 0xFFFFFFFF ends
/// its page, any other slot needs an ESpec index below the ESpec count and the next EKey of the
/// CKey pages in sorted order. Layout: only the last EKey page is partial. @p trailer must be the
/// rest of the file.
std::string clientRuleViolation(const std::vector<u8>& d, std::string_view trailer) {
    if (d.size() < 22 || d[0] != 'E' || d[1] != 'N' || d[2] != 1 || d[3] != 16 || d[4] != 16)
        return "header";
    size_t const cPage = readBE(&d[5], 2) * 1024, ePage = readBE(&d[7], 2) * 1024;
    size_t const cCount = readBE(&d[9], 4), eCount = readBE(&d[13], 4),
                 poolSize = readBE(&d[18], 4);
    size_t pos = 22;
    size_t especs = 0;
    for (size_t i = 0; i < poolSize; ++i)
        especs += d[pos + i] == 0;
    pos += poolSize;
    // keyAt: where a page's first key sits (CKey entries start with count and size, 6 bytes).
    auto checkIndex = [&](size_t count, size_t pageSize, size_t pagesAt,
                          size_t keyAt) -> std::string {
        for (size_t i = 0; i < count; ++i) {
            const u8* entry = &d[pos + i * 32];
            const u8* page = &d[pagesAt + i * pageSize];
            if (i && std::memcmp(entry - 32, entry, 16) >= 0)
                return "page index not strictly increasing";
            if (std::memcmp(entry, page + keyAt, 16) != 0)
                return "page index first key differs from its page";
            if (std::memcmp(storages::common::md5Hash(std::span(page, pageSize)).data(), entry + 16,
                            16) != 0)
                return "page MD5";
        }
        return {};
    };
    size_t const cPagesAt = pos + cCount * 32;
    if (auto e = checkIndex(cCount, cPage, cPagesAt, 6); !e.empty())
        return "CKey " + e;
    std::vector<std::array<u8, 16>> eKeys;
    const u8* prevCKey = nullptr;
    for (size_t pg = 0; pg < cCount; ++pg) {
        const u8* page = &d[cPagesAt + pg * cPage];
        for (size_t off = 0; off + 6 + 16 <= cPage && page[off] != 0;) {
            const u8* cKey = page + off + 6;
            if (prevCKey && std::memcmp(prevCKey, cKey, 16) >= 0)
                return "CKey entries not sorted";
            prevCKey = cKey;
            for (u8 k = 0; k < page[off]; ++k) {
                std::array<u8, 16> ek;
                std::memcpy(ek.data(), cKey + 16 + 16 * k, 16);
                eKeys.push_back(ek);
            }
            off += 6 + 16 + 16 * size_t(page[off]);
        }
    }
    std::sort(eKeys.begin(), eKeys.end());
    pos = cPagesAt + cCount * cPage;
    size_t const ePagesAt = pos + eCount * 32;
    if (auto e = checkIndex(eCount, ePage, ePagesAt, 0); !e.empty())
        return "EKey " + e;
    size_t next = 0;
    for (size_t pg = 0; pg < eCount; ++pg) {
        const u8* page = &d[ePagesAt + pg * ePage];
        size_t off = 0;
        bool ended = false;
        for (; off + 25 <= ePage; off += 25) {
            if (readBE(page + off + 16, 4) == 0xFFFFFFFFu) {
                ended = true;
                break;
            }
            if (readBE(page + off + 16, 4) >= especs)
                return "ESpec index out of range";
            if (next >= eKeys.size() || std::memcmp(page + off, eKeys[next].data(), 16) != 0)
                return "EKey slot is not the next expected EKey";
            ++next;
        }
        if (ended && pg + 1 != eCount)
            return "partial EKey page before the last";
    }
    if (next != eKeys.size())
        return "EKey pages miss EKeys";
    size_t const end = ePagesAt + eCount * ePage;
    if (std::string_view(reinterpret_cast<const char*>(d.data()) + end, d.size() - end) != trailer)
        return "trailing ESpec";
    return {};
}

} // namespace

TEST_CASE("Encoding serialize meets the client's EKey page rules", "[casc][encoding]") {
    // 163 slots fit a 4 KiB EKey page; the counts straddle one and two pages.
    for (size_t n : {1u, 162u, 163u, 164u, 325u, 326u, 327u, 1000u}) {
        INFO("entries: " << n);
        EncodingTable table;
        for (size_t i = 0; i < n; ++i) {
            EncodingEntry e;
            for (int b = 0; b < 4; ++b) {
                e.cKey[b] = u8(i >> (8 * b));
                e.eKey[15 - b] = u8((i * 2654435761u) >> (8 * b));
            }
            e.cKey[15] = 0xC0;
            e.eKey[0] = u8(i * 7);
            e.fileSize = 1000 + i;
            e.encodedSize = 500 + i;
            e.eSpec = i % 3 ? "z" : "b:{65536*=z}";
            table.insert(e);
        }
        std::string const trailer = "b:{65536*=z}";
        auto bytes = table.serialize(trailer);
        CHECK(clientRuleViolation(bytes, trailer) == "");
        CHECK(clientRuleViolation(table.serialize(), "") == "");

        // The EKey page size field holds the encoded size, not the content size.
        size_t const eCount = readBE(&bytes[13], 4);
        size_t const firstEPage = bytes.size() - trailer.size() - eCount * 4096;
        u64 const size0 = readBE(&bytes[firstEPage + 20], 5);
        CHECK(size0 >= 500);
        CHECK(size0 < 500 + n);

        auto reparsed = EncodingTable::parse(bytes);
        REQUIRE(reparsed.entryCount() == n);
        CHECK(EncodingTable::openLazy(bytes).isValid());
    }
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

namespace {

void writeBE16At(std::vector<u8>& d, size_t off, u16 v) {
    d[off] = u8(v >> 8);
    d[off + 1] = u8(v);
}

void writeBE32At(std::vector<u8>& d, size_t off, u32 v) {
    for (int i = 0; i < 4; ++i)
        d[off + i] = u8(v >> (24 - 8 * i));
}

/// 22-byte ENCODING header: magic, version, key sizes, page sizes, page counts, eSpec size.
std::vector<u8> makeHeader(u16 cKeyPageSizeKB, u32 cKeyPageCount) {
    std::vector<u8> h(22, 0);
    h[0] = 'E';
    h[1] = 'N';
    h[2] = 1;
    h[3] = 16;
    h[4] = 16;
    writeBE16At(h, 5, cKeyPageSizeKB);
    writeBE16At(h, 7, 4);
    writeBE32At(h, 9, cKeyPageCount);
    writeBE32At(h, 13, 0);
    writeBE32At(h, 18, 0);
    return h;
}

void requireRejectedEverywhere(const std::vector<u8>& bytes) {
    CHECK_FALSE(EncodingTable::parse(bytes).isValid());
    CHECK_FALSE(EncodingTable::openLazy(bytes).isValid());
    CHECK_FALSE(openOnline(bytes).isValid());
}

} // namespace

TEST_CASE("Encoding rejects CKey page regions the data cannot hold", "[casc][encoding]") {
    EncodingTable original;
    constexpr u32 kCount = 300; // 107 entries per 4 KB page, so 3 CKey pages
    for (u32 i = 0; i < kCount; ++i) {
        EncodingEntry e;
        std::memcpy(e.cKey.data(), &i, 4);
        e.cKey[15] = 0xC0;
        std::memcpy(e.eKey.data(), &i, 4);
        e.eKey[15] = 0xE0;
        e.fileSize = u64(i) + 7;
        original.insert(e);
    }
    auto const valid = original.serialize();

    u32 const pageCount =
        (u32(valid[9]) << 24) | (u32(valid[10]) << 16) | (u32(valid[11]) << 8) | u32(valid[12]);
    u32 const eSpecSize =
        (u32(valid[18]) << 24) | (u32(valid[19]) << 16) | (u32(valid[20]) << 8) | u32(valid[21]);
    REQUIRE(pageCount == 3);
    size_t const pagesStart = 22 + size_t(eSpecSize) + size_t(pageCount) * 32;

    std::array<u8, 16> probe{};
    u32 const probeId = kCount - 1; // lives on the last CKey page
    std::memcpy(probe.data(), &probeId, 4);
    probe[15] = 0xC0;

    SECTION("untouched bytes still parse on every path") {
        auto eager = EncodingTable::parse(valid);
        CHECK(eager.isValid());
        CHECK(eager.entryCount() == kCount);
        CHECK(eager.findByCKey(probe) != nullptr);

        auto lazy = EncodingTable::openLazy(valid);
        REQUIRE(lazy.isValid());
        auto const* hit = lazy.findByCKey(probe);
        REQUIRE(hit != nullptr);
        CHECK(hit->fileSize == u64(probeId) + 7);

        auto online = openOnline(valid);
        REQUIRE(online.isValid());
        hit = online.findByCKey(probe);
        REQUIRE(hit != nullptr);
        CHECK(hit->fileSize == u64(probeId) + 7);
    }

    SECTION("(a) truncated inside the CKey pages") {
        std::vector<u8> truncated(valid.begin(), valid.begin() + pagesStart + 4096 + 2048);
        requireRejectedEverywhere(truncated);
    }

    SECTION("(b) bare header claiming 0xFFFFFFFF pages of 0xFFFF KB") {
        requireRejectedEverywhere(makeHeader(0xFFFF, 0xFFFFFFFFu));
    }

    SECTION("(b) huge page size with a real CKey TOC but no pages") {
        // The TOC is present, so the lazy paths get past their TOC read and
        // reach the up-front m_entries reserve. Kept under one 64 KB BLTE
        // frame so the online blob takes its single-frame path.
        constexpr u32 kPages = 2000;
        auto bytes = makeHeader(0xFFFF, kPages);
        bytes.resize(bytes.size() + size_t(kPages) * 32, 0);
        requireRejectedEverywhere(bytes);
    }

    SECTION("(c) CKey page size of 0") {
        auto zeroPage = valid;
        writeBE16At(zeroPage, 5, 0);
        requireRejectedEverywhere(zeroPage);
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
