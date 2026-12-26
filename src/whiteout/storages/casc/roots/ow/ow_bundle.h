// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file ow_bundle.h
/// @brief Overwatch asset bundle reader.
///
/// Two assets in five have no file of their own: the CMF lists a content key
/// for them, but the encoding table has never heard of it. They sit inside a
/// bundle — type 0x09C, which the client registers as binary_package_data —
/// that packs a dozen or so small assets back to back behind a table of
/// contents. The table says where each asset starts; how long it is, only the
/// CMF knows.
///
/// Internal header — not part of the public include path.
#pragma once

#include <whiteout/common_types.h>

#include <optional>
#include <span>
#include <vector>

namespace whiteout::storages::casc::ow {

/// Asset type id of a bundle, and the first GUID that can carry it.
inline constexpr u32 kBundleTypeId = 0x09C;
inline constexpr u64 kBundleGuidBase = 0x0D90000000000000ULL;

/// One asset in a bundle's table of contents.
struct BundleEntry {
    u64 guid = 0;
    u32 offset = 0; ///< From the start of the bundle file.
};

/// Read a bundle's table of contents. Covers the layout Overwatch 1.48 brought
/// in; the one before it has an extra header field.
/// @return nullopt when the table does not fit the file or an asset starts
///         outside the space behind it.
std::optional<std::vector<BundleEntry>> parseBundle(std::span<const u8> data);

} // namespace whiteout::storages::casc::ow
