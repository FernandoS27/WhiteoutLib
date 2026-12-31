// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// deflate_test: Unit tests for zlib_compress/zlib_decompress (deflate.h)
/// and the optimized zlibInflateFast (inflate_fast.h).
///
/// Tests cover:
///   - Round-trip: compress → decompress for various data patterns/sizes.
///   - Cross-validation: inflate_fast produces identical output to zlib_decompress.
///   - Edge cases: empty, 1-byte, all-zero, incompressible, very large.
///   - DEFLATE block types: stored, fixed Huffman, dynamic Huffman.
///   - Error handling: truncated, corrupted, invalid zlib headers.
///   - Back-reference patterns: distance=1 (memset), short overlap, long overlap.

#include "../src/whiteout/common/checksum.h"
#include "../src/whiteout/common/deflate.h"
#include "../src/whiteout/storages/common/inflate_fast.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/benchmark/catch_benchmark.hpp>

#include <algorithm>
#include <cstring>
#include <numeric>
#include <random>
#include <span>
#include <string>
#include <vector>

using namespace whiteout;

// Shorthand for the fast inflate.
static std::vector<u8> inflateFast(std::span<const u8> src, size_t expectedSize = 0) {
    return storages::common::zlibInflateFast(src, expectedSize);
}

// ============================================================================
// Helpers
// ============================================================================

/// Generate pseudo-random data with a fixed seed for reproducibility.
static std::vector<u8> randomData(size_t size, u32 seed = 42) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<u32> dist(0, 255);
    std::vector<u8> data(size);
    for (auto& b : data)
        b = static_cast<u8>(dist(rng));
    return data;
}

/// Generate highly compressible data (repeating pattern).
static std::vector<u8> repeatPattern(const std::vector<u8>& pattern, size_t totalSize) {
    std::vector<u8> data(totalSize);
    for (size_t i = 0; i < totalSize; ++i)
        data[i] = pattern[i % pattern.size()];
    return data;
}

/// Generate data that exercises distance=1 back-references (run of same byte).
static std::vector<u8> runOfByte(u8 value, size_t count) {
    return std::vector<u8>(count, value);
}

// ============================================================================
// deflate.h: zlib_compress / zlib_decompress round-trip
// ============================================================================

TEST_CASE("deflate round-trip empty", "[deflate]") {
    std::vector<u8> empty;
    auto compressed = zlib_compress(empty);
    CHECK_FALSE(compressed.empty());

    auto decompressed = zlib_decompress(compressed);
    CHECK(decompressed.empty());
}

TEST_CASE("deflate round-trip 1 byte", "[deflate]") {
    std::vector<u8> data = {0xAB};
    auto compressed = zlib_compress(data);
    auto decompressed = zlib_decompress(compressed);
    CHECK(decompressed == data);
}

TEST_CASE("deflate round-trip sequential 256 bytes", "[deflate]") {
    std::vector<u8> data(256);
    std::iota(data.begin(), data.end(), u8(0));

    auto compressed = zlib_compress(data);
    auto decompressed = zlib_decompress(compressed);
    CHECK(decompressed == data);
}

TEST_CASE("deflate round-trip 64KB", "[deflate]") {
    std::vector<u8> data(65536);
    std::iota(data.begin(), data.end(), u8(0));

    auto compressed = zlib_compress(data);
    auto decompressed = zlib_decompress(compressed);
    CHECK(decompressed == data);
}

TEST_CASE("deflate round-trip 1MB random", "[deflate]") {
    auto data = randomData(1024 * 1024);
    auto compressed = zlib_compress(data);
    auto decompressed = zlib_decompress(compressed);
    CHECK(decompressed == data);
}

TEST_CASE("deflate round-trip all zeros", "[deflate]") {
    auto data = runOfByte(0x00, 100000);
    auto compressed = zlib_compress(data);
    CHECK(compressed.size() < data.size()); // Should compress well.
    auto decompressed = zlib_decompress(compressed);
    CHECK(decompressed == data);
}

TEST_CASE("deflate round-trip repeating pattern", "[deflate]") {
    auto data = repeatPattern({0xDE, 0xAD, 0xBE, 0xEF}, 200000);
    auto compressed = zlib_compress(data);
    CHECK(compressed.size() < data.size());
    auto decompressed = zlib_decompress(compressed);
    CHECK(decompressed == data);
}

TEST_CASE("deflate round-trip single repeated byte", "[deflate]") {
    // Exercises distance=1 back-references heavily.
    auto data = runOfByte(0xFF, 300000);
    auto compressed = zlib_compress(data);
    auto decompressed = zlib_decompress(compressed);
    CHECK(decompressed == data);
}

TEST_CASE("deflate round-trip short repeating patterns", "[deflate]") {
    // Distance 2-7 back-references (short overlap copy path).
    for (size_t patLen = 2; patLen <= 7; ++patLen) {
        std::vector<u8> pattern(patLen);
        std::iota(pattern.begin(), pattern.end(), u8(0x10));
        auto data = repeatPattern(pattern, 50000);
        auto compressed = zlib_compress(data);
        auto decompressed = zlib_decompress(compressed);
        CHECK(decompressed == data);
    }
}

/// The two tables a stream's first block describes, if it is a dynamic one:
/// whether a repeat runs from the literals' lengths into the distances', and
/// whether four equal lengths lie across the border, where one could.
struct TableBorder {
    bool dynamic = false;
    bool crossed = false;
    bool tempting = false;
};
static TableBorder tableBorder(const std::vector<u8>& stream) {
    size_t at = 16; // past the zlib header
    auto bits = [&](u32 count) {
        u32 value = 0;
        for (u32 i = 0; i < count; ++i, ++at)
            value |= static_cast<u32>(stream[at / 8] >> (at % 8) & 1) << i;
        return value;
    };
    TableBorder out;
    bits(1);
    if (bits(2) != 2)
        return out;
    out.dynamic = true;
    size_t const literals = bits(5) + 257;
    size_t const total = literals + bits(5) + 1;
    u32 const codes = bits(4) + 4;
    static constexpr u8 kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    u32 length[19] = {};
    for (u32 i = 0; i < codes; ++i)
        length[kOrder[i]] = bits(3);
    auto symbol = [&] {
        // Canonical: the codes of a length follow on from those of the last.
        u32 code = 0, first = 0;
        for (u32 n = 1; n <= 7; ++n) {
            code = code << 1 | bits(1);
            u32 index = 0;
            for (u32 s = 0; s < 19; ++s) {
                if (length[s] == n && first + index++ == code)
                    return s;
            }
            first = (first + index) << 1;
        }
        FAIL("no such code");
        return 0u;
    };
    std::vector<u32> lengths;
    while (lengths.size() < total) {
        size_t const from = lengths.size();
        u32 const s = symbol();
        if (s < 16)
            lengths.push_back(s);
        else if (s == 16)
            lengths.insert(lengths.end(), 3 + bits(2), u32{lengths.back()});
        else
            lengths.insert(lengths.end(), s == 17 ? 3 + bits(3) : 11 + bits(7), 0u);
        out.crossed = out.crossed || (from < literals && lengths.size() > literals);
    }
    for (size_t i = literals - 3; i < literals; ++i) {
        out.tempting = out.tempting || (i + 4 <= total && lengths[i] == lengths[i + 1] &&
                                        lengths[i] == lengths[i + 2] && lengths[i] == lengths[i + 3]);
    }
    return out;
}

TEST_CASE("deflate keeps the runs of its two tables apart, as zlib does", "[deflate]") {
    // A skin's weights, bytes over 255, some as the one before: short streams
    // with many distances.
    u32 tempting = 0;
    for (u32 seed = 0; seed < 2000; ++seed) {
        std::mt19937 rng(seed);
        std::vector<f64> weights(100 + rng() % 200);
        const u32 values = 4 + seed % 60;
        for (size_t i = 0; i < weights.size(); ++i)
            weights[i] = i > 0 && rng() % 3 == 0 ? weights[i - 1] : static_cast<f32>(rng() % values) / 255.0f;
        std::vector<u8> raw(weights.size() * sizeof(f64));
        std::memcpy(raw.data(), weights.data(), raw.size());
        const std::vector<u8> stream = zlib_compress(raw);
        const TableBorder border = tableBorder(stream);
        INFO("seed " << seed);
        CHECK_FALSE(border.crossed);
        tempting += border.dynamic && border.tempting;
        CHECK(zlib_decompress(stream) == raw);
    }
    INFO(tempting << " streams where a run could cross");
    CHECK(tempting > 5);
}

TEST_CASE("deflate round-trip with expectedSize hint", "[deflate]") {
    auto data = randomData(8192);
    auto compressed = zlib_compress(data);
    auto decompressed = zlib_decompress(compressed, nullptr, data.size());
    CHECK(decompressed == data);
}

TEST_CASE("deflate error reporting", "[deflate]") {
    std::string error;

    // Invalid zlib header.
    std::vector<u8> garbage = {0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00};
    auto result = zlib_decompress(garbage, &error);
    CHECK(result.empty());
    CHECK_FALSE(error.empty());
}

TEST_CASE("deflate rejects too-short input", "[deflate]") {
    // Less than 6 bytes (zlib header + adler-32 minimum).
    std::vector<u8> tiny = {0x78, 0x9C, 0x03};
    auto result = zlib_decompress(tiny);
    CHECK(result.empty());
}

// ============================================================================
// inflate_fast: zlibInflateFast round-trip and cross-validation
// ============================================================================

TEST_CASE("inflate_fast round-trip empty", "[inflate_fast]") {
    std::vector<u8> empty;
    auto compressed = zlib_compress(empty);
    auto result = inflateFast(compressed, 0);
    CHECK(result.empty());
}

TEST_CASE("inflate_fast round-trip 1 byte", "[inflate_fast]") {
    std::vector<u8> data = {0x42};
    auto compressed = zlib_compress(data);
    auto result = inflateFast(compressed, data.size());
    CHECK(result == data);
}

// A stream that holds more than the caller expects must not be written past the buffer, however
// small that is.
TEST_CASE("inflate_fast stays inside a small output buffer", "[inflate_fast]") {
    using whiteout::storages::common::zlibInflateFastInto;
    // One literal and the longest match, then enough input to keep the fast loop running.
    std::vector<u8> data(259, u8{0x42});
    auto const tail = randomData(4096);
    data.insert(data.end(), tail.begin(), tail.end());
    auto const compressed = zlib_compress(data);
    for (size_t size = 0; size <= 300; ++size) {
        INFO("buffer of " << size);
        std::vector<u8> memory(size + 1024, u8{0xCC});
        auto const written = zlibInflateFastInto(std::span<u8>(memory).first(size), compressed);
        CHECK_FALSE(written);
        CHECK(std::all_of(memory.begin() + static_cast<std::ptrdiff_t>(size), memory.end(),
                          [](u8 byte) { return byte == 0xCC; }));
    }
}

TEST_CASE("inflate_fast round-trip 64KB with known size", "[inflate_fast]") {
    std::vector<u8> data(65536);
    std::iota(data.begin(), data.end(), u8(0));

    auto compressed = zlib_compress(data);
    auto result = inflateFast(compressed, data.size());
    CHECK(result == data);
}

TEST_CASE("inflate_fast round-trip 64KB without known size", "[inflate_fast]") {
    // Use random data — the heuristic (src.size() * 4) only works when
    // compression ratio is modest.  Highly compressible data needs expectedSize.
    auto data = randomData(65536);

    auto compressed = zlib_compress(data);
    auto result = inflateFast(compressed, 0); // Heuristic allocation.
    CHECK(result == data);
}

TEST_CASE("inflate_fast round-trip 1MB random", "[inflate_fast]") {
    auto data = randomData(1024 * 1024);
    auto compressed = zlib_compress(data);
    auto result = inflateFast(compressed, data.size());
    CHECK(result == data);
}

TEST_CASE("inflate_fast round-trip all zeros", "[inflate_fast]") {
    auto data = runOfByte(0x00, 100000);
    auto compressed = zlib_compress(data);
    auto result = inflateFast(compressed, data.size());
    CHECK(result == data);
}

TEST_CASE("inflate_fast round-trip repeating pattern", "[inflate_fast]") {
    auto data = repeatPattern({0xDE, 0xAD, 0xBE, 0xEF}, 200000);
    auto compressed = zlib_compress(data);
    auto result = inflateFast(compressed, data.size());
    CHECK(result == data);
}

TEST_CASE("inflate_fast round-trip single repeated byte", "[inflate_fast]") {
    auto data = runOfByte(0xAA, 300000);
    auto compressed = zlib_compress(data);
    auto result = inflateFast(compressed, data.size());
    CHECK(result == data);
}

TEST_CASE("inflate_fast round-trip short overlap distances", "[inflate_fast]") {
    // Exercises distance 2-7 (doubling copy path in inflate_fast).
    for (size_t patLen = 2; patLen <= 7; ++patLen) {
        std::vector<u8> pattern(patLen);
        std::iota(pattern.begin(), pattern.end(), u8(0x20));
        auto data = repeatPattern(pattern, 50000);
        auto compressed = zlib_compress(data);

        auto result = inflateFast(compressed, data.size());
        CAPTURE(patLen);
        CHECK(result == data);
    }
}

TEST_CASE("inflate_fast round-trip distance >= 8 (wide copy)", "[inflate_fast]") {
    // Exercises the 8-byte wide copy path.
    std::vector<u8> pattern(16);
    std::iota(pattern.begin(), pattern.end(), u8(0x30));
    auto data = repeatPattern(pattern, 100000);
    auto compressed = zlib_compress(data);
    auto result = inflateFast(compressed, data.size());
    CHECK(result == data);
}

// ============================================================================
// Cross-validation: inflate_fast vs zlib_decompress byte-identical
// ============================================================================

TEST_CASE("cross-validate: inflate_fast == zlib_decompress (random data)", "[inflate_fast][cross]") {
    // Multiple sizes and seeds to exercise different code paths.
    for (u32 seed = 0; seed < 5; ++seed) {
        for (size_t sz : {128, 4096, 32768, 131072, 524288}) {
            auto data = randomData(sz, seed * 1000 + 1);
            auto compressed = zlib_compress(data);

            auto slow = zlib_decompress(compressed);
            auto fast = inflateFast(compressed, data.size());

            CAPTURE(seed, sz);
            REQUIRE(slow == data);
            REQUIRE(fast == data);
            CHECK(fast == slow);
        }
    }
}

TEST_CASE("cross-validate: inflate_fast == zlib_decompress (compressible data)", "[inflate_fast][cross]") {
    struct TestCase {
        std::string label;
        std::vector<u8> data;
    };
    std::vector<TestCase> cases;

    // All zeros.
    cases.push_back({"all_zeros_64K", runOfByte(0, 65536)});

    // Single repeated byte.
    cases.push_back({"single_byte_256K", runOfByte(0xCC, 262144)});

    // 4-byte repeating pattern.
    cases.push_back({"pattern4_128K", repeatPattern({1, 2, 3, 4}, 131072)});

    // 13-byte pattern (prime — not power-of-two aligned).
    cases.push_back({"pattern13_100K", repeatPattern({10,20,30,40,50,60,70,80,90,100,110,120,130}, 100000)});

    // Sequential bytes.
    {
        std::vector<u8> seq(65536);
        std::iota(seq.begin(), seq.end(), u8(0));
        cases.push_back({"sequential_64K", std::move(seq)});
    }

    // Two-value alternating.
    cases.push_back({"alternating_64K", repeatPattern({0x00, 0xFF}, 65536)});

    for (auto& [label, data] : cases) {
        auto compressed = zlib_compress(data);
        auto slow = zlib_decompress(compressed);
        auto fast = inflateFast(compressed, data.size());

        CAPTURE(label);
        REQUIRE(slow == data);
        REQUIRE(fast == data);
    }
}

// ============================================================================
// inflate_fast: edge cases and error handling
// ============================================================================

TEST_CASE("inflate_fast rejects empty input", "[inflate_fast][error]") {
    auto result = inflateFast({}, 0);
    CHECK(result.empty());
}

TEST_CASE("inflate_fast rejects too-short input", "[inflate_fast][error]") {
    std::vector<u8> tiny = {0x78, 0x9C, 0x03};
    auto result = inflateFast(tiny, 0);
    CHECK(result.empty());
}

TEST_CASE("inflate_fast rejects invalid zlib header", "[inflate_fast][error]") {
    std::vector<u8> bad = {0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00};
    auto result = inflateFast(bad, 0);
    CHECK(result.empty());
}

TEST_CASE("inflate_fast rejects preset dictionary flag", "[inflate_fast][error]") {
    // CMF=0x78 (deflate, window=7), FLG=0xBB (FDICT set, FCHECK adjusted).
    // 0x78BB: (0x78 << 8 | 0xBB) = 0x78BB, 0x78BB % 31 = 0.
    std::vector<u8> fdict = {0x78, 0xBB, 0x00, 0x00, 0x00, 0x00};
    auto result = inflateFast(fdict, 0);
    CHECK(result.empty());
}

TEST_CASE("deflate rejects every truncation of a dynamic-Huffman stream", "[deflate][error]") {
    // zlib (level 9) output for the text below: one dynamic block. Cut short,
    // the old inflater read zeros past the end and grew its output forever.
    static const u8 kDynamic[] = {
    0x78, 0xDA, 0x95, 0xCF, 0xC7, 0x0D, 0x80, 0x30, 0x10, 0x44, 0xD1, 0xFB, 0x56, 0xB1, 0x25, 0x38,
    0x23, 0xD3, 0x0D, 0xC1, 0x64, 0x58, 0x30, 0x98, 0x54, 0x3D, 0x12, 0x1D, 0xEC, 0x79, 0xF4, 0xA4,
    0xF9, 0x22, 0xC7, 0xA3, 0x0B, 0xB8, 0xA5, 0xBE, 0x1A, 0xB1, 0x8C, 0x74, 0x2D, 0xD8, 0xD0, 0x8D,
    0x43, 0x9A, 0xD7, 0x1D, 0xE9, 0x0C, 0xF1, 0x9F, 0xA7, 0xE2, 0x7D, 0xB0, 0xA6, 0x16, 0x05, 0x48,
    0x1E, 0x90, 0xA0, 0x78, 0xC0, 0x80, 0xE6, 0x01, 0x0F, 0x86, 0x79, 0xC9, 0x81, 0xE5, 0x09, 0x65,
    0xC1, 0xF1, 0x84, 0x76, 0x90, 0x31, 0xBB, 0x3D, 0x7C, 0xDA, 0xDB, 0x87, 0xF7,
    };
    std::string text;
    for (int i = 0; i < 8; ++i)
        text += std::to_string(i) + ": the quick brown fox jumps over the lazy dog " + std::to_string(i * i) + "\n";
    std::vector<u8> const expected(text.begin(), text.end());

    std::span<const u8> const stream(kDynamic);
    CHECK(zlib_decompress(stream) == expected);
    for (size_t keep = 6; keep < stream.size(); ++keep)
        CHECK(zlib_decompress(stream.first(keep)).empty());
}

TEST_CASE("inflate_fast rejects truncated compressed data", "[inflate_fast][error]") {
    auto data = randomData(10000);
    auto compressed = zlib_compress(data);

    // Truncate at various points.
    for (size_t cutAt : {size_t{6}, compressed.size() / 4, compressed.size() / 2}) {
        std::vector<u8> truncated(compressed.begin(), compressed.begin() + cutAt);
        auto result = inflateFast(truncated, data.size());
        // Must not crash.  May return empty (failure) or partial data that
        // doesn't match the original.  The key invariant is correctness:
        // it should never return the full correct data from truncated input.
        CHECK(result != data);
    }
}

TEST_CASE("inflate_fast rejects corrupted data", "[inflate_fast][error]") {
    auto data = randomData(50000);
    auto compressed = zlib_compress(data);

    // Flip bits in the middle of compressed data.
    auto corrupted = compressed;
    corrupted[compressed.size() / 2] ^= 0xFF;
    corrupted[compressed.size() / 2 + 1] ^= 0x55;

    auto result = inflateFast(corrupted, data.size());
    // Either fails (empty) or produces wrong data — must not crash.
    // We can't assert empty because corruption might still produce valid
    // DEFLATE tokens; the key invariant is no crash/UB.
    CHECK((result.empty() || result != data));
}

// ============================================================================
// Size boundary tests: exercise the fast/careful loop transition
// ============================================================================

TEST_CASE("inflate_fast near output safety margin (258 bytes)", "[inflate_fast][boundary]") {
    // Data sizes near the wpSafeEnd = outCap - 258 boundary.
    for (size_t sz : {200, 258, 259, 300, 512, 1024}) {
        auto data = randomData(sz, static_cast<u32>(sz));
        auto compressed = zlib_compress(data);
        auto result = inflateFast(compressed, data.size());
        CAPTURE(sz);
        CHECK(result == data);
    }
}

TEST_CASE("inflate_fast very small data (careful loop only)", "[inflate_fast][boundary]") {
    // Data so small the fast loop may never run (output < 258 bytes).
    for (size_t sz = 1; sz <= 260; sz += 13) {
        auto data = randomData(sz, static_cast<u32>(sz + 100));
        auto compressed = zlib_compress(data);
        auto result = inflateFast(compressed, data.size());
        CAPTURE(sz);
        CHECK(result == data);
    }
}

TEST_CASE("inflate_fast 4MB stress", "[inflate_fast][stress]") {
    auto data = randomData(4 * 1024 * 1024, 999);
    auto compressed = zlib_compress(data);

    auto fast = inflateFast(compressed, data.size());
    REQUIRE(fast.size() == data.size());
    CHECK(fast == data);
}

TEST_CASE("inflate_fast 4MB compressible stress", "[inflate_fast][stress]") {
    auto data = repeatPattern({0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08}, 4 * 1024 * 1024);
    auto compressed = zlib_compress(data);

    auto fast = inflateFast(compressed, data.size());
    REQUIRE(fast.size() == data.size());
    CHECK(fast == data);
}

// ============================================================================
// Benchmarks: zlib_decompress (general) vs zlibInflateFast (optimized)
// ============================================================================
// Run with: deflate_test.exe "[bench]" --benchmark-samples 20

TEST_CASE("bench: 1MB random data inflate", "[bench]") {
    auto data = randomData(1024 * 1024, 7777);
    auto compressed = zlib_compress(data);

    // Verify both produce correct output first.
    REQUIRE(zlib_decompress(compressed) == data);
    REQUIRE(inflateFast(compressed, data.size()) == data);

    BENCHMARK("zlib_decompress 1MB random") {
        return zlib_decompress(compressed);
    };
    BENCHMARK("zlibInflateFast 1MB random (known size)") {
        return inflateFast(compressed, data.size());
    };
    BENCHMARK("zlibInflateFast 1MB random (unknown size)") {
        return inflateFast(compressed, 0);
    };
}

TEST_CASE("bench: 1MB compressible inflate", "[bench]") {
    auto data = repeatPattern({0xDE, 0xAD, 0xBE, 0xEF}, 1024 * 1024);
    auto compressed = zlib_compress(data);

    REQUIRE(zlib_decompress(compressed) == data);
    REQUIRE(inflateFast(compressed, data.size()) == data);

    BENCHMARK("zlib_decompress 1MB pattern") {
        return zlib_decompress(compressed);
    };
    BENCHMARK("zlibInflateFast 1MB pattern (known size)") {
        return inflateFast(compressed, data.size());
    };
}

TEST_CASE("bench: 1MB all-zeros inflate", "[bench]") {
    auto data = runOfByte(0x00, 1024 * 1024);
    auto compressed = zlib_compress(data);

    REQUIRE(zlib_decompress(compressed) == data);
    REQUIRE(inflateFast(compressed, data.size()) == data);

    BENCHMARK("zlib_decompress 1MB zeros") {
        return zlib_decompress(compressed);
    };
    BENCHMARK("zlibInflateFast 1MB zeros (known size)") {
        return inflateFast(compressed, data.size());
    };
}

TEST_CASE("bench: 4MB random data inflate", "[bench]") {
    auto data = randomData(4 * 1024 * 1024, 12345);
    auto compressed = zlib_compress(data);

    REQUIRE(zlib_decompress(compressed) == data);
    REQUIRE(inflateFast(compressed, data.size()) == data);

    BENCHMARK("zlib_decompress 4MB random") {
        return zlib_decompress(compressed);
    };
    BENCHMARK("zlibInflateFast 4MB random (known size)") {
        return inflateFast(compressed, data.size());
    };
}

TEST_CASE("bench: 4MB compressible inflate", "[bench]") {
    auto data = repeatPattern({1, 2, 3, 4, 5, 6, 7, 8}, 4 * 1024 * 1024);
    auto compressed = zlib_compress(data);

    REQUIRE(zlib_decompress(compressed) == data);
    REQUIRE(inflateFast(compressed, data.size()) == data);

    BENCHMARK("zlib_decompress 4MB pattern") {
        return zlib_decompress(compressed);
    };
    BENCHMARK("zlibInflateFast 4MB pattern (known size)") {
        return inflateFast(compressed, data.size());
    };
}

TEST_CASE("bench: 64KB small frame inflate", "[bench]") {
    // Typical BLTE frame size.
    auto data = randomData(65536, 9999);
    auto compressed = zlib_compress(data);

    REQUIRE(zlib_decompress(compressed) == data);
    REQUIRE(inflateFast(compressed, data.size()) == data);

    BENCHMARK("zlib_decompress 64KB random") {
        return zlib_decompress(compressed);
    };
    BENCHMARK("zlibInflateFast 64KB random (known size)") {
        return inflateFast(compressed, data.size());
    };
}

// ============================================================================
// The deflater: block forms, sizes, the append form
// ============================================================================

/// The block type (0 stored, 1 fixed, 2 dynamic) of a zlib stream's first block.
static u32 firstBlockType(const std::vector<u8>& stream) {
    return (stream[2] >> 1) & 3;
}

/// Bytes drawn from a few values, some far likelier than others.
static std::vector<u8> skewedData(size_t size, u32 seed) {
    std::mt19937 rng(seed);
    std::vector<u8> data(size);
    for (auto& b : data) {
        u32 const r = rng() % 100;
        b = static_cast<u8>(r < 50 ? 'e' : r < 75 ? 't' : r < 90 ? 'a' + rng() % 8 : rng());
    }
    return data;
}

TEST_CASE("deflate writes each block in its smallest form", "[deflate]") {
    // Noise cannot be coded smaller: stored. A handful of bytes is not worth
    // a table of code lengths: fixed. Skewed data is: dynamic.
    CHECK(firstBlockType(zlib_compress(randomData(20000, 7))) == 0);
    CHECK(firstBlockType(zlib_compress(std::vector<u8>{'a', 'b', 'c'})) == 1);
    CHECK(firstBlockType(zlib_compress(skewedData(20000, 8))) == 2);

    // Stored costs five bytes to each 65,535, and the zlib wrapper six.
    for (size_t size : {size_t{1}, size_t{4096}, size_t{65535}, size_t{65536}, size_t{300000}}) {
        auto const data = randomData(size, static_cast<u32>(size));
        auto const compressed = zlib_compress(data);
        INFO(size << " bytes");
        CHECK(compressed.size() <= size + size / 1000 + 64);
        CHECK(zlib_decompress(compressed) == data);
        CHECK(inflateFast(compressed, size) == data);
    }
}

TEST_CASE("deflate round-trips data of many shapes through both inflaters", "[deflate]") {
    for (u32 shape = 0; shape < 5; ++shape) {
        for (size_t size : {size_t{0},     size_t{1},     size_t{2},     size_t{3},      size_t{257},   size_t{258},
                            size_t{259},   size_t{4095},  size_t{4096},  size_t{32767},  size_t{32768}, size_t{32769},
                            size_t{70000}, size_t{200000}, size_t{1} << 21}) {
            std::vector<u8> data;
            switch (shape) {
            case 0:
                data = skewedData(size, static_cast<u32>(size) + 1);
                break;
            case 1:
                data = runOfByte(0x42, size);
                break;
            case 2: // A phrase repeated from further back than a short window reaches.
                data = repeatPattern(randomData(20011, 3), size);
                break;
            case 3: // More symbols than one block takes: several blocks, each with its own codes.
                data = skewedData(size, 5);
                for (size_t i = 0; i + 4 <= size; i += 7)
                    data[i] = static_cast<u8>(i >> 8);
                break;
            default:
                data = randomData(size, static_cast<u32>(size) + 9);
                break;
            }
            auto const compressed = zlib_compress(data);
            INFO("shape " << shape << ", " << size << " bytes");
            REQUIRE(!compressed.empty());
            CHECK(zlib_decompress(compressed) == data);
            if (size != 0)
                CHECK(inflateFast(compressed, size) == data);
        }
    }
}

TEST_CASE("deflate finds a match at the far end of the window", "[deflate]") {
    // 32,768 bytes back is the furthest a match may reach; one byte more is
    // out of reach and must not be used.
    for (size_t gap : {size_t{32768 - 300}, size_t{32768}, size_t{32769}}) {
        std::vector<u8> data = randomData(300, 11);
        std::vector<u8> const filler = randomData(gap - 300, 12);
        data.insert(data.end(), filler.begin(), filler.end());
        data.insert(data.end(), data.begin(), data.begin() + 300);
        auto const compressed = zlib_compress(data);
        INFO("gap " << gap);
        CHECK(zlib_decompress(compressed) == data);
        CHECK(inflateFast(compressed, data.size()) == data);
    }
}

TEST_CASE("zlib_compress_append adds a stream behind what is there", "[deflate]") {
    auto const data = skewedData(10000, 13);
    auto const alone = zlib_compress(data);
    std::vector<u8> out = {9, 8, 7};
    REQUIRE(zlib_compress_append(out, data));
    REQUIRE(out.size() == alone.size() + 3);
    CHECK(out[0] == 9);
    CHECK(out[2] == 7);
    CHECK(std::equal(alone.begin(), alone.end(), out.begin() + 3));
    // Again on the same thread: what the compressor keeps between calls
    // does not leak from one stream into the next.
    for (size_t size : {size_t{50}, size_t{100000}, size_t{4096}, size_t{0}}) {
        auto const next = skewedData(size, static_cast<u32>(size));
        std::vector<u8> stream;
        REQUIRE(zlib_compress_append(stream, next));
        CHECK(zlib_decompress(stream) == next);
        CHECK(stream == zlib_compress(next));
    }
}

// ============================================================================
// CRC-32
// ============================================================================

TEST_CASE("crc32 gives the reference values at every length and alignment", "[checksum]") {
    auto of = [](const std::string& text) { return crc32(reinterpret_cast<const u8*>(text.data()), text.size()); };
    CHECK(of("") == 0x00000000u);
    CHECK(of("a") == 0xE8B7BE43u);
    CHECK(of("123456789") == 0xCBF43926u);
    CHECK(of("The quick brown fox jumps over the lazy dog") == 0x414FA339u);

    // Eight bytes a step against a byte a step.
    auto const data = randomData(300, 21);
    for (size_t start = 0; start < 9; ++start) {
        for (size_t length = 0; start + length <= data.size(); length += (length < 40 ? 1 : 37)) {
            u32 reference = 0xFFFFFFFF;
            for (size_t i = 0; i < length; ++i)
                reference = CRC32_TABLE[(reference ^ data[start + i]) & 0xFF] ^ (reference >> 8);
            reference ^= 0xFFFFFFFF;
            INFO("start " << start << ", length " << length);
            REQUIRE(crc32(data.data() + start, length) == reference);
        }
    }
}
