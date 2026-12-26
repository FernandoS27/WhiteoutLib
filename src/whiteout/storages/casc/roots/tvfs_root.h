// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file tvfs_root.h
/// @brief TVFS root manifest parser (prefix-tree, WC3 Reforged).
///
/// Internal header — not part of the public include path.
#pragma once

#include "common/path_index.h"
#include "root.h"

#include <array>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace whiteout::interfaces {
class WorkerPool;
}

namespace whiteout::storages::casc {

/// Resolver function for VFS sub-manifest data.
/// Given an EKey (eKeySize bytes), returns a view of the decoded TVFS blob, or
/// empty on failure. The resolver owns the storage and must keep it alive for
/// the whole traversal — WoW retail resolves ~280 MB of sub-manifests, half of
/// it a single blob, so handing back copies dominated the parse.
using VfsResolver = std::function<std::span<const u8>(std::span<const u8> eKey)>;

/// Extra work the traversal does while a leaf name is still in cache.
///
/// WoW retail encodes locale/content flags, a FileDataId and a CKey in the leaf
/// name itself. Decoding there rather than in a second pass over the finished
/// table saves re-reading several million scattered strings, and a caller that
/// has a listfile is going to replace every one of those names anyway.
enum class TvfsLeafDecode : u8 {
    None,        ///< Store leaf names verbatim.
    Wow,         ///< Decode WoW leaf names into the entry and keep the name.
    WowDropPath, ///< Decode WoW leaf names and leave the entry's path empty.
};

class TvfsRoot final : public RootManifest {
public:
    /// Parse a single TVFS blob (no sub-container resolution).
    /// @param data     Raw (BLTE-decoded) TVFS root bytes.
    /// @param pool     Optional worker pool for parallel index building.
    /// @param buildIdx Build the path index. Pass false when a decorator
    ///                 (WowTvfsRoot) builds its own indices — avoids a wasted
    ///                 O(n) pass. Call ensureIndexed() later if needed.
    /// @return Parsed root, or nullptr on failure.
    static std::unique_ptr<TvfsRoot> parse(std::span<const u8> data,
                                           interfaces::WorkerPool* pool = nullptr,
                                           bool buildIdx = true,
                                           TvfsLeafDecode leafDecode = TvfsLeafDecode::None);

    /// Parse a TVFS blob with sub-container resolution (WC3 Reforged multi-VFS).
    /// When a leaf entry's EKey matches a known VFS sub-manifest, the entry is
    /// treated as a sub-container: a ':' separator is appended to the path and
    /// the sub-manifest is recursively parsed with that prefix. This matches
    /// CascLib's path reporting behavior.
    /// @param data      Raw (BLTE-decoded) TVFS root bytes.
    /// @param resolver  Resolves VFS sub-manifest EKeys to decoded data.
    /// @param vfsEKeys  EKeys of known VFS sub-manifests (matched by first eKeySize bytes).
    /// @param pool      Optional worker pool for parallel index building.
    /// @param buildIdx  Build the path index (see single-arg overload).
    static std::unique_ptr<TvfsRoot> parse(std::span<const u8> data, const VfsResolver& resolver,
                                           const std::vector<std::array<u8, 16>>& vfsEKeys,
                                           interfaces::WorkerPool* pool = nullptr,
                                           bool buildIdx = true,
                                           TvfsLeafDecode leafDecode = TvfsLeafDecode::None);

    /// Leaf handling this root was parsed with. Decorators use it to tell
    /// whether the entries already carry decoded metadata.
    TvfsLeafDecode leafDecode() const {
        return m_leafDecode;
    }

    /// Build the path index if it hasn't been built yet. No-op otherwise.
    void ensureIndexed(interfaces::WorkerPool* pool = nullptr);

    /// Move the entry table out, leaving this root empty. Used by decorators
    /// (WowTvfsRoot) that transform the entries in place — avoids a second
    /// allocation + copy of a multi-million-element vector.
    EntryTable takeEntries();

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
        return RootFormat::Tvfs;
    }

protected:
    const std::vector<RootEntry>& entries() const override {
        return m_table.entries;
    }
    std::vector<RootEntry>& mutableEntries() override {
        return m_table.entries;
    }

private:
    EntryTable m_table;
    TvfsLeafDecode m_leafDecode = TvfsLeafDecode::None;

    /// Exact path lookup. Of entries with one path the last listed comes first.
    PathIndex m_byPath;

    void buildIndex(interfaces::WorkerPool* pool);
};

} // namespace whiteout::storages::casc
