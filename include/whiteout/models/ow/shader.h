// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file shader.h
 * @brief The programs an Overwatch material is drawn with: its group (`085`)
 *        says how the surface is blended and has a program (`087`) for each pass,
 *        each with a reflection (`040`) that names what it reads.
 */

#include <optional>
#include <string>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/ow/guid.h>

namespace whiteout::models::ow {

/// What the shader of a material is made from: the index of Material::shaderSource,
/// a file (`088`) no install has. Those of one source read the same slots for the
/// same things; what they do besides is their group's own.
namespace sources {
inline constexpr u32 kSurface = 0x21;
inline constexpr u32 kDecal = 0x22;
inline constexpr u32 kUnlit = 0x23;
inline constexpr u32 kDetailed = 0x24; ///< Under a second colour and normal over it all.
inline constexpr u32 kLayered = 0x25;  ///< Two surfaces, mixed by the vertices' colour.
inline constexpr u32 kGlass = 0x26;
inline constexpr u32 kCutout = 0x27;
inline constexpr u32 kSkin = 0x2B;
inline constexpr u32 kHero = 0x2C;
inline constexpr u32 kSky = 0x2E;
inline constexpr u32 kBackdrop = 0x2F; ///< Far away, with a light of its own.
inline constexpr u32 kGraph = 0x32;    ///< An artist's own, of any kind.
inline constexpr u32 kHair = 0x33;
inline constexpr u32 kCloth = 0x34;
inline constexpr u32 kLeaves = 0x35;
inline constexpr u32 kShell = 0x36; ///< A highlight over what is below: an eye's wet layer.
inline constexpr u32 kWindow = 0x37;
inline constexpr u32 kGlowCard = 0x38;
inline constexpr u32 kWater = 0x65;
inline constexpr u32 kSkinGlow = 0xA7;
inline constexpr u32 kSnow = 0xAC;
inline constexpr u32 kTeamHeroRim = 0xAF;
inline constexpr u32 kTeamGlass = 0xBE;
inline constexpr u32 kLogo = 0xBF;
inline constexpr u32 kTeamSkin = 0xC2;
inline constexpr u32 kLeagueHero = 0xC8;
inline constexpr u32 kLeagueGlass = 0xCB;
inline constexpr u32 kLeagueSkin = 0xCC;
inline constexpr u32 kHeroNew = 0xD9;
inline constexpr u32 kEye = 0xDD;
inline constexpr u32 kPatch = 0xE0; ///< Fades out into what is behind it.
inline constexpr u32 kDyed = 0xED;
inline constexpr u32 kTeamHero = 0xFA;
inline constexpr u32 kFur = 0x10D;
inline constexpr u32 kWax = 0x10E;
} // namespace sources

struct ShaderProgram {
    /// Bits of @ref pass. The colour is drawn by one of the passes with kDrawsColor,
    /// and those with kBestColor are the game's at its best settings.
    static constexpr u32 kLit = 0x1; ///< Reads the lamps from lists instead of one by one.
    static constexpr u32 kVariant = 0xFF0000; ///< Drawn for a view of its own.
    static constexpr u32 kDrawsColor = 0x7000000;
    static constexpr u32 kBestColor = 0x6000000;
    static constexpr u32 kDebugged = 0x10000000; ///< Can leave out terms of the light.

    u32 pass = 0;
    /// What it was compiled with, bits; 0 for the plain one.
    u32 permutation = 0;
    Guid shader = 0;     ///< Type `087`.
    Guid reflection = 0; ///< Type `040`.
    bool pixel = false;  ///< Else it moves vertices.
};

/// Type `085`: the programs a material is drawn with.
struct ShaderGroup {
    /// Bits of @ref flags, and nothing else says how a surface is blended. Without
    /// one of the first five it is solid.
    static constexpr u32 kDecal = 0x2; ///< Over what the solid ones left, before it is lit.
    static constexpr u32 kAlpha = 0x4;
    static constexpr u32 kAdditive = 0x8;
    /// The program's second colour multiplies what is behind, its first is added.
    static constexpr u32 kTwoColors = 0x10;
    static constexpr u32 kPremultiplied = 0x20;
    static constexpr u32 kOver = kAlpha | kAdditive | kTwoColors | kPremultiplied; ///< Not solid.
    static constexpr u32 kSolidLast = 0x40;    ///< Solid, and drawn after the light.
    static constexpr u32 kLitItself = 0x200000; ///< Its program has the light in it.
    /// What a decal writes; the rest stays as it is below it.
    static constexpr u32 kDecalColor = 0x80;
    static constexpr u32 kDecalReflectance = 0x100;
    static constexpr u32 kDecalEmission = 0x200;
    static constexpr u32 kDecalOcclusion = 0x400;
    static constexpr u32 kDecalNormal = 0x800;
    static constexpr u32 kDecalRoughness = 0x1000;
    static constexpr u32 kDecalMultiplies = 0x2000; ///< Its colour does, doubled.
    static constexpr u32 kDecalBlendsOcclusion = 0x8000; ///< Else it multiplies.
    static constexpr u32 kDecalChanges = kDecalColor | kDecalReflectance | kDecalEmission | kDecalOcclusion |
                                         kDecalNormal | kDecalRoughness | kDecalMultiplies |
                                         kDecalBlendsOcclusion;

    /// The place of the program that draws depth alone, and so reads no map but
    /// the opacity.
    static constexpr size_t kDepth = 20;

    u32 flags = 0;
    std::vector<ShaderProgram> programs; ///< Those for vertices, then those for pixels.

    /// The pixel program that draws the surface's colour, plain and at the best
    /// settings; null for a group without one.
    const ShaderProgram* main() const;
    /// The one that moves the vertices for @ref main: of the same pass, or of that
    /// pass without kLit, which means nothing to it, or of that pass and more, as a
    /// decal's is.
    const ShaderProgram* mainVertex() const;
};

/// What a program reads, by the names it reads it by (see @ref slots and
/// @ref constants).
struct ShaderReflection {
    struct Constant {
        u32 id = 0;
        u16 offset = 0; ///< In its buffer, bytes.
        u16 size = 0;
        u32 type = 0;
    };
    struct Buffer {
        u32 reg = 0;
        u16 size = 0;
        u64 id = 0;
        std::vector<Constant> constants;
    };
    /// What a program takes a register's texture to be.
    enum class Shape : u8 {
        Buffer = 0, ///< Of four floats a row.
        Line = 1,
        Plane = 2,
        Volume = 3,
        Cube = 4,
        Planes = 6,
        Cubes = 7,
        RawBuffer = 16,
    };
    struct Texture {
        u32 slot = 0;
        u32 type = 0;
        std::optional<u32> reg; ///< Only the program itself says, and of the shape too.
        Shape shape = Shape::Plane;
    };
    std::vector<Buffer> buffers;
    std::vector<Texture> textures;
    std::vector<u32> samplers; ///< Registers; empty without the program.

    bool reads(u32 slot) const;
    const Constant* constant(u32 id) const; ///< Null when it reads none of that name.
};

/// What a program reads of the vertices.
struct ShaderInputs {
    u32 uvSets = 0; ///< A bit for each, the first the lowest.
    u8 color = 0;   ///< A bit for each channel of their colour, red the lowest.
};

/// What a program is given and what it gives, by name.
struct ShaderSignature {
    enum class Component : u8 { Unknown = 0, Uint = 1, Int = 2, Float = 3 };
    struct Element {
        std::string name; ///< Without its number, "TEXCOORD".
        u32 index = 0;
        Component component = Component::Unknown;
        u8 mask = 0; ///< A bit for each channel it has, the first the lowest.
        u8 used = 0; ///< Of an input, those that are read.
    };
    std::vector<Element> inputs;
    std::vector<Element> outputs;
};

/// Type `087`, unpacked.
struct ShaderCode {
    enum class Stage : u8 { Vertex = 1, Pixel = 2 };

    Stage stage = Stage::Vertex;
    std::vector<u8> code; ///< A DXBC container with DXIL in it.
};

} // namespace whiteout::models::ow
