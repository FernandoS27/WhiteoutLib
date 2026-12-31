// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file store_checks.h
/// @brief Checks on a local store's metadata that RawStoreWriter and verifyStore() share. Both are
///        defined in raw_store_writer.cpp.
///
/// Internal header — not part of the public include path.
#pragma once

#include <whiteout/common_types.h>

#include <array>
#include <span>
#include <string>
#include <vector>

namespace whiteout::storages::casc {

/// Why @p bytes is not the CDN index @p key names, or an empty string if it is.
std::string indexDefect(const std::array<u8, 16>& key, std::span<const u8> bytes);

/// The configs one row of .build.info names, as lowercase hex.
struct BuildKeys {
    std::string build;
    std::string cdn;
};

/// The keys of every row, or nothing if there is no row or one lacks a valid key.
/// parseBuildInfo() is no help here: it pads a cut-off key instead of reporting it.
std::vector<BuildKeys> readBuildKeys(std::span<const u8> buildInfo);

} // namespace whiteout::storages::casc
