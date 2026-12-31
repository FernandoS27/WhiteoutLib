// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file casc_raw_store_writer_test.cpp
/// @brief RawStoreWriter: the store it writes, what it refuses, and how it fails.
///
/// All data is synthetic. tests/data/casc_raw_store holds a store made by an independent writer
/// (see its README).

#include "whiteout/common/file_sync.h"
#include "whiteout/storages/casc/codec/blte.h"
#include "whiteout/storages/casc/roots/mndx_writer.h"
#include "whiteout/storages/casc/storage/writer.h"
#include "whiteout/storages/casc/tables/encoding.h"
#include "whiteout/storages/casc/tables/index.h"
#include "whiteout/storages/casc/tables/local_idx.h"
#include "whiteout/storages/common/hex.h"
#include "whiteout/storages/common/jenkins.h"
#include "whiteout/storages/common/md5.h"

#include <whiteout/storages/casc/raw_store_writer.h>
#include <whiteout/storages/casc/storage.h>
#include <whiteout/storages/casc/store_verify.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;
using storages::common::hexEncode16;
using storages::common::md5Hash;

namespace fs = std::filesystem;

static_assert(!std::is_copy_constructible_v<RawStoreWriter>);
static_assert(std::is_nothrow_move_constructible_v<RawStoreWriter>);

namespace {

using Key = std::array<u8, 16>;
using Bytes = std::vector<u8>;
using Tree = std::map<std::string, Bytes>;

constexpr u32 kSegmentStart = 480;
constexpr u32 kLocalHeaderSize = 30;

struct Blob {
    Key key{};
    Bytes bytes;
};

struct TestDir {
    fs::path path;
    explicit TestDir(const std::string& name)
        : path(fs::temp_directory_path() / ("whiteout_raw_store_" + name)) {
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
    std::string utf8() const {
        auto const u8 = path.u8string();
        return {u8.begin(), u8.end()};
    }
};

Bytes readAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// Every file below @p root, by its path relative to it.
Tree readTree(const fs::path& root) {
    Tree tree;
    for (auto const& entry : fs::recursive_directory_iterator(root))
        if (entry.is_regular_file())
            tree[entry.path().lexically_relative(root).generic_string()] = readAll(entry.path());
    return tree;
}

void checkSameTree(const Tree& actual, const Tree& expected) {
    for (auto const& [name, bytes] : expected) {
        CAPTURE(name);
        auto const it = actual.find(name);
        REQUIRE(it != actual.end());
        CHECK((it->second == bytes));
    }
    CHECK(actual.size() == expected.size());
}

Bytes toBytes(const std::string& text) {
    return {text.begin(), text.end()};
}

Bytes noise(size_t size, u32 seed) {
    std::mt19937 rng(seed);
    Bytes data(size);
    for (u8& byte : data)
        byte = static_cast<u8>(rng());
    return data;
}

void putBE32(Bytes& out, u32 value) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(static_cast<u8>(value >> shift));
}

u32 readLE32(const u8* p) {
    return u32(p[0]) | u32(p[1]) << 8 | u32(p[2]) << 16 | u32(p[3]) << 24;
}

/// "BLTE" without a chunk table: the EKey covers the whole blob.
Blob plainBlob(size_t size, u32 seed) {
    Blob blob;
    blob.bytes = {'B', 'L', 'T', 'E', 0, 0, 0, 0, 'N'};
    auto const body = noise(size, seed);
    blob.bytes.insert(blob.bytes.end(), body.begin(), body.end());
    blob.key = md5Hash(blob.bytes);
    return blob;
}

/// "BLTE" with a chunk table: the EKey covers the header and the table only.
Blob chunkedBlob(const std::vector<Bytes>& chunks) {
    Blob blob;
    blob.bytes = {'B', 'L', 'T', 'E'};
    putBE32(blob.bytes, u32(12 + 24 * chunks.size()));
    putBE32(blob.bytes, 0x0F000000 | u32(chunks.size()));
    for (auto const& chunk : chunks) {
        putBE32(blob.bytes, u32(chunk.size()));
        putBE32(blob.bytes, u32(chunk.size() - 1));
        auto const hash = md5Hash(chunk);
        blob.bytes.insert(blob.bytes.end(), hash.begin(), hash.end());
    }
    blob.key = md5Hash(blob.bytes);
    for (auto const& chunk : chunks)
        blob.bytes.insert(blob.bytes.end(), chunk.begin(), chunk.end());
    return blob;
}

Bytes rawChunk(size_t size, u32 seed) {
    auto chunk = noise(size, seed);
    chunk.insert(chunk.begin(), u8('N'));
    return chunk;
}

Blob encoded(const Bytes& content, u32 frameSize = 0x10000) {
    BlteEncodeOptions opts;
    opts.frameSize = frameSize;
    Blob blob;
    blob.bytes = blteEncode(content, opts);
    blob.key = blteEKey(blob.bytes);
    return blob;
}

/// A valid archive index with @p pages blocks, as the CDN serves them.
std::pair<std::string, Bytes> makeIndex(u32 seed, u32 pages = 2) {
    Bytes out;
    Bytes lastKeys;
    Bytes hashes;
    for (u32 page = 0; page < pages; ++page) {
        auto block = noise(24 * 5, seed * 100 + page);
        lastKeys.insert(lastKeys.end(), block.end() - 24, block.end() - 8);
        block.resize(4096);
        auto const hash = md5Hash(block);
        hashes.insert(hashes.end(), hash.begin(), hash.begin() + 8);
        out.insert(out.end(), block.begin(), block.end());
    }
    Bytes toc = lastKeys;
    toc.insert(toc.end(), hashes.begin(), hashes.end());
    out.insert(out.end(), toc.begin(), toc.end());

    Bytes fields = {1, 0, 0, 4, 4, 4, 16, 8, u8(5 * pages), 0, 0, 0};
    auto padded = fields;
    padded.resize(fields.size() + 8);
    auto const tocHash = md5Hash(toc);
    auto const footerHash = md5Hash(padded);
    Bytes footer(tocHash.begin(), tocHash.begin() + 8);
    footer.insert(footer.end(), fields.begin(), fields.end());
    footer.insert(footer.end(), footerHash.begin(), footerHash.begin() + 8);
    out.insert(out.end(), footer.begin(), footer.end());
    return {hexEncode16(md5Hash(footer)), out};
}

/// Positions in Metadata::indices of archive-group and patch-archive-group.
constexpr bool isGroupIndex(size_t at) {
    return at == 2 || at == 4;
}

/// Everything besides the blobs that a store needs, and the calls that add it.
struct Metadata {
    std::vector<std::pair<std::string, Bytes>> indices; ///< One per CDN config line below.
    std::string buildKey;
    std::string cdnKey;
    Bytes build;
    Bytes cdn;
    Bytes buildInfo;

    explicit Metadata(const std::string& buildText = "# Build Configuration\n\nroot = 00\n") {
        for (u32 i = 0; i < 7; ++i)
            indices.push_back(makeIndex(i + 1));
        auto const& at = indices;
        cdn = toBytes("# CDN Configuration\n\narchives = " + at[0].first + " " + at[1].first +
                      "\narchives-index-size = 1 2\narchive-group = " + at[2].first +
                      "\npatch-archives = " + at[3].first + "\npatch-archives-index-size = 3" +
                      "\npatch-archive-group = " + at[4].first + "\nfile-index = " + at[5].first +
                      "\nfile-index-size = 4\npatch-file-index = " + at[6].first +
                      "\npatch-file-index-size = 5\n");
        build = toBytes(buildText);
        buildKey = hexEncode16(md5Hash(build));
        cdnKey = hexEncode16(md5Hash(cdn));
        buildInfo = toBytes("Branch!STRING:0|Active!DEC:1|Build Key!HEX:16|CDN Key!HEX:16|"
                            "Version!STRING:0|Product!STRING:0\nus|1|" +
                            buildKey + "|" + cdnKey + "|1.0|test\n");
    }

    void addTo(RawStoreWriter& writer) const {
        REQUIRE(writer.addConfig(buildKey, build));
        REQUIRE(writer.addConfig(cdnKey, cdn));
        for (auto const& [key, bytes] : indices)
            REQUIRE(writer.addArchiveIndex(key, bytes));
    }
};

/// Small blobs, some of them chunked, that fill all 16 buckets.
std::vector<Blob> manyBlobs() {
    std::vector<Blob> blobs;
    for (u32 i = 0; i < 160; ++i)
        blobs.push_back(i % 4 ? plainBlob(20 + i, i)
                              : chunkedBlob({rawChunk(30, i), rawChunk(1 + i, 1000 + i)}));
    std::array<u32, 16> counts{};
    for (auto const& blob : blobs)
        ++counts[idxBucketOf(blob.key)];
    REQUIRE(std::find(counts.begin(), counts.end(), 0u) == counts.end());
    return blobs;
}

RawStoreOptions smallSegments(u32 size = 4096) {
    RawStoreOptions opts;
    opts.segmentSize = size;
    return opts;
}

RawStoreWriter mustCreate(const TestDir& dir, const RawStoreOptions& opts = smallSegments()) {
    auto writer = RawStoreWriter::create(dir.utf8(), opts);
    REQUIRE(writer);
    return std::move(*writer);
}

void addAll(RawStoreWriter& writer, const std::vector<Blob>& blobs) {
    for (auto const& blob : blobs) {
        INFO(writer.detail());
        REQUIRE(writer.addBlob(blob.key, blob.bytes));
    }
}

void checkRefused(const RawStoreWriter& writer, bool result, RawStoreError expected) {
    INFO(writer.detail());
    CHECK_FALSE(result);
    CHECK(writer.error() == expected);
    CHECK_FALSE(writer.detail().empty());
}

bool hasIdxOrBuildInfo(const fs::path& root) {
    auto const tree = readTree(root);
    return std::any_of(tree.begin(), tree.end(), [](auto const& file) {
        return file.first.ends_with(".idx") || file.first == ".build.info";
    });
}

/// The reference store: file bytes by path (see the fixture's README).
Tree loadReference() {
    auto const packed = readAll(fs::path(WHITEOUT_CASC_RAW_STORE_FIXTURE_DIR) / "reference.bin");
    Tree tree;
    for (size_t pos = 0; pos < packed.size();) {
        REQUIRE(pos + 10 <= packed.size());
        size_t const nameSize = packed[pos] | packed[pos + 1] << 8;
        size_t const fileSize = readLE32(&packed[pos + 2]);
        size_t const prefix = readLE32(&packed[pos + 6]);
        pos += 10;
        REQUIRE(pos + nameSize + prefix <= packed.size());
        auto const at = packed.begin() + std::ptrdiff_t(pos);
        std::string const name(at, at + std::ptrdiff_t(nameSize));
        Bytes file(at + std::ptrdiff_t(nameSize), at + std::ptrdiff_t(nameSize + prefix));
        file.resize(fileSize);
        tree[name] = std::move(file);
        pos += nameSize + prefix;
    }
    return tree;
}

/// The blobs of a store in segment order, read from the local headers.
std::vector<Blob> blobsOf(const Tree& tree) {
    std::vector<Blob> blobs;
    for (auto const& [name, file] : tree) {
        if (!name.starts_with("SC2Data/data/data."))
            continue;
        for (size_t pos = kSegmentStart; pos < file.size();) {
            REQUIRE(pos + kLocalHeaderSize <= file.size());
            size_t const size = readLE32(&file[pos + 16]);
            REQUIRE(size > kLocalHeaderSize);
            REQUIRE(pos + size <= file.size());
            Blob blob;
            std::reverse_copy(&file[pos], &file[pos] + 16, blob.key.begin());
            blob.bytes.assign(&file[pos] + kLocalHeaderSize, &file[pos] + size);
            blobs.push_back(std::move(blob));
            pos += size;
        }
    }
    return blobs;
}

} // namespace

TEST_CASE("RawStoreWriter matches the reference writer byte for byte", "[casc][raw_store]") {
    auto const expected = loadReference();
    auto const blobs = blobsOf(expected);
    REQUIRE(blobs.size() == 96);

    TestDir dir("reference");
    auto writer = mustCreate(dir);
    size_t notBlte = 0;
    for (auto const& blob : blobs) {
        bool const isBlte = std::memcmp(blob.bytes.data(), "BLTE", 4) == 0;
        notBlte += !isBlte;
        bool const added =
            isBlte ? writer.addBlob(blob.key, blob.bytes) : writer.addRawBlob(blob.key, blob.bytes);
        INFO(writer.detail());
        REQUIRE(added);
    }
    CHECK(notBlte == 1);
    for (auto const& [name, bytes] : expected) {
        auto const leaf = fs::path(name).filename();
        INFO(name << ": " << writer.detail());
        if (name.starts_with("SC2Data/config/"))
            REQUIRE(writer.addConfig(leaf.string(), bytes));
        else if (name.starts_with("SC2Data/indices/"))
            REQUIRE(writer.addArchiveIndex(leaf.stem().string(), bytes));
    }
    bool const finished = writer.finish(expected.at(".build.info"));
    INFO(writer.detail());
    REQUIRE(finished);
    CHECK(writer.error() == RawStoreError::None);
    CHECK(writer.detail().empty());

    checkSameTree(readTree(dir.path), expected);
}

TEST_CASE("Storage opens a RawStoreWriter store and reads every blob back", "[casc][raw_store]") {
    std::map<std::string, Bytes> files;
    std::vector<Blob> blobs;
    EncodingTable encoding;
    MndxBuildInput rootInput;
    rootInput.packages = {"mods/test.sc2mod"};
    auto addContent = [&](const Bytes& content, u32 frameSize) {
        auto blob = encoded(content, frameSize);
        EncodingEntry entry;
        entry.cKey = md5Hash(content);
        entry.eKey = blob.key;
        entry.fileSize = content.size();
        encoding.insert(entry, "z");
        blobs.push_back(std::move(blob));
        return entry.cKey;
    };

    for (u32 i = 0; i < 120; ++i) {
        std::string const name = "data/file" + std::to_string(i) + ".bin";
        auto const content = noise(100 + 13 * i, i);
        MndxBuildFile file;
        file.path = name;
        MndxBuildFile::Record record;
        record.size = u32(content.size());
        record.cKey = addContent(content, 512);
        file.records.push_back(record);
        rootInput.files.push_back(file);
        rootInput.fullNames.push_back("mods/test.sc2mod/" + name);
        files["mods/test.sc2mod/" + name] = content;
    }
    CHECK(std::any_of(blobs.begin(), blobs.end(), [](const Blob& blob) {
        return blteParseFrameLayout(blob.bytes).frames.size() > 1;
    }));

    Bytes root;
    REQUIRE(buildMndxRoot(rootInput, root));
    auto const rootKey = addContent(root, 0x10000);
    auto const table = encoding.serialize();
    blobs.push_back(encoded(table));
    Metadata const meta("# Build Configuration\n\nroot = " + hexEncode16(rootKey) +
                        "\nencoding = " + hexEncode16(md5Hash(table)) + " " +
                        hexEncode16(blobs.back().key) +
                        "\nencoding-size = " + std::to_string(table.size()) + " " +
                        std::to_string(blobs.back().bytes.size()) + "\n");

    TestDir dir("open");
    {
        auto writer = mustCreate(dir, smallSegments(0x8000));
        addAll(writer, blobs);
        meta.addTo(writer);
        bool const finished = writer.finish(meta.buildInfo);
        INFO(writer.detail());
        REQUIRE(finished);
    }
    CHECK(fs::exists(dir.path / "SC2Data/data/data.001"));

    std::string error;
    auto storage = Storage::open(dir.utf8(), &error);
    INFO(error);
    REQUIRE(storage);
    for (auto const& [name, content] : files) {
        CAPTURE(name);
        auto const read = storage->readFile(name);
        REQUIRE(read);
        CHECK((*read == content));
    }
}

TEST_CASE("RawStoreWriter::create wants a missing or empty root", "[casc][raw_store]") {
    TestDir dir("create");
    SECTION("missing, with a missing parent") {
        auto const nested = dir.utf8() + "/a/b";
        CHECK(RawStoreWriter::create(nested));
        CHECK(fs::is_directory(dir.path / "a/b/SC2Data"));
    }
    SECTION("empty") {
        fs::create_directories(dir.path);
        CHECK(RawStoreWriter::create(dir.utf8()));
    }
    SECTION("holding something") {
        fs::create_directories(dir.path / "other");
        CHECK_FALSE(RawStoreWriter::create(dir.utf8()));
        CHECK_FALSE(fs::exists(dir.path / "SC2Data"));
    }
    SECTION("a file") {
        std::ofstream(dir.path) << "x";
        CHECK_FALSE(RawStoreWriter::create(dir.utf8()));
    }
    SECTION("bad options") {
        RawStoreOptions other;
        other.rootFormat = RootFormat::Tvfs;
        CHECK_FALSE(RawStoreWriter::create(dir.utf8(), other));
        CHECK_FALSE(RawStoreWriter::create(""));
        CHECK_FALSE(RawStoreWriter::create(dir.utf8(), smallSegments(0)));
        CHECK_FALSE(RawStoreWriter::create(dir.utf8(), smallSegments(kSegmentStart + 30)));
        CHECK_FALSE(RawStoreWriter::create(dir.utf8(), smallSegments(0x40000001)));
        for (const char* folder : {"", ".", "..", "a/b", "a\\b", "c:"}) {
            RawStoreOptions opts;
            opts.dataFolder = folder;
            CHECK_FALSE(RawStoreWriter::create(dir.utf8(), opts));
        }
        CHECK_FALSE(fs::exists(dir.path));
    }
}

TEST_CASE("RawStoreWriter handles UTF-8 roots and another data folder", "[casc][raw_store]") {
    TestDir dir("utf8");
    auto const root = dir.utf8() + "/\xC5\xBC\xE6\x97\xA5";
    auto opts = smallSegments();
    opts.dataFolder = "Data";
    auto writer = RawStoreWriter::create(root, opts);
    REQUIRE(writer);
    Metadata const meta;
    addAll(*writer, manyBlobs());
    meta.addTo(*writer);
    REQUIRE(writer->finish(meta.buildInfo));
    fs::path const path = dir.path / fs::path(u8"\u017C\u65E5");
    CHECK(fs::exists(path / ".build.info"));
    CHECK(fs::exists(path / "Data/data/data.000"));
    CHECK(fs::exists(path / "Data/data/0f00000001.idx"));
}

TEST_CASE("RawStoreWriter keeps to its root when the working directory changes",
          "[casc][raw_store]") {
    TestDir dir("relative");
    fs::create_directories(dir.path / "first");
    fs::create_directories(dir.path / "second");
    struct RestoreDirectory {
        fs::path path = fs::current_path();
        ~RestoreDirectory() {
            std::error_code ec;
            fs::current_path(path, ec);
        }
    } const restore;

    Metadata const meta;
    fs::current_path(dir.path / "first");
    auto writer = RawStoreWriter::create("store", smallSegments());
    REQUIRE(writer);
    fs::current_path(dir.path / "second");
    addAll(*writer, manyBlobs());
    meta.addTo(*writer);
    REQUIRE(writer->finish(meta.buildInfo));
    CHECK(fs::exists(dir.path / "first/store/.build.info"));
    CHECK(fs::is_empty(dir.path / "second"));
}

TEST_CASE("RawStoreWriter refuses damaged blobs and writes nothing of them", "[casc][raw_store]") {
    TestDir dir("refuse");
    TestDir cleanDir("refuse_clean");
    auto const blobs = manyBlobs();
    Metadata const meta;
    auto writer = mustCreate(dir);
    REQUIRE(writer.addBlob(blobs[0].key, blobs[0].bytes));

    auto const chunked = chunkedBlob({rawChunk(100, 1), rawChunk(80, 2)});
    auto const plain = plainBlob(100, 3);
    auto refuse = [&](const Key& key, const Bytes& bytes) {
        checkRefused(writer, writer.addBlob(key, bytes), RawStoreError::DamagedData);
        CHECK(writer.detail().find(hexEncode16(key)) != std::string::npos);
    };
    auto changed = [](Bytes bytes, size_t at) {
        bytes[at] ^= 1;
        return bytes;
    };

    // Wrong key; a changed byte in the body, the table and the magic.
    refuse(plain.key, chunked.bytes);
    refuse(plain.key, changed(plain.bytes, 50));
    refuse(chunked.key, changed(chunked.bytes, chunked.bytes.size() - 1));
    refuse(chunked.key, changed(chunked.bytes, 70));
    refuse(chunked.key, changed(chunked.bytes, 30));
    refuse(chunked.key, changed(chunked.bytes, 0));
    // Every truncation, and a trailing byte. The key only covers the header, so for most of these
    // it still matches.
    for (size_t size = 0; size < chunked.bytes.size(); ++size)
        REQUIRE_FALSE(writer.addBlob(chunked.key, std::span<const u8>(chunked.bytes).first(size)));
    auto longer = chunked.bytes;
    longer.push_back(0);
    refuse(chunked.key, longer);
    // Tables that lie about themselves, under the key of their own bytes.
    for (auto const& [at, value] :
         {std::pair<size_t, u8>{12, 0xFF}, {9, 0xFF}, {7, 61}, {4, 0x7F}}) {
        auto forged = chunked.bytes;
        forged[at] = value;
        refuse(blteEKey(forged), forged);
    }
    refuse(md5Hash(Bytes{}), {});
    Bytes const notBlte = noise(64, 9);
    refuse(md5Hash(notBlte), notBlte);

    // The same writer takes the good copies, and nothing of the refused ones is in the store.
    addAll(writer, {blobs.begin() + 1, blobs.end()});
    REQUIRE(writer.addBlob(chunked.key, chunked.bytes));
    meta.addTo(writer);
    REQUIRE(writer.finish(meta.buildInfo));

    auto clean = mustCreate(cleanDir);
    addAll(clean, blobs);
    REQUIRE(clean.addBlob(chunked.key, chunked.bytes));
    meta.addTo(clean);
    REQUIRE(clean.finish(meta.buildInfo));
    checkSameTree(readTree(dir.path), readTree(cleanDir.path));
}

TEST_CASE("RawStoreWriter does not decode", "[casc][raw_store]") {
    TestDir dir("encrypted");
    auto writer = mustCreate(dir);
    auto secret = noise(60, 5);
    secret[0] = 'E'; // Encrypted under a key nobody has.
    auto const blob = chunkedBlob({rawChunk(40, 6), secret});
    CHECK(writer.addBlob(blob.key, blob.bytes));
}

TEST_CASE("RawStoreWriter refuses wrong calls", "[casc][raw_store]") {
    TestDir dir("calls");
    auto writer = mustCreate(dir);
    auto const blob = plainBlob(100, 1);
    auto const other = plainBlob(100, 2);
    REQUIRE(writer.addBlob(blob.key, blob.bytes));

    SECTION("a key it already has") {
        checkRefused(writer, writer.addBlob(blob.key, blob.bytes), RawStoreError::BadInput);
        checkRefused(writer, writer.addRawBlob(blob.key, noise(20, 1)), RawStoreError::BadInput);
        // The .idx keeps nine bytes of a key, so two keys that share them cannot both be found.
        auto almost = blob.key;
        almost[9] ^= 1;
        checkRefused(writer, writer.addRawBlob(almost, noise(20, 1)), RawStoreError::BadInput);
        CHECK(writer.detail().find("first nine bytes") != std::string::npos);
    }
    SECTION("a key whose index slot is taken") {
        // IndexTable folds byte 8 into byte 0, so these two different keys share a slot.
        Key first{};
        Key second{};
        first[0] = 1;
        second[8] = 1;
        auto const raw = noise(20, 1);
        REQUIRE(writer.addRawBlob(first, raw));
        checkRefused(writer, writer.addRawBlob(second, raw), RawStoreError::BadInput);
        CHECK(writer.detail().find("slot") != std::string::npos);
        {
            auto const drop = std::move(writer);
        }
        CHECK(blobsOf(readTree(dir.path)).size() == 2);
    }
    SECTION("no bytes") {
        checkRefused(writer, writer.addRawBlob(other.key, {}), RawStoreError::BadInput);
        CHECK(writer.addRawBlob(other.key, noise(20, 1)));
    }
    SECTION("a key of the wrong length") {
        checkRefused(writer, writer.addBlob(std::span<const u8>(other.key).first(9), other.bytes),
                     RawStoreError::BadInput);
        checkRefused(writer, writer.addBlob({}, other.bytes), RawStoreError::BadInput);
    }
    SECTION("a blob larger than a segment") {
        // "BLTE", headerSize and mode are nine bytes.
        size_t const most = 4096 - kSegmentStart - kLocalHeaderSize - 9;
        auto const large = plainBlob(most + 1, 3);
        auto const fits = plainBlob(most, 4);
        checkRefused(writer, writer.addBlob(large.key, large.bytes), RawStoreError::BadInput);
        CHECK(writer.addBlob(fits.key, fits.bytes));
        CHECK(writer.addBlob(other.key, other.bytes));
        {
            auto const drop = std::move(writer);
        }
        CHECK(fs::file_size(dir.path / "SC2Data/data/data.001") == 4096);
        CHECK(fs::exists(dir.path / "SC2Data/data/data.002"));
    }
    SECTION("BLTE as raw bytes") {
        checkRefused(writer, writer.addRawBlob(other.key, other.bytes), RawStoreError::BadInput);
    }
    SECTION("a moved-from writer") {
        auto const target = std::move(writer);
        CHECK(target.error() == RawStoreError::None);
        CHECK_FALSE(writer.addBlob(other.key, other.bytes)); // NOLINT(bugprone-use-after-move)
        CHECK(writer.error() == RawStoreError::BadInput);
    }
}

TEST_CASE("RawStoreWriter stops at 256 segments", "[casc][raw_store]") {
    TestDir dir("segments");
    // Room for exactly one of these blobs per segment.
    auto writer = mustCreate(dir, smallSegments(kSegmentStart + kLocalHeaderSize + 109));
    for (u32 i = 0; i < 256; ++i) {
        auto const blob = plainBlob(100, i);
        REQUIRE(writer.addBlob(blob.key, blob.bytes));
    }
    auto const extra = plainBlob(100, 256);
    checkRefused(writer, writer.addBlob(extra.key, extra.bytes), RawStoreError::BadInput);
    CHECK(fs::exists(dir.path / "SC2Data/data/data.255"));
    CHECK_FALSE(fs::exists(dir.path / "SC2Data/data/data.256"));
}

TEST_CASE("RawStoreWriter checks configs and archive indices", "[casc][raw_store]") {
    TestDir dir("metadata");
    auto writer = mustCreate(dir);
    auto const config = toBytes("# Build Configuration\n");
    auto const key = hexEncode16(md5Hash(config));
    checkRefused(writer, writer.addConfig(std::string(32, '0'), config),
                 RawStoreError::DamagedData);
    for (std::string const& bad :
         {std::string(), std::string("../../x"), key + "0", std::string(31, 'a') + "g"}) {
        checkRefused(writer, writer.addConfig(bad, config), RawStoreError::BadInput);
        checkRefused(writer, writer.addArchiveIndex(bad, config), RawStoreError::BadInput);
    }

    auto const [name, index] = makeIndex(1, 3);
    checkRefused(writer, writer.addArchiveIndex(std::string(32, '0'), index),
                 RawStoreError::DamagedData);
    // First block, last key and block hash behind the blocks, each part of the footer.
    for (size_t const at : {size_t(5), size_t(4096 * 3 + 2), size_t(4096 * 3 + 50),
                            index.size() - 28, index.size() - 17, index.size() - 1}) {
        CAPTURE(at);
        auto damaged = index;
        damaged[at] ^= 1;
        checkRefused(writer, writer.addArchiveIndex(name, damaged), RawStoreError::DamagedData);
    }
    checkRefused(writer, writer.addArchiveIndex(name, {}), RawStoreError::DamagedData);
    checkRefused(writer, writer.addArchiveIndex(name, std::span<const u8>(index).subspan(4096)),
                 RawStoreError::DamagedData);
    CHECK(readTree(dir.path).empty());

    // Adding a file twice is harmless: its name fixes its content. Names are case-insensitive.
    auto upper = key;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](char c) { return c >= 'a' && c <= 'f' ? char(c - 'a' + 'A') : c; });
    CHECK(writer.addConfig(upper, config));
    CHECK(writer.addConfig(key, config));
    CHECK(writer.addArchiveIndex(name, index));
    CHECK(writer.addArchiveIndex(name, index));
    auto const tree = readTree(dir.path);
    CHECK(tree.size() == 2);
    CHECK((tree.at("SC2Data/config/" + key.substr(0, 2) + "/" + key.substr(2, 2) + "/" + key) ==
           config));
    CHECK((tree.at("SC2Data/indices/" + name + ".index") == index));
}

TEST_CASE("RawStoreWriter::finish names what is missing and can be called again",
          "[casc][raw_store]") {
    TestDir dir("missing");
    auto const blobs = manyBlobs();
    Metadata const meta;
    auto writer = mustCreate(dir);
    auto missing = [&](const std::string& item) {
        checkRefused(writer, writer.finish(meta.buildInfo), RawStoreError::MissingPiece);
        INFO(writer.detail());
        CHECK(writer.detail().find(item) != std::string::npos);
        CHECK_FALSE(hasIdxOrBuildInfo(dir.path));
    };

    missing("bucket:00");
    CHECK(writer.detail().find("bucket:0f") != std::string::npos);
    std::vector<Blob> held;
    for (auto const& blob : blobs) {
        if (idxBucketOf(blob.key) == 11)
            held.push_back(blob);
        else
            REQUIRE(writer.addBlob(blob.key, blob.bytes));
    }
    missing("bucket:0b");
    CHECK(writer.detail().find("bucket:0a") == std::string::npos);
    addAll(writer, held);

    missing("config:" + meta.buildKey);
    REQUIRE(writer.addConfig(meta.buildKey, meta.build));
    missing("config:" + meta.cdnKey);
    CHECK(writer.detail() == "config:" + meta.cdnKey);
    REQUIRE(writer.addConfig(meta.cdnKey, meta.cdn));
    for (size_t i = 0; i < meta.indices.size(); ++i) {
        if (isGroupIndex(i))
            continue;
        auto const& [key, bytes] = meta.indices[i];
        missing("index:" + key);
        CHECK(writer.detail().find(meta.indices[2].first) == std::string::npos);
        CHECK(writer.detail().find(meta.indices[4].first) == std::string::npos);
        REQUIRE(writer.addArchiveIndex(key, bytes));
    }

    SECTION("a .build.info that names no build") {
        for (std::string const& text :
             {std::string(), std::string("Build Key!HEX:16|CDN Key!HEX:16\n"),
              std::string("Build Key!HEX:16|CDN Key!HEX:16\n|\n"),
              std::string("Build Key!HEX:16|CDN Key!HEX:16\n") + meta.buildKey + "|1234\n",
              std::string("Build Key!HEX:16\n") + meta.buildKey + "\n"}) {
            CAPTURE(text);
            checkRefused(writer, writer.finish(toBytes(text)), RawStoreError::BadInput);
        }
        CHECK_FALSE(hasIdxOrBuildInfo(dir.path));
    }
    SECTION("a second row whose configs are not there") {
        auto twoRows = meta.buildInfo;
        auto const row =
            toBytes("eu|0|" + std::string(32, 'a') + "|" + meta.cdnKey + "|1.0|test\n");
        twoRows.insert(twoRows.end(), row.begin(), row.end());
        checkRefused(writer, writer.finish(twoRows), RawStoreError::MissingPiece);
        CHECK(writer.detail() == "config:" + std::string(32, 'a'));
    }

    REQUIRE(writer.finish(meta.buildInfo));
    CHECK(writer.error() == RawStoreError::None);
    CHECK((readAll(dir.path / ".build.info") == meta.buildInfo));

    // A finished store takes nothing more.
    auto const extra = plainBlob(50, 777);
    auto const before = readTree(dir.path);
    checkRefused(writer, writer.addBlob(extra.key, extra.bytes), RawStoreError::BadInput);
    checkRefused(writer, writer.addConfig(meta.buildKey, meta.build), RawStoreError::BadInput);
    checkRefused(writer, writer.finish(meta.buildInfo), RawStoreError::BadInput);
    checkSameTree(readTree(dir.path), before);
}

TEST_CASE("RawStoreWriter::finish does not need the group indices", "[casc][raw_store]") {
    TestDir dir("groups");
    Metadata const meta;
    auto writer = mustCreate(dir);
    addAll(writer, manyBlobs());
    REQUIRE(writer.addConfig(meta.buildKey, meta.build));
    REQUIRE(writer.addConfig(meta.cdnKey, meta.cdn));
    for (size_t i = 0; i < meta.indices.size(); ++i) {
        if (!isGroupIndex(i))
            REQUIRE(writer.addArchiveIndex(meta.indices[i].first, meta.indices[i].second));
    }
    bool const finished = writer.finish(meta.buildInfo);
    INFO(writer.detail());
    CHECK(finished);
}

TEST_CASE("flush_file and flush_directory report what they cannot flush", "[casc][raw_store]") {
    using whiteout::common::flush_directory;
    using whiteout::common::flush_file;
    TestDir dir("sync");
    fs::create_directories(dir.path);
    std::ofstream(dir.path / "file") << "x";

    CHECK(flush_file(dir.utf8() + "/file"));
    CHECK_FALSE(flush_file(dir.utf8() + "/missing"));
    CHECK(flush_directory(dir.utf8()));
    CHECK((readAll(dir.path / "file") == Bytes{'x'}));
#ifndef _WIN32 // flush_directory() does nothing there.
    CHECK_FALSE(flush_directory(dir.utf8() + "/missing"));
    CHECK_FALSE(flush_directory(dir.utf8() + "/file"));
#endif
}

TEST_CASE("Dropping a RawStoreWriter keeps the blobs it took", "[casc][raw_store]") {
    TestDir dir("drop");
    auto const blobs = manyBlobs();
    {
        auto writer = mustCreate(dir);
        addAll(writer, blobs);
    }
    CHECK_FALSE(hasIdxOrBuildInfo(dir.path));
    auto const kept = blobsOf(readTree(dir.path));
    REQUIRE(kept.size() == blobs.size());
    for (size_t i = 0; i < kept.size(); ++i)
        CHECK((kept[i].key == blobs[i].key && kept[i].bytes == blobs[i].bytes));
}

namespace {

fs::path segmentFile(const TestDir& dir, u32 number) {
    std::string const digits = std::to_string(number);
    return dir.path / "SC2Data/data" / ("data." + std::string(3 - digits.size(), '0') + digits);
}

u32 segmentCount(const TestDir& dir) {
    u32 count = 0;
    while (fs::exists(segmentFile(dir, count)))
        ++count;
    return count;
}

void writeAll(const fs::path& path, const Bytes& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    REQUIRE(out.good());
}

void flipByte(const fs::path& path, size_t at) {
    auto bytes = readAll(path);
    REQUIRE(at < bytes.size());
    bytes[at] ^= 1;
    writeAll(path, bytes);
}

/// The folder a writer leaves that took @p blobs and was not finished.
void leaveUnfinished(const TestDir& dir, const std::vector<Blob>& blobs) {
    dir.clear();
    auto writer = mustCreate(dir);
    addAll(writer, blobs);
}

/// The store a writer makes of @p blobs without a stop.
Tree finishedStore(const std::vector<Blob>& blobs, const Metadata& meta) {
    // Several tests call this, and ctest runs them at the same time.
    TestDir dir("uninterrupted_" + std::to_string(std::random_device{}()));
    auto writer = mustCreate(dir);
    addAll(writer, blobs);
    meta.addTo(writer);
    REQUIRE(writer.finish(meta.buildInfo));
    return readTree(dir.path);
}

/// Resume, check that exactly the first blobs are there, add the others and finish.
/// @return How many there were.
size_t resumeAndFinish(const TestDir& dir, const std::vector<Blob>& blobs, const Metadata& meta,
                       RawResumeDamage onDamage = RawResumeDamage::Refuse) {
    auto why = RawResumeError::BadInput;
    auto writer = RawStoreWriter::resume(dir.utf8(), smallSegments(), onDamage, &why);
    CHECK(why == RawResumeError::None);
    REQUIRE(writer);
    auto const has = [&](const Blob& blob) { return writer->hasBlob(blob.key); };
    auto const missing = std::find_if_not(blobs.begin(), blobs.end(), has);
    CHECK(std::none_of(missing, blobs.end(), has));
    addAll(*writer, {missing, blobs.end()});
    meta.addTo(*writer);
    INFO(writer->detail());
    REQUIRE(writer->finish(meta.buildInfo));
    return size_t(missing - blobs.begin());
}

/// That resume() gives no writer, for the reason @p expected, and changes nothing.
void checkNotResumed(const TestDir& dir, RawResumeError expected,
                     const RawStoreOptions& opts = smallSegments()) {
    auto const before = readTree(dir.path);
    auto why = RawResumeError::None;
    CHECK_FALSE(RawStoreWriter::resume(dir.utf8(), opts, RawResumeDamage::Refuse, &why));
    CHECK(why == expected);
    checkSameTree(readTree(dir.path), before);
}

} // namespace

TEST_CASE("RawStoreWriter::resume gives the store of an uninterrupted run", "[casc][raw_store]") {
    TestDir dir("resume");
    Metadata const meta;
    auto const blobs = manyBlobs();
    auto const expected = finishedStore(blobs, meta);

    leaveUnfinished(dir, blobs);
    u32 const segments = segmentCount(dir);
    REQUIRE(segments >= 3);

    SECTION("after the last blob") {
        CHECK(resumeAndFinish(dir, blobs, meta) == blobs.size());
        checkSameTree(readTree(dir.path), expected);
    }
    SECTION("after a cut anywhere") {
        // Within the reserved start, a local header, a blob, and at the edges between them.
        for (u32 const last : {0u, 1u, segments - 1}) {
            for (size_t const size : {0, 100, 479, 480, 481, 509, 510, 511, 530, 700, 1111}) {
                CAPTURE(last, size);
                leaveUnfinished(dir, blobs);
                for (u32 i = last + 1; i < segments; ++i)
                    fs::remove(segmentFile(dir, i));
                if (fs::file_size(segmentFile(dir, last)) < size)
                    continue; // The last segment is short.
                fs::resize_file(segmentFile(dir, last), size);
                auto const kept = blobsOf([&] {
                    auto tree = readTree(dir.path);
                    // Only whole segments: what is left of the cut one is checked by the result.
                    tree.erase("SC2Data/data/" + segmentFile(dir, last).filename().string());
                    return tree;
                }());
                CHECK(resumeAndFinish(dir, blobs, meta) >= kept.size());
                checkSameTree(readTree(dir.path), expected);
            }
        }
    }
    SECTION("before the first blob") {
        leaveUnfinished(dir, {});
        CHECK(resumeAndFinish(dir, blobs, meta) == 0);
        checkSameTree(readTree(dir.path), expected);
    }
    SECTION("twice in a row") {
        for (u32 i = 2; i < segments; ++i)
            fs::remove(segmentFile(dir, i));
        fs::resize_file(segmentFile(dir, 1), 600);
        for (int i = 0; i < 2; ++i) {
            auto writer = RawStoreWriter::resume(dir.utf8(), smallSegments());
            REQUIRE(writer);
            auto const next = std::find_if_not(blobs.begin(), blobs.end(), [&](auto const& blob) {
                return writer->hasBlob(blob.key);
            });
            REQUIRE(next != blobs.end());
            REQUIRE(writer->addBlob(next->key, next->bytes));
        }
        resumeAndFinish(dir, blobs, meta);
        checkSameTree(readTree(dir.path), expected);
    }
    SECTION("with configs and indices of the first run") {
        {
            auto writer = RawStoreWriter::resume(dir.utf8(), smallSegments());
            REQUIRE(writer);
            meta.addTo(*writer);
        }
        CHECK(resumeAndFinish(dir, blobs, meta) == blobs.size());
        checkSameTree(readTree(dir.path), expected);
    }
}

TEST_CASE("RawStoreWriter::resume finds a damaged blob", "[casc][raw_store]") {
    TestDir dir("resume_damage");
    Metadata const meta;
    auto const blobs = manyBlobs(); // The first has a chunk table.
    auto const expected = finishedStore(blobs, meta);
    leaveUnfinished(dir, blobs);

    // Damaged in a completed segment or in the last one.
    bool const completed = GENERATE(true, false);
    if (!completed) {
        for (u32 i = segmentCount(dir) - 1; i > 0; --i)
            fs::remove(segmentFile(dir, i));
    }
    size_t const second = kSegmentStart + kLocalHeaderSize + blobs[0].bytes.size();
    auto const [what, at, kept] = GENERATE_COPY(table<std::string, size_t, size_t>({
        {"key", second, 1},
        {"size", second + 18, 1},
        {"checksums of the local header", second + 29, 1},
        {"content", second + kLocalHeaderSize + 12, 1},
        {"chunk, which the EKey does not cover", second - 1, 0},
    }));
    CAPTURE(completed, what);
    flipByte(segmentFile(dir, 0), at);

    if (completed)
        checkNotResumed(dir, RawResumeError::Damaged);
    CHECK(resumeAndFinish(dir, blobs, meta,
                          completed ? RawResumeDamage::Drop : RawResumeDamage::Refuse) == kept);
    checkSameTree(readTree(dir.path), expected);
}

TEST_CASE("RawStoreWriter::resume takes up a finish() that was cut off", "[casc][raw_store]") {
    TestDir dir("resume_finish");
    Metadata const meta;
    auto blobs = manyBlobs();
    auto const raw = noise(40, 5);
    Key const rawKey = md5Hash(raw);
    Tree expected;
    {
        auto writer = mustCreate(dir);
        addAll(writer, blobs);
        REQUIRE(writer.addRawBlob(rawKey, raw)); // In the last segment, which is complete too.
        meta.addTo(writer);
        REQUIRE(writer.finish(meta.buildInfo));
        expected = readTree(dir.path);
    }
    fs::rename(dir.path / ".build.info", dir.path / ".build.info.tmp");
    auto const data = dir.path / "SC2Data/data";

    SECTION("before the rename") {}
    SECTION("within the .idx files") {
        fs::resize_file(data / "0700000001.idx", 100);
        for (char const digit : std::string("89abcdef"))
            fs::remove(data / (std::string("0") + digit + "00000001.idx"));
    }
    SECTION("before the first .idx file") {
        for (char const digit : std::string("0123456789abcdef"))
            fs::remove(data / (std::string("0") + digit + "00000001.idx"));
        fs::resize_file(dir.path / ".build.info.tmp", 3);
    }
    SECTION("and the last segment is damaged") {
        flipByte(segmentFile(dir, segmentCount(dir) - 1), kSegmentStart + 40);
        checkNotResumed(dir, RawResumeError::Damaged);
        return;
    }
    SECTION("but not a store the client has used") {
        SECTION("with a newer .idx") {
            writeAll(data / "0000000002.idx", toBytes("x"));
        }
        SECTION("with its shmem") {
            writeAll(data / "shmem", {});
        }
        SECTION("with its local headers") {
            flipByte(segmentFile(dir, 1), 7);
        }
        checkNotResumed(dir, RawResumeError::NotUnfinished);
        return;
    }
    {
        auto writer = RawStoreWriter::resume(dir.utf8(), smallSegments());
        REQUIRE(writer);
        CHECK(writer->hasBlob(rawKey));
        CHECK(std::all_of(blobs.begin(), blobs.end(),
                          [&](auto const& blob) { return writer->hasBlob(blob.key); }));
        CHECK_FALSE(hasIdxOrBuildInfo(dir.path));
        CHECK_FALSE(fs::exists(dir.path / ".build.info.tmp"));
        meta.addTo(*writer);
        REQUIRE(writer->finish(meta.buildInfo));
    }
    checkSameTree(readTree(dir.path), expected);
}

TEST_CASE("RawStoreWriter::resume keeps raw blobs of closed segments only", "[casc][raw_store]") {
    TestDir dir("resume_raw");
    auto const raw = noise(200, 5);
    Key const key = md5Hash(raw);
    auto const before = plainBlob(100, 1);
    auto const after = plainBlob(100, 2);
    bool const closed = GENERATE(false, true);
    CAPTURE(closed);
    {
        auto writer = mustCreate(dir);
        REQUIRE(writer.addBlob(before.key, before.bytes));
        REQUIRE(writer.addRawBlob(key, raw));
        REQUIRE(writer.addBlob(after.key, after.bytes));
        auto const large = plainBlob(3500, 3); // Goes into the next segment.
        if (closed)
            REQUIRE(writer.addBlob(large.key, large.bytes));
    }
    auto writer = RawStoreWriter::resume(dir.utf8(), smallSegments());
    REQUIRE(writer);
    CHECK(writer->hasBlob(before.key));
    CHECK(writer->hasBlob(key) == closed);
    CHECK(writer->hasBlob(after.key) == closed);
}

TEST_CASE("RawStoreWriter::resume refuses other folders and leaves them alone",
          "[casc][raw_store]") {
    TestDir dir("resume_refuse");
    leaveUnfinished(dir, manyBlobs());
    // Damage that resume() would cut off if it took the folder.
    fs::resize_file(segmentFile(dir, segmentCount(dir) - 1), 600);
    auto const data = dir.path / "SC2Data/data";
    auto opts = smallSegments();
    auto expected = RawResumeError::NotUnfinished;

    SECTION("a finished store") {
        writeAll(dir.path / ".build.info", toBytes("x"));
        expected = RawResumeError::Finished;
    }
    SECTION("an .idx file that no finish() announced") {
        writeAll(data / "0000000001.idx", toBytes("x"));
    }
    SECTION("the client's shmem") {
        writeAll(data / "shmem", {});
    }
    SECTION("a folder in place of a segment") {
        fs::create_directory(data / "data.999");
    }
    SECTION("a missing segment") {
        fs::remove(segmentFile(dir, 1));
    }
    SECTION("a segment with local headers of the client") {
        flipByte(segmentFile(dir, 1), 7);
    }
    SECTION("such a segment behind a damaged one") {
        flipByte(segmentFile(dir, 0), kSegmentStart);
        flipByte(segmentFile(dir, 2), 7);
    }
    SECTION("a segment larger than the option") {
        opts.segmentSize = 2048;
    }
    SECTION("a non-MNDX root") {
        opts.rootFormat = RootFormat::Wow;
        expected = RawResumeError::BadInput;
    }
    SECTION("an option out of range") {
        opts.segmentSize = 0x40000001;
        expected = RawResumeError::BadInput;
    }
    SECTION("another data folder") {
        opts.dataFolder = "Data";
    }
#ifdef __linux__
    SECTION("a segment that is a link") {
        auto const target = dir.path / "elsewhere";
        fs::rename(segmentFile(dir, 1), target);
        fs::create_symlink(target, segmentFile(dir, 1));
    }
    SECTION("a segment that cannot be read") {
        auto const before = readTree(dir.path);
        auto const path = segmentFile(dir, 1);
        fs::permissions(path, fs::perms::none);
        bool const readable = std::ifstream(path).good();
        auto why = RawResumeError::None;
        bool const resumed =
            RawStoreWriter::resume(dir.utf8(), opts, RawResumeDamage::Drop, &why).has_value();
        fs::permissions(path, fs::perms::owner_all);
        if (readable)
            SKIP("permissions do not apply to this user");
        CHECK_FALSE(resumed);
        CHECK(why == RawResumeError::Inaccessible);
        checkSameTree(readTree(dir.path), before);
        return;
    }
#endif
    checkNotResumed(dir, expected, opts);
}

TEST_CASE("RawStoreWriter::resume wants an existing store folder", "[casc][raw_store]") {
    TestDir dir("resume_missing");
    auto why = RawResumeError::None;
    CHECK_FALSE(RawStoreWriter::resume(dir.utf8(), {}, RawResumeDamage::Refuse, &why));
    CHECK(why == RawResumeError::NotUnfinished);
    CHECK_FALSE(RawStoreWriter::resume("", {}, RawResumeDamage::Refuse, &why));
    CHECK(why == RawResumeError::BadInput);
    CHECK_FALSE(fs::exists(dir.path));
    // Files next to the store's folder are fine.
    leaveUnfinished(dir, {});
    writeAll(dir.path / "StarCraft II.exe", toBytes("x"));
    CHECK(RawStoreWriter::resume(dir.utf8()));
}

TEST_CASE("RawStoreWriter::hasBlob wants the whole key", "[casc][raw_store]") {
    TestDir dir("has_blob");
    auto writer = mustCreate(dir);
    auto const blob = plainBlob(50, 1);
    CHECK_FALSE(writer.hasBlob(blob.key));
    REQUIRE(writer.addBlob(blob.key, blob.bytes));
    CHECK(writer.hasBlob(blob.key));
    auto other = blob.key;
    other[15] ^= 1;
    CHECK_FALSE(writer.hasBlob(other));
    CHECK_FALSE(writer.hasBlob(std::span<const u8>(blob.key).first(9)));
}

TEST_CASE("RawStoreWriter::hasBlob knows keys whose short hashes are equal", "[casc][raw_store]") {
    TestDir dir("has_blob_hash");
    auto writer = mustCreate(dir);
    // keyHash64 folds byte 8 into byte 7, the index into another one.
    std::array<u8, 16> first{1, 2, 3, 4, 5, 6, 7, 9, 0, 1};
    std::array<u8, 16> second{1, 2, 3, 4, 5, 6, 7, 0, 9, 1};
    std::vector<u8> const bytes{'r', 'a', 'w', '!', '!'};
    REQUIRE(writer.addRawBlob(first, bytes));
    REQUIRE(writer.addRawBlob(second, bytes));
    CHECK(writer.hasBlob(first));
    CHECK(writer.hasBlob(second));
}

#ifdef __linux__
// /dev/full accepts an open and fails every write with ENOSPC, like a disk that is full.
TEST_CASE("RawStoreWriter reports a failed write and stops", "[casc][raw_store]") {
    if (!fs::exists("/dev/full"))
        SKIP("no /dev/full");
    TestDir dir("full");
    Metadata const meta;
    auto const extra = plainBlob(50, 777);
    auto fill = [&](const std::string& name) { fs::create_symlink("/dev/full", dir.path / name); };
    auto checkStopped = [&](RawStoreWriter& writer, bool result) {
        checkRefused(writer, result, RawStoreError::WriteFailed);
        checkRefused(writer, writer.addBlob(extra.key, extra.bytes), RawStoreError::WriteFailed);
        checkRefused(writer, writer.addRawBlob(extra.key, noise(9, 1)), RawStoreError::WriteFailed);
        checkRefused(writer, writer.addConfig(meta.buildKey, meta.build),
                     RawStoreError::WriteFailed);
        checkRefused(writer, writer.addArchiveIndex(meta.indices[0].first, meta.indices[0].second),
                     RawStoreError::WriteFailed);
        checkRefused(writer, writer.finish(meta.buildInfo), RawStoreError::WriteFailed);
        CHECK_FALSE(fs::exists(dir.path / ".build.info"));
    };

    SECTION("in a large blob, at once") {
        auto writer = mustCreate(dir, RawStoreOptions{});
        fill("SC2Data/data/data.000");
        auto const large = plainBlob(5 << 20, 1);
        checkStopped(writer, writer.addBlob(large.key, large.bytes));
    }
    SECTION("in small blobs, at the segment change") {
        auto writer = mustCreate(dir);
        fill("SC2Data/data/data.000");
        auto const first = plainBlob(3000, 1);
        auto const second = plainBlob(3000, 2);
        REQUIRE(writer.addBlob(first.key, first.bytes));
        checkStopped(writer, writer.addBlob(second.key, second.bytes));
    }
    SECTION("a segment that cannot be opened") {
        auto writer = mustCreate(dir);
        fs::create_directories(dir.path / "SC2Data/data/data.000");
        checkStopped(writer, writer.addBlob(extra.key, extra.bytes));
    }
    SECTION("in a config") {
        auto writer = mustCreate(dir);
        auto const& key = meta.buildKey;
        auto const folder = "SC2Data/config/" + key.substr(0, 2) + "/" + key.substr(2, 2);
        fs::create_directories(dir.path / folder);
        fill(folder + "/" + key);
        checkStopped(writer, writer.addConfig(key, meta.build));
    }
    SECTION("in finish()") {
        auto writer = mustCreate(dir, smallSegments(0x100000));
        std::string const target = GENERATE("SC2Data/data/data.000", "SC2Data/data/0000000001.idx",
                                            "SC2Data/data/0f00000001.idx", ".build.info.tmp");
        CAPTURE(target);
        fill(target);
        addAll(writer, manyBlobs());
        meta.addTo(writer);
        checkStopped(writer, writer.finish(meta.buildInfo));
    }
}

TEST_CASE("RawStoreWriter works below a folder that cannot be read", "[casc][raw_store]") {
    TestDir dir("unreadable");
    Metadata const meta;
    fs::create_directories(dir.path);
    fs::permissions(dir.path, fs::perms::owner_write | fs::perms::owner_exec);
    auto writer = RawStoreWriter::create(dir.utf8() + "/new/store");
    bool finished = false;
    if (writer) {
        addAll(*writer, manyBlobs());
        meta.addTo(*writer);
        finished = writer->finish(meta.buildInfo);
    }
    fs::permissions(dir.path, fs::perms::owner_all); // So that it can be removed.
    CHECK(finished);
}

TEST_CASE("RawStoreWriter::resume takes up a finish() that failed", "[casc][raw_store]") {
    if (!fs::exists("/dev/full"))
        SKIP("no /dev/full");
    TestDir dir("full_resume");
    Metadata const meta;
    auto const blobs = manyBlobs();
    auto const target = dir.path / "SC2Data/data/0700000001.idx";
    {
        auto writer = mustCreate(dir);
        fs::create_symlink("/dev/full", target);
        addAll(writer, blobs);
        meta.addTo(writer);
        checkRefused(writer, writer.finish(meta.buildInfo), RawStoreError::WriteFailed);
    }
    CHECK(fs::exists(dir.path / "SC2Data/data/0000000001.idx"));
    CHECK(readAll(dir.path / ".build.info.tmp") == meta.buildInfo);
    fs::remove(target);
    CHECK(resumeAndFinish(dir, blobs, meta) == blobs.size());
    checkSameTree(readTree(dir.path), finishedStore(blobs, meta));
}

// /dev/null takes every write and fails fsync() with EINVAL: a flush that fails.
TEST_CASE("RawStoreWriter reports a failed flush and stops", "[casc][raw_store]") {
    TestDir dir("flush");
    Metadata const meta;
    auto fill = [&](const std::string& name) { fs::create_symlink("/dev/null", dir.path / name); };
    auto checkStopped = [&](RawStoreWriter& writer, bool result) {
        checkRefused(writer, result, RawStoreError::WriteFailed);
        checkRefused(writer, writer.finish(meta.buildInfo), RawStoreError::WriteFailed);
        CHECK_FALSE(fs::exists(dir.path / ".build.info"));
    };

    SECTION("of a segment, when it is closed") {
        auto writer = mustCreate(dir);
        fill("SC2Data/data/data.000");
        auto const first = plainBlob(3000, 1);
        auto const second = plainBlob(3000, 2);
        REQUIRE(writer.addBlob(first.key, first.bytes));
        checkStopped(writer, writer.addBlob(second.key, second.bytes));
    }
    SECTION("of a config") {
        auto writer = mustCreate(dir);
        auto const& key = meta.buildKey;
        auto const folder = "SC2Data/config/" + key.substr(0, 2) + "/" + key.substr(2, 2);
        fs::create_directories(dir.path / folder);
        fill(folder + "/" + key);
        checkStopped(writer, writer.addConfig(key, meta.build));
    }
    SECTION("in finish()") {
        auto writer = mustCreate(dir, smallSegments(0x100000));
        std::string const target =
            GENERATE("SC2Data/data/data.000", "SC2Data/data/0000000001.idx", ".build.info.tmp");
        CAPTURE(target);
        fill(target);
        addAll(writer, manyBlobs());
        meta.addTo(writer);
        checkStopped(writer, writer.finish(meta.buildInfo));
    }
}
#endif

// ---- append() ----

namespace {

using SlotType = LocalIdxSlotType;

/// A finished store of the first build, and the blobs and metadata that lead to the second.
struct Update {
    TestDir dir;
    std::vector<Blob> old;
    std::vector<Blob> added;
    Metadata first;
    Metadata second{"# Build Configuration\n\nroot = 01\n"};
    Tree before;

    explicit Update(const std::string& name) : dir("append_" + name) {
        old = manyBlobs();
        for (u32 i = 0; i < 12; ++i)
            added.push_back(i % 3 ? plainBlob(700 + i, 5000 + i)
                                  : chunkedBlob({rawChunk(400, 6000 + i), rawChunk(300, i)}));
        auto writer = mustCreate(dir);
        addAll(writer, old);
        first.addTo(writer);
        REQUIRE(writer.finish(first.buildInfo));
        before = readTree(dir.path);
    }

    void write(const std::string& name, const Bytes& bytes) const {
        fs::create_directories((dir.path / name).parent_path());
        writeAll(dir.path / name, bytes);
    }

    void restore(const Tree& tree) const {
        dir.clear();
        for (auto const& [name, bytes] : tree)
            write(name, bytes);
    }

    RawStoreWriter append(const RawStoreOptions& opts = smallSegments()) const {
        auto why = RawAppendError::BadInput;
        auto writer = RawStoreWriter::append(dir.utf8(), opts, &why);
        CHECK(why == RawAppendError::None);
        REQUIRE(writer);
        return std::move(*writer);
    }

    /// Add what is missing of the second build and finish.
    /// @return How many blobs of `added` were there already.
    size_t appendAndFinish() const {
        auto writer = append();
        for (auto const& blob : old)
            REQUIRE(writer.hasBlob(blob.key));
        size_t held = 0;
        for (auto const& blob : added) {
            if (writer.hasBlob(blob.key)) {
                ++held;
                continue;
            }
            INFO(writer.detail());
            REQUIRE(writer.addBlob(blob.key, blob.bytes));
        }
        REQUIRE(writer.addConfig(second.buildKey, second.build));
        bool const finished = writer.finish(second.buildInfo);
        INFO(writer.detail());
        REQUIRE(finished);
        return held;
    }

    /// Append gives no writer, for the reason @p expected, and changes nothing.
    void checkRefusal(RawAppendError expected,
                      const RawStoreOptions& opts = smallSegments()) const {
        auto const tree = readTree(dir.path);
        auto why = RawAppendError::None;
        CHECK_FALSE(RawStoreWriter::append(dir.utf8(), opts, &why));
        CHECK(why == expected);
        checkSameTree(readTree(dir.path), tree);
    }

    void checkVerifies() const {
        auto const report = verifyStore(dir.utf8());
        for (auto const& problem : report.problems)
            UNSCOPED_INFO(problem.file << ": " << problem.text);
        CHECK(report.ok());
    }

    /// The store passes, holds every blob where its index says, and still has its old files.
    void checkComplete(const Tree& earlier) const {
        checkVerifies();
        auto const tree = readTree(dir.path);
        CHECK((tree.at(".build.info") == second.buildInfo));
        for (auto const& [name, bytes] : earlier) {
            if (name == ".build.info" || name == "SC2Data/data/shmem")
                continue;
            CAPTURE(name);
            REQUIRE(tree.contains(name));
            CHECK((tree.at(name) == bytes));
        }
        auto const index = IndexTable::load(dir.utf8() + "/SC2Data");
        for (auto const* blobs : {&old, &added}) {
            for (auto const& blob : *blobs) {
                const IndexEntry* entry = index.find(std::span<const u8>(blob.key).first(9));
                REQUIRE(entry);
                auto const& data = tree.at(
                    "SC2Data/data/" + segmentFile(dir, entry->archiveIndex).filename().string());
                REQUIRE(entry->archiveOffset + kLocalHeaderSize + blob.bytes.size() <= data.size());
                CHECK(std::equal(blob.bytes.begin(), blob.bytes.end(),
                                 data.begin() + entry->archiveOffset + kLocalHeaderSize));
            }
        }
    }

    /// The newest .idx file of a bucket.
    fs::path idx(u32 bucket) const {
        u32 generation = 1;
        while (fs::exists(dir.path / "SC2Data/data" / localIdxName(bucket, generation + 1)))
            ++generation;
        return dir.path / "SC2Data/data" / localIdxName(bucket, generation);
    }
};

LocalIdxSlot slotOf(SlotType type, const Key& key, u64 position = 0, u32 size = 0) {
    LocalIdxSlot slot;
    std::copy_n(key.begin(), slot.key.size(), slot.key.begin());
    slot.archive = u32(position >> 30);
    slot.offset = u32(position & 0x3FFFFFFF);
    slot.size = size;
    slot.type = u8(type);
    return slot;
}

/// Write journal slots behind those that are there, as the client does.
void plantSlots(const fs::path& path, const std::vector<LocalIdxSlot>& slots) {
    auto file = readAll(path);
    size_t const journal = (0x28 + readLE32(&file[0x20]) + 0xFFF) & ~size_t{0xFFF};
    size_t number = 0;
    auto at = [&] { return &file[journal + number / 21 * 512 + number % 21 * 24]; };
    while (readLE32(at()) != 0)
        ++number;
    for (auto const& slot : slots) {
        u8* p = at();
        ++number;
        std::copy(slot.key.begin(), slot.key.end(), p + 4);
        for (int b = 0; b < 5; ++b)
            p[13 + b] = u8(slot.position() >> (8 * (4 - b)));
        for (int b = 0; b < 4; ++b)
            p[18 + b] = u8(slot.size >> (8 * b));
        p[22] = slot.type;
        u32 hash = 0;
        u32 other = 0;
        storages::common::jenkinsHashlittle2(p + 4, 19, hash, other);
        hash |= 0x80000000;
        for (int b = 0; b < 4; ++b)
            p[b] = u8(hash >> (8 * b));
    }
    writeAll(path, file);
}

LocalIdx readIdx(const fs::path& path) {
    auto const file = readAll(path);
    auto const digits = path.filename().string().substr(0, 2);
    auto idx = parseLocalIdx(file, u32(std::stoul(digits, nullptr, 16)));
    REQUIRE(idx.problems.empty());
    return idx;
}

LocalIdxRecord recordOf(const Update& store, const Blob& blob) {
    for (auto const& record : readIdx(store.idx(idxBucketOf(blob.key))).records)
        if (std::equal(record.key.begin(), record.key.end(), blob.key.begin()))
            return record;
    FAIL("no record");
    return {};
}

} // namespace

TEST_CASE("RawStoreWriter::append brings a store to another build", "[casc][raw_store]") {
    Update const store("update");
    store.write("SC2Data/data/shmem", noise(100, 1));
    u32 const oldSegments = segmentCount(store.dir);
    {
        auto writer = store.append();
        CHECK_FALSE(fs::exists(store.dir.path / "SC2Data/data/shmem"));
        auto const& known = store.old[3];
        checkRefused(writer, writer.addBlob(known.key, known.bytes), RawStoreError::BadInput);
        CHECK(writer.detail().find("first nine bytes") != std::string::npos);
    }
    CHECK(store.appendAndFinish() == 0);
    store.checkComplete(store.before);
    CHECK(segmentCount(store.dir) > oldSegments + 1);

    // Only buckets that got a blob have a new generation.
    std::array<bool, 16> touched{};
    for (auto const& blob : store.added)
        touched[idxBucketOf(blob.key)] = true;
    REQUIRE(std::find(touched.begin(), touched.end(), false) != touched.end());
    auto const tree = readTree(store.dir.path);
    for (u32 bucket = 0; bucket < 16; ++bucket)
        CHECK(tree.contains("SC2Data/data/" + localIdxName(bucket, 2)) == touched[bucket]);
    size_t added = 1; // The build config.
    for (bool const isTouched : touched)
        added += isTouched;
    CHECK(tree.size() == store.before.size() + added + segmentCount(store.dir) - oldSegments);

    // And once more.
    auto const extra = plainBlob(40, 9999);
    auto writer = store.append();
    REQUIRE(writer.addBlob(extra.key, extra.bytes));
    REQUIRE(writer.finish(store.second.buildInfo));
    store.checkComplete(tree);
    auto again = store.append();
    CHECK(again.hasBlob(extra.key));
}

TEST_CASE("RawStoreWriter::append can go on after a stop anywhere", "[casc][raw_store]") {
    Update const store("stop");
    store.appendAndFinish();
    auto const after = readTree(store.dir.path);

    // The new files in the order in which they are written.
    std::vector<std::string> segments;
    std::vector<std::string> idxFiles;
    for (auto const& [name, bytes] : after) {
        if (store.before.contains(name))
            continue;
        if (name.ends_with(".idx"))
            idxFiles.push_back(name);
        else if (name.starts_with("SC2Data/data/"))
            segments.push_back(name);
    }
    REQUIRE(segments.size() >= 2);
    REQUIRE(idxFiles.size() >= 2);

    SECTION("in a data file") {
        for (size_t i = 0; i < segments.size(); ++i) {
            auto const& whole = after.at(segments[i]);
            for (size_t const size : {size_t(0), size_t(479), size_t(480), size_t(500), size_t(511),
                                      whole.size() / 2, whole.size() - 1, whole.size()}) {
                CAPTURE(i, size);
                auto tree = store.before;
                for (size_t k = 0; k < i; ++k)
                    tree[segments[k]] = after.at(segments[k]);
                tree[segments[i]] = {whole.begin(), whole.begin() + std::ptrdiff_t(size)};
                store.restore(tree);
                store.checkVerifies(); // The old build is still good.
                store.appendAndFinish();
                checkSameTree(readTree(store.dir.path), after);
            }
        }
    }
    SECTION("between the .idx files") {
        for (size_t count = 0; count <= idxFiles.size(); ++count) {
            CAPTURE(count);
            auto tree = store.before;
            for (auto const& name : segments)
                tree[name] = after.at(name);
            for (size_t k = 0; k < count; ++k)
                tree[idxFiles[k]] = after.at(idxFiles[k]);
            if (count < idxFiles.size())
                tree[idxFiles[count] + ".tmp"] = Bytes(100, 7);
            store.restore(tree);
            store.checkVerifies();
            size_t const held = store.appendAndFinish();
            store.checkComplete(store.before);
            if (count == 0 || count == idxFiles.size()) {
                CHECK(held == store.added.size());
                checkSameTree(readTree(store.dir.path), after);
            } else {
                CHECK(held < store.added.size());
                CHECK(held > 0);
            }
        }
    }
}

TEST_CASE("RawStoreWriter::append looks at left-over data files", "[casc][raw_store]") {
    Update const store("leftover");
    u32 const next = segmentCount(store.dir);
    auto const file = "SC2Data/data/" + segmentFile(store.dir, next).filename().string();
    auto const later = "SC2Data/data/" + segmentFile(store.dir, next + 1).filename().string();

    SECTION("the client has written to it") {
        auto bytes = Bytes(600);
        bytes[200] = 1;
        store.write(file, bytes);
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("the client has written to a later one") {
        store.write(file, Bytes(480));
        store.write(later, noise(480, 1));
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("a number is missing") {
        store.write(later, Bytes(480));
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("a blob the store has by now, before a new one") {
        // The client may have fetched it between the two runs.
        TestDir other("append_leftover_blobs");
        std::vector<Blob> const blobs = {store.old[5], store.added[0]};
        leaveUnfinished(other, blobs);
        auto bytes = readAll(segmentFile(other, 0));
        for (size_t pos = kSegmentStart; pos < bytes.size();) {
            u32 const size = readLE32(&bytes[pos + 16]);
            Key key{};
            std::reverse_copy(&bytes[pos], &bytes[pos] + 16, key.begin());
            auto const header = makeLocalEntryHeader(key, size - kLocalHeaderSize, next, u32(pos));
            std::copy(header.begin(), header.end(), bytes.begin() + std::ptrdiff_t(pos));
            pos += size;
        }
        store.write(file, bytes);
        CHECK(store.appendAndFinish() == 1);
        store.checkComplete(store.before);
        // Its record is still the only one: the copy in the left-over file is dead weight.
        auto const& twice = store.old[5];
        auto const records = readIdx(store.idx(idxBucketOf(twice.key))).records;
        CHECK(std::count_if(records.begin(), records.end(), [&](const LocalIdxRecord& record) {
                  return std::equal(record.key.begin(), record.key.end(), twice.key.begin());
              }) == 1);
        auto const grown = readAll(store.dir.path / file);
        REQUIRE(grown.size() > bytes.size());
        CHECK(std::equal(bytes.begin(), bytes.end(), grown.begin()));
    }
}

TEST_CASE("RawStoreWriter::append refuses a store it cannot extend", "[casc][raw_store]") {
    Update const store("refuse");
    std::string const data = "SC2Data/data/";
    auto const slot = [&](u8 type) {
        auto made = slotOf(SlotType::Complete, store.added[0].key, 1000, 50);
        made.type = type;
        return made;
    };

    SECTION("bad arguments") {
        auto why = RawAppendError::None;
        CHECK_FALSE(RawStoreWriter::append("", {}, &why));
        CHECK(why == RawAppendError::BadInput);
        store.checkRefusal(RawAppendError::BadInput, smallSegments(100));
        RawStoreOptions other;
        other.rootFormat = RootFormat::Diablo4;
        store.checkRefusal(RawAppendError::BadInput, other);
    }
    SECTION("no folder") {
        store.dir.clear();
        auto why = RawAppendError::None;
        CHECK_FALSE(RawStoreWriter::append(store.dir.utf8(), {}, &why));
        CHECK(why == RawAppendError::NotFinished);
        CHECK_FALSE(RawStoreWriter::append(store.dir.utf8()));
    }
    SECTION("no .build.info") {
        fs::remove(store.dir.path / ".build.info");
        store.checkRefusal(RawAppendError::NotFinished);
    }
    SECTION("no data folder") {
        fs::remove_all(store.dir.path / "SC2Data/data");
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("a missing bucket") {
        fs::remove(store.idx(3));
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("damaged entries") {
        flipByte(store.idx(3), 0x28);
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("a damaged newest generation") {
        store.write(data + localIdxName(3, 2), Bytes(0x10000));
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("a temporary file the client stops at") {
        store.write(data + "0300000002._idx", Bytes(0x10000));
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("the client's repair marker") {
        store.write(data + "CASCRepair.mrk", {});
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("a missing data file") {
        fs::remove(segmentFile(store.dir, 1));
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("a data file without its start") {
        fs::resize_file(segmentFile(store.dir, 1), 479);
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("a journal that names a missing data file") {
        auto made = slot(1);
        made.archive = segmentCount(store.dir);
        plantSlots(store.idx(3), {made});
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("a damaged journal slot") {
        plantSlots(store.idx(3), {slot(1)});
        flipByte(store.idx(3), 0x1000 + 8);
        store.checkRefusal(RawAppendError::Damaged);
    }
    SECTION("unknown journal slots") {
        u8 const type = GENERATE(0, 4, 5, 8, 255);
        plantSlots(store.idx(3), {slot(type)});
        store.checkRefusal(RawAppendError::Unsupported);
    }
}

TEST_CASE("RawStoreWriter::append reads the client's journal", "[casc][raw_store]") {
    Update const store("journal");
    auto const& known = store.old[0];
    auto const& fresh = store.added[1];
    auto const place = recordOf(store, known);
    // Any place will do for a blob that is not there: append() does not read it.
    u64 const start = u64{1} << 30 | 600;
    auto const plant = [&](const Blob& blob, const std::vector<LocalIdxSlot>& slots) {
        plantSlots(store.idx(idxBucketOf(blob.key)), slots);
    };
    auto const checkBlocked = [&](const Blob& blob) {
        auto writer = store.append();
        CHECK_FALSE(writer.hasBlob(blob.key));
        checkRefused(writer, writer.addBlob(blob.key, blob.bytes), RawStoreError::KeyBlocked);
        checkRefused(writer, writer.addRawBlob(blob.key, noise(9, 1)), RawStoreError::KeyBlocked);
        CHECK(writer.addBlob(store.added[2].key, store.added[2].bytes));
    };
    auto const checkHeld = [&](const Blob& blob) {
        auto writer = store.append();
        CHECK(writer.hasBlob(blob.key));
        checkRefused(writer, writer.addBlob(blob.key, blob.bytes), RawStoreError::BadInput);
    };
    using enum LocalIdxSlotType;

    SECTION("a new blob") {
        plant(fresh, {slotOf(Complete, fresh.key, start, 100)});
        checkHeld(fresh);
    }
    SECTION("a blob made whole by its spans, in any order") {
        plant(fresh,
              {slotOf(Allocated, fresh.key, start, 100), slotOf(Present, fresh.key, start, 40),
               slotOf(Present, fresh.key, start + 70, 30),
               slotOf(Present, fresh.key, start + 40, 30)});
        checkHeld(fresh);
    }
    SECTION("nothing of it there") {
        plant(fresh, {slotOf(Allocated, fresh.key, start, 100)});
        checkBlocked(fresh);
    }
    SECTION("a span missing") {
        plant(fresh,
              {slotOf(Allocated, fresh.key, start, 100), slotOf(Present, fresh.key, start, 40),
               slotOf(Present, fresh.key, start + 41, 59)});
        checkBlocked(fresh);
    }
    SECTION("a span taken away again") {
        plant(fresh,
              {slotOf(Complete, fresh.key, start, 100), slotOf(Absent, fresh.key, start + 50, 1)});
        checkBlocked(fresh);
    }
    SECTION("a span taken away and put back") {
        plant(fresh,
              {slotOf(Complete, fresh.key, start, 100), slotOf(Absent, fresh.key, start + 50, 10),
               slotOf(Present, fresh.key, start + 45, 20)});
        checkHeld(fresh);
    }
    SECTION("a span of an old blob taken away") {
        plant(known, {slotOf(Absent, known.key, place.position() + 30, 5)});
        checkBlocked(known);
    }
    SECTION("a removed blob") {
        plant(known, {slotOf(Removed, known.key)});
        checkBlocked(known);
    }
    SECTION("removed and fetched again by the client") {
        plant(known, {slotOf(Removed, known.key), slotOf(Complete, known.key, start, 100)});
        checkHeld(known);
    }
    SECTION("a blob with room, and nothing of it there") {
        // The client lists the room, then an empty record at position 0.
        auto const path = store.idx(idxBucketOf(known.key));
        auto records = readIdx(path).records;
        auto nothing = place;
        nothing.archive = nothing.offset = nothing.size = 0;
        records.push_back(nothing);
        writeAll(path, makeLocalIdx(RootFormat::Mndx, idxBucketOf(known.key), records));
        checkBlocked(known);
        plant(known, {slotOf(Present, known.key, place.position(), place.size)});
        checkHeld(known);
    }
    SECTION("a blob whose records say it is held in part") {
        auto const path = store.idx(idxBucketOf(known.key));
        auto records = readIdx(path).records;
        auto prefix = place;
        prefix.size = 40;
        records.push_back(prefix);
        writeAll(path, makeLocalIdx(RootFormat::Mndx, idxBucketOf(known.key), records));
        checkBlocked(known);
        prefix.offset += 40;
        prefix.size = place.size - 40;
        records.push_back(prefix);
        writeAll(path, makeLocalIdx(RootFormat::Mndx, idxBucketOf(known.key), records));
        checkHeld(known);
    }
}

TEST_CASE("RawStoreWriter::append carries the journal over", "[casc][raw_store]") {
    Update const store("carry");
    // 24 slots, so that there is a second page.
    u32 const bucket = 5;
    std::vector<LocalIdxSlot> slots;
    for (u32 i = 0; i < 24; ++i)
        slots.push_back(slotOf(SlotType::Complete, md5Hash(noise(8, 7000 + i)), 2000 + i, 40));
    plantSlots(store.idx(bucket), slots);
    auto const old = readIdx(store.idx(bucket));
    REQUIRE(old.slots.size() == 24);
    CHECK(old.journal.size() == 1024);

    // The records grow past 4 KiB, which moves the journal.
    auto writer = store.append();
    std::mt19937 rng(1);
    for (u32 added = 0; added < 230;) {
        Key key{};
        for (u8& byte : key)
            byte = u8(rng());
        if (idxBucketOf(key) != bucket)
            continue;
        REQUIRE(writer.addRawBlob(key, noise(10, added)));
        ++added;
    }
    REQUIRE(writer.finish(store.first.buildInfo));

    auto const path = store.idx(bucket);
    CHECK(path.filename() == localIdxName(bucket, 2));
    CHECK(fs::file_size(path) == 0x10000);
    auto const now = readIdx(path);
    CHECK(now.records.size() == old.records.size() + 230);
    CHECK((now.journal == old.journal));
}

TEST_CASE("RawStoreWriter::append uses the configs and indices that are there",
          "[casc][raw_store]") {
    Update const store("metadata");
    auto const index = "SC2Data/indices/" + store.first.indices[0].first + ".index";
    auto const& key = store.first.cdnKey;
    auto const cdn = "SC2Data/config/" + key.substr(0, 2) + "/" + key.substr(2, 2) + "/" + key;
    auto const missing = [&](RawStoreWriter& writer, const std::string& item) {
        checkRefused(writer, writer.finish(store.second.buildInfo), RawStoreError::MissingPiece);
        CHECK(writer.detail() == item);
        CHECK((readAll(store.dir.path / ".build.info") == store.first.buildInfo));
    };

    SECTION("nothing added at all") {
        auto writer = store.append();
        REQUIRE(writer.finish(store.first.buildInfo));
        checkSameTree(readTree(store.dir.path), store.before);
    }
    SECTION("the new config missing") {
        auto writer = store.append();
        missing(writer, "config:" + store.second.buildKey);
        REQUIRE(writer.addConfig(store.second.buildKey, store.second.build));
        REQUIRE(writer.finish(store.second.buildInfo));
        store.checkVerifies();
    }
    SECTION("damaged ones are written anew") {
        flipByte(store.dir.path / index, 7);
        flipByte(store.dir.path / cdn, 7);
        auto writer = store.append();
        REQUIRE(writer.addConfig(store.second.buildKey, store.second.build));
        missing(writer, "config:" + key);
        REQUIRE(writer.addConfig(key, store.first.cdn));
        missing(writer, "index:" + store.first.indices[0].first);
        REQUIRE(
            writer.addArchiveIndex(store.first.indices[0].first, store.first.indices[0].second));
        REQUIRE(writer.finish(store.second.buildInfo));
        store.checkVerifies();
    }
    SECTION("good ones are left alone") {
        auto const then = fs::file_time_type::clock::now() - std::chrono::hours(1);
        fs::last_write_time(store.dir.path / index, then);
        fs::last_write_time(store.dir.path / cdn, then);
        auto const indexTime = fs::last_write_time(store.dir.path / index);
        auto const cdnTime = fs::last_write_time(store.dir.path / cdn);
        auto writer = store.append();
        store.second.addTo(writer);
        REQUIRE(writer.finish(store.second.buildInfo));
        // In brackets, as Catch2 cannot print a file time with libc++.
        CHECK((fs::last_write_time(store.dir.path / index) == indexTime));
        CHECK((fs::last_write_time(store.dir.path / cdn) == cdnTime));
    }
}

TEST_CASE("RawStoreWriter::append notices a client that ran in between", "[casc][raw_store]") {
    Update const store("raced");
    auto const theirs = plainBlob(60, 4242);
    u32 const bucket = idxBucketOf(theirs.key);
    auto writer = store.append();
    addAll(writer, store.added);
    REQUIRE(writer.addConfig(store.second.buildKey, store.second.build));

    SECTION("a journal grew") {
        plantSlots(store.idx(bucket), {slotOf(SlotType::Complete, theirs.key, 600, 100)});
    }
    SECTION("a new generation") {
        auto idx = readIdx(store.idx(bucket));
        idx.records.push_back(slotOf(SlotType::Complete, theirs.key, 600, 100));
        store.write("SC2Data/data/" + localIdxName(bucket, 2),
                    makeLocalIdx(RootFormat::Mndx, bucket, idx.records));
    }
    checkRefused(writer, writer.finish(store.second.buildInfo), RawStoreError::WriteFailed);
    CHECK((readAll(store.dir.path / ".build.info") == store.first.buildInfo));

    store.appendAndFinish();
    CHECK(store.append().hasBlob(theirs.key));
}

TEST_CASE("RawStoreWriter::append notices a client that was cut off", "[casc][raw_store]") {
    // A client writes its data first and the journal after it. To it, the new data files are free
    // space.
    Update const store("cut_off");
    u32 const next = segmentCount(store.dir);
    auto writer = store.append();
    addAll(writer, store.added);
    REQUIRE(writer.addConfig(store.second.buildKey, store.second.build));
    REQUIRE(segmentCount(store.dir) > next + 1);
    auto const overwrite = [&](u32 segment, size_t at) {
        std::fstream file(segmentFile(store.dir, segment),
                          std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(std::streamoff(at));
        file.put('Z');
        REQUIRE(file.good());
    };
    auto const checkNoticed = [&] {
        checkRefused(writer, writer.finish(store.second.buildInfo), RawStoreError::WriteFailed);
        CHECK((readAll(store.dir.path / ".build.info") == store.first.buildInfo));
        for (u32 bucket = 0; bucket < 16; ++bucket)
            CHECK(store.idx(bucket).filename() == localIdxName(bucket, 1));
    };

    SECTION("it made its shmem") {
        store.write("SC2Data/data/shmem", noise(100, 1));
        checkNoticed();
        store.appendAndFinish();
        store.checkComplete(store.before);
    }
    SECTION("it wrote its headers into a new data file") {
        u32 const segment = GENERATE_COPY(next, next + 1);
        overwrite(segment, 100);
        checkNoticed();
        store.checkRefusal(RawAppendError::Damaged);
    }
}

#ifdef _WIN32
TEST_CASE("RawStoreWriter::append leaves a store alone that is in use", "[casc][raw_store]") {
    Update const store("in_use");
    store.write("SC2Data/data/shmem", noise(100, 1));
    {
        std::ifstream const client(store.dir.path / "SC2Data/data/shmem");
        REQUIRE(client);
        store.checkRefusal(RawAppendError::InUse);
    }
    CHECK(store.appendAndFinish() == 0);
}
#endif

#ifdef __linux__
TEST_CASE("RawStoreWriter::append leaves the store good when a write fails", "[casc][raw_store]") {
    if (!fs::exists("/dev/full"))
        SKIP("no /dev/full");
    Update const store("full");
    u32 const bucket = idxBucketOf(store.added.back().key);
    // The disk is full, or, with /dev/null, a flush fails.
    std::string const device = GENERATE("/dev/full", "/dev/null");
    std::string const target =
        GENERATE_COPY(std::string("segment"), "SC2Data/data/" + localIdxName(bucket, 2) + ".tmp",
                      std::string(".build.info.tmp"));
    CAPTURE(device, target);
    auto writer = store.append();
    auto const path = target == "segment" ? segmentFile(store.dir, segmentCount(store.dir) + 1)
                                          : store.dir.path / target;
    fs::create_symlink(device, path);
    bool ok = true;
    for (auto const& blob : store.added)
        ok = ok && writer.addBlob(blob.key, blob.bytes);
    ok = ok && writer.addConfig(store.second.buildKey, store.second.build);
    checkRefused(writer, ok && writer.finish(store.second.buildInfo), RawStoreError::WriteFailed);
    fs::remove(path);

    CHECK((readAll(store.dir.path / ".build.info") == store.first.buildInfo));
    store.checkVerifies();
    store.appendAndFinish();
    store.checkComplete(store.before);
}
#endif
