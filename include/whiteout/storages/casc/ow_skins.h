// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file ow_skins.h
 * @brief What each of Overwatch's skins swaps, from an install's resource graph.
 */

#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>

namespace whiteout::storages::casc {

/// One file a skin puts in the place of another; both are GUIDs.
struct OwSkinSwap {
    u64 source = 0;
    u64 target = 0;
};

struct OwSkin {
    u64 theme = 0; ///< Type `0A6`: what an unlock names it by.
    std::vector<OwSkinSwap> swaps;
};

/**
 * @brief The skins of a resource graph (`.trg`, beside the content manifests).
 * @param file The whole file. Changed in place when it is encrypted.
 * @param name Its name as the storage lists it, without a folder: the
 *             decryption depends on it.
 * @return std::nullopt when it cannot be read, as on a build without a key.
 * @bind skip — changes its input in place.
 */
std::optional<std::vector<OwSkin>> parseOwSkins(std::span<u8> file, std::string_view name);

} // namespace whiteout::storages::casc
