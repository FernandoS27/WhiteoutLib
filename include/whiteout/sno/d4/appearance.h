// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// A Diablo IV appearance (`.app`): skeleton, looks and their materials, and
/// the geometry, with vertex and index buffers as spans into the parsed file.

#include <whiteout/sno/d4/common.h>
#include <whiteout/sno/d4/skeleton.h>

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace whiteout::sno {
struct SnoFile;
}

namespace whiteout::sno::d4 {

class Game;

/// `eSemantic`: the index into `pnVertexElemPerSemantic`.
enum class VertexSemantic : u8 {
    Position,
    Uv0,
    Uv1,
    Uv2,
    Uv3,
    Uv4,
    Uv5,
    Color0,
    Color1,
    Normal,
    Tangent,
    BlendIndices,
    BlendWeight,
};
inline constexpr size_t kVertexSemanticCount = 13;

/// `eFormat`, as DXGI names it.
enum class VertexFormat : u8 {
    Rgba32F,
    Rgb32F,
    Rg32F,
    Rgba16Snorm,
    Rgba8Uint,
    Rgba8Unorm,
    R32F,
    Rg16F,
    Rgba8Snorm,
    R32Uint,
    Rgba16F,
};

struct VertexElement {
    u32 semantic = 0;
    u32 format = 0;
    u32 offset = 0;
};

struct VertexBuffer {
    i32 format = 0; ///< `eVBFormat`: 4 static, 6 skinned, 29/30 SpeedTree, ...
    u32 stride = 0;
    std::vector<VertexElement> elements;
    /// The element per semantic, 0xFF when absent.
    std::array<u8, kVertexSemanticCount> elementPerSemantic{};
    /// `fOptional`: the high-detail set LOD 0 draws with.
    bool optional = false;
    std::span<const u8> bytes;

    u32 vertexCount() const {
        return stride ? static_cast<u32>(bytes.size() / stride) : 0;
    }
    const VertexElement* element(VertexSemantic s) const {
        u8 const i = elementPerSemantic[static_cast<size_t>(s)];
        return i < elements.size() ? &elements[i] : nullptr;
    }
};

struct IndexBuffer {
    std::span<const u16> indices;
    bool optional = false;
};

struct Segment {
    /// The palette: BLENDINDICES index it, it indexes the skeleton (at most 128).
    /// Empty over skinned vertices in 50 segments of 3.3.0, each vertex weighing
    /// 255 on index 0: a rigid part.
    std::vector<i32> boneIds;
    u32 vertexCount = 0;
    u32 firstVertex = 0; ///< `nVertOffset` / stride
    u32 indexCount = 0;
    u32 indexOffset = 0; ///< In indices; the indices count from `firstVertex`
};

/// `tNameInfo`: what a piece provides (players and NPC parts).
struct NameInfo {
    i32 type = 0; ///< 0 persona body, 1 hair, 2 beard, 3 head, 5 armour, 6/7 jewellery, ...
    u32 flags = 0;
    u8 persona = 0;
    u8 state = 0;
    u32 style = 0;    ///< The number in the piece's name: `barM_stor196_*` → 196
    u32 slotHash = 0; ///< hashLowerColon("trs"), ...
    u32 npcComponentNameHash = 0;
    u32 detailHash = 0;
    /// A conditional piece (`flags` 2) shows only while slot `conditionSlot`
    /// (a slot hash) wears style `conditionStyle`, or, on an NPC, component
    /// `conditionComponent` (`unk_c15f7d2`, `unk_92fdd14`, `unk_b0b7d46`).
    u32 conditionStyle = 0;
    u32 conditionSlot = 0;
    u32 conditionComponent = 0;
};

struct SubObject {
    u32 flags = 0;
    u32 hash = 0;
    i32 materialIndex = 0; ///< Into Appearance::materials
    i32 vertexBuffer = 0;
    i32 indexBuffer = 0;
    i32 baseLodSubObject = -1;
    /// -1 on static sub-objects of boned models: drawn in model space, unskinned.
    i32 boneParent = -1;
    i32 maxLod = -1;
    u32 shaderMapOverride = 0xFFFFFFFFu;
    Aabb bounds;
    NameInfo nameInfo;
    bool hasCloth = false; ///< `ptClothData`; cloth simulation is not read
    std::vector<Segment> segments;
};

struct Lod {
    f32 distance = 0.f;
    std::vector<SubObject> subObjects;
    /// LOD-0 sub-object → its index here, -1 when dropped (empty at LOD 0).
    std::vector<i32> baseSubObjectIndexMap;
};

struct Chunk {
    Aabb bounds;
    std::vector<Lod> lods;
    std::vector<VertexBuffer> vertexBuffers;
    std::vector<IndexBuffer> indexBuffers;
};

/// One look's material entry (`SubObjectAppearance`).
struct LookMaterial {
    u32 flags = 0;
    i32 material = -1;
    i32 overrideMaterial = -1;
    i32 cloth = -1;
    i32 highQualityCloth = -1;
    i32 effectGroup = -1;
    std::vector<i32> variantMaterials; ///< By the actor's `eVariantType`, -1 = none

    /// Drawn in this look: flag bit 0, or a cloth.
    bool visible() const {
        return (flags & 1u) || cloth != -1;
    }
    /// The material for an actor variant: its variant entry when there is one.
    i32 materialFor(i32 variant) const {
        if (variant > 0 && static_cast<size_t>(variant) < variantMaterials.size() &&
            variantMaterials[variant] != -1)
            return variantMaterials[variant];
        return material;
    }
};

struct AppearanceMaterial {
    u32 hash = 0;
    bool personaMaterial = false;
    u8 persona = 0;
    std::vector<LookMaterial> looks; ///< One per look
};

/// `arLookVariantMap`: a tile's look variant replaces looks pairwise.
struct LookVariantMap {
    u32 lookVariant = 0;
    std::vector<std::pair<u32, u32>> overrides; ///< {base look hash, override look hash}
};

struct Appearance {
    std::shared_ptr<const SnoFile> file; ///< Holds the spans' bytes
    i32 snoId = -1;
    u32 flags = 0;
    Skeleton skeleton;
    std::vector<Chunk> chunks;
    Aabb bounds;
    Sphere sphere;
    std::vector<u32> looks; ///< Name hashes
    std::vector<AppearanceMaterial> materials;
    std::vector<LookVariantMap> lookVariants;
    u32 lookVariant = 0xFFFFFFFFu;

    /// `Appearance_FindLookIndex`: the exact hash, else h(look0 ":" name), else 0.
    size_t findLook(u32 hash) const;
    /// A sub-object's entry for a look, null when the look or material is out of range.
    const LookMaterial* lookMaterial(const SubObject& so, size_t look) const;
};

std::optional<Appearance> readAppearance(const Game& game, std::shared_ptr<const SnoFile> file,
                                         std::vector<std::string>* issues = nullptr);

/// One semantic of `count` vertices from `first`, widened to four floats:
/// float formats as stored, snorm and unorm normalised, integer formats as
/// their values, missing components (0, 0, 0, 1). Empty when the semantic is
/// absent, its format unknown, or the range outside the buffer.
std::vector<Vector4f> decodeSemantic(const VertexBuffer& vb, VertexSemantic semantic, u32 first,
                                     u32 count);

/// A vertex range in the form a renderer takes.
struct Vertices {
    std::vector<Vector3f> positions;
    std::vector<Vector3f> normals;
    std::vector<Vector4f> tangents; ///< w: the bitangent sign; cross(N, T)·w runs along −v
    std::vector<Vector2f> uv0, uv1;
    std::vector<std::array<u8, 4>> colors;       ///< COLOR0, RGBA8; empty when absent
    std::vector<std::array<u8, 4>> blendIndices; ///< Into the segment's palette; empty when unskinned
    std::vector<std::array<u8, 4>> blendWeights; ///< unorm8, the bytes sum to 255
};

/// Decode a range. SpeedTree's formats 29 and 30 decode their normal and
/// tangent from UV1 through the game's Fibonacci set, and their UV from
/// (POSITION.w, UV0.w). nullopt, with an issue, without a readable POSITION or
/// when the range lies outside the buffer.
std::optional<Vertices> decodeVertices(const VertexBuffer& vb, u32 first, u32 count,
                                       std::vector<std::string>* issues = nullptr);

/// The normal or tangent a SpeedTree vertex's byte `i` names.
Vector3f speedTreeDirection(u8 i);

} // namespace whiteout::sno::d4
