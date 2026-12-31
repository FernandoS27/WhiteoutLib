// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/storages/casc/store_verify.h>

#include "../../common/unicode_path.h"
#include "../common/byte_order.h"
#include "../common/hex.h"
#include "../common/mapped_file.h"
#include "../common/md5.h"
#include "codec/blte.h"
#include "storage/constants.h"
#include "storage/store_checks.h"
#include "storage/writer.h"
#include "tables/config.h"
#include "tables/local_idx.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <tuple>
#include <utility>

namespace whiteout::storages::casc {

using storages::common::hexEncode;
using storages::common::hexEncode16;
using storages::common::md5Hash;
using storages::common::readBE32;
using storages::common::readLE32;

namespace fs = std::filesystem;

namespace {

using Key = std::array<u8, kEKeySize>;
using Kind = StoreProblemKind;

/// Larger files of these kinds are not read; the client's are far smaller.
constexpr u64 kMaxIdxSize = 16 << 20;
constexpr u64 kMaxTextSize = 16 << 20;

constexpr size_t kReadBufferSize = 1 << 20;

/// BLTE: magic and header size, then flags, chunk count and 24 bytes per chunk.
constexpr size_t kBlteHeader = 8;
constexpr size_t kChunkTable = 12;
constexpr size_t kChunkEntry = 24;
constexpr size_t kChunkHash = 8;
constexpr u32 kMaxChunks = 0xFFFFFF;

using Record = LocalIdxRecord;

std::string describe(const Record& record) {
    return hexEncode(record.key.data(), record.key.size()) + " at " + std::to_string(record.offset);
}

struct Verifier {
    const StoreVerifyOptions& opts;
    fs::path root;
    StoreVerifyReport report{};

    LocalDataFiles files{};
    std::vector<Record> records{};
    u64 done = 0;
    u64 total = 0;

    std::ifstream segment{};
    std::string segmentName{}; ///< Relative to root.
    std::vector<u8> buffer{};

    std::set<std::array<u8, kLocalIdxKeySize>> empty{}; ///< Keys with a record of size 0.
    std::vector<std::pair<u64, u64>> present{}; ///< What is there of a blob, in its segment.
    bool isPartial = false;                     ///< That is not all of it.

    void problem(Kind kind, const std::string& file, std::string text) {
        if (report.problems.size() < opts.maxProblems) {
            report.problems.push_back({kind, file, std::move(text)});
        } else {
            ++report.omittedProblems;
        }
    }

    fs::path pathOf(const std::string& name) const {
        return root / whiteout::common::utf8_to_path(name);
    }

    /// The names of the files in a folder, sorted. A missing folder has none.
    std::vector<std::string> list(const std::string& folder) {
        std::vector<std::string> names;
        std::error_code ec;
        fs::directory_iterator it(pathOf(folder), ec);
        if (ec == std::errc::no_such_file_or_directory) {
            return names;
        }
        for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
            names.push_back(whiteout::common::path_to_utf8(it->path().filename()));
        }
        if (ec) {
            problem(Kind::Unreadable, folder, ec.message());
        }
        std::sort(names.begin(), names.end());
        return names;
    }

    bool exists(const std::string& name) const {
        std::error_code ec;
        return fs::exists(pathOf(name), ec);
    }

    /// The content of a file of at most @p maxSize bytes; empty if it is empty or unreadable.
    std::vector<u8> readWhole(const std::string& name, u64 maxSize) {
        std::error_code ec;
        u64 const size = fs::file_size(pathOf(name), ec);
        if (ec || size > maxSize) {
            problem(Kind::Unreadable, name, ec ? ec.message() : "the file is too large");
            return {};
        }
        if (size == 0) {
            return {};
        }
        auto bytes = storages::common::readFileFully(whiteout::common::path_to_utf8(pathOf(name)));
        if (!bytes) {
            problem(Kind::Unreadable, name, "cannot read the file");
            return {};
        }
        return std::move(*bytes);
    }

    // ---- .build.info, configs and indices ----

    void checkMetadata() {
        std::vector<BuildKeys> builds;
        if (exists(".build.info")) {
            builds = readBuildKeys(readWhole(".build.info", kMaxTextSize));
        }
        if (builds.empty()) {
            problem(Kind::BuildInfo, ".build.info",
                    "missing, without a row, or with a row without a valid Build Key and CDN Key");
        }

        std::set<std::string> seen;
        std::set<std::string> required;
        for (auto const& build : builds) {
            for (bool const isCdn : {false, true}) {
                auto const& key = isCdn ? build.cdn : build.build;
                if (!seen.insert(key).second) {
                    continue;
                }
                auto const name =
                    configFilePath(opts.dataFolder, storages::common::hexDecode16(key));
                if (!exists(name)) {
                    problem(Kind::ConfigMissing, name, "the config is missing");
                    continue;
                }
                auto const bytes = readWhole(name, kMaxTextSize);
                if (hexEncode16(md5Hash(bytes)) != key) {
                    problem(Kind::ConfigDamaged, name, "the config is not its MD5");
                    continue;
                }
                ++report.configs;
                if (isCdn) {
                    for (auto& index : parseCdnIndexKeys(bytes)) {
                        required.insert(std::move(index));
                    }
                }
            }
        }
        checkIndices(required);
    }

    void checkIndices(std::set<std::string>& required) {
        auto const folder = opts.dataFolder + "/indices";
        for (auto const& file : list(folder)) {
            Key key{};
            if (!file.ends_with(".index") ||
                !storages::common::hexDecode(file.substr(0, file.size() - 6), key.data(),
                                             key.size())) {
                continue;
            }
            required.erase(hexEncode16(key));
            auto const name = folder + "/" + file;
            auto const mapped =
                storages::common::MappedFile::open(whiteout::common::path_to_utf8(pathOf(name)));
            auto const defect = indexDefect(key, mapped ? mapped->data() : std::span<const u8>());
            if (defect.empty()) {
                ++report.indices;
            } else {
                problem(Kind::IndexDamaged, name, defect);
            }
        }
        for (auto const& key : required) {
            problem(Kind::IndexMissing, folder + "/" + key + ".index", "the index is missing");
        }
    }

    // ---- .idx files ----

    void checkIndexFiles() {
        auto const folder = opts.dataFolder + "/data";
        if (!files.repairMarker.empty()) {
            problem(Kind::RepairMarker, folder + "/" + files.repairMarker,
                    "the client marked the store as damaged");
        }
        for (u32 bucket = 0; bucket < kLocalIdxBuckets; ++bucket) {
            if (files.blocksClient(bucket)) {
                problem(Kind::UnfinishedIdx, folder + "/" + files.temporary[bucket],
                        "a temporary file that is not older than the bucket's .idx file");
            }
        }
        for (u32 bucket = 0; bucket < kLocalIdxBuckets; ++bucket) {
            if (files.newest[bucket].empty()) {
                char text[40];
                std::snprintf(text, sizeof(text), "bucket %02x has no .idx file", bucket);
                problem(Kind::BucketMissing, folder, text);
                continue;
            }
            checkIdx(folder + "/" + files.newest[bucket], bucket);
        }
    }

    void checkIdx(const std::string& name, u32 bucket) {
        ++report.idxFiles;
        auto const idx = parseLocalIdx(readWhole(name, kMaxIdxSize), bucket);
        for (auto const& [kind, text] : idx.problems) {
            problem(kind, name, text);
        }
        report.journalSlots += idx.slots.size();
        report.records += idx.records.size();
        size_t const added = records.size();
        addRecords(idx);
        for (size_t i = added; i < records.size(); ++i) {
            total += records[i].size;
        }
    }

    /// Take in the records of a bucket as they would be with the journal folded in.
    void addRecords(const LocalIdx& idx) {
        std::set<std::array<u8, kLocalIdxKeySize>> changed;
        for (auto const& slot : idx.slots) {
            changed.insert(slot.key);
        }
        std::vector<Record> old;
        for (auto const& record : idx.records) {
            (changed.contains(record.key) ? old : records).push_back(record);
        }

        for (auto const& [key, state] : replayLocalIdx(old, idx.slots)) {
            auto const& whole = state.whole();
            if (!whole) {
                // Removed, or parts of a blob nobody knows the place of.
                if (!state.present().empty()) {
                    ++report.partialBlobs;
                }
                continue;
            }
            records.push_back(recordOf(key, *whole));
            if (state.holding() == LocalHolding::Whole) {
                continue;
            }
            size_t const before = records.size();
            for (auto part : state.present()) {
                part.start = std::max(part.start, whole->start);
                part.end = std::min(part.end, whole->end);
                if (part.start < part.end) {
                    records.push_back(recordOf(key, part));
                }
            }
            if (records.size() == before) {
                records.push_back(recordOf(key, {0, 0}));
            }
        }
    }

    static Record recordOf(const std::array<u8, kLocalIdxKeySize>& key,
                           const LocalKeyState::Span& span) {
        Record record;
        record.key = key;
        record.archive = static_cast<u32>(span.start >> 30);
        record.offset = static_cast<u32>(span.start & 0x3FFFFFFF);
        record.size = static_cast<u32>(span.end - span.start);
        return record;
    }

    // ---- Blobs ----

    /// Report the progress; false once the caller has asked to stop.
    bool proceed() {
        if (!report.cancelled && opts.progress && !opts.progress(done, total)) {
            report.cancelled = true;
        }
        return !report.cancelled;
    }

    bool read(u64 position, std::span<u8> out) {
        segment.clear();
        segment.seekg(static_cast<std::streamoff>(position));
        segment.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
        return segment.good();
    }

    /// MD5 of a range of the open segment, or nothing if it cannot be read or the caller stops.
    std::optional<Key> hashRange(u64 position, u64 size) {
        storages::common::MD5 hasher;
        buffer.resize(kReadBufferSize);
        while (size != 0) {
            auto const part = std::span<u8>(buffer).first(
                static_cast<size_t>(std::min<u64>(size, buffer.size())));
            if (!proceed()) {
                return std::nullopt;
            }
            if (!read(position, part)) {
                problem(Kind::Unreadable, segmentName, "cannot read the file");
                return std::nullopt;
            }
            hasher.update(part);
            position += part.size();
            size -= part.size();
        }
        return hasher.finalize();
    }

    /// At start the client reads the headers in front of every data file up to the last one that
    /// is not empty. Files that records point at are left to checkSegment().
    void checkSegments() {
        std::set<u32> used;
        for (auto const& record : records) {
            used.insert(record.archive);
        }

        u32 last = 0;
        std::map<u32, u64> sizes;
        for (auto const& [number, file] : files.segments) {
            std::error_code ec;
            u64 const size = fs::file_size(pathOf(opts.dataFolder + "/data/" + file), ec);
            sizes[number] = ec ? 0 : size;
            if (sizes[number] > 0) {
                last = std::max(last, number);
            }
        }
        for (u32 number = 0; number < last; ++number) {
            auto const found = sizes.find(number);
            if (used.contains(number) ||
                (found != sizes.end() && found->second >= kSegmentReserved)) {
                continue;
            }
            problem(Kind::SegmentMissing, segmentPath(number),
                    found == sizes.end() ? "the data file is missing, but later ones are there"
                                         : "the data file is too short for the client's headers");
        }
    }

    std::string segmentPath(u32 archive) const {
        return opts.dataFolder + "/data/" + localSegmentName(archive);
    }

    void checkBlobs() {
        // Of a blob it has only made room for, the client lists the room and an empty record.
        std::erase_if(records, [this](const Record& record) {
            if (record.size == 0) {
                empty.insert(record.key);
            }
            return record.size == 0;
        });
        std::sort(records.begin(), records.end(), [](const Record& a, const Record& b) {
            // The longest record of a position first.
            return std::tie(a.archive, a.offset, b.size, a.key) <
                   std::tie(b.archive, b.offset, a.size, b.key);
        });

        size_t first = 0;
        while (first < records.size() && proceed()) {
            u32 const archive = records[first].archive;
            size_t next = first;
            while (next < records.size() && records[next].archive == archive) {
                ++next;
            }
            checkSegment(archive, std::span<const Record>(records).subspan(first, next - first));
            first = next;
        }
    }

    /// The records of one data file, in order.
    void checkSegment(u32 archive, std::span<const Record> all) {
        segmentName = segmentPath(archive);
        std::error_code ec;
        u64 const fileSize = fs::file_size(pathOf(segmentName), ec);
        segment.close();
        segment.clear();
        if (!ec) {
            segment.open(pathOf(segmentName), std::ios::binary);
        }
        if (ec || !segment) {
            for (auto const& record : all) {
                done += record.size;
            }
            auto const kind =
                ec == std::errc::no_such_file_or_directory ? Kind::OutOfSegment : Kind::Unreadable;
            return problem(kind, segmentName,
                           "cannot open the data file of " + std::to_string(all.size()) +
                               " records");
        }

        for (size_t i = 0; i < all.size() && proceed();) {
            // A blob, and the records that point into it.
            auto const& blob = all[i];
            size_t next = i + 1;
            while (next < all.size() && all[next].offset < blob.end()) {
                ++next;
            }
            auto const inside = all.subspan(i + 1, next - i - 1);
            for (auto const& record : inside) {
                // A client lists what it holds of a blob as further records under its key.
                if (record.key != blob.key || record.end() > blob.end()) {
                    problem(Kind::Overlap, segmentName,
                            describe(record) + " points into the blob of " + describe(blob));
                }
                if (record.end() > fileSize) {
                    problem(Kind::OutOfSegment, segmentName,
                            describe(record) + " ends past the end of the file");
                }
            }
            findPresent(blob, inside);
            if (!isPartial && blob.end() > fileSize) {
                problem(Kind::OutOfSegment, segmentName,
                        describe(blob) + " ends past the end of the file");
            } else {
                checkBlob(archive, blob);
            }
            for (; i < next; ++i) {
                done += all[i].size;
            }
        }
    }

    /// Set present and isPartial for a blob. If it has further records, only they say what is
    /// there.
    void findPresent(const Record& blob, std::span<const Record> inside) {
        present.clear();
        for (auto const& record : inside) {
            if (record.key != blob.key) {
                continue;
            }
            // In order of their offset, and those that touch or overlap are one.
            if (!present.empty() && record.offset <= present.back().second) {
                present.back().second = std::max(present.back().second, record.end());
            } else {
                present.emplace_back(record.offset, record.end());
            }
        }
        if (present.empty() && !empty.contains(blob.key)) {
            present.emplace_back(blob.offset, blob.end());
        }
        isPartial = !holds(blob.offset, blob.end());
    }

    /// Whether the store has these bytes of the blob findPresent() was called for.
    bool holds(u64 from, u64 to) const {
        return std::any_of(present.begin(), present.end(), [&](auto const& part) {
            return from >= part.first && to <= part.second;
        });
    }

    void checkBlob(u32 archive, const Record& record) {
        std::array<u8, kArchiveEntryHeaderSize> header{};
        if (record.size < header.size()) {
            return problem(Kind::RecordMismatch, segmentName,
                           describe(record) + " is smaller than a local header");
        }
        if (!holds(record.offset, u64{record.offset} + header.size())) {
            ++report.partialBlobs;
            return;
        }
        if (!read(record.offset, header)) {
            return problem(Kind::Unreadable, segmentName, "cannot read the file");
        }

        auto sealed = header;
        sealLocalEntryHeader(sealed, archive, record.offset);
        if (sealed != header) {
            return problem(Kind::LocalHeader, segmentName,
                           describe(record) + ": the local header fails a checksum");
        }
        Key eKey{};
        std::reverse_copy(header.begin(), header.begin() + eKey.size(), eKey.begin());
        if (!std::equal(record.key.begin(), record.key.end(), eKey.begin()) ||
            readLE32(header.data() + kEKeySize) != record.size) {
            return problem(Kind::RecordMismatch, segmentName,
                           describe(record) + ": the local header has another key or size");
        }

        if (record.size == header.size()) {
            // The client's own headers at the start of a segment hold nothing.
            if (record.offset >= kSegmentReserved) {
                problem(Kind::RecordMismatch, segmentName, describe(record) + " holds no data");
            }
            return;
        }
        checkContent(record, eKey);
    }

    void checkContent(const Record& record, const Key& eKey) {
        u64 const start = u64{record.offset} + kArchiveEntryHeaderSize;
        u64 const size = record.size - kArchiveEntryHeaderSize;
        auto damaged = [&](const std::string& why) {
            problem(Kind::DamagedBlob, segmentName, describe(record) + ": " + why);
        };
        auto unreadable = [&] { problem(Kind::Unreadable, segmentName, "cannot read the file"); };
        u64& count = isPartial ? report.partialBlobs : report.blobs;

        std::array<u8, kBlteHeader> head{};
        if (!holds(start, start + std::min<u64>(size, head.size()))) {
            ++report.partialBlobs;
            return;
        }
        if (!read(start, std::span<u8>(head).first(
                             static_cast<size_t>(std::min<u64>(size, head.size()))))) {
            return unreadable();
        }
        if (size < 4 || std::memcmp(head.data(), "BLTE", 4) != 0) {
            // Patch manifests are stored as they are, and their key is not a hash to check.
            if (std::memcmp(head.data(), "PA", 2) != 0) {
                return damaged("neither BLTE nor a patch manifest");
            }
            ++report.rawBlobs;
            return;
        }
        if (size < head.size()) {
            return damaged("the blob is shorter than a BLTE header");
        }

        u32 const headerSize = readBE32(head.data() + 4);
        if (headerSize == 0) { // No chunk table: the EKey covers the whole blob.
            if (holds(start, start + size)) {
                auto const hash = hashRange(start, size);
                if (!hash) {
                    return;
                }
                if (*hash != eKey) {
                    return damaged("the blob does not match its EKey");
                }
            }
            ++count;
            return;
        }

        if (headerSize < kChunkTable || headerSize > size ||
            (headerSize - kChunkTable) % kChunkEntry != 0 ||
            (headerSize - kChunkTable) / kChunkEntry > kMaxChunks) {
            return damaged("the chunk table has an impossible size");
        }
        if (!holds(start, start + headerSize)) {
            ++report.partialBlobs;
            return;
        }
        std::vector<u8> table(headerSize);
        if (!read(start, table)) {
            return unreadable();
        }
        if (blteEKey(table) != eKey) {
            return damaged("the blob does not match its EKey");
        }

        std::vector<BlteFrameLayout::Frame> frames((headerSize - kChunkTable) / kChunkEntry);
        for (size_t i = 0; i < frames.size(); ++i) {
            const u8* entry = table.data() + kChunkTable + i * kChunkEntry;
            frames[i] = {readBE32(entry), readBE32(entry + 4)};
        }
        if ((readBE32(table.data() + kBlteHeader) & kMaxChunks) != frames.size() ||
            !blteFrameTableIsPlausible(frames, headerSize, size)) {
            return damaged("the chunk table does not describe the blob");
        }

        u64 position = start + headerSize;
        for (size_t i = 0; i < frames.size(); ++i) {
            u64 const chunk = frames[i].compressedSize;
            if (holds(position, position + chunk)) {
                auto const hash = hashRange(position, chunk);
                if (!hash) {
                    return;
                }
                const u8* expected = table.data() + kChunkTable + i * kChunkEntry + kChunkHash;
                if (std::memcmp(hash->data(), expected, hash->size()) != 0) {
                    return damaged("chunk " + std::to_string(i) + " does not match its MD5");
                }
            }
            position += chunk;
        }
        ++count;
    }
};

} // namespace

StoreVerifyReport verifyStore(const std::string& root, const StoreVerifyOptions& opts) {
    Verifier verifier{opts, whiteout::common::utf8_to_path(root)};
    std::error_code ec;
    if (!fs::is_directory(verifier.pathOf(opts.dataFolder + "/data"), ec)) {
        verifier.problem(Kind::Unreadable, opts.dataFolder + "/data", "there is no store here");
        return std::move(verifier.report);
    }
    verifier.checkMetadata();
    verifier.files = sortLocalDataFiles(verifier.list(opts.dataFolder + "/data"));
    verifier.checkIndexFiles();
    verifier.checkSegments();
    verifier.checkBlobs();
    // The final sample, so that done reaches total.
    if (!verifier.report.cancelled && opts.progress) {
        opts.progress(verifier.total, verifier.total);
    }
    return std::move(verifier.report);
}

} // namespace whiteout::storages::casc
