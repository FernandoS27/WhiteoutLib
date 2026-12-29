// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file guid.h
 * @brief How Overwatch names a file: a 64-bit GUID that carries its type.
 */

#include <string>
#include <string_view>

#include <whiteout/common_types.h>

namespace whiteout::models::ow {

/// 0 names nothing.
using Guid = u64;

/// The types this reader knows, by the game's own type ids.
enum class AssetType : u16 {
    None = 0,
    Map = 0x002,
    Entity = 0x003,
    Texture = 0x004,
    Animation = 0x006,
    Skeleton = 0x007,
    Material = 0x008,
    Model = 0x00C,
    Effect = 0x00D,
    Look = 0x01A,
    BlendTree = 0x020,
    BlendTreeSet = 0x021,
    ShaderReflection = 0x040,
    HeroUnlocks = 0x058,
    Hero = 0x075,
    Text = 0x07C,
    ClothSettings = 0x081,
    ShaderGroup = 0x085,
    Shader = 0x087,
    ShaderSource = 0x088,
    EffectPart = 0x08E,
    ClipEffect = 0x08F,
    Skin = 0x0A6,
    MaterialData = 0x0B3,
    Unlock = 0x0A5,
    MapPlacements = 0x0BC,
    HeroPose = 0x0BF,
    TeamColors = 0x0CE,
    LocalizedTexture = 0x0F1, ///< A Texture with words in it, stored by language.
    Environment = 0x117,
    HeroModel = 0x118, ///< What heroes since Overwatch 2 have in place of a Model.
    HeroLook = 0x119,
    VertexData = 0x161,
};

/// The type id: bits 48-59 in reverse order, plus one.
constexpr AssetType assetType(Guid guid) {
    u32 field = static_cast<u32>((guid >> 48) & 0xFFF);
    u32 reversed = 0;
    for (int i = 0; i < 12; ++i, field >>= 1) {
        reversed = (reversed << 1) | (field & 1);
    }
    return guid == 0 ? AssetType::None : static_cast<AssetType>(reversed + 1);
}

/// What tells two files of one type apart.
constexpr u64 assetIndex(Guid guid) {
    return guid & 0xFFFFFFFFFFFFull;
}

/// A model may have its most detailed level in a file of its own. That one's GUID
/// has this bit, and is otherwise the model's.
inline constexpr Guid kFinestLevel = 0x200000000ull;
constexpr bool isFinestLevel(Guid guid) {
    const AssetType type = assetType(guid);
    return (type == AssetType::Model || type == AssetType::HeroModel) && (guid & kFinestLevel) != 0;
}

/// The region every install carries: the global one.
inline constexpr std::string_view kGlobalRegion = "rdev";

/// The storage path of a file that is not localized. It has no extension:
/// CASC lookup finds an Overwatch file by its GUID with or without one.
std::string assetPath(Guid guid, std::string_view region = kGlobalRegion);

/// The storage path of a text file in @p locale (`enus`).
std::string textPath(Guid guid, std::string_view locale, std::string_view region = kGlobalRegion);

/// The GUID a storage path ends in, with or without an extension; 0 when it
/// does not end in sixteen hex digits.
Guid guidOfPath(std::string_view path);

} // namespace whiteout::models::ow
