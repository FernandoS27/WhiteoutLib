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
    /// A bit of @ref state: drawn into shadows and never into the picture. What the
    /// editor shows of collision and of volumes has it.
    static constexpr u32 kNotDrawn = 0x2;

    Guid shaderGroup = 0;  ///< Type `085`; says how the surface is blended too.
    Guid shaderSource = 0; ///< Type `088`.
    Guid data = 0;         ///< Type `0B3`.
    u32 state = 0;
    /// How many UV sets its shaders read. With one, baked occlusion is on the first.
    u8 uvSets = 0;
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
inline constexpr u32 kPackedGlass = 0x49E57F4E;    ///< Unnamed; the same on glass,
inline constexpr u32 kPackedCloth = 0x7856AC8F;    ///< on cloth,
inline constexpr u32 kPackedLeaf = 0x2D82D9D6;     ///< on leaves
inline constexpr u32 kPackedWindow = 0xE59AB49E;   ///< and on windows.
/// Unnamed; what older team skins have for a packed map: glossiness, then
/// occlusion in the other two. Their reflectance is the alpha of `albedospecular`.
inline constexpr u32 kPackedLeague = 0x390DEAB1;
inline constexpr u32 kTeamColor = 0x77BFC5D7; ///< Unnamed; what team skins have for `basecolor`.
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
    0x8B5A6290; ///< `stranddir`; which way strands run, or clouds flow, along U and V.
inline constexpr u32 kDyeMask = 0x6DCA6EDE; ///< Unnamed; how much of each dye hair takes.
/// Unnamed; finer strands than hair's own maps have: a picture of them, and where they are: two
/// turns it is laid in, a full one at 1, how much there is of them, and in alpha which counts.
inline constexpr u32 kStrandTile = 0x2D3C6C30;
inline constexpr u32 kStrandDetail = 0xF4746568;
inline constexpr u32 kFurColor = 0x86DAAC6B;   ///< Unnamed; what fur has for `basecolor`.
/// Unnamed; fur's `strandnoise` in red, and in green where light from behind comes through.
inline constexpr u32 kFurNoise = 0xA33FFC6D;
/// Unnamed; fur's opacity, on the second UV set. An eye's wet layer may have it too.
inline constexpr u32 kStrandMask = 0xD2AE128C;
inline constexpr u32 kSkinColor = 0xB317E4FD; ///< Unnamed; only skin: added to `basecolor`.
inline constexpr u32 kSkinCurvature = 0x9714B253; ///< `basecurvature`; how sharply the skin bends.
inline constexpr u32 kSkinScatter = 0xD738CC75; ///< `skincurv`; how far the picture is blurred there.
inline constexpr u32 kSkinEmissive = 0x5ACB436A; ///< `emissivemask`; skin's `baseemissive`.
inline constexpr u32 kSkinDiffusion =
    0x0CDA8A9E; ///< Unnamed; what light does in skin, by its angle and the curvature.
inline constexpr u32 kRimMask = 0x5CD3F052; ///< Unnamed; where the two rim tints are.
inline constexpr u32 kIrisColor = 0xCB507C11;      ///< `iriscolor`; only eyes: the whole eyeball.
inline constexpr u32 kWindowEmissive = 0xFCF02C64; ///< `emissive`; a mask, and linear.
/// Unnamed; what is behind a window: the room, and before it a curtain, its cover in
/// alpha. The alpha of `basecolor` is the frame's.
inline constexpr u32 kRoom = 0x5956D95C;
inline constexpr u32 kCurtain = 0xDFC2ABF2;
/// Unnamed; of glass. By its facing, how much of `tintmap`, of the edge's light, turned
/// over, and of the paint there is. The paint or dirt on it, which hides by its alpha.
/// In red, how strong the normal is.
inline constexpr u32 kGlassRamp = 0x1E7BC53E;
inline constexpr u32 kGlassPaint = 0xB02D5995;
inline constexpr u32 kGlassBump = 0xA92DB409;
/// Unnamed; the light around as the level's probes have it. No material sets it: a
/// program that reads it mirrors its surroundings.
inline constexpr u32 kProbes = 0x41665658;
inline constexpr u32 kWaterGloss = 0x6B8F3240; ///< Unnamed; water's glossiness, in red.
inline constexpr u32 kOverlayAo = 0xB51B729E;      ///< `overlayao`; of a surface in two layers.
inline constexpr u32 kSkyMap = 0xFCDABC89;         ///< Unnamed; a whole sky.
inline constexpr u32 kSkyPicture = 0x351D8F9E;     ///< Unnamed; a part of one, its opacity in alpha.
/// Unnamed; clouds. A grey with a gamma of 2.2 in red and the opacity in green, or, as
/// the program has it, a colour with the opacity in alpha.
inline constexpr u32 kClouds = 0xE7871A96;
inline constexpr u32 kCloudGlow = 0x30E78153; ///< Unnamed; in red, how the sun shines through them.
/// Unnamed; stars: noise, in red how bright one is and in green its colour; in green
/// where there are any, the red added to that colour; and the colours, their lower half
/// how each twinkles: how much, how fast, and out of step with the others by the blue.
inline constexpr u32 kStars = 0xF1C12D0A;
inline constexpr u32 kStarMask = 0x414BCE5E;
inline constexpr u32 kStarColors = 0x93D7FE0D;
/// `baseoverlay` and `basenormaloverlay`: a colour, which counts twice, and a normal
/// over the whole of a surface.
inline constexpr u32 kBaseOverlay = 0x28AC4354;
inline constexpr u32 kBaseOverlayNormal = 0x220BF945;
inline constexpr u32 kOverlay = 0xB9FF3CBE; ///< `overlay`; the same over one in two layers,
inline constexpr u32 kOverlayNormal = 0x711E8C08; ///< and `overlaynormal`.
/// Unnamed; the upper of two layers. The height, one channel, says where it starts.
inline constexpr u32 kLayerColor = 0xB067E858;
inline constexpr u32 kLayerNormal = 0x9D35DA5E;
inline constexpr u32 kLayerPacked = 0x312060C8;
inline constexpr u32 kLayerHeight = 0x66CED33B;
/// Unnamed; crystals in the snow of the upper layer, and in the lower one: how strongly one
/// flashes in red and at which angle in green. And a cube of what they mirror.
inline constexpr u32 kGlints = 0x80027D71;
inline constexpr u32 kLowerGlints = 0x0E8D7A92;
inline constexpr u32 kGlintCube = 0x1BF258B5;
/// Unnamed; of far scenery: the sun's shadow on it in red, and a cube of what it mirrors.
inline constexpr u32 kOwnShadow = 0x4265FF63;
inline constexpr u32 kOwnCube = 0x707412F7;
/// Numbered, as an artist's graph has its maps; on layered surfaces a second glossiness.
inline constexpr u32 kGlossFactor = 0xA5030545;
/// `detailblendmap`: how much there is of each of the small patterns below, which are
/// only seen close up. They hold a normal, occlusion and glossiness.
inline constexpr u32 kDetailMask = 0x0EEE7BAE;
inline constexpr std::array<u32, 8> kDetail{0x4B9F2A16, 0x3C981A80, 0xA5914B3A, 0xD2967BAC,
                                            0x4CF2EE0F, 0x3BF5DE99, 0xA2FC8F23, 0xD5FBBFB5};
/// The array the game copies those into, which its programs name; no material has it.
inline constexpr u32 kDetailArray = 0xF13009C2;
/// Unnamed, what heroes wear. Where the two tints by the angle are; the colour of both, and
/// of what they make cloth of, as older team skins have them.
inline constexpr u32 kTintMask = 0x326B7054;
inline constexpr u32 kTintColor = 0xECE287EE;
inline constexpr u32 kClothColor = 0x40C7BBBA;
/// A shimmer: its colours in a row, how strong it is by the angle in another, the noise that
/// shifts them and where it is; and the grains of the glitter in it.
inline constexpr u32 kShimmerColors = 0xEF000FF9;
inline constexpr u32 kShimmerCurve = 0x2739C52E;
inline constexpr u32 kShimmerNoise = 0x0D1FBA46;
inline constexpr u32 kShimmerMask = 0x01B3BD24;
inline constexpr u32 kGlitter = 0x4E3AFD07;
inline constexpr u32 kRelief = 0xED3669FC;    ///< A height, looked into.
inline constexpr u32 kCoatGloss = 0x35F6534F; ///< Of a second coat over all, and
inline constexpr u32 kCoatNormal = 0x53C925E9; ///< its normal.
/// Dyed cloth's greys, one for the dye's ramp and two for its shades; `kDyeMask` says where.
inline constexpr u32 kDyeShades = 0xEDA6D298;
/// Older team skins: by the texel a row of the palette and a reflectance, or a tile; the
/// palette; the tiles; and the grey and the shades of the palette's rows.
inline constexpr u32 kPaletteIndex = 0xEAD000AD;
inline constexpr u32 kPalette = 0xF0E22C1B;
inline constexpr u32 kPaletteTiles = 0x9896E397;
inline constexpr u32 kPaletteShade = 0x09A173F3;
/// Newer team skins: by the texel up to four of the team's eight dyes, in whole numbers, and
/// how much there is of each, layers of little tiles. `kPaletteShade` is their grey and their
/// shade, and the paint of a team's glass; its other paint.
inline constexpr u32 kTeamDyeIndex = 0x55BA46FC;
inline constexpr u32 kTeamDyeShares = 0x6FE7D563;
inline constexpr u32 kTeamGlassPaint = 0x81ECDE70;
/// A team's logo, which only the team's own file fills: as a decal's maps.
inline constexpr u32 kLogoColor = 0xA3B90C0B;
inline constexpr u32 kLogoOpacity = 0x5E04BC6E;
inline constexpr u32 kLogoNormal = 0x6F4404F4;
inline constexpr u32 kLogoPacked = 0x04AB4A0E;
inline constexpr u32 kLogoOcclusion = 0xF0FF2B5B;
inline constexpr u32 kIrisNormal = 0x924E14FE;     ///< `irisnormal`
inline constexpr u32 kCorneaNormal = 0xA4A53533;   ///< `corneanormal`
inline constexpr u32 kPupilMask = 0x33604056;      ///< `pupilmask`
} // namespace slots

/// Constants a material sets, identified as slots are. None of their names is
/// known; these say what they do, as the compiled shaders use them. A UV set is
/// an integer, the first being 1.
namespace constants {
inline constexpr u32 kUvScale = 0x704029EA;          ///< Two floats, for all the maps on the first set,
inline constexpr u32 kUvOffset = 0x811D50FA;         ///< and two more, added.
inline constexpr u32 kGlassUvScale = 0x959A5872;     ///< The same two of glass.
inline constexpr u32 kGlassUvOffset = 0x64C72162;
inline constexpr u32 kEmissiveUvScale = 0x1A1A8D9E;  ///< The same two of a backdrop's `baseemissive`.
inline constexpr u32 kEmissiveUvOffset = 0xEB47F48E;
inline constexpr u32 kWindowEmissiveUvScale = 0x784C2821;
/// Of a window's room and curtain: how far behind the pane each is, along U and V, then
/// the scale over that; and how far the normal bends the way to them.
inline constexpr u32 kRoomDepth = 0x330C8C11;
inline constexpr u32 kRoomUvScale = 0x5A201695;
inline constexpr u32 kCurtainDepth = 0x0A81B0D4;
inline constexpr u32 kCurtainUvScale = 0xD4AF1176;
inline constexpr u32 kWindowRefraction = 0x2D891459;
inline constexpr u32 kWaterUvScale = 0xDE44C49D; ///< Of `normal`, one float.
inline constexpr u32 kWaterOcclusionUvSet = 0xC0BAB5A1;
/// Read by a vertex program that repeats the maps over a stretched object. It counts
/// V from the bottom of the first tile, so that all maps start one tile lower.
inline constexpr u32 kTiling = 0x7F4535E1;
inline constexpr u32 kOpacityUvSet = 0x4E323118;     ///< The set `basemask` is laid out on.
inline constexpr u32 kOverlayAoUvSet = 0xE98CD32E;
inline constexpr u32 kLeagueEmissiveUvSet = 0x43EB38FD;
inline constexpr u32 kEmissiveScale = 0x91D6C98F;    ///< How bright `baseemissive` glows, linear.
inline constexpr u32 kEmissiveScaleAlt = 0xC1BE91CC; ///< The same on other materials.
inline constexpr u32 kGlassEmissiveScale = 0x2861D981;
inline constexpr u32 kEyeEmissiveScale = 0xEF1DCDD4; ///< Two: of the white, of the iris.
/// Of an eye: its frame in the model's rest pose, three rows of four, for what is on +X and
/// what is on -X; how large the eyeball's picture is and how deep the iris lies in it, both
/// as shares of it; how far from the middle the iris is seen; the cornea's index of
/// refraction; the pupil's stretch along U and V where @ref slots::kPupilMask is full, and the
/// scales it goes between; how much that mask counts.
inline constexpr std::array<u32, 2> kEyeFrame{0x170BAC35, 0x2CD8E93F};
inline constexpr u32 kEyeScale = 0xC21AD76F;
inline constexpr u32 kEyeDepth = 0x26989064;
inline constexpr u32 kEyeIrisReach = 0xC9C623B4;
inline constexpr u32 kEyeRefraction = 0xDD684045;
inline constexpr u32 kEyePupil = 0x8DF7BDAD;
inline constexpr u32 kEyePupilStrength = 0xA9AEDD5F;
/// The glossiness of its white and of its iris, what it reflects, as a packed map's red, and
/// the least of a light that its highlight has; how far light wraps on the white, and how
/// sharply it ends there.
inline constexpr std::array<u32, 2> kEyeGloss{0xC0409D1E, 0x16694C50};
inline constexpr u32 kEyeReflectance = 0xEF81DD13;
inline constexpr u32 kEyeHighlight = 0xFF10412C;
inline constexpr u32 kEyeWrap = 0xBAC164BB;
inline constexpr u32 kTeamGlow = 0xCF73230B;   ///< The team's: a colour and a strength.
inline constexpr u32 kLeagueGlow = 0x82A209EE; ///< The same on older team skins.
inline constexpr u32 kUnlitScale = 0x7D47A5D5; ///< One number.
/// Of the wet layer over an eye, which has no packed map: its glossiness, what it
/// reflects seen straight on, how much of the surroundings, and its opacity.
inline constexpr u32 kShellGloss = 0xC21D79BE;
inline constexpr u32 kShellReflectance = 0xDC1A8FB5;
inline constexpr u32 kShellSurroundings = 0x2FBEDF9A;
inline constexpr u32 kShellOpacity = 0x125D001B;
/// Of a sky, how bright its picture, map or clouds are, linear.
inline constexpr u32 kSkyBrightness = 0x4020F36C;
/// Clouds: their colour; how far they drift a second, and swing by the cosine of the
/// time times a rate, all along U and V; how far they flow along `stranddir` and how
/// often a second; around the sun, how narrow its light in them is and how strong.
inline constexpr u32 kCloudTint = 0x97232711;
inline constexpr u32 kCloudDrift = 0xA872EE0B;
inline constexpr u32 kCloudSwing = 0x2D182FEA;
inline constexpr u32 kCloudSwingRate = 0x55DB78B5;
inline constexpr u32 kCloudFlow = 0x8840965C;
inline constexpr u32 kCloudFlowRate = 0x4485365D;
inline constexpr u32 kCloudSunFocus = 0x858B3ADA;
inline constexpr u32 kCloudSunlight = 0x2F4E4A1F;
inline constexpr u32 kStarScale = 0x8B31B566; ///< Of the noise's UVs.
inline constexpr u32 kStarTwinkle = 0xD0AF79B3; ///< How fast, times each star's own.
/// The air, light scattered once on its way through a shell around the ground, metres
/// and four floats each. The sun's edge, by the cosine of the angle to it, times .x plus
/// .y, and in .w what the haze's phase is scaled by. The share of the molecules, by
/// colour; .w and the next one's .w are that phase's, `(.w * cosine + .w) ^ -1.5`. The
/// haze's share. The ground's radius, the square of the air's, and in .w that less the
/// square of the ground's. The colour at the horizon, and in .w how bright the rest is.
/// The extinction a metre, under 0, and in .w the molecules' phase. Their tint and its
/// strength; the haze's. Between which two heights, sines, the horizon gives way, and in
/// how many steps the way is taken.
inline constexpr std::array<u32, 9> kAir{0x5D0C17D5, 0xC405466F, 0xB30276F9, 0x2D66E35A, 0x5A61D3CC,
                                         0xC3688276, 0xB46FB2E0, 0x24D0AF71, 0x53D79FE7};
/// The set an overlay is laid out on, its scale and offset, and how strong its normal is.
inline constexpr u32 kOverlayUvSet = 0x859FBB9D;
inline constexpr u32 kOverlayUvScale = 0x656F1D9A;
inline constexpr u32 kOverlayUvOffset = 0x9432648A;
inline constexpr u32 kOverlayNormalScale = 0x62081FBD;
/// Of a surface in two layers: the set of the lower one's maps, then the upper one's set
/// and scale, the height's own set and scale, and how bright the upper colour is.
inline constexpr u32 kFirstUvSet = 0x7345B086;
inline constexpr u32 kLayerUvSet = 0xF5D1C228;
inline constexpr u32 kLayerUvScale = 0xC251F501;
inline constexpr u32 kHeightUvSet = 0x896D1A9A;
inline constexpr u32 kHeightUvScale = 0xD2342F1D;
inline constexpr u32 kLayerBrightness = 0xD44A3918;
/// The upper layer lies on what faces a direction: a factor and an offset, the factor
/// under 0 for the reverse and 0 for no such thing.
inline constexpr u32 kLayerLies = 0xC1089F93;
inline constexpr u32 kLayerLiesToward = 0x130D5678;
/// Of a decal, integers: whether its maps end at the edge of the picture; whether the
/// red of its opacity, else the green, says how much of its normal there is; whether
/// it reflects as much as it is glossy.
inline constexpr u32 kDecalClamps = 0xA0CCD63B;
inline constexpr u32 kDecalNormalByRed = 0x3C90E14B;
inline constexpr u32 kDecalReflectsByGloss = 0xEB5DC7CE;
/// The set, from 1, that is the place in the world instead: its x and z.
inline constexpr u32 kPlaceAsUvSet = 0xAB686BBE;
/// The small patterns: how much of the normal, of the occlusion and of the glossiness,
/// a negative one turning the pattern over; how it is turned and scaled, about which
/// point; the sets of the pattern and its mask; from how far it fades and where it ends.
inline constexpr u32 kDetailWeights = 0xC1B5B928;
inline constexpr u32 kDetailTurn = 0xF3439C19;
inline constexpr u32 kDetailCenter = 0x12CEAEC7;
inline constexpr u32 kDetailUvSet = 0x1AD6C10D;
inline constexpr u32 kDetailMaskUvSet = 0x4C7CAF4C;
inline constexpr u32 kDetailFades = 0xB2EFEA62;
inline constexpr u32 kDetailEnds = 0x34A74838;
/// Of @ref slots::kGlossFactor, in the block of a graph's constants: its scale; the sum
/// that picks one of the last two UV sets, and the scale on it; and flags.
inline constexpr u32 kGlossFactorScale = 0xE1443A4E;
inline constexpr std::array<u32, 2> kGlossFactorSet{0x96430AD8, 0x0F4A5B62};
inline constexpr u32 kGlossFactorUvScale = 0x784D6BF4;
inline constexpr u32 kGlossFactorFlags = 0x52F5370A;
/// How sharply a glow card fades where it turns away.
inline constexpr u32 kGlowFacing = 0x1EE1B719;
inline constexpr u32 kEmissiveUvSet = 0xC7526E90;    ///< The set `baseemissive` is laid out on.
inline constexpr u32 kOcclusionUvSet = 0x8CA81224;   ///< The set the occlusion is laid out on.
inline constexpr u32 kGlassReflectance = 0xEC149323; ///< Of glass seen straight on, by colour.
/// The cosines between which it goes from mirroring nothing to all of it, the greater
/// first where only the edge does.
inline constexpr u32 kGlassMirrorsFacing = 0xA2F512A2;
/// How much there is of it to look through straight on: at one the tint counts in full.
inline constexpr u32 kGlassThickness = 0x91080787;
/// What it has at the edge by @ref slots::kGlassRamp: a tint, a light and its strength,
/// and the paint.
inline constexpr u32 kGlassEdgeTint = 0x66451936;
inline constexpr u32 kGlassEdgeLight = 0x4BE5AAAA;
inline constexpr u32 kGlassEdgeLightScale = 0xB74A68DD;
inline constexpr u32 kGlassEdgePaint = 0x5898279A;
/// Whether @ref slots::kGlassBump counts, and how far it moves a second.
inline constexpr u32 kGlassBumpOn = 0x88DFA97E;
inline constexpr u32 kGlassBumpDrift = 0xC48A324B;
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
/// Of the surroundings: the glossiness they are seen with, how much of them, how sharply it
/// falls off along the strand; then how much the strand noise shifts the highlights.
inline constexpr u32 kHairShape = 0xEE9BB212;
inline constexpr u32 kHairScatter = 0x4C08EFCD; ///< Light through hair: a colour and its wrap.
/// Of @ref slots::kStrandTile: how often it repeats, how much it changes the occlusion and
/// shifts the highlights, and from how many metres on it fades; to how many, and how much it
/// changes the occlusion of the highlights.
inline constexpr std::array<u32, 2> kStrandDetail{0xD6D83828, 0x4FD16992};
/// Of fur: the highlight's colour where it faces the eye, and the power it goes to white by;
/// how far the noise and all strands lean; how much of the scatter's colour the edge has, and
/// how much light comes through there; how much of the surroundings it reflects.
inline constexpr u32 kFurHighlight = 0x9A1100DF;
inline constexpr std::array<u32, 2> kFurLean{0x2F1DFD1F, 0xAC21B1C6};
inline constexpr std::array<u32, 2> kFurEdge{0x286B61B5, 0x7C473C1D};
inline constexpr u32 kFurSurroundings = 0x3784DA89;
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
/// Dyed cloth has the same kinks and ramps, and a row a dye of: the colours of its two shades
/// and how strong they are; how much of the glossiness and the reflectance it brings; how much
/// the shades change both, by a factor less another times the shade; and the colours of the
/// two tints. The glossiness and the reflectance have a float a dye.
inline constexpr std::array<u32, 2> kDyeShade{0x5E99811E, 0x299EB188};
inline constexpr u32 kDyeGloss = 0xE938AC45;
inline constexpr u32 kDyeReflectance = 0x4D95E60F;
inline constexpr u32 kDyeBrings = 0xD43CEDC9;
inline constexpr u32 kDyeShadesCount = 0x1D5E1FFF;
inline constexpr u32 kDyeShadesFactor = 0x0372FC05;
inline constexpr u32 kDyeShadesLess = 0x576AAE43;
inline constexpr std::array<u32, 2> kDyeTint{0x4A1C7DF5, 0xD3152C4F};
/// The two tints of @ref slots::kTintMask, a row each: the colour, and the power of the facing,
/// under 0 where what faces the eye is tinted; the least it glows, what is added to its weight,
/// the glossiness of the cloth it makes and, an integer, whether it makes any; that cloth's
/// reflectance.
inline constexpr u32 kTintColors = 0x096E833B;
inline constexpr u32 kTintHow = 0x4227B505;
inline constexpr u32 kTintCloth = 0xBE01D500;
/// Of the shimmer: how strong, how far the noise shifts it, and the noise's scale. Of the
/// glitter: how strong and how sharp; its colour; how far it moves a second, and its scale.
inline constexpr u32 kShimmer = 0x5FD7991C;
inline constexpr u32 kGlitterStrength = 0x2412438C;
inline constexpr u32 kGlitterColor = 0x566A56B0;
inline constexpr u32 kGlitterMoves = 0x028FD18F;
/// Of a relief: how often it repeats; its layers seen from the side and straight on; how deep
/// it is; how its glow rises and how strong it is; the colours at the bottom, times the base
/// colour, and at the top. In the flags 2 is for a top that is times it as well. The normal is
/// looked into too, unless that number is 0.
inline constexpr u32 kReliefUvScale = 0x624D9C93;
inline constexpr std::array<u32, 2> kReliefLayers{0xCB046D49, 0x8B4B153F};
inline constexpr u32 kReliefDepth = 0xA00BBEF7;
inline constexpr std::array<u32, 2> kReliefGlow{0x9A66AE33, 0x58807A22};
inline constexpr std::array<u32, 2> kReliefColor{0x01B66391, 0x50153D2F};
inline constexpr u32 kReliefFlags = 0x4748DAC9;
inline constexpr u32 kReliefNormal = 0x3D24C207;
/// Of the second coat's normal: how it is turned and moved, how much the coat has of it
/// instead of the surface's, and, over 0, that it has a map.
inline constexpr u32 kCoatTurn = 0x147BB31F;
inline constexpr u32 kCoatOffset = 0xBC8D9488;
inline constexpr u32 kCoatNormalShare = 0x5763D0CD;
inline constexpr u32 kCoatNormalOn = 0xABC513DA;
inline constexpr u32 kLeagueRim = 0xE38FB97A;      ///< The power of an older team skin's rim.
inline constexpr u32 kPaletteColors = 0x4812606E; ///< What the shades go over to, a row of the palette each.
/// A team's eight dyes, a row each and in a file of the team's (entity.h's TeamColors): the
/// offset and the slope of a ramp over the grey, up to a kink and past it. The shade goes over
/// to @ref kPaletteColors. Then the reflectance each brings, and the material's own for the
/// dyes that bring one under 0.
inline constexpr std::array<u32, 2> kTeamDyeOffset{0x8D5D03C2, 0xFA5A3354};
inline constexpr std::array<u32, 2> kTeamDyeSlope{0x13F1E80C, 0x64F6D89A};
inline constexpr u32 kTeamDyeKink = 0xE5614CCE;
inline constexpr u32 kTeamDyeReflectance = 0x6C5D4590;
inline constexpr u32 kOwnDyeReflectance = 0xD69B9C6C;
/// What a dyed texel has instead of the material's own two @ref kTintColors and
/// @ref kTintCloth.
inline constexpr u32 kTeamDyeTint = 0x477E6AAB;
inline constexpr u32 kTeamDyeCloth = 0xECD889BB;
/// Whole numbers: how far the material moves each dye along the team's eight, round again
/// after the last, for a team whose own number here is 1.
inline constexpr u32 kTeamDyeMoves = 0x970FC174;
inline constexpr u32 kTeamMovesDyes = 0x2F0131E5;
/// The same ramp of a team's glass, and the colour of what is painted on it.
inline constexpr std::array<u32, 2> kTeamGlassOffset{0x224888F6, 0x554FB860};
inline constexpr std::array<u32, 2> kTeamGlassSlope{0x9C3D246A, 0xEB3A14FC};
inline constexpr u32 kTeamGlassKink = 0x8276739A;
inline constexpr u32 kTeamGlassPaint = 0x25E43F37;
/// The light that comes through leaves, times their colour, by as much as its alpha leaves.
inline constexpr u32 kLeafThrough = 0x9FE4EF1F;
/// Of crystals, the upper layer's and the lower's: how often their map repeats, how much is
/// left there of the light around, how strongly they mirror their cube and how sharply.
inline constexpr std::array<u32, 2> kGlintRepeats{0x7AAF0310, 0x5367B7E2};
inline constexpr std::array<u32, 2> kGlintAmbient{0x486875DA, 0x59151FA3};
inline constexpr std::array<u32, 2> kGlintMirrors{0x7F84E5A7, 0xDCD2630E};
inline constexpr std::array<u32, 2> kGlintGloss{0x50825C3B, 0xDE0D5BD8};
} // namespace constants

struct TextureSlot {
    Guid texture = 0;
    u32 slot = 0; ///< See @ref slots.
    u32 flags = 0;
};

struct Constant {
    u32 id = 0; ///< See @ref constants.
    std::vector<f32> value;

    /// Its @p i th float; @p otherwise past the end.
    f32 at(size_t i, f32 otherwise = 0.0f) const {
        return i < value.size() ? value[i] : otherwise;
    }
    u32 integer() const { ///< The first, when it is one of the few that are integers.
        return std::bit_cast<u32>(at(0));
    }
};

/// Constants that are stored as the shader has them in memory. A shader made from
/// an artist's graph has all of the graph's in one.
struct ConstantBlock {
    static constexpr u8 kGraph = 2; ///< The @ref kind of a graph's.

    u8 kind = 0;
    u8 reg = 0; ///< The constant buffer it fills.
    u32 id = 0;
    std::vector<u8> bytes;
};

/// A value that the running game sets, such as how far a dissolve has gone.
struct RuntimeValue {
    Guid id = 0;   ///< Of a type `121` file, which no install has.
    u16 index = 0; ///< Its place among the shader's.
};

struct MaterialData {
    std::vector<TextureSlot> textures;
    std::vector<Constant> constants;
    std::vector<ConstantBlock> blocks;
    std::vector<RuntimeValue> runtime;

    Guid texture(u32 slot) const;           ///< 0 when the material has no such slot.
    const Constant* constant(u32 id) const; ///< Null when the material does not set it.
    /// The constants of its graph; null when its shader is not made from one.
    const ConstantBlock* graph() const;
};

} // namespace whiteout::models::ow
