// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file index.h
/// @brief CASC .idx file parser — maps EKey prefixes to archive offsets.
///
/// Internal header — not part of the public include path.
#pragma once

#include <whiteout/common_types.h>
#include <whiteout/interfaces.h>
#include <whiteout/storages/casc/types.h>

#include <array>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../progress_sink.h"
#include "row_index.h"

namespace whiteout::storages::casc {

struct IndexEntry {
    std::array<u8, 9> eKey{}; ///< The EKey's first bytes, all that an .idx file keeps.
    bool directBLTE = false;  ///< True for .index entries: offset points directly to BLTE data.
    u32 archiveIndex = 0;     ///< Archive number (from shmem/CDN config).
    u32 archiveOffset = 0;    ///< Byte offset within data.XXX.
    u32 encodedSize = 0;      ///< BLTE-encoded size.
};

/// MNDX .idx bucket (0..15): XOR of the first 9 EKey bytes with the high nibble
/// folded into the low one.
/// @p eKey must hold at least 9 bytes.
u8 idxBucketOf(std::span<const u8> eKey);

class IndexTable {
public:
    IndexTable();
    ~IndexTable();
    IndexTable(IndexTable&&) noexcept;
    IndexTable& operator=(IndexTable&&) noexcept;
    IndexTable(const IndexTable&) = delete;
    IndexTable& operator=(const IndexTable&) = delete;

    /// Eagerly parse every .idx in the Data dir.
    /// @param sink Optional per-file progress; null for no reporting.
    static IndexTable load(const std::string& dataDir, interfaces::WorkerPool* pool = nullptr,
                           const ProgressSink* sink = nullptr);

    /// Discover .idx files but defer parsing each bucket until find() needs it.
    static IndexTable loadLazyBuckets(const std::string& dataDir,
                                      interfaces::WorkerPool* pool = nullptr,
                                      const ProgressSink* sink = nullptr);

    void ensureAllBucketsLoaded() const;

    /// True if header parsed (eager populated entries or lazy state ready).
    /// Distinct from entryCount()==0 — lazy tables start at 0.
    bool isValid() const;

    void loadArchiveIndices(const std::string& dataDir,
                            const std::vector<std::array<u8, 16>>& archiveEKeys,
                            interfaces::WorkerPool* pool = nullptr);

    /// Lazy variant — archives parsed on first find() miss.
    void loadArchiveIndicesLazy(const std::string& dataDir,
                                const std::vector<std::array<u8, 16>>& archiveEKeys,
                                interfaces::WorkerPool* pool = nullptr);

    void ensureAllArchivesLoaded() const;

    /// Matches first 9 bytes of eKeyPrefix.
    const IndexEntry* find(std::span<const u8> eKeyPrefix) const;

    /// Warm the bucket a later find of @p eKeyPrefix will probe.
    void prefetch(std::span<const u8> eKeyPrefix) const;

    /// Replaces the entry in the same slot, if any (see insertWouldReplace).
    void insert(const IndexEntry& entry);

    /// The inserted entry that insert() would replace for @p eKey, or null. Slots go by a 64-bit
    /// hash of the first 9 key bytes, so it can be the entry of a different key, which find() does
    /// not report. @p eKey must hold at least 9 bytes.
    const IndexEntry* insertWouldReplace(std::span<const u8> eKey) const;

    /// Only MNDX stores use the folded buckets and journal layout.
    std::vector<std::pair<std::string, std::vector<u8>>> serialize(
        RootFormat format = RootFormat::Unknown) const;

    size_t entryCount() const;

private:
    static u64 eKeyHash(std::span<const u8> eKey);
    static u64 eKeyOf(const IndexEntry& entry) {
        return eKeyHash(entry.eKey);
    }

    /// Which entry stays when two have one key.
    enum class Twice : u8 { KeepFirst, KeepLast };
    void put(const IndexEntry& entry, Twice twice);
    void putAll(const std::vector<std::vector<IndexEntry>>& lists, Twice twice);

    void loadArchive(u32 archiveIdx) const;
    void loadBucket(u8 bucket) const;

    std::vector<IndexEntry> m_entries; ///< One a key.
    RowIndex<IndexEntry, eKeyOf> m_byEKey;

    struct LazyArchives;
    mutable std::unique_ptr<LazyArchives> m_lazyArchives;

    struct LazyBuckets;
    mutable std::unique_ptr<LazyBuckets> m_lazyBuckets;
};

} // namespace whiteout::storages::casc
