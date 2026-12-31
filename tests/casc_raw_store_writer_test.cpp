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
#include "whiteout/storages/casc/tables/encoding.h"
#include "whiteout/storages/casc/tables/index.h"
#include "whiteout/storages/common/hex.h"
#include "whiteout/storages/common/md5.h"

#include <whiteout/storages/casc/raw_store_writer.h>
#include <whiteout/storages/casc/storage.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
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
