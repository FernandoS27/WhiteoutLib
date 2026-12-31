// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file manifest_layout.h
/// @brief Parse code shared by the manifest readers and InstallRoot.
///
/// Internal header — not part of the public include path.
#pragma once

#include <whiteout/storages/casc/manifests.h>

#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace whiteout::storages::casc {

/// The tags of a manifest; their masks stay in the manifest bytes.
struct ManifestTags {
    std::vector<ManifestTag> tags;
    std::vector<size_t> maskOffsets; ///< Per tag, into the manifest bytes.

    /// @p data must be the bytes the tags were read from.
    bool covers(std::span<const u8> data, u32 entry, u32 entryCount, u32 tag) const {
        // Bits are MSB-first.
        return entry < entryCount && tag < tags.size() &&
               (data[maskOffsets[tag] + entry / 8] & (0x80u >> (entry % 8))) != 0;
    }
};

struct InstallLayout {
    struct File {
        std::string_view name; ///< Points into the parsed bytes.
        const u8* hash;        ///< hashSize bytes.
        u32 size;
    };

    u8 hashSize = 0;
    ManifestTags tags;
    std::vector<File> files;
    size_t end = 0; ///< Offset of the first byte after the last file.
};

/// Parse an install manifest. The version byte and any bytes after the last file are left to the
/// caller.
std::optional<InstallLayout> parseInstallLayout(std::span<const u8> data);

} // namespace whiteout::storages::casc
