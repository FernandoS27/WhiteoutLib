// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/storages/casc/raw_store_writer.h>

#include "../../common/file_sync.h"
#include "../../common/unicode_path.h"
#include "../common/byte_order.h"
#include "../common/hex.h"
#include "../common/mapped_file.h"
#include "../common/md5.h"
#include "codec/blte.h"
#include "storage/constants.h"
#include "storage/key_utils.h"
#include "storage/store_checks.h"
#include "storage/writer.h"
#include "tables/config.h"
#include "tables/index.h"
#include "tables/local_idx.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace whiteout::storages::casc {

using storages::common::hexEncode16;
using storages::common::md5Hash;
using storages::common::readBE32;
using storages::common::readLE32;

namespace {

/// An .idx entry holds 30 bits of offset, and the span in its header covers 256 segments.
constexpr u32 kMaxSegmentSize = 0x40000000;
constexpr u32 kMaxSegments = 256;

constexpr size_t kNumBuckets = kLocalIdxBuckets;

/// Smaller blobs are collected up to this size; larger ones are written directly.
constexpr size_t kWriteBufferSize = 1 << 20;

/// Where the chunk table of a BLTE blob starts, the size of an entry and the MD5 within it.
constexpr size_t kChunkTableOffset = 12;
constexpr size_t kChunkEntrySize = 24;
constexpr size_t kChunkHashOffset = 8;

using Key = std::array<u8, kEKeySize>;

/// Why @p blte is not the blob @p eKey names, or an empty string if it is. The EKey of a blob with
/// a chunk table covers the table only, so the chunks are hashed too.
std::string blobDefect(const Key& eKey, std::span<const u8> blte) {
    auto const layout = blteParseFrameLayout(blte);
    if (!layout.valid) {
        return layout.error;
    }
    if (blteEKey(blte) != eKey) {
        return "the blob does not match its EKey";
    }
    if (readBE32(blte.data() + 4) == 0) {
        return {}; // No table: the EKey covered everything.
    }
    for (size_t i = 0; i < layout.frames.size(); ++i) {
        auto const hash = md5Hash(blte.subspan(layout.offsets[i], layout.frames[i].compressedSize));
        const u8* expected =
            blte.data() + kChunkTableOffset + i * kChunkEntrySize + kChunkHashOffset;
        if (std::memcmp(hash.data(), expected, hash.size()) != 0) {
            return "chunk " + std::to_string(i) + " does not match its MD5";
        }
    }
    return {};
}

} // namespace

/// An index is a run of blocks, the last key of each block, a hash of each block, and a footer:
/// hash of the last keys and block hashes (8), version (1), two zeros, block size in KiB (1),
/// offset / size / key / hash bytes (1 each), entry count (4), footer hash (8). Its name is the MD5
/// of the footer, for archive, group, file and patch indices alike. Hashes are the first 8 bytes
/// of an MD5.
std::string indexDefect(const Key& key, std::span<const u8> bytes) {
    constexpr size_t kHashSize = 8;
    constexpr size_t kFooterSize = 28;
    auto matches = [](std::span<const u8> data, const u8* expected) {
        return std::memcmp(md5Hash(data).data(), expected, kHashSize) == 0;
    };

    if (bytes.size() < kFooterSize) {
        return "the index is too short";
    }
    auto const footer = bytes.last(kFooterSize);
    if (md5Hash(footer) != key) {
        return "the footer of the index does not match its name";
    }

    size_t const blockSize = size_t(footer[11]) * 1024;
    size_t const keySize = footer[14];
    if (footer[8] != 1 || footer[15] != kHashSize || blockSize == 0 || keySize == 0) {
        return "the index has an unknown layout";
    }

    size_t const bodySize = bytes.size() - kFooterSize;
    size_t const perBlock = blockSize + keySize + kHashSize;
    size_t const blockCount = bodySize / perBlock;
    if (blockCount * perBlock != bodySize) {
        return "the index has the wrong size";
    }
    if (blockCount == 0) {
        return {};
    }
    auto const toc = bytes.subspan(blockCount * blockSize, blockCount * (keySize + kHashSize));
    if (!matches(toc, footer.data())) {
        return "the block table of the index does not match its hash";
    }
    for (size_t i = 0; i < blockCount; ++i) {
        if (!matches(bytes.subspan(i * blockSize, blockSize),
                     toc.data() + blockCount * keySize + i * kHashSize)) {
            return "block " + std::to_string(i) + " of the index does not match its hash";
        }
    }
    return {};
}

std::vector<BuildKeys> readBuildKeys(std::span<const u8> buildInfo) {
    auto const table = parseTsv(buildInfo);
    auto readKey = [&table](const std::vector<std::string>& row, std::string_view column,
                            std::string& out) {
        auto const it = std::find(table.columns.begin(), table.columns.end(), column);
        auto const at = static_cast<size_t>(it - table.columns.begin());
        Key key{};
        if (at >= row.size() || !storages::common::hexDecode(row[at], key.data(), key.size())) {
            return false;
        }
        out = hexEncode16(key);
        return true;
    };

    std::vector<BuildKeys> builds;
    for (auto const& row : table.rows) {
        BuildKeys keys;
        if (!readKey(row, "Build Key", keys.build) || !readKey(row, "CDN Key", keys.cdn)) {
            return {};
        }
        builds.push_back(std::move(keys));
    }
    return builds;
}

namespace {

bool isFolderName(const std::string& name) {
    return !name.empty() && name != "." && name != ".." &&
           name.find_first_of("/\\:") == std::string::npos;
}

bool isValid(const RawStoreOptions& opts) {
    return opts.rootFormat == RootFormat::Mndx && isFolderName(opts.dataFolder) &&
           opts.segmentSize <= kMaxSegmentSize &&
           opts.segmentSize > kSegmentReserved + kArchiveEntryHeaderSize;
}

bool writeSpan(std::ofstream& file, std::span<const u8> bytes) {
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    return file.good();
}

using ShortKey = std::array<u8, kLocalIdxKeySize>;

/// The content of a file, or nothing if it cannot be read.
std::optional<std::vector<u8>> readFile(const std::string& path) {
    std::error_code ec;
    auto const size = std::filesystem::file_size(whiteout::common::utf8_to_path(path), ec);
    if (ec) {
        return std::nullopt;
    }
    if (size == 0) {
        return std::vector<u8>();
    }
    return storages::common::readFileFully(path);
}

/// What an earlier writer and the client have put into a store.
struct ExistingStore {
    struct Bucket {
        std::string name; ///< Of its newest .idx file.
        Key hash{};       ///< MD5 of that file.
        std::vector<LocalIdxRecord> records;
        std::vector<u8> journal;
    };
    std::array<Bucket, kNumBuckets> buckets;
    /// Every key in a record or in the journal, sorted.
    std::vector<std::pair<ShortKey, LocalHolding>> keys;
    u32 segments = 0; ///< Up to the last one the index names. Those after it are the writer's.

    std::optional<LocalHolding> find(std::span<const u8> eKey) const {
        ShortKey key;
        std::copy_n(eKey.begin(), key.size(), key.begin());
        auto const it =
            std::lower_bound(keys.begin(), keys.end(), key,
                             [](auto const& a, const ShortKey& b) { return a.first < b; });
        if (it == keys.end() || it->first != key) {
            return std::nullopt;
        }
        return it->second;
    }

    /// Take in the parsed file of a bucket. It must have no problems.
    void add(u32 bucket, std::string name, const Key& hash, LocalIdx idx) {
        for (auto const& [key, state] : replayLocalIdx(idx.records, idx.slots)) {
            keys.emplace_back(key, state.holding());
        }
        buckets[bucket] = {std::move(name), hash, std::move(idx.records), std::move(idx.journal)};
    }
};

} // namespace

struct RawStoreWriter::Impl {
    enum class State { Open, Finished, Broken };

    RawStoreOptions opts;
    std::string root;     ///< Absolute, so that a later change of directory does not matter.
    std::string storeDir; ///< root + "/" + opts.dataFolder.

    State state = State::Open;
    RawStoreError error = RawStoreError::None;
    std::string detail;

    IndexTable index;
    std::unordered_set<Key, KeyHash64> keys; ///< Whole, as the index keeps nine bytes of each.
    std::array<u32, kNumBuckets> bucketCounts{};

    /// Only after append(). The index above has just what this writer added, and so has added.
    std::optional<ExistingStore> existing;
    std::array<std::vector<LocalIdxRecord>, kNumBuckets> added;

    std::ofstream segment;
    u32 segmentCount = 0;    ///< Segments started; the open one is the last.
    u32 segmentPosition = 0; ///< Bytes of it handed over, those still in the buffer included.
    std::vector<u8> buffer;

    /// Configs added, each with the indices it names (none for a build config).
    std::map<std::string, std::vector<std::string>> configs;
    std::set<std::string> indices;

    /// Folders that got a new file or folder, to be flushed by finish().
    std::set<std::string> folders;

    ~Impl() {
        // What was accepted should be on disk even if the caller stops early. Nobody is left to
        // hear of a failure.
        if (state == State::Open && segment.is_open()) {
            closeSegment();
        }
    }

    bool fail(RawStoreError reason, std::string text) {
        error = reason;
        detail = std::move(text);
        return false;
    }

    /// The first failed write ends the writer: what is on disk is no longer known.
    bool failWrite(const std::string& path) {
        state = State::Broken;
        return fail(RawStoreError::WriteFailed, "cannot write " + path);
    }

    /// Start of every public call. After a failed write its error and detail stay.
    bool begin() {
        if (state == State::Broken) {
            return false;
        }
        if (state == State::Finished) {
            return fail(RawStoreError::BadInput, "the store is already finished");
        }
        error = RawStoreError::None;
        detail.clear();
        return true;
    }

    std::string segmentPath(u32 number) const {
        return storeDir + "/data/" + localSegmentName(number);
    }

    /// The open one.
    std::string segmentPath() const {
        return segmentPath(segmentCount - 1);
    }

    // ---- Durability ----

    /// Remember the folders from the one holding @p path up to the root.
    void noteFolders(const std::string& path) {
        for (auto end = path.rfind('/'); end != std::string::npos && end >= root.size();
             end = path.rfind('/', end - 1)) {
            folders.insert(path.substr(0, end));
        }
    }

    bool flushFile(const std::string& path) {
        return whiteout::common::flush_file(path) || failWrite(path);
    }

    bool flushFolder(const std::string& path) {
        return whiteout::common::flush_directory(path) || failWrite(path);
    }

    // ---- Segments ----

    bool flushBuffer() {
        bool const ok = writeSpan(segment, buffer);
        buffer.clear();
        return ok || failWrite(segmentPath());
    }

    bool closeSegment() {
        if (!segment.is_open()) { // Nothing was added after append().
            return true;
        }
        if (!flushBuffer()) {
            return false;
        }
        segment.close(); // Flushes the stream, and fails if that or the close does.
        if (!segment.good()) {
            return failWrite(segmentPath());
        }
        return flushFile(segmentPath());
    }

    bool write(std::span<const u8> bytes) {
        if (buffer.size() + bytes.size() > kWriteBufferSize && !flushBuffer()) {
            return false;
        }
        if (bytes.size() >= kWriteBufferSize) {
            return writeSpan(segment, bytes) || failWrite(segmentPath());
        }
        buffer.insert(buffer.end(), bytes.begin(), bytes.end());
        return true;
    }

    bool openNextSegment() {
        if (segment.is_open() && !closeSegment()) {
            return false;
        }
        ++segmentCount;
        segment =
            whiteout::common::open_ofstream(segmentPath(), std::ios::binary | std::ios::trunc);
        if (!segment) {
            return failWrite(segmentPath());
        }
        noteFolders(segmentPath());
        buffer.reserve(kWriteBufferSize);
        segmentPosition = kSegmentReserved;
        return write(std::array<u8, kSegmentReserved>{});
    }

    /// The checks both kinds of blob share, up to those on the content.
    bool acceptsBlob(std::span<const u8> eKey, std::span<const u8> bytes) {
        if (!begin()) {
            return false;
        }
        if (eKey.size() != kEKeySize) {
            return fail(RawStoreError::BadInput, "an EKey has 16 bytes");
        }
        auto const held = existing ? existing->find(eKey) : std::nullopt;
        if (held == LocalHolding::Part) {
            return fail(RawStoreError::KeyBlocked,
                        hexEncode(eKey) + ": the store holds only a part of this blob");
        }
        // Journal slots apply after the records, so the removal would hit the new blob as well.
        if (held == LocalHolding::Removed) {
            return fail(RawStoreError::KeyBlocked,
                        hexEncode(eKey) + ": the journal says that this blob was removed");
        }
        if (held) {
            return fail(
                RawStoreError::BadInput,
                hexEncode(eKey) +
                    ": the store already has a blob whose key has the same first nine bytes");
        }
        if (const IndexEntry* taken = index.insertWouldReplace(eKey)) {
            bool const sameStart = std::equal(taken->eKey.begin(), taken->eKey.end(), eKey.begin());
            return fail(
                RawStoreError::BadInput,
                hexEncode(eKey) +
                    (sameStart ? ": the store already has a blob whose key has the same "
                                 "first nine bytes"
                               : ": the key shares its index slot with " + hexEncode(taken->eKey)));
        }
        if (bytes.size() > opts.segmentSize - kSegmentReserved - kArchiveEntryHeaderSize) {
            return fail(RawStoreError::BadInput,
                        hexEncode(eKey) + ": the blob is larger than a segment");
        }
        if (needsNewSegment(bytes.size()) && segmentCount == kMaxSegments) {
            return fail(RawStoreError::BadInput,
                        hexEncode(eKey) + ": the store has no room for another segment");
        }
        return true;
    }

    bool needsNewSegment(size_t blobSize) const {
        return segmentCount == 0 ||
               segmentPosition + kArchiveEntryHeaderSize + blobSize > opts.segmentSize;
    }

    bool append(const Key& eKey, std::span<const u8> bytes) {
        if (needsNewSegment(bytes.size()) && !openNextSegment()) {
            return false;
        }

        IndexEntry entry;
        std::copy_n(eKey.begin(), entry.eKey.size(), entry.eKey.begin());
        entry.archiveIndex = segmentCount - 1;
        entry.archiveOffset = segmentPosition;
        entry.encodedSize = static_cast<u32>(bytes.size()) + kArchiveEntryHeaderSize;
        if (!write(makeLocalEntryHeader(eKey, static_cast<u32>(bytes.size()), entry.archiveIndex,
                                        entry.archiveOffset)) ||
            !write(bytes)) {
            return false;
        }

        segmentPosition += entry.encodedSize;
        recordBlob(eKey, entry);
        return true;
    }

    void recordBlob(const Key& eKey, const IndexEntry& entry) {
        index.insert(entry);
        keys.insert(eKey);
        u32 const bucket = idxBucketOf(eKey);
        ++bucketCounts[bucket];
        if (!existing) {
            return;
        }
        LocalIdxRecord record;
        std::copy_n(eKey.begin(), record.key.size(), record.key.begin());
        record.archive = entry.archiveIndex;
        record.offset = entry.archiveOffset;
        record.size = entry.encodedSize;
        added[bucket].push_back(record);
    }

    /// Whether the index has an entry for every blob taken. If not, the store cannot be saved.
    bool indexIsComplete() {
        size_t blobs = 0;
        for (u32 const count : bucketCounts) {
            blobs += count;
        }
        if (index.entryCount() == blobs) {
            return true;
        }
        state = State::Broken;
        return fail(RawStoreError::WriteFailed, "the index has lost a blob");
    }

    // ---- Taking up an unfinished store ----

    /// What the folder of an unfinished store holds.
    struct Found {
        u32 segments = 0;
        std::vector<std::string> idxFiles; ///< Paths.
    };

    static bool isMissing(const std::error_code& ec) {
        return ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory;
    }

    /// List the folder. It may hold data.000 and so on without a gap and, if @p finishBegan, the
    /// .idx files finish() writes. A store in use has the client's shmem there too, and in time
    /// .idx files with higher numbers.
    RawResumeError listFolder(bool finishBegan, Found& found) const {
        namespace fs = std::filesystem;
        std::set<std::string> idxNames;
        for (u32 bucket = 0; finishBegan && bucket < kNumBuckets; ++bucket) {
            idxNames.insert(localIdxName(bucket, 1));
        }

        std::error_code ec;
        std::set<std::string> segments;
        fs::directory_iterator it(whiteout::common::utf8_to_path(storeDir + "/data"), ec);
        if (isMissing(ec)) {
            return RawResumeError::NotUnfinished;
        }
        for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
            auto const status = it->symlink_status(ec);
            if (ec) {
                break;
            }
            if (status.type() != fs::file_type::regular) {
                return RawResumeError::NotUnfinished;
            }
            auto const name = whiteout::common::path_to_utf8(it->path().filename());
            if (idxNames.find(name) != idxNames.end()) {
                found.idxFiles.push_back(storeDir + "/data/" + name);
            } else {
                segments.insert(name);
            }
        }
        if (ec) {
            return RawResumeError::Inaccessible;
        }
        if (segments.size() > kMaxSegments) {
            return RawResumeError::NotUnfinished;
        }
        for (u32 number = 0; number < segments.size(); ++number) {
            if (segments.find(localSegmentName(number)) == segments.end()) {
                return RawResumeError::NotUnfinished;
            }
        }
        found.segments = static_cast<u32>(segments.size());
        return RawResumeError::None;
    }

    /// Record the blobs of a segment up to the first one that is not whole, or none of them if
    /// @p record is false. segmentCount and segmentPosition then say where the last blob recorded
    /// ends.
    /// @return None if all of it was recorded, Damaged if not, or why the store cannot be taken.
    RawResumeError scanSegment(u32 number, bool isComplete, bool record) {
        auto const path = segmentPath(number);
        std::error_code ec;
        auto const size = std::filesystem::file_size(whiteout::common::utf8_to_path(path), ec);
        if (ec) {
            return RawResumeError::Inaccessible;
        }
        if (size > opts.segmentSize) {
            return RawResumeError::NotUnfinished;
        }
        auto file = whiteout::common::open_ifstream(path, std::ios::binary);
        auto read = [&file](std::span<u8> out) {
            file.read(reinterpret_cast<char*>(out.data()),
                      static_cast<std::streamsize>(out.size()));
            return file.good();
        };

        std::array<u8, kSegmentReserved> reserved{};
        size_t const reservedSize = std::min<size_t>(size, kSegmentReserved);
        if (!file || !read(std::span<u8>(reserved).first(reservedSize))) {
            return RawResumeError::Inaccessible;
        }
        // The client has been here.
        if (std::any_of(reserved.begin(), reserved.end(), [](u8 byte) { return byte != 0; })) {
            return RawResumeError::NotUnfinished;
        }
        if (reservedSize < kSegmentReserved || !record) {
            return RawResumeError::Damaged;
        }

        std::vector<u8> blob;
        for (u32 position = kSegmentReserved; position < size;) {
            size_t const left = size - position;
            std::array<u8, kArchiveEntryHeaderSize> header;
            if (left <= header.size()) {
                return RawResumeError::Damaged;
            }
            if (!read(header)) {
                return RawResumeError::Inaccessible;
            }

            Key eKey;
            std::reverse_copy(header.begin(), header.begin() + kEKeySize, eKey.begin());
            IndexEntry entry;
            std::copy_n(eKey.begin(), entry.eKey.size(), entry.eKey.begin());
            entry.archiveIndex = number;
            entry.archiveOffset = position;
            entry.encodedSize = readLE32(header.data() + kEKeySize);
            if (entry.encodedSize <= header.size() || entry.encodedSize > left) {
                return RawResumeError::Damaged;
            }
            blob.resize(entry.encodedSize - header.size());
            // The header's checksums cover the key, the size and the place.
            if (header !=
                    makeLocalEntryHeader(eKey, static_cast<u32>(blob.size()), number, position) ||
                index.insertWouldReplace(eKey)) {
                return RawResumeError::Damaged;
            }
            if (!read(blob)) {
                return RawResumeError::Inaccessible;
            }
            // A blob that is not BLTE cannot be checked. In a completed segment, which has been
            // flushed to the disk, it is as good as when it was added.
            bool const isBlte = blob.size() >= 4 && std::memcmp(blob.data(), "BLTE", 4) == 0;
            if (isBlte ? !blobDefect(eKey, blob).empty() : !isComplete) {
                return RawResumeError::Damaged;
            }

            // Since an append() that stopped, a client may have fetched the blob itself.
            if (!existing || !existing->find(eKey)) {
                recordBlob(eKey, entry);
            }
            position += entry.encodedSize;
            segmentCount = number + 1;
            segmentPosition = position;
        }
        return RawResumeError::None;
    }

    /// Record the blobs of the segments from @p first up to @p end, as far as they are whole. The
    /// last one was still being written unless @p isComplete. Changes nothing on the disk.
    /// @param damaged Set if a completed segment is not whole.
    /// @return Why the store cannot be taken, else None.
    RawResumeError scanSegments(u32 first, u32 end, bool isComplete, bool& damaged) {
        // All are looked at, also after a damaged one: one may turn out to be the client's.
        bool whole = true;
        for (u32 number = first; number < end; ++number) {
            bool const isClosed = isComplete || number + 1 < end;
            auto const refusal = scanSegment(number, isClosed, whole);
            if (refusal != RawResumeError::None && refusal != RawResumeError::Damaged) {
                return refusal;
            }
            if (refusal == RawResumeError::Damaged && whole) {
                whole = false;
                damaged = isClosed;
            }
        }
        return RawResumeError::None;
    }

    /// Delete what follows the last blob scanSegments() found and go on there. The writer owns the
    /// segments from @p first up to @p end.
    bool openLastSegment(u32 first, u32 end) {
        std::error_code ec;
        // From the end, so that a stop in between leaves no gap.
        for (u32 number = end; number > segmentCount; --number) {
            std::filesystem::remove(whiteout::common::utf8_to_path(segmentPath(number - 1)), ec);
            if (ec) {
                return false;
            }
        }
        if (segmentCount == first) {
            return true;
        }
        std::filesystem::resize_file(whiteout::common::utf8_to_path(segmentPath()), segmentPosition,
                                     ec);
        if (ec) {
            return false;
        }
        segment = whiteout::common::open_ofstream(segmentPath(), std::ios::binary | std::ios::app);
        noteFolders(segmentPath());
        buffer.reserve(kWriteBufferSize);
        return segment.good();
    }

    /// Find the blobs that are there, then delete what follows them and open the last segment.
    RawResumeError takeUp(RawResumeDamage onDamage) {
        namespace fs = std::filesystem;
        auto const markerPath = whiteout::common::utf8_to_path(temporaryBuildInfoPath());
        std::error_code ec;
        auto const marker = fs::symlink_status(markerPath, ec).type();
        if (marker == fs::file_type::none) {
            return RawResumeError::Inaccessible;
        }
        bool const finishBegan = marker == fs::file_type::regular;
        Found found;
        if (auto const refusal = listFolder(finishBegan, found); refusal != RawResumeError::None) {
            return refusal;
        }

        bool damaged = false;
        if (auto const refusal = scanSegments(0, found.segments, finishBegan, damaged);
            refusal != RawResumeError::None) {
            return refusal;
        }
        if (damaged && onDamage == RawResumeDamage::Refuse) {
            return RawResumeError::Damaged;
        }

        // The marker says what the .idx files are and that the segments are complete, so it goes
        // after the former and before a change to the latter.
        auto remove = [&ec](const std::string& path) {
            fs::remove(whiteout::common::utf8_to_path(path), ec);
            return !ec;
        };
        for (auto const& path : found.idxFiles) {
            if (!remove(path)) {
                return RawResumeError::Inaccessible;
            }
        }
        if (finishBegan &&
            (!whiteout::common::flush_directory(storeDir + "/data") ||
             !remove(temporaryBuildInfoPath()) || !whiteout::common::flush_directory(root))) {
            return RawResumeError::Inaccessible;
        }

        return openLastSegment(0, found.segments) ? RawResumeError::None
                                                  : RawResumeError::Inaccessible;
    }

    // ---- Adding to a finished store ----

    /// The names in the data folder.
    std::vector<std::string> listData(std::error_code& ec) const {
        namespace fs = std::filesystem;
        std::vector<std::string> names;
        fs::directory_iterator it(whiteout::common::utf8_to_path(storeDir + "/data"), ec);
        for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
            names.push_back(whiteout::common::path_to_utf8(it->path().filename()));
        }
        return names;
    }

    /// Read the index of the store and take up what an earlier append() left.
    RawAppendError takeStore() {
        namespace fs = std::filesystem;
        std::error_code ec;
        auto const files = sortLocalDataFiles(listData(ec));
        if (ec) {
            return isMissing(ec) ? RawAppendError::Damaged : RawAppendError::Inaccessible;
        }
        if (!files.repairMarker.empty()) {
            return RawAppendError::Damaged;
        }

        existing.emplace();
        u32 used = 0; // Segments up to the last one the index names.
        bool isKnown = true;
        for (u32 bucket = 0; bucket < kNumBuckets; ++bucket) {
            auto const& name = files.newest[bucket];
            if (name.empty() || files.blocksClient(bucket)) {
                return RawAppendError::Damaged;
            }
            auto const bytes = readFile(storeDir + "/data/" + name);
            if (!bytes) {
                return RawAppendError::Inaccessible;
            }
            auto idx = parseLocalIdx(*bytes, bucket);
            if (!idx.problems.empty()) {
                return RawAppendError::Damaged;
            }
            for (auto const& record : idx.records) {
                used = std::max(used, record.archive + 1);
            }
            for (auto const& slot : idx.slots) {
                switch (static_cast<LocalIdxSlotType>(slot.type)) {
                case LocalIdxSlotType::Complete:
                case LocalIdxSlotType::Allocated:
                case LocalIdxSlotType::Present:
                case LocalIdxSlotType::Absent:
                    used = std::max(used, slot.archive + 1);
                    break;
                case LocalIdxSlotType::Removed: // Has no position.
                    break;
                default:
                    isKnown = false;
                }
            }
            existing->add(bucket, name, md5Hash(*bytes), std::move(idx));
        }
        if (!isKnown) {
            return RawAppendError::Unsupported;
        }
        std::sort(existing->keys.begin(), existing->keys.end());

        // The client opens no store with a gap in the numbers. What follows the last segment it
        // knows is left from an append() that stopped, or it is a client's.
        u32 const end = files.segments.empty() ? 0 : files.segments.rbegin()->first + 1;
        if (end < used || files.segments.size() != end || end > kMaxSegments) {
            return RawAppendError::Damaged;
        }
        for (u32 number = 0; number < used; ++number) {
            auto const size =
                fs::file_size(whiteout::common::utf8_to_path(segmentPath(number)), ec);
            if (ec) {
                return RawAppendError::Inaccessible;
            }
            if (size < kSegmentReserved) {
                return RawAppendError::Damaged;
            }
        }
        existing->segments = used;
        segmentCount = used;
        segmentPosition = opts.segmentSize; // The next blob needs a new one.
        // Nothing names these blobs, so those behind a damaged one can go.
        bool damaged = false;
        if (auto const refusal = scanSegments(used, end, false, damaged);
            refusal != RawResumeError::None) {
            return refusal == RawResumeError::Inaccessible ? RawAppendError::Inaccessible
                                                           : RawAppendError::Damaged;
        }

        // Only now is anything changed. The client makes this file anew at its start, and on
        // Windows it cannot be deleted while a client has it open.
        fs::remove(whiteout::common::utf8_to_path(storeDir + "/data/shmem"), ec);
        if (ec) {
#ifdef _WIN32
            return RawAppendError::InUse;
#else
            return RawAppendError::Inaccessible;
#endif
        }
        return openLastSegment(used, end) ? RawAppendError::None : RawAppendError::Inaccessible;
    }

    /// Know the configs and indices that @p builds need and that the store has already.
    void findMetadata(const std::vector<BuildKeys>& builds) {
        auto findConfig = [this](const std::string& name) {
            auto const path = configFilePath(storeDir, storages::common::hexDecode16(name));
            if (configs.find(name) != configs.end()) {
                return;
            }
            if (auto const bytes = readFile(path); bytes && hexEncode16(md5Hash(*bytes)) == name) {
                configs.emplace(name, parseCdnIndexKeys(*bytes));
            }
        };
        for (auto const& build : builds) {
            findConfig(build.build);
            findConfig(build.cdn);
            auto const cdn = configs.find(build.cdn);
            if (cdn == configs.end()) {
                continue;
            }
            for (auto const& name : cdn->second) {
                if (indices.find(name) == indices.end() && hasGoodIndex(name)) {
                    indices.insert(name);
                }
            }
        }
    }

    std::string indexPath(const std::string& name) const {
        return storeDir + "/indices/" + name + ".index";
    }

    bool hasGoodIndex(const std::string& name) const {
        auto const file = storages::common::MappedFile::open(indexPath(name));
        return file && indexDefect(storages::common::hexDecode16(name), file->data()).empty();
    }

    /// Whether no client has used the store since takeStore(). To a client the new segments are
    /// free space, and it writes a blob before the journal entry for it, so the .idx files alone
    /// do not tell.
    bool storeIsUnchanged() const {
        // The client makes this file when it opens a store, and leaves it there.
        std::error_code ec;
        if (std::filesystem::exists(whiteout::common::utf8_to_path(storeDir + "/data/shmem"), ec) ||
            ec) {
            return false;
        }
        // Before it writes to a segment, it writes its headers there.
        for (u32 number = existing->segments; number < segmentCount; ++number) {
            auto file = whiteout::common::open_ifstream(segmentPath(number), std::ios::binary);
            std::array<char, kSegmentReserved> reserved{};
            if (!file.read(reserved.data(), reserved.size()) ||
                std::any_of(reserved.begin(), reserved.end(),
                            [](char byte) { return byte != 0; })) {
                return false;
            }
        }
        auto const files = sortLocalDataFiles(listData(ec));
        if (ec) {
            return false;
        }
        for (u32 bucket = 0; bucket < kNumBuckets; ++bucket) {
            auto const& known = existing->buckets[bucket];
            if (files.newest[bucket] != known.name || files.blocksClient(bucket)) {
                return false;
            }
            auto const bytes = readFile(storeDir + "/data/" + known.name);
            if (!bytes || md5Hash(*bytes) != known.hash) {
                return false;
            }
        }
        return true;
    }

    /// The next .idx generation of every bucket that got a blob.
    bool writeNextIdxFiles() {
        for (u32 bucket = 0; bucket < kNumBuckets; ++bucket) {
            if (added[bucket].empty()) {
                continue;
            }
            auto const& old = existing->buckets[bucket];
            auto records = old.records;
            records.insert(records.end(), added[bucket].begin(), added[bucket].end());
            auto const bytes =
                makeLocalIdx(opts.rootFormat, bucket, std::move(records), old.journal);
            auto const path =
                storeDir + "/data/" + localIdxName(bucket, localIdxGeneration(old.name) + 1);
            // Not "._idx", the client's own name for such a file: it does not start if it finds
            // one.
            auto const temporary = path + ".tmp";
            if (!writeFile(temporary, bytes)) {
                return false;
            }
            // If the client cannot load it, it goes back to the old one without a word.
            if (readFile(temporary) != bytes || !moveFile(temporary, path)) {
                return failWrite(path);
            }
        }
        return true;
    }

    static bool moveFile(const std::string& from, const std::string& to) {
        std::error_code ec;
        std::filesystem::rename(whiteout::common::utf8_to_path(from),
                                whiteout::common::utf8_to_path(to), ec);
        return !ec;
    }

    /// The end of finish() for a store that was there before. Every step leaves one the client can
    /// open, so each has to be on the disk before the next.
    bool finishAppend(std::span<const u8> buildInfo) {
        if (!storeIsUnchanged()) {
            state = State::Broken;
            return fail(RawStoreError::WriteFailed, "a client has used the store since append()");
        }
        if (!flushFolders() || !writeNextIdxFiles() || !flushFolders()) {
            return false;
        }
        auto const temporary = temporaryBuildInfoPath();
        if (!writeFile(temporary, buildInfo) || !flushFolder(root)) {
            return false;
        }
        if (!moveFile(temporary, buildInfoPath())) {
            return failWrite(buildInfoPath());
        }
        return flushFolder(root);
    }

    std::string buildInfoPath() const {
        return root + "/.build.info";
    }

    /// Where finish() puts .build.info until the store is complete.
    std::string temporaryBuildInfoPath() const {
        return buildInfoPath() + ".tmp";
    }

    // ---- Whole files ----

    bool writeFile(const std::string& path, std::span<const u8> bytes) {
        std::error_code ec;
        std::filesystem::create_directories(whiteout::common::utf8_to_path(path).parent_path(), ec);
        if (ec) {
            return failWrite(path);
        }
        auto file = whiteout::common::open_ofstream(path, std::ios::binary | std::ios::trunc);
        if (!file || !writeSpan(file, bytes)) {
            return failWrite(path);
        }
        file.close();
        if (!file.good()) {
            return failWrite(path);
        }
        noteFolders(path);
        return flushFile(path);
    }

    /// Whether the file is there with this content.
    static bool holds(const std::string& path, std::span<const u8> bytes) {
        auto const old = readFile(path);
        return old && std::equal(old->begin(), old->end(), bytes.begin(), bytes.end());
    }

    /// The new names have to be on the disk before one that relies on them.
    bool flushFolders() {
        return std::all_of(folders.begin(), folders.end(),
                           [this](const std::string& folder) { return flushFolder(folder); });
    }

    static std::string hexEncode(std::span<const u8> key) {
        return storages::common::hexEncode(key.data(), key.size());
    }

    /// Decode a key given in hex, or fail the call.
    bool parseKey(const std::string& text, Key& key) {
        return storages::common::hexDecode(text, key.data(), key.size()) ||
               fail(RawStoreError::BadInput, "a key is 32 hex digits");
    }

    /// Everything a store with @p builds needs and does not have, in the form detail() documents.
    std::string missingPieces(const std::vector<BuildKeys>& builds) const {
        std::vector<std::string> missing;
        auto add = [&missing](std::string item) {
            if (std::find(missing.begin(), missing.end(), item) == missing.end()) {
                missing.push_back(std::move(item));
            }
        };

        for (auto const& build : builds) {
            for (auto const& key : {build.build, build.cdn}) {
                if (configs.find(key) == configs.end()) {
                    add("config:" + key);
                }
            }
            auto const cdn = configs.find(build.cdn);
            if (cdn == configs.end()) {
                continue;
            }
            for (auto const& key : cdn->second) {
                if (indices.find(key) == indices.end()) {
                    add("index:" + key);
                }
            }
        }
        // What the client makes of an .idx without entries is unknown.
        for (size_t bucket = 0; !existing && bucket < kNumBuckets; ++bucket) {
            if (bucketCounts[bucket] == 0) {
                char item[16];
                std::snprintf(item, sizeof(item), "bucket:%02x", static_cast<unsigned>(bucket));
                add(item);
            }
        }

        std::string text;
        for (auto const& item : missing) {
            text += (text.empty() ? "" : " ") + item;
        }
        return text;
    }
};

RawStoreWriter::RawStoreWriter(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
RawStoreWriter::~RawStoreWriter() = default;
RawStoreWriter::RawStoreWriter(RawStoreWriter&&) noexcept = default;
RawStoreWriter& RawStoreWriter::operator=(RawStoreWriter&&) noexcept = default;

std::optional<RawStoreWriter> RawStoreWriter::create(const std::string& root,
                                                     const RawStoreOptions& opts) {
    namespace fs = std::filesystem;
    if (root.empty() || !isValid(opts)) {
        return std::nullopt;
    }

    std::error_code ec;
    auto const rootPath = fs::absolute(whiteout::common::utf8_to_path(root), ec);
    if (ec) {
        return std::nullopt;
    }
    bool const exists = fs::exists(rootPath, ec);
    if (ec) {
        return std::nullopt;
    }
    if (exists && (!fs::is_directory(rootPath, ec) || !fs::is_empty(rootPath, ec) || ec)) {
        return std::nullopt;
    }

    auto impl = std::make_unique<Impl>();
    impl->opts = opts;
    impl->root = whiteout::common::path_to_utf8(rootPath);
    impl->storeDir = impl->root + "/" + opts.dataFolder;
    // The folders above the root that are about to get a new name.
    std::vector<fs::path> parents;
    for (auto path = rootPath; !fs::exists(path, ec) && !ec; path = path.parent_path()) {
        parents.push_back(path.parent_path());
    }
    if (ec) {
        return std::nullopt;
    }
    fs::create_directories(whiteout::common::utf8_to_path(impl->storeDir + "/data"), ec);
    if (ec) {
        return std::nullopt;
    }
    // Best effort: these are not the store's own, and one may be writable but not readable.
    for (auto const& parent : parents) {
        whiteout::common::flush_directory(whiteout::common::path_to_utf8(parent));
    }
    return RawStoreWriter(std::move(impl));
}

std::optional<RawStoreWriter> RawStoreWriter::resume(const std::string& root,
                                                     const RawStoreOptions& opts,
                                                     RawResumeDamage onDamage,
                                                     RawResumeError* why) {
    namespace fs = std::filesystem;
    auto refuse = [why](RawResumeError reason) {
        if (why) {
            *why = reason;
        }
        return std::nullopt;
    };
    if (root.empty() || !isValid(opts)) {
        return refuse(RawResumeError::BadInput);
    }
    std::error_code ec;
    auto const rootPath = fs::absolute(whiteout::common::utf8_to_path(root), ec);
    if (ec) {
        return refuse(RawResumeError::Inaccessible);
    }

    auto impl = std::make_unique<Impl>();
    impl->opts = opts;
    impl->root = whiteout::common::path_to_utf8(rootPath);
    impl->storeDir = impl->root + "/" + opts.dataFolder;
    auto const buildInfo =
        fs::symlink_status(whiteout::common::utf8_to_path(impl->buildInfoPath()), ec).type();
    if (buildInfo == fs::file_type::none) {
        return refuse(RawResumeError::Inaccessible);
    }
    if (buildInfo != fs::file_type::not_found) {
        return refuse(RawResumeError::Finished);
    }
    if (auto const error = impl->takeUp(onDamage); error != RawResumeError::None) {
        return refuse(error);
    }
    if (why) {
        *why = RawResumeError::None;
    }
    return RawStoreWriter(std::move(impl));
}

std::optional<RawStoreWriter> RawStoreWriter::append(const std::string& root,
                                                     const RawStoreOptions& opts,
                                                     RawAppendError* why) {
    namespace fs = std::filesystem;
    auto refuse = [why](RawAppendError reason) {
        if (why) {
            *why = reason;
        }
        return std::nullopt;
    };
    if (root.empty() || !isValid(opts)) {
        return refuse(RawAppendError::BadInput);
    }
    std::error_code ec;
    auto const rootPath = fs::absolute(whiteout::common::utf8_to_path(root), ec);
    if (ec) {
        return refuse(RawAppendError::Inaccessible);
    }

    auto impl = std::make_unique<Impl>();
    impl->opts = opts;
    impl->root = whiteout::common::path_to_utf8(rootPath);
    impl->storeDir = impl->root + "/" + opts.dataFolder;
    auto const buildInfo =
        fs::status(whiteout::common::utf8_to_path(impl->buildInfoPath()), ec).type();
    if (buildInfo == fs::file_type::none) {
        return refuse(RawAppendError::Inaccessible);
    }
    if (buildInfo != fs::file_type::regular) {
        return refuse(RawAppendError::NotFinished);
    }
    if (auto const error = impl->takeStore(); error != RawAppendError::None) {
        return refuse(error);
    }
    if (why) {
        *why = RawAppendError::None;
    }
    return RawStoreWriter(std::move(impl));
}

bool RawStoreWriter::hasBlob(std::span<const u8> eKey) const {
    if (!m_impl || eKey.size() != kEKeySize) {
        return false;
    }
    if (m_impl->existing && m_impl->existing->find(eKey) == LocalHolding::Whole) {
        return true;
    }
    Key key;
    std::copy(eKey.begin(), eKey.end(), key.begin());
    return m_impl->keys.contains(key);
}

bool RawStoreWriter::addBlob(std::span<const u8> eKey, std::span<const u8> blte) {
    if (!m_impl || !m_impl->acceptsBlob(eKey, blte)) {
        return false;
    }
    Key key;
    std::copy(eKey.begin(), eKey.end(), key.begin());
    if (auto const defect = blobDefect(key, blte); !defect.empty()) {
        return m_impl->fail(RawStoreError::DamagedData, hexEncode16(key) + ": " + defect);
    }
    return m_impl->append(key, blte);
}

bool RawStoreWriter::addRawBlob(std::span<const u8> eKey, std::span<const u8> bytes) {
    if (!m_impl || !m_impl->acceptsBlob(eKey, bytes)) {
        return false;
    }
    Key key;
    std::copy(eKey.begin(), eKey.end(), key.begin());
    if (bytes.empty()) {
        return m_impl->fail(RawStoreError::BadInput, hexEncode16(key) + ": the blob is empty");
    }
    // addBlob would have checked it.
    if (bytes.size() >= 4 && std::memcmp(bytes.data(), "BLTE", 4) == 0) {
        return m_impl->fail(RawStoreError::BadInput, hexEncode16(key) + ": this is a BLTE blob");
    }
    return m_impl->append(key, bytes);
}

bool RawStoreWriter::addConfig(const std::string& key, std::span<const u8> bytes) {
    Key hash{};
    if (!m_impl || !m_impl->begin() || !m_impl->parseKey(key, hash)) {
        return false;
    }
    auto const name = hexEncode16(hash);
    if (md5Hash(bytes) != hash) {
        return m_impl->fail(RawStoreError::DamagedData, name + ": the config is not its MD5");
    }
    if (m_impl->configs.find(name) != m_impl->configs.end()) {
        return true;
    }
    auto const path = configFilePath(m_impl->storeDir, hash);
    bool const isThere = m_impl->existing && Impl::holds(path, bytes);
    if (!isThere && !m_impl->writeFile(path, bytes)) {
        return false;
    }
    m_impl->configs.emplace(name, parseCdnIndexKeys(bytes));
    return true;
}

bool RawStoreWriter::addArchiveIndex(const std::string& key, std::span<const u8> bytes) {
    Key hash{};
    if (!m_impl || !m_impl->begin() || !m_impl->parseKey(key, hash)) {
        return false;
    }
    auto const name = hexEncode16(hash);
    if (auto const defect = indexDefect(hash, bytes); !defect.empty()) {
        return m_impl->fail(RawStoreError::DamagedData, name + ": " + defect);
    }
    if (m_impl->indices.find(name) != m_impl->indices.end()) {
        return true;
    }
    auto const path = m_impl->indexPath(name);
    bool const isThere = m_impl->existing && Impl::holds(path, bytes);
    if (!isThere && !m_impl->writeFile(path, bytes)) {
        return false;
    }
    m_impl->indices.insert(name);
    return true;
}

bool RawStoreWriter::finish(std::span<const u8> buildInfo) {
    if (!m_impl || !m_impl->begin()) {
        return false;
    }

    auto const builds = readBuildKeys(buildInfo);
    if (builds.empty()) {
        return m_impl->fail(RawStoreError::BadInput,
                            ".build.info has no row, or one without a valid Build Key and CDN Key");
    }
    if (m_impl->existing) {
        m_impl->findMetadata(builds);
    }
    if (auto missing = m_impl->missingPieces(builds); !missing.empty()) {
        return m_impl->fail(RawStoreError::MissingPiece, std::move(missing));
    }

    if (!m_impl->indexIsComplete() || !m_impl->closeSegment()) {
        return false;
    }
    if (m_impl->existing) {
        if (!m_impl->finishAppend(buildInfo)) {
            return false;
        }
        m_impl->state = Impl::State::Finished;
        return true;
    }
    // Not under its own name before all is complete: this file is what makes the folder a store.
    // Until then it tells resume() that the .idx files are ours, so it has to be on the disk before
    // them, and it stays if anything fails from here on.
    auto const temporaryPath = m_impl->temporaryBuildInfoPath();
    if (!m_impl->writeFile(temporaryPath, buildInfo) || !m_impl->flushFolder(m_impl->root)) {
        return false;
    }
    for (auto const& [name, bytes] : m_impl->index.serialize(m_impl->opts.rootFormat)) {
        if (!m_impl->writeFile(m_impl->storeDir + "/data/" + name, bytes)) {
            return false;
        }
    }
    if (!m_impl->flushFolders()) {
        return false;
    }
    auto const from = whiteout::common::utf8_to_path(temporaryPath);
    auto const to = whiteout::common::utf8_to_path(m_impl->buildInfoPath());
    std::error_code ec;
    std::filesystem::rename(from, to, ec);
    if (ec) {
        return m_impl->failWrite(m_impl->buildInfoPath());
    }
    if (!m_impl->flushFolder(m_impl->root)) {
        // A failed finish() leaves no .build.info.
        std::filesystem::rename(to, from, ec);
        if (ec) {
            std::filesystem::remove(to, ec);
        }
        return false;
    }
    m_impl->state = Impl::State::Finished;
    return true;
}

RawStoreError RawStoreWriter::error() const {
    return m_impl ? m_impl->error : RawStoreError::BadInput;
}

std::string RawStoreWriter::detail() const {
    return m_impl ? m_impl->detail : "the writer was moved from";
}

} // namespace whiteout::storages::casc
