// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file mndx_root.h
/// @brief MNDX trie-based root manifest parser (StarCraft II, Heroes of the Storm).
///
/// Internal header — not part of the public include path.
#pragma once

#include "../tables/flat_hash_map.h"
#include "root.h"

#include <whiteout/storages/casc/types.h>

#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whiteout::interfaces {
class WorkerPool;
}

namespace whiteout::storages::casc {

/// Header words of an MNDX root:
/// https://github.com/sc2-arcade-watcher/sc2-file-format-docs/blob/7a825a66a9f09170971242a7b0f2066a91146d23/mndx-root.md#layout
struct MndxHeaderInfo {
    u32 headerVersion = 0;
    u32 formatVersion = 0;
    u32 buildId = 0;  ///< Header version 2 only, else 0.
    u32 buildId2 = 0; ///< Header version 2 only, else 0.
};

/// Per-record data the shared RootEntry cannot carry. Parallel to the entry
/// vector: recordInfo(i) describes entries()[i].
struct MndxRecordInfo {
    u32 packageIndex = 0;  ///< MAR0 item (record bits 0-23).
    u32 contentSize = 0;   ///< Decoded size in bytes.
    u32 recordIndex = 0;   ///< Position in the on-disk record table.
    u32 groupIndex = 0;    ///< MAR1 item that owns the record.
    u32 relPathOffset = 0; ///< Offset of the package-relative MAR1 path inside RootEntry::path.
    u8 tier = 0;           ///< Record bits 24-29 (0..63).
};

class MndxRoot final : public RootManifest {
public:
    /// Parse an MNDX root file.
    /// @param data  Raw (BLTE-decoded) MNDX root bytes.
    /// @param pool  Optional worker pool; when given, the path index is built
    ///              eagerly with the hashing fanned out over it. Without one
    ///              the index is built lazily on first path lookup.
    /// @return Parsed root, or nullptr on failure.
    static std::unique_ptr<MndxRoot> parse(std::span<const u8> data,
                                           interfaces::WorkerPool* pool = nullptr);

    // --- RootManifest interface ---
    std::vector<const RootEntry*> findByPath(const std::string& path) const override;
    std::vector<const RootEntry*> findByNormalizedPath(
        const std::string& normalizedPath) const override;
    bool hasPath(const std::string& normalizedPath) const override;
    std::vector<const RootEntry*> findByFileDataId(
        u32 fileDataId, FileIdHint hint = FileIdHint::None) const override;
    bool hasFileDataId(u32, FileIdHint = FileIdHint::None) const override {
        return false;
    }
    RootFormat format() const override {
        return RootFormat::Mndx;
    }

    MndxRoot();
    ~MndxRoot() override;

    // --- Lookups as in the client: package, file, content by package ---

    /// The client's path normalization: copy at most 260 bytes (longer input is silently
    /// truncated), ASCII A-Z -> lowercase, '\\' -> '/', non-ASCII bytes untouched, then ONE
    /// trailing '/' removed. Leading separators are NOT stripped.
    static std::string normalizeGamePath(std::string_view path);

    /// MAR0 lookup: package path -> package index (case-insensitive, '\\' == '/').
    std::optional<u32> findPackage(std::string_view packagePath) const;

    /// MAR1 lookup: package-relative file path -> group (MAR1 item), nullopt if unknown.
    std::optional<u32> findGroup(std::string_view file) const;

    /// Package-scoped lookup: the record of @p file whose package index is exactly
    /// @p packageIndex. No fallback to other or enclosing (nested) packages.
    const RootEntry* findInPackage(u32 packageIndex, std::string_view file) const;
    const RootEntry* findInPackage(std::string_view packagePath, std::string_view file) const;

    /// Package-list lookup: the first package in list order that holds @p file wins.
    const RootEntry* findByPackageList(std::span<const u32> packageIndexes,
                                       std::string_view file) const;

    // --- MAR2 (full names): original case and folder enumeration ---

    /// Original-case full name of entry @p i ("<package path>/<file path>", the package part
    /// lowercase as stored, the file part in its original case); empty if MAR2 has no such
    /// name. Records of nested packages that share a full name share this one MAR2 name. The
    /// first call enumerates MAR2 once (about 70 MB for SC2); thread-safe.
    const std::string& originalName(size_t i) const;

    /// Folder listing modeled on the client's FolderIterator: files whose MAR2 name starts with
    /// the raw bytes of package @p packageIndex's path, recursively, in MAR2 trie order. Names
    /// are the MAR2 name from offset len(package path) + 1, original case, or the full name
    /// when @p fullNames. The match is a raw prefix, so a sibling package whose path merely
    /// extends this one's ("foo.sc2modx" vs "foo.sc2mod") also matches, as in that code.
    /// Files of nested packages appear under their enclosing package too.
    std::vector<std::string> listFolder(u32 packageIndex, bool fullNames = false) const;

    /// MAR2 masked search: every full name starting with the raw bytes of @p mask, in trie order.
    std::vector<std::string> searchFullNames(std::string_view mask) const;

    /// MAR2 exact lookup: item id of @p exactName (original case, byte-exact), if present.
    std::optional<u32> findFullName(std::string_view exactName) const;

    /// MAR2 item id -> original-case name (enumerates MAR2 on first use); empty if out of range.
    const std::string& fullNameAt(u32 item) const;

    /// All records as public value records (internal entry order). eKey stays zero.
    std::vector<MndxRecord> records() const;

    // --- MNDX-specific accessors ---
    const MndxHeaderInfo& headerInfo() const {
        return m_header;
    }
    /// MAR0 package paths, indexed by MndxRecordInfo::packageIndex.
    const std::vector<std::string>& packages() const {
        return m_packages;
    }
    size_t recordCount() const {
        return m_entries.size();
    }
    /// Entry i, in MAR1-enumeration order (not record-table order).
    const RootEntry& entryAt(size_t i) const {
        return m_entries[i];
    }
    const MndxRecordInfo& recordInfo(size_t i) const {
        return m_info[i];
    }
    /// Package-relative (MAR1) path of entry i.
    std::string relativePath(size_t i) const {
        return m_entries[i].path.substr(m_info[i].relPathOffset);
    }

protected:
    const std::vector<RootEntry>& entries() const override {
        return m_entries;
    }
    std::vector<RootEntry>& mutableEntries() override {
        return m_entries;
    }

private:
    /// Sentinel terminating a path-collision chain.
    static constexpr u32 kNoPathChain = 0xFFFFFFFFu;

    std::vector<RootEntry> m_entries;
    std::vector<MndxRecordInfo> m_info; ///< Parallel to m_entries.
    std::vector<std::string> m_packages;
    MndxHeaderInfo m_header;

    /// The MAR0 / MAR1 tries kept for exact lookups (defined in the .cpp).
    struct MarSet;
    std::unique_ptr<MarSet> m_mars;
    /// MAR2 item index -> original-case full name, and entry -> MAR2 item (lazy, see
    /// originalName()).
    mutable std::once_flag m_fullNamesOnce;
    mutable std::vector<std::string> m_fullNames;
    mutable std::vector<u32> m_entryFullName;
    void buildFullNames() const;

    /// recordIndex -> index into m_entries / m_info.
    std::vector<u32> m_recToEntry;
    /// Group g owns records [m_groupFirstRecord[g], m_groupFirstRecord[g + 1]).
    std::vector<u32> m_groupFirstRecord;

    /// Path index: normalized-path hash → head entry, chained through
    /// m_pathChain in ascending entry order. Same layout as WowTvfsRoot's.
    mutable FlatHashMap<u32> m_byPathHead;
    mutable std::vector<u32> m_pathChain;
    mutable std::once_flag m_pathIndexOnce;

    /// Build the path index now, fanning the hashing out over @p pool. Only
    /// safe from a thread that is not itself one of that pool's workers;
    /// parse() calls it on the open thread.
    void buildPathIndex(interfaces::WorkerPool* pool);

    /// Build the path index on the calling thread if it hasn't been built yet.
    void ensurePathIndex() const;

    void buildPathIndexImpl(interfaces::WorkerPool* pool) const;

    std::vector<const RootEntry*> findByPathKey(const std::string& normalizedKey) const;
};

} // namespace whiteout::storages::casc
