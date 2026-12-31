// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file casc_store_verify_test.cpp
/// @brief verifyStore(): a good RawStoreWriter store passes, and each break is reported.
///
/// All data is synthetic, except in the optional test of a store named by WHITEOUT_LOCAL_STORE.

#include "whiteout/storages/casc/codec/blte.h"
#include "whiteout/storages/casc/storage/writer.h"
#include "whiteout/storages/casc/tables/index.h"
#include "whiteout/storages/common/hex.h"
#include "whiteout/storages/common/jenkins.h"
#include "whiteout/storages/common/md5.h"

#include <whiteout/storages/casc/raw_store_writer.h>
#include <whiteout/storages/casc/store_verify.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;
using storages::common::hexEncode16;
using storages::common::jenkinsHashlittle2;
using storages::common::md5Hash;

namespace fs = std::filesystem;

namespace {

using Key = std::array<u8, 16>;
using Bytes = std::vector<u8>;
using Kind = StoreProblemKind;

struct Blob {
    Key key{};
    Bytes bytes;
};

Bytes readAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void writeAll(const fs::path& path, const Bytes& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    REQUIRE(out.good());
}

void flip(const fs::path& path, size_t at) {
    auto bytes = readAll(path);
    REQUIRE(at < bytes.size());
    bytes[at] ^= 1;
    writeAll(path, bytes);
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

void putLE32(u8* out, u32 value) {
    for (int i = 0; i < 4; ++i)
        out[i] = static_cast<u8>(value >> (8 * i));
}

u32 getLE32(const u8* p) {
    return u32(p[0]) | u32(p[1]) << 8 | u32(p[2]) << 16 | u32(p[3]) << 24;
}

/// "BLTE" without a chunk table.
Blob plainBlob(size_t size, u32 seed) {
    Blob blob;
    blob.bytes = {'B', 'L', 'T', 'E', 0, 0, 0, 0, 'N'};
    auto const body = noise(size, seed);
    blob.bytes.insert(blob.bytes.end(), body.begin(), body.end());
    blob.key = md5Hash(blob.bytes);
    return blob;
}

/// "BLTE" with a chunk table of raw chunks of @p size bytes each.
Blob chunkedBlob(size_t chunks, size_t size, u32 seed) {
    Blob blob;
    blob.bytes = {'B', 'L', 'T', 'E'};
    putBE32(blob.bytes, u32(12 + 24 * chunks));
    putBE32(blob.bytes, 0x0F000000 | u32(chunks));
    Bytes body;
    for (size_t i = 0; i < chunks; ++i) {
        auto chunk = noise(size - 1, seed * 100 + u32(i));
        chunk.insert(chunk.begin(), u8('N'));
        putBE32(blob.bytes, u32(size));
        putBE32(blob.bytes, u32(size - 1));
        auto const hash = md5Hash(chunk);
        blob.bytes.insert(blob.bytes.end(), hash.begin(), hash.end());
        body.insert(body.end(), chunk.begin(), chunk.end());
    }
    blob.key = md5Hash(blob.bytes);
    blob.bytes.insert(blob.bytes.end(), body.begin(), body.end());
    return blob;
}

/// A valid archive index of one block.
std::pair<std::string, Bytes> makeIndex(u32 seed) {
    auto out = noise(24 * 5, seed);
    Bytes toc(out.end() - 24, out.end() - 8);
    out.resize(4096);
    auto const blockHash = md5Hash(out);
    toc.insert(toc.end(), blockHash.begin(), blockHash.begin() + 8);
    out.insert(out.end(), toc.begin(), toc.end());

    Bytes const fields = {1, 0, 0, 4, 4, 4, 16, 8, 5, 0, 0, 0};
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

/// A store made by RawStoreWriter in its own temporary folder, and where to find things in it.
struct Store {
    fs::path root;
    std::vector<Blob> blobs;
    std::string buildKey;
    std::string cdnKey;
    /// Archive, archive group, patch archive, patch group, file index.
    std::vector<std::string> indexNames;

    /// The first blob has four chunks of 100 bytes, the second is a patch manifest; the rest fill
    /// all buckets and several segments.
    explicit Store(const std::string& name)
        : root(fs::temp_directory_path() / ("whiteout_store_verify_" + name)) {
        clear();
        blobs.push_back(chunkedBlob(4, 100, 1));
        Blob raw;
        raw.bytes = noise(64, 2);
        raw.bytes[0] = 'P';
        raw.bytes[1] = 'A';
        raw.key = md5Hash(noise(16, 3));
        blobs.push_back(raw);
        for (u32 i = 0; i < 160; ++i)
            blobs.push_back(i % 4 ? plainBlob(20 + i, i + 10) : chunkedBlob(2, 30 + i, i + 10));

        RawStoreOptions opts;
        opts.segmentSize = 8192;
        auto const utf8 = root.u8string();
        auto writer = RawStoreWriter::create({utf8.begin(), utf8.end()}, opts);
        REQUIRE(writer);
        for (size_t i = 0; i < blobs.size(); ++i)
            REQUIRE((i == 1 ? writer->addRawBlob(blobs[i].key, blobs[i].bytes)
                            : writer->addBlob(blobs[i].key, blobs[i].bytes)));

        std::vector<std::pair<std::string, Bytes>> indices;
        for (u32 i = 0; i < 5; ++i) {
            indices.push_back(makeIndex(i + 1));
            indexNames.push_back(indices.back().first);
        }
        std::string const cdnText =
            "# CDN Configuration\n\narchives = " + indexNames[0] +
            "\narchive-group = " + indexNames[1] + "\npatch-archives = " + indexNames[2] +
            "\npatch-archive-group = " + indexNames[3] + "\nfile-index = " + indexNames[4] + "\n";
        std::string const buildText = "# Build Configuration\n\nroot = 00\n";
        Bytes const cdn(cdnText.begin(), cdnText.end());
        Bytes const build(buildText.begin(), buildText.end());
        cdnKey = hexEncode16(md5Hash(cdn));
        buildKey = hexEncode16(md5Hash(build));
        REQUIRE(writer->addConfig(buildKey, build));
        REQUIRE(writer->addConfig(cdnKey, cdn));
        for (auto const& [key, bytes] : indices)
            REQUIRE(writer->addArchiveIndex(key, bytes));
        std::string const info =
            "Build Key!HEX:16|CDN Key!HEX:16\n" + buildKey + "|" + cdnKey + "\n";
        REQUIRE(writer->finish(Bytes(info.begin(), info.end())));
    }
    ~Store() {
        clear();
    }
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    void clear() const {
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    StoreVerifyReport verify(const StoreVerifyOptions& opts = {}) const {
        auto const utf8 = root.u8string();
        return verifyStore({utf8.begin(), utf8.end()}, opts);
    }

    fs::path data(const std::string& leaf) const {
        return root / "SC2Data/data" / leaf;
    }
    fs::path config(const std::string& key) const {
        return root / "SC2Data/config" / key.substr(0, 2) / key.substr(2, 2) / key;
    }
    fs::path index(size_t i) const {
        return root / "SC2Data/indices" / (indexNames[i] + ".index");
    }
    fs::path idx(u32 bucket, u32 generation = 1) const {
        char name[20];
        std::snprintf(name, sizeof(name), "%02x%08x.idx", bucket, generation);
        return data(name);
    }
};

// ---- Editing .idx files ----

struct Record {
    std::array<u8, 9> key{};
    u64 position = 0; ///< archive << 30 | offset
    u32 size = 0;
};

std::vector<Record> readRecords(const fs::path& path) {
    auto const file = readAll(path);
    std::vector<Record> records(getLE32(&file[0x20]) / 18);
    for (size_t i = 0; i < records.size(); ++i) {
        const u8* p = &file[0x28 + 18 * i];
        std::copy_n(p, 9, records[i].key.begin());
        for (int b = 9; b < 14; ++b)
            records[i].position = records[i].position << 8 | p[b];
        records[i].size = getLE32(p + 14);
    }
    return records;
}

/// Put @p records into an .idx file, in the order given, with the hashes to match.
void writeRecords(const fs::path& path, const std::vector<Record>& records) {
    auto file = readAll(path);
    std::fill(file.begin() + 0x28, file.begin() + 0x1000, u8{0});
    REQUIRE(records.size() * 18 < 0x1000 - 0x28);
    u32 pc = 0;
    u32 pb = 0;
    for (size_t i = 0; i < records.size(); ++i) {
        u8* p = &file[0x28 + 18 * i];
        std::copy(records[i].key.begin(), records[i].key.end(), p);
        for (int b = 0; b < 5; ++b)
            p[9 + b] = static_cast<u8>(records[i].position >> (8 * (4 - b)));
        putLE32(p + 14, records[i].size);
        jenkinsHashlittle2(p, 18, pc, pb);
    }
    putLE32(&file[0x20], u32(records.size() * 18));
    putLE32(&file[0x24], pc);
    writeAll(path, file);
}

void addRecord(const fs::path& path, const Record& record) {
    auto records = readRecords(path);
    auto const at =
        std::upper_bound(records.begin(), records.end(), record,
                         [](const Record& a, const Record& b) { return a.key < b.key; });
    records.insert(at, record);
    writeRecords(path, records);
}

/// Where the record of a blob is.
struct Found {
    u32 bucket;
    Record record;
    u32 archive() const {
        return u32(record.position >> 30);
    }
    u32 offset() const {
        return u32(record.position & 0x3FFFFFFF);
    }
    std::string segment() const {
        return "data.00" + std::to_string(archive());
    }
};

Found find(const Store& store, const Blob& blob) {
    u32 const bucket = idxBucketOf(blob.key);
    for (auto const& record : readRecords(store.idx(bucket)))
        if (std::equal(record.key.begin(), record.key.end(), blob.key.begin()))
            return {bucket, record};
    FAIL("no record");
    return {};
}

void changeRecord(const Store& store, const Found& found, const Record& changed) {
    auto records = readRecords(store.idx(found.bucket));
    for (auto& record : records)
        if (record.key == found.record.key)
            record = changed;
    writeRecords(store.idx(found.bucket), records);
}

/// Write a journal slot, as the client does when it adds to a store.
void plantSlot(const fs::path& path, size_t number, bool damaged = false) {
    auto file = readAll(path);
    size_t const journal = (0x28 + getLE32(&file[0x20]) + 0xFFF) & ~size_t{0xFFF};
    u8* slot = &file[journal + number / 21 * 512 + number % 21 * 24];
    for (int i = 4; i < 23; ++i)
        slot[i] = static_cast<u8>(i + number);
    u32 pc = 0;
    u32 pb = 0;
    jenkinsHashlittle2(slot + 4, 19, pc, pb);
    putLE32(slot, pc | 0x80000000);
    if (damaged)
        slot[8] ^= 0x40;
    writeAll(path, file);
}

/// Write a journal slot of @p type for a key and a span.
void plantSlot(const fs::path& path, size_t number, u8 type, const Record& record) {
    auto file = readAll(path);
    size_t const journal = (0x28 + getLE32(&file[0x20]) + 0xFFF) & ~size_t{0xFFF};
    u8* slot = &file[journal + number / 21 * 512 + number % 21 * 24];
    std::copy(record.key.begin(), record.key.end(), slot + 4);
    for (int b = 0; b < 5; ++b)
        slot[13 + b] = static_cast<u8>(record.position >> (8 * (4 - b)));
    putLE32(slot + 18, record.size);
    slot[22] = type;
    u32 pc = 0;
    u32 pb = 0;
    jenkinsHashlittle2(slot + 4, 19, pc, pb);
    putLE32(slot, pc | 0x80000000);
    writeAll(path, file);
}

std::string listing(const StoreVerifyReport& report) {
    std::string text;
    for (auto const& problem : report.problems)
        text += std::to_string(int(problem.kind)) + " " + problem.file + ": " + problem.text + "\n";
    return text;
}

/// The store has problems of @p kind only, the first in a file whose name ends in @p file.
void checkReports(const Store& store, Kind kind, const std::string& file) {
    auto const report = store.verify();
    INFO(listing(report));
    CHECK_FALSE(report.ok());
    REQUIRE_FALSE(report.problems.empty());
    for (auto const& problem : report.problems)
        CHECK(problem.kind == kind);
    CHECK(report.problems.front().file.ends_with(file));
    CHECK_FALSE(report.problems.front().text.empty());
}

void checkPasses(const Store& store) {
    auto const report = store.verify();
    INFO(listing(report));
    CHECK(report.ok());
}

std::map<std::string, std::pair<fs::file_time_type, Bytes>> snapshot(const fs::path& root) {
    std::map<std::string, std::pair<fs::file_time_type, Bytes>> tree;
    for (auto const& entry : fs::recursive_directory_iterator(root))
        if (entry.is_regular_file())
            tree[entry.path().generic_string()] = {entry.last_write_time(), readAll(entry.path())};
    return tree;
}

} // namespace

TEST_CASE("verifyStore passes a good store and changes nothing", "[casc][store_verify]") {
    Store const store("good");
    auto const before = snapshot(store.root);

    u64 last = 0;
    u64 total = 0;
    StoreVerifyOptions opts;
    opts.progress = [&](u64 done, u64 of) {
        CHECK(done >= last);
        CHECK(done <= of);
        last = done;
        total = of;
        return true;
    };
    auto const report = store.verify(opts);
    INFO(listing(report));
    CHECK(report.ok());
    CHECK(report.configs == 2);
    CHECK(report.indices == 5);
    CHECK(report.idxFiles == 16);
    CHECK(report.records == store.blobs.size());
    CHECK(report.blobs == store.blobs.size() - 1);
    CHECK(report.rawBlobs == 1);
    CHECK(report.partialBlobs == 0);
    CHECK(report.journalSlots == 0);
    CHECK(last == total);
    CHECK(total > 0);
    CHECK(fs::exists(store.data("data.002")));
    CHECK(snapshot(store.root) == before);
}

TEST_CASE("verifyStore reports a missing store and bad metadata", "[casc][store_verify]") {
    Store const store("metadata");
    SECTION("no store") {
        fs::remove_all(store.root / "SC2Data");
        checkReports(store, Kind::Unreadable, "SC2Data/data");
    }
    SECTION("no .build.info") {
        fs::remove(store.root / ".build.info");
        checkReports(store, Kind::BuildInfo, ".build.info");
    }
    SECTION("a row without a key") {
        std::string const info = "Build Key!HEX:16|CDN Key!HEX:16\n" + store.buildKey + "|00\n";
        writeAll(store.root / ".build.info", Bytes(info.begin(), info.end()));
        checkReports(store, Kind::BuildInfo, ".build.info");
    }
    SECTION("no build config") {
        fs::remove(store.config(store.buildKey));
        checkReports(store, Kind::ConfigMissing, store.buildKey);
    }
    SECTION("a changed CDN config") {
        flip(store.config(store.cdnKey), 3);
        checkReports(store, Kind::ConfigDamaged, store.cdnKey);
    }
    SECTION("no group indices") {
        fs::remove(store.index(1));
        fs::remove(store.index(3));
        checkPasses(store);
    }
    SECTION("no archive index") {
        fs::remove(store.index(0));
        checkReports(store, Kind::IndexMissing, store.indexNames[0] + ".index");
    }
    SECTION("no file index") {
        fs::remove(store.index(4));
        checkReports(store, Kind::IndexMissing, store.indexNames[4] + ".index");
    }
    SECTION("a damaged group index") {
        flip(store.index(1), 100);
        checkReports(store, Kind::IndexDamaged, store.indexNames[1] + ".index");
    }
    SECTION("an empty index") {
        writeAll(store.index(0), {});
        checkReports(store, Kind::IndexDamaged, store.indexNames[0] + ".index");
    }
}

TEST_CASE("verifyStore reports damaged .idx files", "[casc][store_verify]") {
    Store const store("idx");
    auto const path = store.idx(3);
    SECTION("a missing bucket") {
        fs::remove(path);
        checkReports(store, Kind::BucketMissing, "SC2Data/data");
    }
    SECTION("header hash") {
        flip(path, 0x10);
        checkReports(store, Kind::IdxDamaged, "0300000001.idx");
    }
    SECTION("entries hash") {
        flip(path, 0x28);
        checkReports(store, Kind::IdxDamaged, "0300000001.idx");
    }
    SECTION("another bucket's file") {
        writeAll(path, readAll(store.idx(4)));
        checkReports(store, Kind::IdxDamaged, "0300000001.idx");
    }
    SECTION("an entry length past the end") {
        auto file = readAll(path);
        putLE32(&file[0x20], 0xFFFFFFF0);
        writeAll(path, file);
        checkReports(store, Kind::IdxDamaged, "0300000001.idx");
    }
    SECTION("a short file") {
        fs::resize_file(path, 0x8000);
        checkReports(store, Kind::IdxLayout, "0300000001.idx");
    }
    SECTION("bytes before the journal") {
        flip(path, 0xFFF);
        checkReports(store, Kind::IdxLayout, "0300000001.idx");
    }
    SECTION("records out of order") {
        auto records = readRecords(path);
        REQUIRE(records.size() > 1);
        std::swap(records.front(), records.back());
        writeRecords(path, records);
        checkReports(store, Kind::IdxLayout, "0300000001.idx");
    }
    SECTION("a record in the wrong bucket") {
        auto records = readRecords(path);
        addRecord(store.idx(4), records.back());
        records.pop_back();
        writeRecords(path, records);
        checkReports(store, Kind::WrongBucket, "0400000001.idx");
    }
}

TEST_CASE("verifyStore checks the journal", "[casc][store_verify]") {
    Store const store("journal");
    for (size_t slot = 0; slot < 22; ++slot) // Into the second page.
        plantSlot(store.idx(5), slot);
    auto const report = store.verify();
    INFO(listing(report));
    CHECK(report.ok());
    CHECK(report.journalSlots == 22);

    plantSlot(store.idx(5), 21, true);
    checkReports(store, Kind::Journal, "0500000001.idx");
    CHECK(store.verify().problems.front().text.find("slot 0 of page 1") != std::string::npos);
}

TEST_CASE("verifyStore reads the blobs the journal names", "[casc][store_verify]") {
    Store const store("journal_blobs");
    auto const before = store.verify();
    REQUIRE(before.ok());
    // Four chunks of 100 bytes behind a local header and a table of 108 bytes. From here on only
    // the journal knows the blob.
    auto const found = find(store, store.blobs[0]);
    auto const idx = store.idx(found.bucket);
    auto const segment = store.data(found.segment());
    auto records = readRecords(idx);
    std::erase_if(records, [&](const Record& r) { return r.key == found.record.key; });
    writeRecords(idx, records);
    CHECK(store.verify().blobs == before.blobs - 1);

    auto part = [&](u32 from, u32 to) {
        return Record{found.record.key, found.record.position + from, to - from};
    };
    u32 const size = found.record.size;
    u32 const third = 30 + 108 + 200; // Start of the third chunk.

    SECTION("as complete") {
        plantSlot(idx, 0, 1, found.record);
        auto const report = store.verify();
        CHECK(report.ok());
        CHECK(report.blobs == before.blobs);
        CHECK(report.records == before.records - 1);
        flip(segment, found.offset() + third + 5);
        checkReports(store, Kind::DamagedBlob, found.segment());
    }
    SECTION("as parts that make up all of it") {
        plantSlot(idx, 0, 2, found.record);
        plantSlot(idx, 1, 6, part(third, size));
        plantSlot(idx, 2, 6, part(0, third));
        auto const report = store.verify();
        CHECK(report.ok());
        CHECK(report.blobs == before.blobs);
        CHECK(report.partialBlobs == 0);
        flip(segment, found.offset() + third + 5);
        checkReports(store, Kind::DamagedBlob, found.segment());
    }
    SECTION("as parts with a gap") {
        plantSlot(idx, 0, 2, found.record);
        plantSlot(idx, 1, 6, part(0, third));
        flip(segment, found.offset() + third + 5); // Not there yet, so not wrong.
        auto const report = store.verify();
        CHECK(report.ok());
        CHECK(report.blobs == before.blobs - 1);
        CHECK(report.partialBlobs == 1);
        flip(segment, found.offset() + third - 5);
        checkReports(store, Kind::DamagedBlob, found.segment());
    }
    SECTION("as room with nothing in it") {
        plantSlot(idx, 0, 2, found.record);
        auto const report = store.verify();
        CHECK(report.ok());
        CHECK(report.partialBlobs == 1);
    }
    SECTION("past the end of its data file") {
        auto record = found.record;
        record.position = (record.position >> 30 << 30) + 0x100000;
        plantSlot(idx, 0, 1, record);
        checkReports(store, Kind::OutOfSegment, found.segment());
    }
}

TEST_CASE("verifyStore applies the journal to the records", "[casc][store_verify]") {
    Store const store("journal_over_records");
    auto const before = store.verify();
    auto const found = find(store, store.blobs[0]);
    auto const idx = store.idx(found.bucket);
    flip(store.data(found.segment()), found.offset() + 30 + 108 + 5);
    checkReports(store, Kind::DamagedBlob, found.segment());

    SECTION("a removed blob is not looked at") {
        plantSlot(idx, 0, 3, found.record);
        auto const report = store.verify();
        CHECK(report.ok());
        CHECK(report.blobs == before.blobs - 1);
        CHECK(report.partialBlobs == 0);
    }
    SECTION("nor is a part that is gone") {
        auto gone = found.record;
        gone.position += 30 + 108;
        gone.size = 100;
        plantSlot(idx, 0, 7, gone);
        auto const report = store.verify();
        CHECK(report.ok());
        CHECK(report.partialBlobs == 1);
    }
}

TEST_CASE("verifyStore reads the newest generation of a bucket", "[casc][store_verify]") {
    Store const store("generations");
    fs::copy_file(store.idx(3), store.idx(3, 2));
    flip(store.idx(3), 0x28);
    checkPasses(store);
    CHECK(store.verify().idxFiles == 16);

    flip(store.idx(3, 2), 0x28);
    checkReports(store, Kind::IdxDamaged, "0300000002.idx");
}

TEST_CASE("verifyStore reports a temporary .idx file the client stops at", "[casc][store_verify]") {
    Store const store("temporary_idx");
    fs::copy_file(store.idx(3), store.idx(3, 2));
    auto const bytes = readAll(store.idx(3));

    SECTION("newer than the bucket's .idx") {
        writeAll(store.data("0300000003._idx"), bytes);
        checkReports(store, Kind::UnfinishedIdx, "0300000003._idx");
    }
    SECTION("as new as the bucket's .idx") {
        writeAll(store.data("0300000002._idx"), bytes);
        checkReports(store, Kind::UnfinishedIdx, "0300000002._idx");
    }
    SECTION("older, which the client deletes") {
        writeAll(store.data("0300000001._idx"), bytes);
        checkPasses(store);
    }
    SECTION("names the client ignores") {
        writeAll(store.data("0300000003.idx.tmp"), bytes);
        writeAll(store.data("1000000003._idx"), bytes);
        writeAll(store.data("03000003._idx"), bytes);
        checkPasses(store);
    }
}

TEST_CASE("verifyStore reports gaps in the data files", "[casc][store_verify]") {
    Store const store("gaps");
    u32 used = 0;
    auto segment = [&](u32 number) {
        char name[16];
        std::snprintf(name, sizeof(name), "data.%03u", number);
        return store.data(name);
    };
    while (fs::exists(segment(used)))
        ++used;
    auto const leaf = segment(used).filename().string();

    SECTION("a missing one") {
        writeAll(segment(used + 1), Bytes(480));
        checkReports(store, Kind::SegmentMissing, leaf);
        CHECK(store.verify().problems.size() == 1);
    }
    SECTION("an empty one") {
        writeAll(segment(used), {});
        writeAll(segment(used + 1), Bytes(480));
        checkReports(store, Kind::SegmentMissing, leaf);
    }
    SECTION("one too short for the headers") {
        writeAll(segment(used), Bytes(479));
        writeAll(segment(used + 1), Bytes(1));
        checkReports(store, Kind::SegmentMissing, leaf);
    }
    SECTION("no gap: a file no record points at") {
        writeAll(segment(used), Bytes(480));
        writeAll(segment(used + 1), Bytes(480));
        checkPasses(store);
    }
    SECTION("no gap: only empty files follow") {
        writeAll(segment(used + 1), {});
        checkPasses(store);
    }
}

TEST_CASE("verifyStore reports the client's repair marker", "[casc][store_verify]") {
    Store const store("marker");
    writeAll(store.data("CASCRepair.mrk"), {});
    checkReports(store, Kind::RepairMarker, "SC2Data/data/CASCRepair.mrk");
}

TEST_CASE("verifyStore reports records that do not fit the data", "[casc][store_verify]") {
    Store const store("records");
    auto const found = find(store, store.blobs[2]);
    auto const segment = store.data(found.segment());

    SECTION("a truncated segment") {
        fs::resize_file(store.data("data.000"), fs::file_size(store.data("data.000")) - 1);
        checkReports(store, Kind::OutOfSegment, "data.000");
        CHECK(store.verify().problems.size() == 1);
    }
    SECTION("a missing segment") {
        fs::remove(store.data("data.001"));
        checkReports(store, Kind::OutOfSegment, "data.001");
    }
    SECTION("a changed header hash") {
        flip(segment, found.offset() + 22);
        checkReports(store, Kind::LocalHeader, found.segment());
    }
    SECTION("a changed header fold") {
        flip(segment, found.offset() + 29);
        checkReports(store, Kind::LocalHeader, found.segment());
    }
    SECTION("another size") {
        auto changed = found.record;
        --changed.size;
        changeRecord(store, found, changed);
        checkReports(store, Kind::RecordMismatch, found.segment());
    }
    SECTION("another key") {
        auto changed = found.record;
        changed.key[8] ^= 0x11; // The bucket stays.
        changeRecord(store, found, changed);
        checkReports(store, Kind::RecordMismatch, found.segment());
    }
    SECTION("a record inside the blob of another key") {
        auto inner = found.record;
        inner.key[8] ^= 0x11;
        inner.position += 40;
        inner.size = 5;
        addRecord(store.idx(found.bucket), inner);
        checkReports(store, Kind::Overlap, found.segment());
    }
}

TEST_CASE("verifyStore reports damaged blobs", "[casc][store_verify]") {
    Store const store("blobs");
    auto const chunked = find(store, store.blobs[0]);
    auto const plain = find(store, store.blobs[3]);
    REQUIRE(store.blobs[3].bytes[7] == 0);
    auto const damage = [&](const Found& found, size_t at) {
        flip(store.data(found.segment()), found.offset() + 30 + at);
        checkReports(store, Kind::DamagedBlob, found.segment());
    };
    SECTION("in the magic") {
        damage(plain, 0);
    }
    SECTION("in the body of a plain blob") {
        damage(plain, 12);
    }
    SECTION("in the chunk table") {
        damage(chunked, 25);
    }
    SECTION("in the header size") {
        damage(chunked, 4);
    }
    SECTION("in the last chunk") {
        damage(chunked, store.blobs[0].bytes.size() - 1);
    }
}

TEST_CASE("verifyStore accepts what a client's store holds", "[casc][store_verify]") {
    Store const store("client");

    SECTION("a blob held in part") {
        // Full record, a shorter one at the same start, and one inside: the first chunk and the
        // third are there.
        auto const found = find(store, store.blobs[0]);
        u32 const chunks = 30 + 12 + 4 * 24;
        auto prefix = found.record;
        prefix.size = chunks + 100;
        addRecord(store.idx(found.bucket), prefix);
        auto inner = found.record;
        inner.position += chunks + 200;
        inner.size = 100;
        addRecord(store.idx(found.bucket), inner);
        auto const segment = store.data(found.segment());

        flip(segment, found.offset() + chunks + 150); // Second chunk, not held.
        flip(segment, found.offset() + chunks + 350); // Fourth.
        auto const report = store.verify();
        INFO(listing(report));
        CHECK(report.ok());
        CHECK(report.partialBlobs == 1);
        CHECK(report.blobs == store.blobs.size() - 2);
        CHECK(report.records == store.blobs.size() + 2);

        flip(segment, found.offset() + chunks + 250); // Third.
        checkReports(store, Kind::DamagedBlob, found.segment());
    }
    SECTION("a blob with room, and nothing of it there") {
        // The client lists the room, then an empty record at position 0.
        auto const found = find(store, store.blobs[0]);
        auto nothing = found.record;
        nothing.position = 0;
        nothing.size = 0;
        addRecord(store.idx(found.bucket), nothing);
        auto const segment = store.data(found.segment());
        for (size_t const at : {size_t(0), size_t(17), size_t(25), size_t(40), size_t(200)})
            flip(segment, found.offset() + at); // Local header, chunk table and chunks.
        auto const report = store.verify();
        INFO(listing(report));
        CHECK(report.ok());
        CHECK(report.partialBlobs == 1);
        CHECK(report.blobs == store.blobs.size() - 2);
        CHECK(report.records == store.blobs.size() + 1);
    }
    SECTION("a blob of which only a middle part is there") {
        auto const found = find(store, store.blobs[0]);
        auto inner = found.record;
        inner.position += 30 + 12 + 4 * 24 + 100;
        inner.size = 100;
        addRecord(store.idx(found.bucket), inner);
        flip(store.data(found.segment()), found.offset() + 30 + 12 + 4 * 24 + 50);
        auto const report = store.verify();
        INFO(listing(report));
        CHECK(report.ok());
        CHECK(report.partialBlobs == 1);
    }
    SECTION("a blob in two parts that make it whole") {
        auto const found = find(store, store.blobs[0]);
        auto part = found.record;
        part.size = 30 + 12 + 4 * 24 + 150; // Within the second chunk.
        addRecord(store.idx(found.bucket), part);
        part.position += part.size;
        part.size = found.record.size - part.size;
        addRecord(store.idx(found.bucket), part);
        auto const report = store.verify();
        INFO(listing(report));
        CHECK(report.ok());
        CHECK(report.partialBlobs == 0);
        CHECK(report.blobs == store.blobs.size() - 1);

        flip(store.data(found.segment()), found.offset() + 30 + 12 + 4 * 24 + 150);
        checkReports(store, Kind::DamagedBlob, found.segment());
    }
    SECTION("the client's header at the start of a segment") {
        Key key = store.blobs[0].key;
        key[0] ^= 0x5A;
        std::array<u8, 30> header{};
        std::reverse_copy(key.begin(), key.end(), header.begin());
        header[16] = 30;
        header[20] = 1;
        sealLocalEntryHeader(header, 0, 60);
        auto data = readAll(store.data("data.000"));
        std::copy(header.begin(), header.end(), data.begin() + 60);
        writeAll(store.data("data.000"), data);

        Record record;
        std::copy_n(key.begin(), 9, record.key.begin());
        record.position = 60;
        record.size = 30;
        addRecord(store.idx((idxBucketOf(key) + 1) % 16), record);
        checkPasses(store);
    }
}

TEST_CASE("verifyStore bounds its list and can be stopped", "[casc][store_verify]") {
    Store const store("limits");
    for (u32 bucket = 0; bucket < 5; ++bucket)
        flip(store.idx(bucket), 0x28);
    StoreVerifyOptions opts;
    opts.maxProblems = 2;
    auto const capped = store.verify(opts);
    CHECK(capped.problems.size() == 2);
    CHECK(capped.omittedProblems == 3);
    CHECK_FALSE(capped.ok());

    int calls = 0;
    opts.progress = [&](u64, u64) { return ++calls < 3; };
    auto const stopped = store.verify(opts);
    CHECK(stopped.cancelled);
    CHECK(calls == 3);
    CHECK(stopped.blobs < 3);
}

TEST_CASE("verifyStore on a real store", "[casc][store_verify]") {
    const char* root = std::getenv("WHITEOUT_LOCAL_STORE");
    if (!root)
        SKIP("set WHITEOUT_LOCAL_STORE to an install folder");
    auto const report = verifyStore(root);
    WARN("configs " << report.configs << ", indices " << report.indices << ", idx "
                    << report.idxFiles << ", records " << report.records << ", journal slots "
                    << report.journalSlots << ", blobs " << report.blobs << ", raw "
                    << report.rawBlobs << ", partial " << report.partialBlobs << ", omitted "
                    << report.omittedProblems);
    INFO(listing(report));
    CHECK(report.ok());
}
