// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/textures/d2r_texture/sprite.h>

#include <algorithm>
#include <cstring>

#include "d2r_texture_internal.h"

namespace whiteout::textures::d2r_texture {

namespace {

/// "SpA1" as a little-endian u32.
constexpr u32 kSpriteMagic = 0x31417053u;

#pragma pack(push, 1)
/// The pixels follow it.
struct SpriteHeader {
    u32 magic;
    u16 format; ///< A `.texture`'s codes; 31 (RGBA8) for every icon.
    u16 frameWidth;
    u32 width; ///< Of the whole strip
    u32 height;
    u32 reserved0;
    u32 frameCount;
    u32 reserved1[2];
    u32 dataSize;
    u32 reserved2;
};
#pragma pack(pop)
static_assert(sizeof(SpriteHeader) == 40);

} // namespace

std::optional<Sprite> parseSprite(std::span<const u8> bytes) {
    SpriteHeader header{};
    if (bytes.size() < sizeof(header)) {
        return std::nullopt;
    }
    std::memcpy(&header, bytes.data(), sizeof(header));
    // A side past this is no picture of an interface's.
    constexpr u32 kMostPixels = 16384;
    const auto format = d2r_format_to_pixel_format(header.format);
    if (header.magic != kSpriteMagic || !format || header.width == 0 || header.height == 0 ||
        header.width > kMostPixels || header.height > kMostPixels) {
        return std::nullopt;
    }
    Sprite sprite{Texture::create2D(format->format, header.width, header.height, 1), header.frameWidth,
                  std::max(header.frameCount, 1u)};
    sprite.sheet.setSrgb(format->is_srgb);
    const auto pixels = sprite.sheet.mipData(0);
    if (bytes.size() - sizeof(header) < pixels.size()) {
        return std::nullopt;
    }
    std::memcpy(pixels.data(), bytes.data() + sizeof(header), pixels.size());
    if (sprite.frameWidth == 0 || sprite.frameWidth > header.width) {
        sprite.frameWidth = header.width;
    }
    return sprite;
}

} // namespace whiteout::textures::d2r_texture
