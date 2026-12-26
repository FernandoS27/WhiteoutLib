// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_index_test: Validates CASC .idx file parsing against real corpus data.

#include "../src/whiteout/storages/casc/tables/index.h"

#include "../src/whiteout/storages/casc/tables/row_index.h"

#include <catch2/catch_test_macros.hpp>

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

    auto files = table.serialize();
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
