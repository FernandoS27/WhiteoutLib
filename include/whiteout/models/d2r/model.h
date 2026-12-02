// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file model.h
 * @brief A Diablo II Resurrected `.model`: meshes, materials and the bones the
 *        meshes use.
 *
 * Vertices are decoded to floats from the three layouts D2R ships. A skinned
 * mesh names its bones (`boneNames`); it binds to any skeleton that has them,
 * the unit's included. Space is Maya's: Y up, feet.
 */

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/d2r/skeleton.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::d2r {

/// The vertex layouts D2R ships; anything else does not parse.
enum class VertexLayout : u8 {
    Rigid,          ///< 20 B: position, normal, tangent, UV
    Skinned,        ///< 28 B: position, 4 weights, 4 bone indices, normal, tangent, UV
    Colored,        ///< 24 B: position, normal, tangent, colour, UV
    SkinnedColored, ///< 32 B: Skinned plus colour before the UV (one test unit ships it)
};

/// The material techniques D2R names, by its `technique` string.
enum class Technique : u8 {
    Other,
    Standard,
    StandardColor,
    StandardHair,
    AlphaThreshold,
    Variant,
    Foliage,
    Grunge,
    Terrain,
    Glass,
    DetailNormal,
    Clutter,
    Lava,
};

struct TextureBinding {
    std::string role; ///< The material parameter: `AlbedoTexture`, `NormalTexture`, `ORMTexture`, ...
    std::string path; ///< The game path, `data/hd/.../name.texture`.
};

struct Material {
    std::string name;
    Technique technique = Technique::Other;
    std::string techniqueName;
    u32 techniqueHash = 0; ///< FNV-1a of `techniqueName`, as D2R keys techniques.
    std::vector<TextureBinding> textures;
    std::vector<std::pair<std::string, f32>> scalars; ///< Numeric parameters by name.
    /// Text parameters by name: a hair material's `ReflectanceTexture`, its
    /// baked table under `data/hd/global/textures/hair/`.
    std::vector<std::pair<std::string, std::string>> strings;

    const std::string* texture(std::string_view role) const;
    std::optional<f32> scalar(std::string_view name) const;
    const std::string* string(std::string_view name) const;
};

/// Triangles [firstTriangle, firstTriangle + triangleCount) use `material`, an
/// index into the mesh's `materials`.
struct TriangleGroup {
    u32 material = 0;
    u32 firstTriangle = 0;
    u32 triangleCount = 0;
};

struct Mesh {
    std::string name;
    VertexLayout layout = VertexLayout::Rigid;
    std::vector<Vector3f> positions;
    std::vector<Vector3f> normals;
    std::vector<Vector4f> tangents; ///< w is the handedness, +1 or -1.
    std::vector<Vector2f> uvs;
    std::vector<Vector4f> colors; ///< Colored layouts only.
    std::vector<std::array<u8, 4>> boneIndices; ///< Skinned layouts only; index `boneNames`.
    std::vector<Vector4f> boneWeights;           ///< Skinned layouts only.
    std::vector<std::string> boneNames;          ///< The mesh's bone bindings, in order.
    std::vector<u32> indices;                    ///< Three per triangle.
    std::vector<TriangleGroup> groups;
    std::vector<u32> materials; ///< Indices into ModelFile::materials.

    u32 renderLayer = 0;            ///< `meshRenderLayer`: a bit mask.
    bool singleJointSkinning = false; ///< `needsSingleJointSkinning`.
    f32 vertexScale = 1.0f;
    Vector3f boundsMin{0.0f, 0.0f, 0.0f};
    Vector3f boundsMax{0.0f, 0.0f, 0.0f};
};

/// One LOD of a model: every Granny model of the file at its lowest `lodLevel`
/// (a `_lodN.model` also carries LOD N+1, which is left out).
struct ModelFile {
    std::string sourceName; ///< The exporter's file name.
    std::string modelName;  ///< The first Granny model, usually named for its root bone.
    u32 lodLevel = 0;
    u32 modelType = 0;
    bool meshFlipbook = false;
    f32 unitsPerMeter = 1.0f;
    Skeleton skeleton; ///< The bones of the LOD's Granny models, merged by name, parents first.
    std::vector<Mesh> meshes;
    std::vector<Material> materials;
};

const char* techniqueName(Technique technique);

} // namespace whiteout::models::d2r
