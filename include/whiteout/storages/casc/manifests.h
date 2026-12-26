// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/**
 * @file manifests.h
 * @brief Offline readers for the install and download manifests.
 *
 * Both are built from decoded (BLTE-decoded) manifest bytes, with no CASC install or CDN access,
 * and own their data. A manifest lists entries and tags (platform, locale, ...); each tag covers
 * a subset of the entries.
 *
 * open() refuses truncated input and also bytes left over after the last field: with only known
 * versions accepted, either means the layout was not understood.
 *
 * @code
 *   auto install = InstallManifest::open(installBytes);
 *   auto tags = install->tags();
 *   for (u32 i = 0; i < install->entryCount(); ++i)
 *       if (install->hasTag(i, windowsTag))       // index into tags
 *           use(*install->entry(i));
 * @endcode
 */
#pragma once

#if !defined(WHITEOUT_HAS_CASC)
#error                                                                                             \
    "<whiteout/storages/casc/manifests.h> requires CASC support. Configure with -DWHITEOUT_ENABLE_CASC=ON and link against the whiteout_casc target."
#endif

#include <whiteout/common_types.h>

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace whiteout::storages::casc {

/// A manifest tag. The entries it covers are queried with hasTag().
struct ManifestTag {
    std::string name;
    u16 type = 0; ///< Tag group (platform, architecture, locale, ...).
};

/// A file of the install manifest.
struct InstallEntry {
    std::string name;          ///< Path as stored in the manifest.
    std::array<u8, 16> cKey{}; ///< First 16 bytes when the manifest's hashes are longer.
    u32 size = 0;
};

/// An entry of the download manifest.
struct DownloadEntry {
    std::array<u8, 16> eKey{};
    u64 encodedSize = 0;
    u8 priority = 0;             ///< Raw byte; basePriority() is not applied to it.
    std::optional<u32> checksum; ///< Set if the manifest carries checksums.
    /// Flag bytes (version 2 and later). Points into the manifest it was read from.
    std::span<const u8> flags;
};

/// Offline install manifest reader (version 1, hash sizes 16 and 32).
class InstallManifest {
public:
    ~InstallManifest();
    InstallManifest(const InstallManifest&) = delete;
    InstallManifest& operator=(const InstallManifest&) = delete;
    InstallManifest(InstallManifest&& other) noexcept;
    InstallManifest& operator=(InstallManifest&& other) noexcept;

    /// @param data The decoded install manifest; not referenced after the call.
    /// @return The manifest, or std::nullopt if @p data is malformed.
    static std::optional<InstallManifest> open(std::span<const u8> data);

    /// @return Manifest version, 0 for a moved-from object.
    u8 version() const;

    /// @return Every tag; its position is the tag index of hasTag().
    std::vector<ManifestTag> tags() const;

    u32 entryCount() const;

    /// @return Entry @p index, or std::nullopt if out of range.
    std::optional<InstallEntry> entry(u32 index) const;

    /// @return True if tag @p tag covers entry @p entry; false if either is out of range.
    bool hasTag(u32 entry, u32 tag) const;

private:
    struct Impl;
    explicit InstallManifest(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

/// Offline download manifest reader (versions 1 to 3). Entries are decoded one at a time.
class DownloadManifest {
public:
    ~DownloadManifest();
    DownloadManifest(const DownloadManifest&) = delete;
    DownloadManifest& operator=(const DownloadManifest&) = delete;
    DownloadManifest(DownloadManifest&& other) noexcept;
    DownloadManifest& operator=(DownloadManifest&& other) noexcept;

    /// @param data The decoded download manifest; copied.
    /// @return The manifest, or std::nullopt if @p data is malformed.
    static std::optional<DownloadManifest> open(std::span<const u8> data);

    /// @return Manifest version, 0 for a moved-from object.
    u8 version() const;

    /// @return The header's base priority (version 3), otherwise 0.
    u8 basePriority() const;

    /// @return Every tag; its position is the tag index of hasTag().
    std::vector<ManifestTag> tags() const;

    u32 entryCount() const;

    /// @return Entry @p index, or std::nullopt if out of range.
    std::optional<DownloadEntry> entry(u32 index) const;

    /// @return True if tag @p tag covers entry @p entry; false if either is out of range.
    bool hasTag(u32 entry, u32 tag) const;

private:
    struct Impl;
    explicit DownloadManifest(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace whiteout::storages::casc
