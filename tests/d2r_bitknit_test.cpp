// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// BitKnit and the container, held to D2R.exe's own decoder: the goldens were
// recorded by tools/d2r_oracle/record_bitknit.py, which runs sub_140E26A40 under
// Unicorn over a 560-file random sample of the install.

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include <whiteout/models/gltf/json.h>

#include "../src/whiteout/common/checksum.h"
#include "../src/whiteout/models/d2r/bitknit.h"
#include "../src/whiteout/models/d2r/granny_file.h"
#include "d2r_install.h"

using namespace whiteout;
using whiteout::models::d2r::detail::bitknitDecode;
using whiteout::models::d2r::detail::GrannyFile;
namespace json = whiteout::models::gltf::json;

namespace {

std::string crcHex(std::span<const u8> data) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%08x", crc32(data.data(), data.size()));
    return buf;
}

bool matches(const json::Value& expected, u64 count, std::span<const u8> data) {
    return expected.at(0).asNumber() == static_cast<f64>(count) && expected.at(1).asString() == crcHex(data);
}

} // namespace

TEST_CASE("BitKnit: a stored stream copies through, padded to a word", "[d2r]") {
    std::vector<u8> stream = {0xB1, 0x75, 0, 0, 1, 2, 3, 4, 5, 0};
    std::vector<u8> out(5);
    std::string why;
    REQUIRE(bitknitDecode(stream, out, &why));
    CHECK(out == std::vector<u8>{1, 2, 3, 4, 5});

    stream.pop_back(); // the pad is read: a stream without it is short
    CHECK_FALSE(bitknitDecode(stream, out, &why));
}

TEST_CASE("BitKnit: a stream without the magic word fails", "[d2r]") {
    std::vector<u8> stream = {0x34, 0x12, 0, 0, 1, 2, 3, 4};
    std::vector<u8> out(4);
    std::string why;
    CHECK_FALSE(bitknitDecode(stream, out, &why));
    CHECK_FALSE(why.empty());
}

TEST_CASE("BitKnit: every golden matches D2R.exe's decoder", "[d2r][install]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    auto doc = json::Parse(test::d2r::readTestData("bitknit_golden.json"));
    REQUIRE(doc.ok());
    const json::Value& files = doc.value->arrayOf("files");
    REQUIRE(files.size() == 560);

    u64 decodedBytes = 0;
    std::size_t checked = 0;
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < files.size(); ++i) {
        const json::Value& f = files.at(i);
        const std::string& path = f.stringOf("path");
        INFO(path);
        const std::vector<u8> bytes = test::d2r::readInstallFile(*storage, path);
        REQUIRE(bytes.size() == f.u32Of("bytes"));
        GrannyFile file;
        std::string why;
        REQUIRE(file.read(bytes, &why, true));
        const auto& sections = file.sections();
        REQUIRE(sections.size() == f.arrayOf("sections").size());
        for (std::size_t s = 0; s < sections.size(); ++s) {
            const auto data = file.arena().subspan(sections[s].base, sections[s].size);
            decodedBytes += data.size();
            CHECK(matches(f.arrayOf("sections").at(s), data.size(), data));
            CHECK(matches(f.arrayOf("fixups").at(s), file.fixupTables()[s].size() / 12, file.fixupTables()[s]));
            CHECK(matches(f.arrayOf("marshalling").at(s), file.marshallingTables()[s].size() / 16,
                          file.marshallingTables()[s]));
        }
        ++checked;
    }
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    WARN("BitKnit gate: " << checked << " files, " << decodedBytes << " bytes decoded in " << ms << " ms");
    CHECK(checked == 560);
}

// Damage the streams themselves, then fix the CRC so the decoder and the fixup
// checks, not the checksum, meet the damage. Nothing may crash.
TEST_CASE("BitKnit: damaged files fail cleanly", "[d2r][install]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    auto doc = json::Parse(test::d2r::readTestData("bitknit_golden.json"));
    REQUIRE(doc.ok());
    const json::Value& files = doc.value->arrayOf("files");
    std::mt19937 rng(2026);
    std::size_t failures = 0, runs = 0;
    for (std::size_t i = 0; i < 20 && i < files.size(); ++i) {
        const std::vector<u8> original = test::d2r::readInstallFile(*storage, files.at(i * 27).stringOf("path"));
        REQUIRE(original.size() > 456);
        auto refreshCrc = [](std::vector<u8>& b) {
            const u32 c = crc32(b.data() + 104, b.size() - 104);
            std::memcpy(b.data() + 40, &c, 4);
        };
        for (u32 cut = 1; cut <= 16; ++cut) {
            std::vector<u8> b(original.begin(), original.begin() + 456 + (original.size() - 456) * cut / 17);
            const u32 total = static_cast<u32>(b.size());
            std::memcpy(b.data() + 36, &total, 4);
            refreshCrc(b);
            GrannyFile file;
            std::string why;
            failures += !file.read(b, &why);
            ++runs;
        }
        std::uniform_int_distribution<std::size_t> at(456, original.size() - 1);
        for (u32 flip = 0; flip < 64; ++flip) {
            std::vector<u8> b = original;
            b[at(rng)] ^= static_cast<u8>(1u << (flip & 7));
            refreshCrc(b);
            GrannyFile file;
            std::string why;
            if (!file.read(b, &why)) {
                ++failures;
                CHECK_FALSE(why.empty());
            }
            ++runs;
        }
    }
    WARN("robustness: " << runs << " damaged files, " << failures << " refused");
    CHECK(runs == 20 * (16 + 64));
}
