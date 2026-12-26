// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file root.h
/// @brief Abstract CASC root manifest interface + auto-detection.
///
/// Internal header — not part of the public include path.
#pragma once

#include "common/entry_path.h"

#include <whiteout/common_types.h>
#include <whiteout/interfaces.h>
#include <whiteout/storages/casc/types.h>
#include <whiteout/utils/job_group.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whiteout::storages::casc {

// Locale and content flags are defined in the public <whiteout/storages/casc/types.h>.
// Use LocaleMasks:: and ContentFlags:: from there. No duplicate definitions needed.

/// Invalid file-data-ID sentinel.
constexpr u32 kInvalidFileDataId = 0xFFFFFFFF;

/// Callback to resolve a content key (CKey) to raw file data.
/// Used by root parsers that need to fetch sub-resources during parsing
/// (e.g. D3 sub-directories, Overwatch CMF files).
using CKeyResolver = std::function<std::vector<u8>(std::span<const u8, 16> cKey)>;

/// A single entry from a root manifest. There are millions of them in one
/// install, so it owns nothing: its path points into its root's text.
struct RootEntry {
    /// @ref snoFormat of an entry that needs no header made up.
    static constexpr u32 kNoSnoHeader = 0xFFFFFFFF;

    std::array<u8, 16> cKey{};
    std::array<u8, 16> eKey{}; ///< EKey (if available, e.g. from TVFS).
    u64 fileNameHash = 0;      ///< Jenkins hash (WoW path lookup).
    u64 fileSize = 0;          ///< Cached uncompressed size (resolved from encoding).
    EntryPath path;            ///< Resolved path (if available).
    u32 fileDataId = kInvalidFileDataId; ///< WoW-specific file-data ID.
    u32 localeFlags = 0;
    u32 contentFlags = 0;

    /// Container sub-entry support.  When containerOffset != 0 this entry
    /// refers to a slice of a larger container file (e.g. D4 combined meta).
    /// The storage layer decodes the full container and cuts the slice out of
    /// it (sliceContainer, storage/container_slice.h).
    u32 containerOffset = 0; ///< Byte offset within the decoded container (0 = whole file).
    u32 containerSize = 0;   ///< Size of the sub-entry within the container.
    u32 snoFormat = kNoSnoHeader; ///< Format hash of the SNO header to put before the slice.
};
static_assert(sizeof(RootEntry) == 88);

/// A root's entries, and the text their paths point into.
struct EntryTable {
    std::vector<RootEntry> entries;
    TextPool text;
};

/// Select the best matching root entry based on locale/content flags.
/// Returns nullptr only if @p entries is empty.
///
/// @param isAvailable Probe for whether an entry's data can actually be read.
///        One id often carries several variants and a partly-downloaded install
///        may hold only one of them, so a candidate that fails the probe is kept
///        only until a readable candidate turns up.
template <typename AvailFn>
inline const RootEntry* selectBestEntry(const std::vector<const RootEntry*>& entries,
                                        u32 localeFlags, AvailFn&& isAvailable) {
    const RootEntry* firstMatch = nullptr;
    for (auto* e : entries) {
        if (e->contentFlags & ContentFlags::DoNotLoad)
            continue;
        if (localeFlags != 0 && e->localeFlags != 0 && (e->localeFlags & localeFlags) == 0)
            continue;
        if (isAvailable(*e))
            return e;
        if (!firstMatch)
            firstMatch = e;
    }
    if (firstMatch)
        return firstMatch;
    return entries.empty() ? nullptr : entries[0];
}

inline const RootEntry* selectBestEntry(const std::vector<const RootEntry*>& entries,
                                        u32 localeFlags) {
    return selectBestEntry(entries, localeFlags, [](const RootEntry&) { return true; });
}

/// Abstract base class for CASC root manifest parsers.
class RootManifest {
public:
    virtual ~RootManifest() = default;

    /// Find entries matching a path (normalized + Jenkins-hashed internally).
    virtual std::vector<const RootEntry*> findByPath(const std::string& path) const = 0;

    /// Find entries matching an already-normalized path (lowercase, backslash-separated,
    /// no leading/trailing separators). Skips the redundant normalizeCascPath() call.
    /// Default implementation delegates to findByPath().
    virtual std::vector<const RootEntry*> findByNormalizedPath(
        const std::string& normalizedPath) const {
        return findByPath(normalizedPath);
    }

    /// Check whether any entry exists for an already-normalized path.
    /// Default scans findByNormalizedPath but subclasses can override for O(1).
    virtual bool hasPath(const std::string& normalizedPath) const {
        return !findByNormalizedPath(normalizedPath).empty();
    }

    /// Check whether any entry exists for a FileDataId.
    /// Default scans findByFileDataId but subclasses can override for O(1).
    virtual bool hasFileDataId(u32 fileDataId, FileIdHint hint = FileIdHint::None) const {
        return !findByFileDataId(fileDataId, hint).empty();
    }

    /// Find entries by WoW-style FileDataId (returns empty for non-WoW roots).
    /// @param hint Sub-type hint (used by D4 to select child/meta/payload/etc.).
    virtual std::vector<const RootEntry*> findByFileDataId(
        u32 fileDataId, FileIdHint hint = FileIdHint::None) const = 0;

    /// Find entries by content key (linear scan — override for faster lookup).
    virtual std::vector<const RootEntry*> findByCKey(std::span<const u8, 16> cKey) const {
        std::vector<const RootEntry*> results;
        for (auto& e : entries()) {
            if (std::memcmp(e.cKey.data(), cKey.data(), 16) == 0)
                results.push_back(&e);
        }
        return results;
    }

    /// Enumerate all entries, in @ref entries() order, with each entry's index
    /// into it. Callback returns false to stop.
    ///
    /// The index is what lets a caller keep a side table keyed on entries. The
    /// path is whole, and good until the callback returns; it is handed over
    /// beside the entry because Overwatch's assets hold none, only what theirs
    /// is made from.
    virtual void enumerateIndexed(
        const std::function<bool(const RootEntry&, size_t, std::string_view path)>& callback)
        const {
        auto const& all = entries();
        std::string path;
        for (size_t i = 0; i < all.size(); ++i) {
            if (!callback(all[i], i, all[i].path.into(path)))
                break;
        }
    }

    /// Enumerate all entries. Callback returns false to stop.
    void enumerate(
        const std::function<bool(const RootEntry&, std::string_view path)>& callback) const {
        enumerateIndexed([&callback](const RootEntry& e, size_t, std::string_view path) {
            return callback(e, path);
        });
    }

    /// Enumerate entries whose path starts with @p prefix, to the letter.
    void enumerateUnder(
        std::string_view prefix,
        const std::function<bool(const RootEntry&, std::string_view path)>& callback) const {
        enumerate([&](const RootEntry& e, std::string_view path) {
            return !path.starts_with(prefix) || callback(e, path);
        });
    }

    /// Total number of root entries.
    virtual size_t entryCount() const {
        return entries().size();
    }

    /// Which root format this manifest represents.
    virtual RootFormat format() const = 0;

    /// Pre-resolve additional data for all entries (e.g. file sizes from
    /// encoding). The callback is given each entry and its index, so it can
    /// also fill side tables the storage layer keys on entries.
    ///
    /// With a @p pool the callback runs over disjoint stretches of the entries
    /// at once, which is worth having once a root holds millions of them —
    /// Overwatch's holds twenty-four million, and the lookup behind this is a
    /// cache miss per entry. The callback then has to tolerate that: writing to
    /// its own entry or to per-index storage is fine, sharing a cursor or a
    /// std::vector<bool> is not.
    template <typename Fn>
    void resolveEntries(Fn&& fn, interfaces::WorkerPool* pool = nullptr) {
        auto& all = mutableEntries();
        constexpr size_t kMinParallel = 1u << 16;
        if (pool == nullptr || all.size() < kMinParallel) {
            for (size_t i = 0; i < all.size(); ++i)
                fn(all[i], i);
            return;
        }

        size_t const threads = std::max<size_t>(pool->threadCount(), 1);
        size_t const chunk =
            std::max<size_t>((all.size() + threads * 4 - 1) / (threads * 4), 1u << 14);
        size_t const chunks = (all.size() + chunk - 1) / chunk;

        utils::JobGroup jobGroup;
        jobGroup.add(chunks);
        for (size_t c = 0; c < chunks; ++c) {
            interfaces::WorkerTask task;
            task.fn = [&, c]() {
                size_t const begin = c * chunk;
                size_t const end = std::min(begin + chunk, all.size());
                for (size_t i = begin; i < end; ++i)
                    fn(all[i], i);
                jobGroup.done();
            };
            pool->submit(task);
        }
        jobGroup.wait();
    }

    /// Auto-detect root format from raw (BLTE-decoded) data and construct
    /// the correct parser.
    /// @param data  Raw root file data.
    /// @return Parsed manifest, or nullptr on failure.
    static std::unique_ptr<RootManifest> parse(std::span<const u8> data);

protected:
    /// Access the flat entry storage. Subclasses must override this.
    virtual const std::vector<RootEntry>& entries() const = 0;

    /// Mutable access to entries (for pre-resolution during load).
    virtual std::vector<RootEntry>& mutableEntries() = 0;
};

// Well-known root format magic signatures.
namespace RootSignature {
constexpr u32 kMFST = 0x4D465354;       ///< 'TSFM' WoW root signature (build 30080+).
constexpr u32 kTVFS = 0x53465654;       ///< 'TVFS' (WC3 Reforged / TVFS root).
constexpr u32 kMNDX = 0x58444E4D;       ///< 'MNDX' (SC2, HotS trie-based root).
constexpr u32 kD3Root = 0x8007D0C4;     ///< Diablo 3 root directory signature.
constexpr u32 kD3Dir = 0xEAF1FE87;      ///< Diablo 3 subdirectory signature.
constexpr u32 kD3Packages = 0xAABB0002; ///< Diablo 3 packages signature.
} // namespace RootSignature

} // namespace whiteout::storages::casc
