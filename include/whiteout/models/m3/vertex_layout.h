// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file vertex_layout.h
 * @brief Where each element of an `.m3` vertex record sits, from `MODL.vertexFlags`.
 *
 * The file states no offsets. The game adds up what the flag word declares, in
 * one fixed order (StarCraft II 4.8, sub_1021C6A00 for the size and
 * sub_1021C6730 for the offsets). The parser, the converter's encoder and a
 * renderer describing the raw blob all ask here, so they cannot disagree.
 */

#include <array>
#include <cstddef>

#include <whiteout/models/m3/types.h>

namespace whiteout::m3 {

/// What every shipped declaration states besides its optional elements: the
/// position, bone weights, bone indices, normal and tangent. A record always
/// holds them, so a word that leaves them out is read as if it did not (files
/// this library once wrote state their UV bits alone).
inline constexpr u32 kBaseVertexFlags = 0x01800061u;

/// Byte offsets into one vertex record. The position is at 0.
///
/// The normal, UVs and tangent each have a second, float form in the game's
/// rule. It is counted here, so what follows it is placed right, but no shipped
/// model stores one and the accessors decode the packed form alone.
struct VertexLayout {
    static constexpr std::size_t kMaxUvSets = 4;

    std::size_t stride = 0;
    std::size_t boneWeights = 0;
    std::size_t boneIndices = 0;
    std::size_t normal = 0;
    std::size_t color = 0; ///< Read only when `hasColor`.
    std::array<std::size_t, kMaxUvSets> uvs{};
    std::size_t uvCount = 0;
    std::size_t tangent = 0;
    std::size_t customData = 0; ///< Read only when `hasCustomData`.
    bool hasColor = false;
    bool hasCustomData = false;
};

/// The layout @p flags declares.
constexpr VertexLayout VertexLayoutOf(VertexFormatFlag flags) {
    const u32 bits = static_cast<u32>(flags) | kBaseVertexFlags;
    const auto has = [bits](u32 bit) { return (bits & bit) != 0; };

    VertexLayout out;
    std::size_t at = 12; // The position.
    const auto place = [&at](std::size_t size) {
        const std::size_t offset = at;
        at += size;
        return offset;
    };
    const auto skip = [&](u32 bit, std::size_t size) {
        if (has(bit)) {
            at += size;
        }
    };

    skip(0x80000002u, 16); // A float4 position beside the float3 one.
    out.boneWeights = place(4);
    out.boneIndices = place(4);
    out.normal = place(has(0x80u) ? 12 : 4);
    skip(0x100u, 4); // Point size.
    out.hasColor = has(static_cast<u32>(VertexFormatFlag::VertexColor));
    if (out.hasColor) {
        out.color = place(4);
    }
    skip(0x400u, 4);  // A second colour.
    skip(0x800u, 4);  // Two packed texture coordinates.
    skip(0x1000u, 4);
    for (u32 set = 0; set < VertexLayout::kMaxUvSets; ++set) {
        const bool floats = has(0x2000u << set);
        if (floats || has(static_cast<u32>(VertexFormatFlag::UV1) << set)) {
            out.uvs[out.uvCount++] = place(floats ? 8 : 4);
        }
    }
    out.tangent = place(has(0x200000u) ? 12 : 4);
    if (has(0x2400000u)) {
        place(has(0x400000u) ? 12 : 4); // A binormal.
    }
    skip(0x4000000u, 12); // Two float3 and two float texture coordinates.
    skip(0x8000000u, 12);
    skip(0x10000000u, 4);
    skip(0x20000000u, 4);
    out.hasCustomData = has(static_cast<u32>(VertexFormatFlag::CustomData));
    if (out.hasCustomData) {
        out.customData = place(4);
    }
    out.stride = at;
    return out;
}

} // namespace whiteout::m3
