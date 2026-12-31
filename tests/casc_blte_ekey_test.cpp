// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file casc_blte_ekey_test.cpp
/// @brief MNDX keys cover the BLTE header when present. StorageWritable keeps whole-blob keys.

#include "whiteout/storages/casc/codec/blte.h"
#include "whiteout/storages/casc/tables/config.h"
#include "whiteout/storages/casc/tables/encoding.h"
#include "whiteout/storages/casc/tables/index.h"
#include "whiteout/storages/common/md5.h"

#include <whiteout/storages/casc/storage.h>
#include <whiteout/storages/casc/storage_writable.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;
using storages::common::md5Hash;

namespace fs = std::filesystem;

namespace {

using Key = std::array<u8, 16>;

constexpr size_t kLocalHeaderSize = 30;

std::string hex(const Key& key) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    for (u8 const byte : key) {
        out += kDigits[byte >> 4];
        out += kDigits[byte & 0xF];
    }
    return out;
}

u32 headerSizeOf(std::span<const u8> blob) {
    return u32(blob[4]) << 24 | u32(blob[5]) << 16 | u32(blob[6]) << 8 | u32(blob[7]);
}

/// Incompressible bytes, so that the encoder stores every frame raw.
std::vector<u8> noise(size_t size, u32 seed) {
    std::mt19937 rng(seed);
    std::vector<u8> data(size);
    for (u8& byte : data)
        byte = static_cast<u8>(rng());
    return data;
}

std::vector<u8> readAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct TestDir {
    fs::path path;
    explicit TestDir(const std::string& name) : path(fs::temp_directory_path() / name) {
        clear();
    }
    ~TestDir() {
        clear();
    }
    TestDir(const TestDir&) = delete;
    TestDir& operator=(const TestDir&) = delete;
    void clear() const {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

/// The tables of a saved storage, read from disk.
struct Saved {
    fs::path dataDir;
    BuildConfig config;
    IndexTable index;
    std::map<u32, std::vector<u8>> archives;

    explicit Saved(const fs::path& storage) : dataDir(storage / "Data") {
        for (auto const& entry : fs::recursive_directory_iterator(dataDir / "config")) {
            if (!entry.is_regular_file())
                continue;
            auto const bytes = readAll(entry.path());
            std::string const text(bytes.begin(), bytes.end());
            if (text.find("encoding = ") != std::string::npos)
                config = parseBuildConfig(bytes);
        }
        index = IndexTable::load(dataDir.string());
    }

    /// The blob the index lists under @p eKey, after checking that the key is the
    /// right one for it and that its local header carries the same key.
    std::vector<u8> checkedBlob(const Key& eKey) {
        CAPTURE(hex(eKey));
        const IndexEntry* entry = index.find(std::span<const u8>(eKey).first(9));
        REQUIRE(entry);
        auto& archive = archives[entry->archiveIndex];
        if (archive.empty()) {
            std::string name = std::to_string(entry->archiveIndex);
            name.insert(0, 3 - name.size(), '0');
            archive = readAll(dataDir / "data" / ("data." + name));
        }
        REQUIRE(size_t(entry->archiveOffset) + entry->encodedSize <= archive.size());
        auto const at = archive.begin() + entry->archiveOffset;
        std::vector<u8> const blob(at + kLocalHeaderSize, at + entry->encodedSize);
        CHECK(hex(eKey) == hex(md5Hash(blob)));
        Key reversed = eKey;
        std::reverse(reversed.begin(), reversed.end());
        CHECK(std::equal(reversed.begin(), reversed.end(), at));
        return blob;
    }

    /// The decoded ENCODING table, found the way a reader finds it.
    std::vector<u8> encodingTable() {
        auto decoded = blteDecode(checkedBlob(config.encodingEKey));
        REQUIRE(decoded.success);
        CHECK(hex(md5Hash(decoded.data)) == hex(config.encodingCKey));
        return std::move(decoded.data);
    }
};

/// "BLTE", headerSize 0, one raw frame holding "hello".
std::vector<u8> headerlessBlob() {
    return {'B', 'L', 'T', 'E', 0, 0, 0, 0, 'N', 'h', 'e', 'l', 'l', 'o'};
}

/// The same frame behind a chunk table with one entry, which blteEncode never writes.
std::vector<u8> oneEntryTableBlob() {
    std::vector<u8> blob = {'B', 'L', 'T', 'E', 0, 0, 0, 36, 0x0F, 0, 0, 1, 0, 0, 0, 6, 0, 0, 0, 5};
    Key const frameHash = md5Hash(std::vector<u8>{'N', 'h', 'e', 'l', 'l', 'o'});
    blob.insert(blob.end(), frameHash.begin(), frameHash.end());
    blob.insert(blob.end(), {'N', 'h', 'e', 'l', 'l', 'o'});
    return blob;
}

} // namespace

TEST_CASE("the EKey of a blob without a chunk table covers the whole blob", "[casc][blte_ekey]") {
    CHECK(hex(blteEKey(headerlessBlob())) == "223af2408e96c494a58160e35e2eb5a3");
}

TEST_CASE("the EKey of a blob with a chunk table covers the header only", "[casc][blte_ekey]") {
    SECTION("one entry") {
        auto const blob = oneEntryTableBlob();
        REQUIRE(blteDecode(blob).success);
        CHECK(hex(blteEKey(blob)) == "f3d229d7579f599c4c4c87814d8398a5");
    }
    SECTION("several entries") {
        auto const blob = blteEncode(noise(200000, 1));
        REQUIRE(headerSizeOf(blob) == 12 + 24 * 4);
        CHECK(blteEKey(blob) == md5Hash(std::span<const u8>(blob).first(12 + 24 * 4)));
        CHECK(blteEKey(blob) != md5Hash(blob));
    }
}

TEST_CASE("the EKey of a malformed blob covers the whole blob", "[casc][blte_ekey]") {
    // Exactly sized vectors, so that a sanitizer sees any read past the end.
    for (size_t const size : {0, 4, 7}) {
        auto const full = headerlessBlob();
        std::vector<u8> const blob(full.begin(), full.begin() + size);
        CHECK(blteEKey(blob) == md5Hash(blob));
    }
    auto blob = oneEntryTableBlob();
    blob.resize(35);
    CHECK(blteEKey(blob) == md5Hash(blob));
    blob[4] = blob[5] = blob[6] = blob[7] = 0xFF;
    CHECK(blteEKey(blob) == md5Hash(blob));
}

TEST_CASE("a saved storage keys its files by the entire BLTE blob", "[casc][blte_ekey]") {
    TestDir const dir("whiteout_blte_ekey_files");
    std::map<std::string, std::vector<u8>> const files = {{"small.bin", noise(1000, 2)},
                                                          {"large.bin", noise(200000, 3)}};
    auto writer = StorageWritable::create();
    for (auto const& [name, data] : files)
        REQUIRE(writer.writeFile(name, data));
    REQUIRE(writer.save(dir.path.string()));

    Saved saved(dir.path);
    auto const table = EncodingTable::parse(saved.encodingTable());
    auto storage = Storage::open(dir.path.string());
    REQUIRE(storage);
    for (auto const& [name, data] : files) {
        CAPTURE(name);
        const EncodingEntry* entry = table.findByCKey(md5Hash(data));
        REQUIRE(entry);
        auto const blob = saved.checkedBlob(entry->eKey);
        CHECK((headerSizeOf(blob) != 0) == (data.size() > 0x10000));
        auto const info = storage->fileInfo(name);
        REQUIRE(info);
        CHECK(hex(info->eKey) == hex(entry->eKey));
        CHECK(storage->readFile(name) == data);
    }
}

TEST_CASE("TVFS keeps both encodings of identical content", "[casc][blte_ekey]") {
    TestDir const dir("whiteout_tvfs_same_content");
    std::vector<u8> const content(4096, 42);
    WriteOptions raw;
    raw.compress = false;
    auto writer = StorageWritable::create();
    REQUIRE(writer.writeFile("compressed.bin", content));
    REQUIRE(writer.writeFile("raw.bin", content, raw));
    REQUIRE(writer.save(dir.path.string()));

    Saved saved(dir.path);
    auto const table = EncodingTable::parse(saved.encodingTable());
    std::vector<Key> keys;
    auto const cKey = md5Hash(content);
    for (auto const& entry : table.entries()) {
        if (entry.cKey == cKey) {
            keys.push_back(entry.eKey);
        }
    }
    REQUIRE(keys.size() == 2);
    CHECK(keys.front() != keys.back());
    for (auto const& key : keys) {
        auto const decoded = blteDecode(saved.checkedBlob(key));
        REQUIRE(decoded.success);
        CHECK(decoded.data == content);
    }
}

TEST_CASE("a saved storage keys large manifests by the entire BLTE blob", "[casc][blte_ekey]") {
    // Enough files for ENCODING, and the root or D3 subdirectory, to need several frames.
    constexpr u32 kFiles = 4000;
    CreateOptions opts;
    opts.rootFormat = GENERATE(RootFormat::Tvfs, RootFormat::Diablo3);
    CAPTURE(opts.rootFormat == RootFormat::Diablo3);
    TestDir const dir("whiteout_blte_ekey_manifests");
    auto writer = StorageWritable::create(opts);
    for (u32 i = 0; i < kFiles; ++i)
        REQUIRE(writer.writeFile("file" + std::to_string(i), noise(16, i)));
    REQUIRE(writer.save(dir.path.string()));

    Saved saved(dir.path);
    auto const encoding = saved.encodingTable();
    REQUIRE(encoding.size() > 0x10000);
    REQUIRE(headerSizeOf(saved.checkedBlob(saved.config.encodingEKey)) != 0);
    // Every other blob: the files, the root, the D3 subdirectory and the download manifest.
    auto const table = EncodingTable::parse(encoding);
    size_t chunkedManifests = 0;
    for (auto const& entry : table.entries()) {
        auto const blob = saved.checkedBlob(entry.eKey);
        chunkedManifests += headerSizeOf(blob) != 0;
    }
    CHECK(table.entries().size() > kFiles);
    CHECK(chunkedManifests == 1);

    auto storage = Storage::open(dir.path.string());
    REQUIRE(storage);
    CHECK(storage->readFile("file7") == noise(16, 7));
}

TEST_CASE("the EKey rule matches real blobs", "[casc][blte_ekey]") {
    // A folder of blobs, each in a file named by its EKey.
    const char* const folder = std::getenv("WHITEOUT_BLTE_DIR");
    if (!folder)
        SKIP("WHITEOUT_BLTE_DIR is not set");
    size_t checked = 0, chunked = 0;
    for (auto const& entry : fs::recursive_directory_iterator(folder)) {
        auto const name = entry.path().filename().string();
        if (!entry.is_regular_file() || name.size() != 32)
            continue;
        auto const blob = readAll(entry.path());
        CHECK(hex(blteEKey(blob)) == name);
        ++checked;
        chunked += blob.size() >= 8 && headerSizeOf(blob) != 0;
    }
    WARN(checked << " blobs checked, " << chunked << " with a chunk table");
    CHECK(checked > 0);
}
