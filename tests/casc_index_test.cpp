// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_index_test: Validates CASC .idx file parsing against real corpus data.

#include "../src/whiteout/storages/casc/tables/index.h"
#include "../src/whiteout/storages/common/md5.h"

#include "../src/whiteout/storages/casc/tables/row_index.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

static std::string findCorpusBase() {
    for (auto& p : {"Corpus/CASC", "../Corpus/CASC", "../../Corpus/CASC",
                     "C:/Projects/WhiteoutLib/Corpus/CASC"}) {
        if (std::filesystem::exists(p))
            return p;
    }
    return "";
}

TEST_CASE("Load D3 .idx files", "[casc][index][corpus]") {
    auto corpus = findCorpusBase();
    if (corpus.empty()) { SKIP("Corpus not found"); }

    auto table = IndexTable::load(corpus + "/Diablo III/Data");
    CHECK(table.entryCount() > 0);
    CHECK(table.entryCount() > 1000);
}

TEST_CASE("Load WC3 .idx files", "[casc][index][corpus]") {
    auto corpus = findCorpusBase();
    if (corpus.empty()) { SKIP("Corpus not found"); }

    auto table = IndexTable::load(corpus + "/Warcraft III/Data");
    CHECK(table.entryCount() > 0);
    CHECK(table.entryCount() > 1000);
}

TEST_CASE("Index lookup nonexistent EKey", "[casc][index][corpus]") {
    auto corpus = findCorpusBase();
    if (corpus.empty()) { SKIP("Corpus not found"); }

    auto table = IndexTable::load(corpus + "/Warcraft III/Data");
    std::array<u8, 9> fakeKey{};
    fakeKey.fill(0xFF);
    CHECK(table.find(fakeKey) == nullptr);
}

TEST_CASE("Index insert and find", "[casc][index]") {
    IndexTable table;
    IndexEntry entry;
    entry.eKey = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09};
    entry.archiveIndex = 42;
    entry.archiveOffset = 12345;
    entry.encodedSize = 6789;
    table.insert(entry);

    CHECK(table.entryCount() == 1);

    auto found = table.find(std::span<const u8>(entry.eKey.data(), 9));
    REQUIRE(found != nullptr);
    CHECK(found->archiveIndex == 42);
    CHECK(found->archiveOffset == 12345);
    CHECK(found->encodedSize == 6789);
}

TEST_CASE("Index serialize round-trip", "[casc][index]") {
    IndexTable table;

    for (u32 i = 0; i < 10; ++i) {
        IndexEntry entry;
        entry.eKey[0] = u8(i);
        entry.eKey[1] = u8(i + 1);
        entry.eKey[2] = u8(i + 2);
        entry.archiveIndex = i;
        entry.archiveOffset = i * 1000;
        entry.encodedSize = i * 100 + 50;
        table.insert(entry);
    }

    CHECK(table.entryCount() == 10);

    auto serialized = table.serialize();
    CHECK_FALSE(serialized.empty());
}

namespace {

struct Row {
    u64 key = 0;
    u32 value = 0;
};
u64 rowKey(const Row& row) {
    return row.key;
}

} // namespace

TEST_CASE("A row index finds what a plain map does", "[casc][index]") {
    std::mt19937_64 rng(11);
    // Even keys, few keys, keys that begin alike, and keys of the last slots.
    for (int const kind : {0, 1, 2, 3}) {
        for (bool const reserved : {false, true}) {
            INFO("keys of kind " << kind << ", reserved " << reserved);
            std::vector<Row> rows;
            RowIndex<Row, rowKey> index;
            std::unordered_map<u64, u32> plain;
            CHECK(index.find(rows, 0) == nullptr);
            if (reserved)
                index.reserve(rows, 3000);
            size_t different = 0;
            auto const key = [&] {
                u64 const any = rng();
                return kind == 0   ? any
                       : kind == 1 ? any % 700
                       : kind == 2 ? (any << 32) % (u64(900) << 32) + 0x11223344
                                   : any | 0xFFFFFFu;
            };
            for (u32 i = 0; i < 3000; ++i) {
                rows.push_back({key(), i});
                auto const [at, added] = plain.emplace(rows.back().key, i);
                different += index.add(rows, i) != at->second;
            }
            for (auto const& [k, row] : plain) {
                index.prefetch(k);
                index.prefetchRow(rows, k);
                const Row* const found = index.find(rows, k);
                different += found == nullptr || found->value != row;
            }
            for (int i = 0; i < 3000; ++i) {
                u64 const k = key();
                different += (index.find(rows, k) != nullptr) != plain.contains(k);
            }
            CHECK(different == 0);
        }
    }
}

TEST_CASE("Index keeps the entry inserted last", "[casc][index]") {
    std::mt19937_64 rng(5);
    IndexTable table;
    std::map<std::array<u8, 9>, u32> plain;
    for (u32 i = 0; i < 4000; ++i) {
        IndexEntry entry;
        for (u8& b : entry.eKey)
            b = u8(rng());
        if (i % 4 == 3)
            entry.eKey = std::next(plain.begin(), rng() % std::min<size_t>(plain.size(), 50))->first;
        entry.archiveOffset = i;
        table.insert(entry);
        plain[entry.eKey] = i;
    }
    CHECK(table.entryCount() == plain.size());
    size_t different = 0;
    for (auto const& [key, offset] : plain) {
        table.prefetch(key);
        const IndexEntry* const found = table.find(key);
        different += found == nullptr || found->archiveOffset != offset;
    }
    CHECK(different == 0);
}

static std::array<u8, 16> keyFromHex(const char* hex) {
    std::array<u8, 16> k{};
    for (size_t i = 0; hex[2 * i] && i < 16; ++i)
        k[i] = u8(std::strtoul(std::string(hex + 2 * i, 2).c_str(), nullptr, 16));
    return k;
}

TEST_CASE("Index bucket is the XOR fold of the first 9 EKey bytes", "[casc][index]") {
    // 9-byte keys read from the bucket files of a Blizzard-written StarCraft II store
    // ({bb}xxxxxxxx.idx); each sits in a bucket other than its first nibble.
    struct Case {
        const char* key;
        u8 bucket;
    };
    for (auto [hex, bucket] : {Case{"1001f4c93e9242a4dd", 0}, Case{"0002f159e0813927f4", 3},
                               Case{"0001983aa96c288656", 7}, Case{"000400dfe8d7eb9e73", 12},
                               Case{"00032fe6d593044ebe", 15}}) {
        auto k = keyFromHex(hex);
        CHECK(idxBucketOf(k) == bucket);
    }
}

namespace {

IndexEntry makeEntry(u8 keyByte, u32 offset, u32 size) {
    IndexEntry e;
    e.eKey.fill(0);
    std::fill_n(e.eKey.begin(), 9, keyByte);
    e.archiveOffset = offset;
    e.encodedSize = size;
    return e;
}

/// Write one version-7 .idx file holding @p records in exactly this order.
void writeIdx(const std::filesystem::path& path, const std::vector<IndexEntry>& records) {
    std::vector<u8> file(40 + records.size() * 18, 0);
    file[0] = 16; // header data size
    file[8] = 7;  // version
    file[12] = 4; // size field length
    file[13] = 5; // offset field length
    file[14] = 9; // key length
    file[15] = 30;
    u32 const dataSize = u32(records.size() * 18);
    std::memcpy(file.data() + 32, &dataSize, 4);
    u8* out = file.data() + 40;
    for (auto const& r : records) {
        std::memcpy(out, r.eKey.data(), 9);
        u64 const packed = (u64(r.archiveIndex) << 30) | r.archiveOffset;
        for (int i = 0; i < 5; ++i)
            out[9 + i] = u8(packed >> (8 * (4 - i)));
        std::memcpy(out + 14, &r.encodedSize, 4);
        out += 18;
    }
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(file.data()), std::streamsize(file.size()));
}

} // namespace

TEST_CASE("Lazy find tries the folded bucket, then the first nibble, then the rest",
          "[casc][index]") {
    namespace fs = std::filesystem;
    fs::path const dir = fs::temp_directory_path() / "whiteout_casc_index_order";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "data");

    // First nibble 1, folded bucket 3. Each file holds the key at another offset.
    IndexEntry entry = makeEntry(0, 1000, 500);
    entry.eKey[0] = 0x12;
    REQUIRE(idxBucketOf(entry.eKey) == 3);
    struct File {
        const char* name;
        u32 offset;
    };
    File const other{"0000000001.idx", 1000};
    File const nibble{"0100000001.idx", 2000};
    File const folded{"0300000001.idx", 3000};
    std::vector<File> files;
    SECTION("folded") {
        files = {other, nibble, folded};
    }
    SECTION("first nibble") {
        files = {other, nibble};
    }
    SECTION("any other") {
        files = {other};
    }
    for (auto const& file : files) {
        entry.archiveOffset = file.offset;
        writeIdx(dir / "data" / file.name, {entry});
    }

    auto const u8dir = dir.u8string();
    auto const table = IndexTable::loadLazyBuckets(std::string(u8dir.begin(), u8dir.end()));
    auto const* got = table.find(std::span<const u8>(entry.eKey.data(), 9));
    REQUIRE(got != nullptr);
    CHECK(got->archiveOffset == files.back().offset);

    fs::remove_all(dir, ec);
}

TEST_CASE("Only MNDX uses folded buckets and a journal", "[casc][index]") {
    IndexEntry entry;
    entry.eKey[0] = 0x12; // First nibble 1, folded bucket 3.
    entry.encodedSize = 100;
    IndexTable table;
    table.insert(entry);
    for (auto format :
         {RootFormat::Unknown, RootFormat::Tvfs, RootFormat::Wow, RootFormat::WowTvfs,
          RootFormat::Diablo3, RootFormat::Diablo4, RootFormat::Overwatch, RootFormat::Mndx}) {
        CAPTURE(static_cast<int>(format));
        bool const mndx = format == RootFormat::Mndx;
        auto const files = table.serialize(format);
        REQUIRE(files.size() == 16);
        auto const& bytes = files[mndx ? 3 : 1].second;
        REQUIRE(bytes.size() == (mndx ? 65536 : 4096));
        CHECK(bytes[40] == entry.eKey[0]);
        if (!mndx) {
            auto const digest = storages::common::md5Hash(std::span(bytes).subspan(40, 18));
            CHECK(std::equal(digest.begin(), digest.end(), bytes.end() - digest.size()));
        }
    }
}

TEST_CASE("Index serialize files each key under its bucket and loads it back", "[casc][index]") {
    IndexTable table;
    std::vector<std::array<u8, 9>> keys;
    for (u32 i = 0; i < 64; ++i) {
        IndexEntry entry;
        for (size_t j = 0; j < entry.eKey.size(); ++j)
            entry.eKey[j] = u8(i * 37 + j * 11 + (i >> 2));
        entry.archiveIndex = i % 3;
        entry.archiveOffset = 0x1000 + i * 64;
        entry.encodedSize = 30 + i;
        table.insert(entry);
        keys.push_back(entry.eKey);
    }

    auto files = table.serialize(RootFormat::Mndx);
    REQUIRE(files.size() == 16);
    auto dir = std::filesystem::temp_directory_path() / "whiteout_casc_idx_bucket";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    for (auto& [name, bytes] : files) {
        u8 const bucket = u8(std::stoul(name.substr(0, 2), nullptr, 16));
        CHECK(bytes[10] == bucket);
        u32 dataSize = 0;
        std::memcpy(&dataSize, bytes.data() + 32, 4);
        for (size_t off = 40; off + 18 <= 40 + dataSize; off += 18)
            CHECK(idxBucketOf(std::span<const u8>(bytes.data() + off, 9)) == bucket);
        std::ofstream(dir / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    }

    for (bool lazy : {false, true}) {
        auto loaded =
            lazy ? IndexTable::loadLazyBuckets(dir.string()) : IndexTable::load(dir.string());
        for (auto& k : keys) {
            auto* hit = loaded.find(std::span<const u8>(k.data(), 9));
            REQUIRE(hit != nullptr);
            CHECK(std::memcmp(hit->eKey.data(), k.data(), 9) == 0);
        }
    }
    std::filesystem::remove_all(dir);
}

// The client's layout: span in the header, records, zeros for its journal, no
// footer. reference.bin holds the expected files (see its README).
TEST_CASE("Index serialize writes the client's .idx layout", "[casc][index]") {
    namespace fs = std::filesystem;
    std::ifstream in(fs::path(WHITEOUT_CASC_IDX_FIXTURE_DIR) / "reference.bin", std::ios::binary);
    REQUIRE(in);

    std::vector<std::vector<u8>> expected(16);
    std::vector<IndexEntry> entries;
    IndexTable table;
    for (auto& file : expected) {
        u32 size = 0, prefix = 0;
        in.read(reinterpret_cast<char*>(&size), 4);
        in.read(reinterpret_cast<char*>(&prefix), 4);
        REQUIRE(in);
        file.assign(size, 0);
        in.read(reinterpret_cast<char*>(file.data()), prefix);
        REQUIRE(in);
        for (size_t off = 40; off + 18 <= prefix; off += 18) {
            IndexEntry e;
            std::memcpy(e.eKey.data(), file.data() + off, 9);
            u64 packed = 0;
            for (int i = 9; i < 14; ++i)
                packed = (packed << 8) | file[off + i];
            e.archiveIndex = u32(packed >> 30);
            e.archiveOffset = u32(packed & 0x3FFFFFFF);
            std::memcpy(&e.encodedSize, file.data() + off + 14, 4);
            table.insert(e);
            entries.push_back(e);
        }
    }

    auto files = table.serialize(RootFormat::Mndx);
    REQUIRE(files.size() == 16);
    fs::path const dir = fs::temp_directory_path() / "whiteout_casc_idx_layout";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "data");
    for (size_t b = 0; b < 16; ++b) {
        auto const& [name, bytes] = files[b];
        INFO(name);
        CHECK(bytes.size() == expected[b].size());
        CHECK((bytes == expected[b]));
        std::ofstream(dir / "data" / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    }

    auto const u8dir = dir.u8string();
    std::string const dataDir(u8dir.begin(), u8dir.end());
    for (bool const lazy : {false, true}) {
        CAPTURE(lazy);
        auto loaded = lazy ? IndexTable::loadLazyBuckets(dataDir) : IndexTable::load(dataDir);
        for (auto const& want : entries) {
            auto const* got = loaded.find(std::span<const u8>(want.eKey.data(), 9));
            REQUIRE(got != nullptr);
            CHECK(got->archiveIndex == want.archiveIndex);
            CHECK(got->archiveOffset == want.archiveOffset);
            CHECK(got->encodedSize == want.encodedSize);
        }
        CHECK(loaded.entryCount() == entries.size());
    }
    fs::remove_all(dir, ec);
}

TEST_CASE("Index serialize sizes files by their records", "[casc][index]") {
    // 1818 records end just before 0x8000. One more moves the journal to the next
    // page, and its room no longer fits in the first 64 KiB.
    bool const oneMore = GENERATE(false, true);
    IndexTable table;
    for (u32 i = 0; i < (oneMore ? 1819u : 1818u); ++i) {
        IndexEntry e;
        e.archiveOffset = i * 64;
        e.encodedSize = 64;
        e.eKey[0] = e.eKey[1] = u8(i);
        e.eKey[2] = e.eKey[3] = u8(i >> 8);
        table.insert(e);
    }
    auto files = table.serialize(RootFormat::Mndx);
    REQUIRE(files.size() == 16);
    CHECK(files[0].second.size() == (oneMore ? 0x20000u : 0x10000u));

    // Empty buckets claim one byte of records, which CascLib accepts.
    for (size_t b = 1; b < 16; ++b) {
        auto const& bytes = files[b].second;
        CHECK(bytes.size() == 0x10000);
        u32 length = 0, hash = 0;
        std::memcpy(&length, bytes.data() + 32, 4);
        std::memcpy(&hash, bytes.data() + 36, 4);
        CHECK(length == 1);
        CHECK(hash == 0);
    }
}

// A blob that is only partly on disk is listed several times under one key.
TEST_CASE("Index keeps the largest record of a repeated key", "[casc][index]") {
    namespace fs = std::filesystem;
    fs::path const dir = fs::temp_directory_path() / "whiteout_casc_index_repeated";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "data");

    IndexEntry const full = makeEntry(0x02, 1000, 5000);
    IndexEntry const shorter = makeEntry(0x02, 1000, 3000);
    IndexEntry const inside = makeEntry(0x02, 3000, 1000);
    IndexEntry const before = makeEntry(0x01, 0, 1000);
    IndexEntry const after = makeEntry(0x03, 6000, 700);

    std::vector<IndexEntry> records;
    SECTION("client order") {
        records = {before, full, shorter, inside, after};
    }
    SECTION("reverse order") {
        records = {before, inside, shorter, full, after};
    }
    SECTION("equal sizes keep the first") {
        records = {before, full, makeEntry(0x02, 9000, 5000), after};
    }
    // The first nibble of these keys is 0. The folded rule names other buckets, which have no file.
    writeIdx(dir / "data" / "0000000001.idx", records);

    auto const u8dir = dir.u8string();
    std::string const dataDir(u8dir.begin(), u8dir.end());
    for (bool const lazy : {false, true}) {
        CAPTURE(lazy);
        auto table = lazy ? IndexTable::loadLazyBuckets(dataDir) : IndexTable::load(dataDir);
        for (auto const& want : {before, full, after}) {
            auto const* got = table.find(std::span<const u8>(want.eKey.data(), 9));
            REQUIRE(got != nullptr);
            CHECK(got->archiveOffset == want.archiveOffset);
            CHECK(got->encodedSize == want.encodedSize);
        }
        CHECK(table.entryCount() == 3);
    }

    fs::remove_all(dir, ec);
}
