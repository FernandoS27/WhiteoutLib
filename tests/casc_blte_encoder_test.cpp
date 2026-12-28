// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file casc_blte_encoder_test.cpp
/// @brief encodeBlte() writes the blob its ESpec string describes, or refuses.

#include "whiteout/storages/casc/blte_espec.h"
#include "whiteout/storages/casc/codec/blte.h"
#include "whiteout/storages/common/md5.h"

#include <whiteout/storages/casc/blte_encoder.h>
#include <whiteout/utils/simple_thread_pool.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;
using storages::common::md5Hash;

namespace {

using Reason = ESpecRefusal::Reason;

struct Block {
    char mode;
    size_t size; ///< Decoded.
};

std::vector<u8> noise(size_t size) {
    std::mt19937 rng(static_cast<u32>(size) + 1);
    std::vector<u8> data(size);
    for (u8& byte : data)
        byte = static_cast<u8>(rng());
    return data;
}

std::vector<u8> text(size_t size) {
    std::vector<u8> data(size);
    for (size_t i = 0; i < size; ++i)
        data[i] = static_cast<u8>("whiteout "[i % 9] + i / 4096 % 7);
    return data;
}

u32 be32(const u8* p) {
    return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | u32(p[3]);
}

bool equals(std::span<const u8> a, std::span<const u8> b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end());
}

/// Decode one chunk on its own, as a blob without a table.
std::vector<u8> decodeChunk(std::span<const u8> chunk) {
    std::vector<u8> blob = {'B', 'L', 'T', 'E', 0, 0, 0, 0};
    blob.insert(blob.end(), chunk.begin(), chunk.end());
    auto decoded = blteDecode(blob);
    REQUIRE(decoded.success);
    return decoded.data;
}

void checkDecodes(const EncodedBlob& blob, std::span<const u8> data) {
    auto decoded = blteDecode(blob.data);
    REQUIRE(decoded.success);
    CHECK(equals(decoded.data, data));
}

/// A blob with no table: one chunk of the given mode, keyed by the whole blob.
void checkSingle(std::span<const u8> data, const std::string& spec, char mode) {
    INFO(spec << " over " << data.size() << " bytes");
    auto blob = encodeBlte(data, spec);
    REQUIRE(blob);
    REQUIRE(blob->data.size() > 8);
    CHECK(std::memcmp(blob->data.data(), "BLTE\0\0\0\0", 8) == 0);
    CHECK(blob->data[8] == u8(mode));
    CHECK(blob->eKey == md5Hash(std::span<const u8>(blob->data)));
    if (mode == 'N')
        CHECK(equals(std::span<const u8>(blob->data).subspan(9), data));
    checkDecodes(*blob, data);
}

/// A blob with a table holding exactly @p blocks.
void checkTable(std::span<const u8> data, const std::string& spec,
                const std::vector<Block>& blocks) {
    INFO(spec << " over " << data.size() << " bytes");
    auto blob = encodeBlte(data, spec);
    REQUIRE(blob);
    std::span<const u8> const bytes(blob->data);
    size_t const headerSize = 12 + 24 * blocks.size();
    REQUIRE(bytes.size() >= headerSize);
    CHECK(std::memcmp(bytes.data(), "BLTE", 4) == 0);
    CHECK(be32(bytes.data() + 4) == headerSize);
    CHECK(bytes[8] == 0x0F);
    REQUIRE((be32(bytes.data() + 8) & 0xFFFFFF) == blocks.size());
    size_t offset = headerSize;
    size_t decodedOffset = 0;
    for (size_t i = 0; i < blocks.size(); ++i) {
        INFO("block " << i);
        const u8* entry = bytes.data() + 12 + 24 * i;
        u32 const encodedSize = be32(entry);
        CHECK(be32(entry + 4) == blocks[i].size);
        REQUIRE(encodedSize >= 1);
        REQUIRE(offset + encodedSize <= bytes.size());
        auto chunk = bytes.subspan(offset, encodedSize);
        auto const digest = md5Hash(chunk);
        CHECK(std::memcmp(entry + 8, digest.data(), 16) == 0);
        CHECK(chunk[0] == u8(blocks[i].mode));
        REQUIRE(decodedOffset + blocks[i].size <= data.size());
        CHECK(equals(decodeChunk(chunk), data.subspan(decodedOffset, blocks[i].size)));
        offset += encodedSize;
        decodedOffset += blocks[i].size;
    }
    CHECK(offset == bytes.size());
    CHECK(decodedOffset == data.size());
    CHECK(blob->eKey == md5Hash(bytes.first(headerSize)));
    checkDecodes(*blob, data);
}

void checkRefused(std::span<const u8> data, const std::string& spec, Reason reason) {
    INFO(spec.substr(0, 80) << " over " << data.size() << " bytes");
    ESpecRefusal refusal{reason == Reason::BadSyntax ? Reason::TooLarge : Reason::BadSyntax};
    CHECK_FALSE(encodeBlte(data, spec, &refusal));
    CHECK(refusal.reason == reason);
    CHECK_FALSE(encodeBlte(data, spec));
}

} // namespace

TEST_CASE("Without b the blob is one chunk and no table", "[casc][blte]") {
    for (auto const& data : {text(0), text(1), text(200000), noise(70000)}) {
        checkSingle(data, "n", 'N');
        for (const char* spec : {"z", "z:0", "z:6", "z:9", "z:{6}", "z:{9,zlib}"})
            checkSingle(data, spec, 'Z');
    }
}

TEST_CASE("b writes a table with the blocks named", "[casc][blte]") {
    auto const data = text(1000);
    checkTable(data, "b:1000=n", {{'N', 1000}});
    checkTable(data, "b:{1000=z}", {{'Z', 1000}});
    checkTable(data, "b:*=z:6", {{'Z', 1000}});
    checkTable(data, "b:{100=n,900=z:{6}}", {{'N', 100}, {'Z', 900}});
    checkTable(data, "b:{100*3=z,*=n}", {{'Z', 100}, {'Z', 100}, {'Z', 100}, {'N', 700}});
    checkTable(data, "b:{100=n,300*3=z}", {{'N', 100}, {'Z', 300}, {'Z', 300}, {'Z', 300}});
    checkTable(data, "b:400*=z:{6,zlib}", {{'Z', 400}, {'Z', 400}, {'Z', 200}});
    checkTable(data, "b:{168=z:6,64K*=z:6}", {{'Z', 168}, {'Z', 832}});
}

TEST_CASE("b with short, exact and long data", "[casc][blte]") {
    checkTable(text(10), "b:64K*=z:6", {{'Z', 10}});
    checkTable(text(131072), "b:64K*=n", {{'N', 65536}, {'N', 65536}});
    checkTable(text(131073), "b:64K*=n", {{'N', 65536}, {'N', 65536}, {'N', 1}});
    checkTable(text(1 << 20), "b:{1M=z}", {{'Z', 1 << 20}});
    // Nothing left for the repeat.
    checkTable(text(168), "b:{168=z,64K*=z}", {{'Z', 168}});
}

TEST_CASE("A z chunk stays z when it grows", "[casc][blte]") {
    auto const data = noise(150000);
    checkTable(data, "b:64K*=z", {{'Z', 65536}, {'Z', 65536}, {'Z', 18928}});
    auto blob = encodeBlte(data, "z");
    REQUIRE(blob);
    CHECK(blob->data.size() > data.size() + 9);
}

TEST_CASE("The level does not change the result", "[casc][blte]") {
    auto const data = text(200000);
    auto plain = encodeBlte(data, "b:64K*=z");
    auto level = encodeBlte(data, "b:64K*=z:{1,zlib}");
    REQUIRE(plain);
    REQUIRE(level);
    CHECK(plain->data == level->data);
}

TEST_CASE("A worker pool does not change the result", "[casc][blte]") {
    utils::SimpleThreadPool pool(4);
    auto data = noise(500000);
    auto const tail = text(500000);
    data.insert(data.end(), tail.begin(), tail.end());
    for (const char* spec : {"n", "z", "b:4K*=z", "b:{100=n,1K*50=z,*=z}", "b:64K*=n"}) {
        INFO(spec);
        auto serial = encodeBlte(data, spec);
        auto parallel = encodeBlte(data, spec, nullptr, &pool);
        REQUIRE(serial);
        REQUIRE(parallel);
        CHECK(serial->data == parallel->data);
        CHECK(serial->eKey == parallel->eKey);
    }
}

TEST_CASE("Strings that are not ESpecs are refused as bad syntax", "[casc][blte]") {
    auto const data = text(100);
    for (const char* spec : {"",
                             "x",
                             "N",
                             "nn",
                             "n ",
                             " n",
                             "n,z",
                             "z:",
                             "z:10",
                             "z:-1",
                             "z:a",
                             "z:{",
                             "z:{6",
                             "z:{6,}",
                             "z:{}",
                             "z:{mpq}",
                             "z:{6,foo}",
                             "z:{6,zlib,1}",
                             "z6",
                             "b",
                             "b:",
                             "b:{",
                             "b:{}",
                             "b:{100=n",
                             "b:{100=n,}",
                             "b:100",
                             "b:100=",
                             "b:=n",
                             "b:0=n",
                             "b:100*0=n",
                             "b:100k=n",
                             "b:K=n",
                             "b:*",
                             "b:**=n",
                             "b:*2=n",
                             "b:100**=n",
                             "b:{100=n}}",
                             "b:{100=x}",
                             "e",
                             "e:{}",
                             "e:{k,i}",
                             "e:{,i,n}",
                             "e:{k,,n}",
                             "e:{k,i,x}",
                             "e:{k,i,b:10=n}",
                             "e:{k,i,n",
                             "b:{0=n,e:{k,i,n}}",
                             "b:{100=e:{k,i,n},x}",
                             "b:{99999999999999999999=n,x}"})
        checkRefused(data, spec, Reason::BadSyntax);
    checkRefused(data, std::string("n\0", 2), Reason::BadSyntax);
}

TEST_CASE("Valid strings the encoder cannot honour are refused as unsupported", "[casc][blte]") {
    auto const data = text(100);
    for (const char* spec :
         {"z:{6,mpq}", "z:{6,lz4hc}", "z:{6,lz4}", "e:{0123456789ABCDEF,01020304,n}",
          "e:{0123456789ABCDEF,01020304,z:{6,mpq},S}", "b:{16K*=z:{6,mpq}}",
          "b:{50=n,*=e:{0123456789ABCDEF,01020304,z}}", "b:{100=b:100=n}", "b:100=b:{*=z}",
          "b:{100=b:{50*=n},1=n}"})
        checkRefused(data, spec, Reason::Unsupported);

    std::string deep;
    for (int i = 0; i < 100000; ++i)
        deep += "b:*=";
    ESpecRefusal refusal{Reason::SizeMismatch};
    CHECK_FALSE(encodeBlte(data, deep + "n", &refusal));
    CHECK(refusal.reason == Reason::Unsupported);
}

TEST_CASE("Blocks that do not fit the data are refused", "[casc][blte]") {
    auto const data = text(1000);
    for (const char* spec :
         {"b:999=n", "b:1001=n", "b:{500=n,499=n}", "b:{500=n,501=n}", "b:100*9=n", "b:100*11=n",
          "b:{1000=n,*=z}", "b:{2000=n,*=z}", "b:{100*=n,1=n}", "b:{*=z,100=n}", "b:{100*=n,*=n}",
          "b:4095M=n", "b:4294967295*16777215=n", "b:{600=z,600*=z,1=n}"})
        checkRefused(data, spec, Reason::SizeMismatch);
    for (const char* spec : {"b:64K*=z", "b:*=z", "b:1=n", "b:{1*=n}"})
        checkRefused({}, spec, Reason::SizeMismatch);
}

TEST_CASE("Sizes and counts beyond the format are refused", "[casc][blte]") {
    auto const data = text(1000);
    for (const char* spec :
         {"b:4294967296=n", "b:4096M=n", "b:4194304K*=n", "b:99999999999999999999=n",
          "b:18446744073709551617K=n", "b:1*16777216=n", "b:1*99999999999999999999=n",
          "b:{4096M*=z}", "b:{100=n,4294967296*2=z}"})
        checkRefused(data, spec, Reason::TooLarge);

    // Over 2^24 - 1 blocks only once the data is counted.
    std::vector<u8> const big(size_t{1} << 24);
    checkRefused(big, "b:1*=n", Reason::TooLarge);
    checkRefused(big, "b:{1*16777215=n,*=n}", Reason::TooLarge);
}

// Parses every ESpec of a decoded ENCODING file; skipped unless WHITEOUT_ENCODING_FILE names one.
TEST_CASE("Every ESpec of a real ENCODING file parses", "[casc][blte]") {
    const char* path = std::getenv("WHITEOUT_ENCODING_FILE");
    if (!path)
        SKIP("WHITEOUT_ENCODING_FILE not set");
    std::ifstream in(path, std::ios::binary);
    std::vector<u8> const file{std::istreambuf_iterator<char>(in),
                               std::istreambuf_iterator<char>()};
    REQUIRE(file.size() > 22);
    REQUIRE(file[0] == 'E');
    REQUIRE(file[1] == 'N');
    size_t const cKeySize = file[3];
    size_t const eKeySize = file[4];
    size_t const cPageSize = size_t{1024} * (file[5] << 8 | file[6]);
    size_t const ePageSize = size_t{1024} * (file[7] << 8 | file[8]);
    size_t const cPages = be32(&file[9]);
    size_t const ePages = be32(&file[13]);
    size_t const blockSize = be32(&file[18]);
    // The file's own ESpec follows the last page.
    size_t const trailing = 22 + blockSize + cPages * (cKeySize + 16 + cPageSize) +
                            ePages * (eKeySize + 16 + ePageSize);
    REQUIRE(trailing < file.size());

    std::vector<std::string> specs;
    for (size_t at = 22; at < 22 + blockSize;) {
        std::string spec(reinterpret_cast<const char*>(&file[at]));
        at += spec.size() + 1;
        specs.push_back(spec);
    }
    specs.emplace_back(file.begin() + trailing, std::find(file.begin() + trailing, file.end(), 0));

    size_t supported = 0, unsupported = 0;
    for (const auto& spec : specs) {
        Reason reason{};
        if (parseESpec(spec, reason)) {
            ++supported;
        } else {
            INFO(spec);
            CHECK(reason == Reason::Unsupported);
            unsupported += reason == Reason::Unsupported;
        }
    }
    WARN(path << ": " << specs.size() << " ESpec strings (trailing one included), " << supported
              << " supported, " << unsupported << " unsupported, "
              << specs.size() - supported - unsupported << " refused otherwise");
}
