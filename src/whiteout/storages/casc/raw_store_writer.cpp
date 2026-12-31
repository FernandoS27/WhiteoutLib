// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/storages/casc/raw_store_writer.h>

#include "../../common/file_sync.h"
#include "../../common/unicode_path.h"
#include "../common/byte_order.h"
#include "../common/hex.h"
#include "../common/md5.h"
#include "codec/blte.h"
#include "storage/constants.h"
#include "storage/writer.h"
#include "tables/config.h"
#include "tables/index.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

namespace whiteout::storages::casc {

using storages::common::hexEncode16;
using storages::common::md5Hash;
using storages::common::readBE32;

namespace {

/// The client keeps 16 local headers of its own at the start of each segment; zeros stand for
/// none.
constexpr u32 kSegmentReserved = 16 * kArchiveEntryHeaderSize;

/// An .idx entry holds 30 bits of offset, and the span in its header covers 256 segments.
constexpr u32 kMaxSegmentSize = 0x40000000;
constexpr u32 kMaxSegments = 256;

constexpr size_t kNumBuckets = 16;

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

/// Why @p bytes is not the CDN index @p key names, or an empty string if it is.
///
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

/// The configs one row of .build.info names, as lowercase hex.
struct BuildKeys {
    std::string build;
    std::string cdn;
};

/// The keys of every row, or nothing if there is no row or one lacks a valid key.
/// parseBuildInfo() is no help here: it pads a cut-off key instead of reporting it.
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

bool isFolderName(const std::string& name) {
    return !name.empty() && name != "." && name != ".." &&
           name.find_first_of("/\\:") == std::string::npos;
}

bool writeSpan(std::ofstream& file, std::span<const u8> bytes) {
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    return file.good();
}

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
    std::array<u32, kNumBuckets> bucketCounts{};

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

    std::string segmentPath() const {
        char name[16];
        std::snprintf(name, sizeof(name), "data.%03u", segmentCount - 1);
        return storeDir + "/data/" + name;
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
        index.insert(entry);
        ++bucketCounts[idxBucketOf(eKey)];
        return true;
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
        for (size_t bucket = 0; bucket < kNumBuckets; ++bucket) {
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
    if (root.empty() || opts.rootFormat != RootFormat::Mndx || !isFolderName(opts.dataFolder) ||
        opts.segmentSize > kMaxSegmentSize ||
        opts.segmentSize <= kSegmentReserved + kArchiveEntryHeaderSize) {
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
    if (!m_impl->writeFile(configFilePath(m_impl->storeDir, hash), bytes)) {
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
    if (!m_impl->writeFile(m_impl->storeDir + "/indices/" + name + ".index", bytes)) {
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
    if (auto missing = m_impl->missingPieces(builds); !missing.empty()) {
        return m_impl->fail(RawStoreError::MissingPiece, std::move(missing));
    }

    if (!m_impl->indexIsComplete() || !m_impl->closeSegment()) {
        return false;
    }
    for (auto const& [name, bytes] : m_impl->index.serialize(m_impl->opts.rootFormat)) {
        if (!m_impl->writeFile(m_impl->storeDir + "/data/" + name, bytes)) {
            return false;
        }
    }
    // Last, and under its own name only once complete: this file is what makes the folder a store.
    auto const buildInfoPath = m_impl->root + "/.build.info";
    auto const temporaryPath = buildInfoPath + ".tmp";
    bool written = m_impl->writeFile(temporaryPath, buildInfo);
    // The new names have to be on the disk before the one that says the store is complete.
    for (auto it = m_impl->folders.begin(); written && it != m_impl->folders.end(); ++it) {
        written = m_impl->flushFolder(*it);
    }
    std::error_code ec;
    if (written) {
        std::filesystem::rename(whiteout::common::utf8_to_path(temporaryPath),
                                whiteout::common::utf8_to_path(buildInfoPath), ec);
    }
    if (!written || ec) {
        std::filesystem::remove(whiteout::common::utf8_to_path(temporaryPath), ec);
        return m_impl->failWrite(buildInfoPath);
    }
    if (!m_impl->flushFolder(m_impl->root)) {
        // A failed finish() leaves no .build.info.
        std::filesystem::remove(whiteout::common::utf8_to_path(buildInfoPath), ec);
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
