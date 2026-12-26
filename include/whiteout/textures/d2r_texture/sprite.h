// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file sprite.h
 * @brief Reads Diablo II Resurrected's `.sprite` files: its interface pictures,
 *        an item's icon among them (`data/hd/global/ui/items/`).
 */

#include <optional>
#include <span>

#include <whiteout/common_types.h>
#include <whiteout/textures/texture.h>

namespace whiteout::textures::d2r_texture {

/// A `.sprite`: a strip of frames side by side, one picture for most.
struct Sprite {
    Texture sheet;
    u32 frameWidth = 0;
    u32 frameCount = 1;
};

/// nullopt for bytes that are no `.sprite`, or one of a format not known here.
std::optional<Sprite> parseSprite(std::span<const u8> bytes);

} // namespace whiteout::textures::d2r_texture
