// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file encoding.h
/// @brief CASC ENCODING manifest parser — maps CKey → EKey.
///
/// Internal header — not part of the public include path.
#pragma once

#include <whiteout/common_types.h>
#include <whiteout/interfaces.h>

#include <array>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "../storage/key_utils.h"
#include "row_index.h"

namespace whiteout::storages::casc {

class CdnFetcher; // forward decl — defined in cdn/cdn_fetcher.h
class KeyRing;    // forward decl — defined in codec/crypto.h

struct EncodingEntry {
    std::array<u8, 16> cKey{};
    std::array<u8, 16> eKey{}; ///< Primary EKey (first encoding key).
    u64 fileSize = 0;          ///< Uncompressed file size.
    /// Size of the BLTE blob stored under eKey, written to the EKey pages by serialize().
    /// Set by writers; parsing does not read the EKey pages, so parsed entries leave it 0.
    u64 encodedSize = 0;
};

class EncodingTable {
public:
    EncodingTable();
    ~EncodingTable();
    EncodingTable(EncodingTable&&) noexcept;
    EncodingTable& operator=(EncodingTable&&) noexcept;
    EncodingTable(const EncodingTable&) = delete;
    EncodingTable& operator=(const EncodingTable&) = delete;

    /// Eager parse — full table in memory, lookups are pure hash hits.
    static EncodingTable parse(std::span<const u8> data, interfaces::WorkerPool* pool = nullptr);

    /// Lazy parse — only header + CKey page TOC up front; pages decoded
    /// on findByCKey miss. findByEKey forces ensureFullyParsed.
    static EncodingTable openLazy(std::span<const u8> data, interfaces::WorkerPool* pool = nullptr);

    /// Lazy + range-fetched over CDN. fetcher must outlive the table.
    static EncodingTable openLazyOnline(CdnFetcher* fetcher, const std::string& archiveKeyHex,
                                        u64 archiveOffset, u32 encodedSize,
                                        const KeyRing* keys = nullptr,
                                        interfaces::WorkerPool* pool = nullptr);

    class LazyEncodingBlob; // opaque; impls live in encoding.cpp

    /// Force-parse any pending lazy pages and build the EKey index.
    void ensureFullyParsed() const;

    /// True if header parsed (eager or lazy); distinct from entryCount()==0,
    /// which lazy tables legitimately return until the first page faults in.
    bool isValid() const;

    const EncodingEntry* findByCKey(std::span<const u8, 16> cKey, size_t matchBytes = 0) const;

    /// Warm the bucket a later findByCKey of @p cKey will probe.
    void prefetchCKey(std::span<const u8, 16> cKey) const;

    /// Second stage of the same warm-up: resolve the bucket (already warm from
    /// an earlier prefetchCKey) and touch the entry it points at. findByCKey
    /// costs two dependent misses, and a key alone cannot locate the second.
    void prefetchCKeyEntry(std::span<const u8, 16> cKey) const;

    const EncodingEntry* findByEKey(std::span<const u8, 16> eKey, size_t matchBytes = 0) const;

    /// Add @p entry for @ref serialize to write, with its BLTE encoding
    /// specification ("z", "n", "b:{65536*=z}"). Parsing a table leaves the
    /// specifications out: only a writer needs them.
    void insert(const EncodingEntry& entry, std::string eSpec = "n");
    /// Serialize in Blizzard's layout: CKey and EKey pages filled greedily, the last EKey page,
    /// unless full, ended by an end-marker slot (Blizzard's clients reject an EKey page that is
    /// neither full nor ended by one), and @p trailingESpec (the ESpec the table itself will be
    /// BLTE-encoded with) appended after the EKey pages, not NUL-terminated.
    std::vector<u8> serialize(std::string_view trailingESpec = {}) const;
    size_t entryCount() const;

    /// Forces ensureFullyParsed() in lazy mode.
    const std::vector<EncodingEntry>& entries() const;

private:
    static u64 cKeyOf(const EncodingEntry& entry) {
        return keyHash64(entry.cKey);
    }
    static u64 eKeyOf(const EncodingEntry& entry) {
        return keyHash64(entry.eKey);
    }

    mutable std::vector<EncodingEntry> m_entries;
    mutable RowIndex<EncodingEntry, cKeyOf> m_byCKey;
    mutable RowIndex<EncodingEntry, eKeyOf> m_byEKey;
    std::vector<std::string> m_eSpecs; ///< Of the first entries, as inserted.

    struct LazyState;
    mutable std::unique_ptr<LazyState> m_lazy;

    void parseCKeyPage(u32 pageIdx) const;
    static bool initLazyFromBlob(LazyState& state, std::unique_ptr<LazyEncodingBlob> blob);
};

} // namespace whiteout::storages::casc
