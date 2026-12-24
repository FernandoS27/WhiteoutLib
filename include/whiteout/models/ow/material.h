// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file material.h
 * @brief What an Overwatch model is drawn with: a look (`01A`, or `119` for a
 *        `118` model) names a material (`008`) for each of the model's keys, and
 *        the material's data (`0B3`) holds its textures and constants.
 */

#include <array>
#include <bit>
#include <cstddef>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/ow/guid.h>

namespace whiteout::models::ow {

struct LookEntry {
    u64 key = 0; ///< One of Model::materialKeys.
    Guid material = 0;
};

struct Look {
    std::vector<LookEntry> entries;
    /// The parts of the model shown to begin with, of Model::partIds; any other of
    /// them is hidden.
    std::vector<u32> shownParts;

    /// 0 when the look has no such key. What has that key is not drawn with this
    /// look: a hero model also holds the arms its player sees.
    Guid find(u64 key) const;
};

struct Material {
    /// Bits of @ref state, by what the materials that have them share.
    static constexpr u32 kEffect = 0x100;     ///< Lights itself: glows, screens, shields.
    static constexpr u32 kBlended = 0x400;    ///< Drawn after the solid ones: glass, hair, effects.
    static constexpr u32 kFoliage = 0x400000; ///< Leaves and grass: cut out, seen from both sides.

    Guid shaderGroup = 0;  ///< Type `085`.
    Guid shaderSource = 0; ///< Type `088`.
    Guid data = 0;         ///< Type `0B3`.
    u32 state = 0;
};

/// Type `085`: the shaders (`087`) a material is drawn with, each in the place
/// of its pass.
struct ShaderGroup {
    /// The one that draws depth alone, and so reads no map but the opacity.
    static constexpr size_t kDepth = 20;

    std::vector<Guid> shaders;
};

/// Texture slots. The game identifies a slot by the CRC-32 of its lowercase
/// name; the names in comments hash to these values.
///
/// A packed map's red is a reflectance: up to a half it is a dielectric's, a
/// half being 3.5%, and from there to one it is how metallic the surface is. Its green and blue are the same glossiness.
namespace slots {
inline constexpr u32 kBaseColor = 0xAD10F602;    ///< `basecolor`; alpha is occlusion.
inline constexpr u32 kBaseNormal = 0x169615AA;   ///< `basenormal`
inline constexpr u32 kBaseEmissive = 0xBCBE747D; ///< `baseemissive`; a mask over the base colour.
inline constexpr u32 kBaseAo = 0xC6D17199;       ///< `baseao`; replaces the base colour's alpha.
inline constexpr u32 kBaseMask =
    0x5862A480; ///< `basemask`; cuts the surface out where its red is under a half.
inline constexpr u32 kPacked = 0x20AF06CE;         ///< Unnamed; a packed map, see above.
inline constexpr u32 kPackedAlt = 0x65BCF745;      ///< Unnamed; the same on a few materials.
inline constexpr u32 kPackedDecal = 0xB96FB351;    ///< Unnamed; the same on decals.
inline constexpr u32 kPackedGlass = 0x49E57F4E;    ///< Unnamed; the same on glass.
inline constexpr u32 kColor = 0x665648E9;          ///< `color`; on decals and leaves.
inline constexpr u32 kLeafColor = 0xB85EA8CF;      ///< Unnamed; what leaves have for `color`.
inline constexpr u32 kUnlitColor = 0xA47EC15D;     ///< Unnamed; the one map of a flat material.
inline constexpr u32 kAo = 0xE03234D0;             ///< `ao`
inline constexpr u32 kTintMap = 0x0403F89A;        ///< `tintmap`; only glass has it.
inline constexpr u32 kWindOffset = 0x558F7064;     ///< `windoffset`; only leaves have it.
inline constexpr u32 kEmissiveColor = 0xEDCD5483;  ///< `emissivecolor`
inline constexpr u32 kNormal = 0x218568E4;         ///< `normal`
inline constexpr u32 kNormalMap = 0x0DB044E6;      ///< `normalmap`
inline constexpr u32 kDiffuseColor = 0x49E5C1E3;   ///< `diffusecolor`
inline constexpr u32 kAlbedoSpecular = 0x7DC1AB9F; ///< `albedospecular`
inline constexpr u32 kEmissiveMap = 0x58FF5009;    ///< `emissivemap`
inline constexpr u32 kOpacity = 0x43FD6D66;        ///< `opacity`
inline constexpr u32 kStrandNoise = 0x4296F04A;    ///< `strandnoise`; only hair has it.
inline constexpr u32 kStrandDirection =
    0x8B5A6290;                             ///< Unnamed; which way strands run, along U and V.
inline constexpr u32 kDyeMask = 0x6DCA6EDE; ///< Unnamed; how much of each dye hair takes.
inline constexpr u32 kFurColor = 0x86DAAC6B;   ///< Unnamed; what fur has for `basecolor`.
/// Unnamed; fur's opacity, on the second UV set. An eye's wet layer may have it too.
inline constexpr u32 kStrandMask = 0xD2AE128C;
inline constexpr u32 kSkinColor = 0xB317E4FD; ///< Unnamed; only skin: added to `basecolor`.
inline constexpr u32 kSkinCurvature = 0xD738CC75; ///< Unnamed; how sharply the skin bends.
inline constexpr u32 kSkinDiffusion =
    0x0CDA8A9E; ///< Unnamed; what light does in skin, by its angle and the curvature.
inline constexpr u32 kRimMask = 0x5CD3F052; ///< Unnamed; where the two rim tints are.
inline constexpr u32 kIrisColor = 0xCB507C11;      ///< `iriscolor`; only eyes: the whole eyeball.
inline constexpr u32 kIrisNormal = 0x924E14FE;     ///< `irisnormal`
inline constexpr u32 kCorneaNormal = 0xA4A53533;   ///< `corneanormal`
inline constexpr u32 kPupilMask = 0x33604056;      ///< `pupilmask`
} // namespace slots

/// Constants a material sets, identified as slots are. None of their names is
/// known; these say what they do, as the compiled shaders use them. A UV set is
/// an integer, the first being 1.
namespace constants {
inline constexpr u32 kUvScale = 0x704029EA;          ///< Two floats.
inline constexpr u32 kEmissiveScale = 0x91D6C98F;    ///< How bright `baseemissive` glows, linear.
inline constexpr u32 kEmissiveScaleAlt = 0xC1BE91CC; ///< The same on other materials.
inline constexpr u32 kEmissiveUvSet = 0xC7526E90;    ///< The set `baseemissive` is laid out on.
inline constexpr u32 kOcclusionUvSet = 0x8CA81224;   ///< The set the occlusion is laid out on.
inline constexpr u32 kGlassReflectance = 0xEC149323; ///< Of glass seen straight on.
/// An integer: 1 when the curvature is three times `kSkinColor`'s red.
inline constexpr u32 kSkinCurvatureFromColor = 0x266D3C49;
/// Two floats, each over 0 when the material has that rim tint: the colour goes
/// over to the tint's where the surface turns away, by the rim mask's red and
/// green.
inline constexpr u32 kRimTints = 0xB223B742;
inline constexpr std::array<u32, 2> kRimColor{0x13A78A1F, 0x97CE1472};
inline constexpr std::array<u32, 2> kRimExponent{0x1EE1B719, 0x7EA0F77A};
/// Hair's two highlights: how wide each is, then how far along the strand.
inline constexpr u32 kHairHighlights = 0x7792E3A8;
inline constexpr std::array<u32, 2> kHairHighlightColor{0x842EEB86, 0xEB3D0DAA};
/// What the surroundings add to them: unknown, how much, how sharply it falls
/// off along the strand; then how much the strand noise shifts them.
inline constexpr u32 kHairShape = 0xEE9BB212;
inline constexpr u32 kHairScatter = 0x4C08EFCD; ///< Light through hair: a colour and its wrap.
/// Hair of newer heroes comes in grey and is dyed: up to three dyes, each a
/// ramp over the base colour's green with a kink. This holds the three kinks,
/// then under a half for one dye all over, over it for all three by `kDyeMask`,
/// and 0 for none. The others hold one row of four floats a dye.
inline constexpr u32 kDyeKinks = 0x1293679C;
inline constexpr std::array<u32, 2> kDyeOffset{0x93D6AD3F, 0xE4D19DA9}; ///< Under and over it.
inline constexpr std::array<u32, 2> kDyeSlope{0x37C0D968, 0x40C7E9FE};
/// What a dye puts in the highlights' and the scatter's place, and how much of
/// it: of the first highlight, the second, the scatter's colour and its wrap.
inline constexpr std::array<u32, 2> kDyeHighlightColor{0xA98F3940, 0x301B9071};
inline constexpr u32 kDyeScatter = 0xEC2985D6;
inline constexpr u32 kDyeWeights = 0xF4ABA6DF;
} // namespace constants

struct TextureSlot {
    Guid texture = 0;
    u32 slot = 0; ///< See @ref slots.
    u32 flags = 0;
};

struct Constant {
    u32 id = 0; ///< See @ref constants.
    std::array<f32, 12> value{};
    u32 size = 0; ///< Floats of @ref value that are stored.

    u32 integer() const { ///< The first, when it is one of the few that are integers.
        return std::bit_cast<u32>(value[0]);
    }
};

struct MaterialData {
    std::vector<TextureSlot> textures;
    std::vector<Constant> constants; ///< Those of up to twelve floats.

    Guid texture(u32 slot) const;           ///< 0 when the material has no such slot.
    const Constant* constant(u32 id) const; ///< Null when the material does not set it.
};

} // namespace whiteout::models::ow
