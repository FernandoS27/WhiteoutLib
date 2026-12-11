// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_blte_test: Validates BLTE encode/decode round-trip and edge cases.

#include "../src/whiteout/storages/casc/codec/blte.h"
#include "../src/whiteout/storages/casc/codec/crypto.h"

#include <whiteout/utils/simple_thread_pool.h>

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <numeric>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

// ============================================================================
// Round-Trip Tests
// ============================================================================

TEST_CASE("BLTE round-trip empty data", "[casc][blte]") {
    std::vector<u8> empty;
    auto encoded = blteEncode(empty);
    CHECK_FALSE(encoded.empty());

    auto result = blteDecode(encoded);
    CHECK(result.success);
    CHECK(result.data.empty());
}

TEST_CASE("BLTE round-trip 1 byte", "[casc][blte]") {
    std::vector<u8> data = {0x42};
    auto encoded = blteEncode(data);
    auto result = blteDecode(encoded);
    CHECK(result.success);
    CHECK(result.data == data);
}

TEST_CASE("BLTE round-trip 64KB", "[casc][blte]") {
    std::vector<u8> data(65536);
    std::iota(data.begin(), data.end(), u8(0));

    auto encoded = blteEncode(data);
    auto result = blteDecode(encoded);
    CHECK(result.success);
    CHECK(result.data == data);
}

TEST_CASE("BLTE round-trip 1MB multi-frame", "[casc][blte]") {
    std::vector<u8> data(1024 * 1024);
    for (size_t i = 0; i < data.size(); ++i)
        data[i] = static_cast<u8>(i * 37 + 13);

    auto encoded = blteEncode(data);
    auto result = blteDecode(encoded);
    CHECK(result.success);
    CHECK(result.data == data);
}

TEST_CASE("BLTE round-trip raw mode", "[casc][blte]") {
    std::vector<u8> data(200);
    std::iota(data.begin(), data.end(), u8(0));

    BlteEncodeOptions opts;
    opts.compress = false;
    auto encoded = blteEncode(data, opts);
    auto result = blteDecode(encoded);
    CHECK(result.success);
    CHECK(result.data == data);
}

TEST_CASE("BLTE round-trip small frames", "[casc][blte]") {
    std::vector<u8> data(500);
    for (size_t i = 0; i < data.size(); ++i)
        data[i] = static_cast<u8>(i ^ 0xAA);

    BlteEncodeOptions opts;
    opts.frameSize = 100;
    auto encoded = blteEncode(data, opts);
    auto result = blteDecode(encoded);
    CHECK(result.success);
    CHECK(result.data == data);
}

// ============================================================================
// Error/Edge Cases
// ============================================================================

TEST_CASE("BLTE decode empty input", "[casc][blte]") {
    auto result = blteDecode({});
    CHECK_FALSE(result.success);
    CHECK_FALSE(result.error.empty());
}

TEST_CASE("BLTE decode garbage data", "[casc][blte]") {
    std::vector<u8> garbage = {0x01, 0x02, 0x03, 0x04};
    auto result = blteDecode(garbage);
    CHECK_FALSE(result.success);
}

TEST_CASE("BLTE decode truncated", "[casc][blte]") {
    std::vector<u8> truncated = {'B', 'L', 'T', 'E', 0x00, 0x00};
    auto result = blteDecode(truncated);
    CHECK_FALSE(result.success);
}

// ============================================================================
// Frame-Table Validation
// ============================================================================

namespace {

void appendBE32(std::vector<u8>& out, u32 value) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(u8(value >> shift));
}

struct TestFrame {
    std::vector<u8> payload; ///< Mode byte first.
    u32 uncompressedSize;    ///< Whatever the frame table should claim.
};

/// A multi-frame BLTE laid out the way blteEncode lays one out, with each
/// frame's uncompressed size taken from the caller instead of the data.
std::vector<u8> buildMultiFrameBlte(const std::vector<TestFrame>& frames) {
    std::vector<u8> out = {'B', 'L', 'T', 'E'};
    appendBE32(out, u32(12 + 24 * frames.size()));
    appendBE32(out, 0x0F000000u | u32(frames.size()));
    for (const auto& f : frames) {
        appendBE32(out, u32(f.payload.size()));
        appendBE32(out, f.uncompressedSize);
        out.resize(out.size() + 16, 0); // MD5 — decode does not check it.
    }
    for (const auto& f : frames)
        out.insert(out.end(), f.payload.begin(), f.payload.end());
    return out;
}

} // namespace

TEST_CASE("BLTE decode rejects a frame claiming 4 GiB", "[casc][blte]") {
    // A raw frame, then a zlib frame holding an empty stream. The table spans
    // the blob exactly, so the only thing wrong with the forged blob is the
    // second frame's claim.
    std::vector<u8> const raw = {'N', 1, 2, 3, 4};
    std::vector<u8> const emptyZlib = {'Z', 0x78, 0x9C, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01};

    auto const honest = buildMultiFrameBlte({{raw, 4}, {emptyZlib, 0}});
    auto const decoded = blteDecode(honest);
    REQUIRE(decoded.success);
    CHECK(decoded.data == std::vector<u8>{1, 2, 3, 4});

    auto const forged = buildMultiFrameBlte({{raw, 4}, {emptyZlib, 0xFFFFFFFFu}});
    REQUIRE(forged.size() == honest.size());
    auto const result = blteDecode(forged);
    CHECK_FALSE(result.success);
    CHECK_FALSE(result.error.empty());
    CHECK_FALSE(blteParseFrameLayout(forged).valid);
}

TEST_CASE("BLTE decode rejects a frame table that does not span the blob", "[casc][blte]") {
    std::vector<u8> data(300);
    std::iota(data.begin(), data.end(), u8(0));
    BlteEncodeOptions opts;
    opts.frameSize = 100;
    auto const blte = blteEncode(data, opts);
    REQUIRE(blteDecode(blte).success);

    SECTION("blob one byte short of the table") {
        auto shortBlob = blte;
        shortBlob.pop_back();
        CHECK_FALSE(blteDecode(shortBlob).success);
        CHECK_FALSE(blteParseFrameLayout(shortBlob).valid);
    }
    SECTION("blob one byte past the table") {
        auto longBlob = blte;
        longBlob.push_back(0);
        CHECK_FALSE(blteDecode(longBlob).success);
        CHECK_FALSE(blteParseFrameLayout(longBlob).valid);
    }
}

TEST_CASE("BLTE multi-frame blteEncode output still decodes", "[casc][blte]") {
    // Zero runs deflate close to the format's ceiling, so the first two frames
    // sit near the ratio limit; the rest repeat with a 256-byte period.
    std::vector<u8> data(4 * 65536 + 123);
    for (size_t i = 2 * 65536; i < data.size(); ++i)
        data[i] = static_cast<u8>(i * 37 + 13);

    auto const blte = blteEncode(data);
    auto const layout = blteParseFrameLayout(blte);
    REQUIRE(layout.valid);
    CHECK(layout.frames.size() == 5);

    auto const result = blteDecode(blte);
    REQUIRE(result.success);
    CHECK(result.data == data);
}

TEST_CASE("BLTE frame-table check holds each frame to 1032:1", "[casc][blte]") {
    // One frame: 36-byte header + 10 encoded bytes = a 46-byte blob.
    std::vector<BlteFrameLayout::Frame> frames = {{10, 10320}};
    CHECK(blteFrameTableIsPlausible(frames, 36, 46));

    frames[0].uncompressedSize = 10321;
    CHECK_FALSE(blteFrameTableIsPlausible(frames, 36, 46));

    frames[0].uncompressedSize = 10;
    CHECK_FALSE(blteFrameTableIsPlausible(frames, 36, 45));
    CHECK_FALSE(blteFrameTableIsPlausible(frames, 36, 47));
}

TEST_CASE("BLTE decode rejects a frame table with no frames", "[casc][blte]") {
    // headerSize 12 covers magic, headerSize and flags/count with no entries
    // after them, so this table spans its 12-byte blob exactly.
    std::vector<u8> const blte = {'B', 'L', 'T', 'E', 0, 0, 0, 0x0C, 0x0F, 0, 0, 0};
    CHECK_FALSE(blteDecode(blte).success);
    CHECK_FALSE(blteParseFrameLayout(blte).valid);

    // With a pool the batch decoder takes its DAG path, which decodes a
    // layout of at most one frame inline from frames[0].
    utils::SimpleThreadPool pool(2);
    std::vector<BlteBatchEntry> const entries = {{blte}};
    auto const results = blteDecodeBatch(entries, nullptr, &pool);
    REQUIRE(results.size() == 1);
    CHECK_FALSE(results[0].success);
}

TEST_CASE("BLTE decode rejects a headerSize that disagrees with the frame count", "[casc][blte]") {
    std::vector<u8> data(300);
    std::iota(data.begin(), data.end(), u8(0));
    BlteEncodeOptions opts;
    opts.frameSize = 100;
    auto blte = blteEncode(data, opts);
    REQUIRE(blteDecode(blte).success);

    // headerSize 8 too large, with 8 trailing bytes to keep it spanning the blob.
    u32 const headerSize =
        (u32(blte[4]) << 24) | (u32(blte[5]) << 16) | (u32(blte[6]) << 8) | u32(blte[7]);
    u32 const inflated = headerSize + 8;
    for (int i = 0; i < 4; ++i)
        blte[4 + i] = u8(inflated >> (24 - 8 * i));
    blte.resize(blte.size() + 8, 0);

    CHECK_FALSE(blteDecode(blte).success);
    CHECK_FALSE(blteParseFrameLayout(blte).valid);
}

TEST_CASE("BLTE decode rejects a lone table-described frame claiming 4 GiB", "[casc][blte]") {
    // frameCount 1 with headerSize != 0 decodes through the single-frame fast
    // path, which still hands the claim to the inflater as its output size.
    std::vector<u8> const raw = {'N', 1, 2, 3, 4};
    std::vector<u8> const emptyZlib = {'Z', 0x78, 0x9C, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01};

    auto const decoded = blteDecode(buildMultiFrameBlte({{raw, 4}}));
    REQUIRE(decoded.success);
    CHECK(decoded.data == std::vector<u8>{1, 2, 3, 4});

    auto const forged = buildMultiFrameBlte({{emptyZlib, 0xFFFFFFFFu}});
    CHECK_FALSE(blteDecode(forged).success);
    CHECK_FALSE(blteParseFrameLayout(forged).valid);
}
