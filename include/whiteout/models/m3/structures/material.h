// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file material.h
 * @brief Material structures — standard, displacement, composite, terrain, volume, and more
 *
 * Defines all M3 material chunk types: MaterialMap (MATM) for type+index
 * dispatch, TextureLayer (LAYR) for animated texture references, and the
 * full set of material types: StandardMaterial (MAT_), DisplacementMaterial
 * (DIS_), CompositeMaterial (CMP_), TerrainMaterial (TER_), VolumeMaterial
 * (VOL_), HairMaterial (HAI_, defunct), VolumeNoiseMaterial (VON_),
 * CreepMaterial (CREP), STBMaterial (STBM), ReflectionMaterial (REF_),
 * LensFlare (LFLR), and DataDrivenMaterial (MADD).
 *
 * @see M3_FILE_FORMAT_SPECIFICATION.md §11 Materials
 */

#include "base.h"

namespace whiteout {
namespace m3 {

// ============================================================================
// Materials
// ============================================================================

/**
 * @brief MATM — Material map entry (v0, 8 bytes)
 *
 * Maps a material type enum to an index into the corresponding material array.
 * The MODL root references an array of these; the renderer uses materialType
 * to dispatch to the correct material vector.
 */
struct MaterialMap {
    MaterialType materialType = MaterialType::Standard; ///< Material type (1=standard, 2=displacement, etc.)
    u32 materialIndex = 0;     ///< Index into the typed material array
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief LAYR — Texture layer (v0–v26, 352–464 bytes)
 *
 * A single texture binding with animated color tint, UV transforms, flipbook
 * parameters, fresnel settings, and AVI video playback controls. Materials
 * embed multiple optional TextureLayer instances for diffuse, specular,
 * emissive, normal, and other texture slots.
 */
/// Every field is initialised for the same reason `StandardMaterial`'s are:
/// the parser fills all of them, but a conversion builds a layer from scratch
/// (`layerFrom`) and a default-initialised one handed to the writer carries
/// stack junk into the file. It did -- the halves of live heap pointers landed
/// in `flipbookColumns`, `textureSource` and the fresnel fields of every
/// exported layer, and the Galaxy editor crashed on the ones whose low byte
/// came out zero (`reference_m3_layer_stack_junk`).
struct TextureLayer {
    u32 id = 0;                                      ///< Layer identifier
    std::string texturePath;                         ///< Texture file path (Ref<CHAR>)
    AnimRef<ColorBGRA> color;                        ///< Animated color tint
    TextureLayerFlag flags = TextureLayerFlag::None; ///< Layer flags (wrap, flipbook, video, etc.)
    UVMappingMode uvMapping = UVMappingMode::ExplicitUV0;   ///< UV mapping source
    ColorChannelSelect colorType = ColorChannelSelect::RGB; ///< Channel selection
    /// The multiply and the map alpha rest at ONE, on all 148 sampled shipped
    /// solid-colour layers and every textured one. The game writes a layer
    /// constant only when its init differs from its null or it animates, and
    /// puts the null back after each draw, so a still layer reads whatever the
    /// last layer in its slot left. A fade carrier left a zero alpha and hid
    /// the footman's alpha-tested body (`reference_m3_layer_null_is_the_rest`).
    AnimRef<f32> rgbMultiply{.nullValue = 1.0f};            ///< RGB multiply factor
    AnimRef<f32> rgbAdd;                                    ///< RGB additive factor
    u32 pocTexture = 0;                                     ///< POC texture reference
    f32 noiseAmplitude = 0.0f;                              ///< Noise amplitude (v24+)
    f32 noiseFrequency = 0.0f;                              ///< Noise frequency (v24+)
    /// Not zero: -1 on every one of the corpus's 23,988 shipped layers, because
    /// the editor reads this as `b_iIsRTTTexture = textureSource != -1`
    /// (`sub_141F96390`) and a render-target layer has its UVs remapped into the
    /// target's sub-rect -- `uv * p_vRTTTextureOffsetScale.zw + .xy`, a constant
    /// nothing fills for a layer that reads a file, so every texel of the model
    /// samples uv (0,0). It is also one of the four terms that mark a layer ACTIVE,
    /// so a zero here switched on all eighteen slots, empty ones included.
    u32 textureSource = 0xFFFFFFFFu;                        ///< Texture source override
    u32 aviFrameRate = 0;                                   ///< AVI playback frame rate
    u32 aviStart = 0;                                       ///< AVI start frame
    u32 aviStop = 0;                                        ///< AVI stop frame
    u32 aviLoop = 0;                                        ///< AVI loop mode
    u32 aviSync = 0;                                        ///< AVI sync mode
    AnimRef<u32> aviPlay;                                   ///< AVI play control
    AnimRef<u32> aviRestart;                                ///< AVI restart control
    u32 flipbookRows = 0;                                   ///< Flipbook grid rows
    u32 flipbookColumns = 0;                                ///< Flipbook grid columns
    AnimRef<u16> currentFrame;                              ///< Animated flipbook frame index
    AnimRef<Vector2f> uvOffset;                             ///< Animated UV offset
    AnimRef<Vector3f> uvAngle;                              ///< Animated UV rotation angles
    AnimRef<Vector2f> uvTiling;                             ///< Animated UV tiling
    AnimRef<f32> wOffset;                                   ///< Animated W offset (3D textures)
    AnimRef<f32> wTiling;                                   ///< Animated W tiling (3D textures)
    AnimRef<f32> mapAlpha{.nullValue = 1.0f};               ///< Animated map alpha; rests at one (above)
    AnimRef<Vector3f> triplanarOffset;                      ///< Tri-planar UV offset (v23+)
    AnimRef<Vector3f> triplanarScale;                       ///< Tri-planar UV scale (v23+)
    /// -1, its own UVs: 1,033 of 1,033 sampled shipped diffuse layers, and the
    /// editor reads the value as the tri-planar UV source (18, none, when -1).
    u32 uvSourceRelated = 0xFFFFFFFFu;                      ///< Layer whose UV setup this one shares; -1 = own
    FresnelMode fresnelMode = FresnelMode::None;            ///< Fresnel effect mode
    // Off, but with the ramp every shipped layer states: 4 / 0 / 1 on 3,519
    // of 3,679 sampled textured layers, mode None or not.
    f32 fresnelExponent = 4.0f;                             ///< Fresnel exponent (edge sharpness)
    f32 fresnelMin = 0.0f;                                  ///< Fresnel minimum intensity
    f32 fresnelMax = 1.0f;                                  ///< Fresnel maximum intensity
    Vector3f fresnelTranslation{};                          ///< Fresnel UV translation (v25+)
    Vector3f fresnelMask{};                                 ///< Fresnel mask vector (v25+)
    Vector2f fresnelRotation{};                             ///< Fresnel UV rotation (v25+)
    u32 uvDensity = 0; ///< UV density hint (v0–v25, absent in v26)
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief MAT_ — Standard material (v0–v20, 268–352 bytes)
 *
 * The primary material type with up to 18 texture layers (diffuse, specular,
 * emissive, normal, height, etc.), blend mode, HDR multipliers, and
 * per-version extensions for normal-blend and gloss layers.
 */
/// @wem rename=M3Standard
struct StandardMaterial {
    std::string name; ///< Material name (Ref<CHAR>)
    MaterialAdditionalFlag additionalFlags = MaterialAdditionalFlag::None; ///< Additional flags
    // GeometryVisible, not None: 35,492 of the corpus's 35,533 v20 materials
    // set it and the 41 that do not are trigger volumes meant to be unseen. A
    // parsed or restored material overwrites this, so only one BUILT from
    // scratch keeps it -- and one built without it reaches the Galaxy editor
    // as a model that loads, casts a shadow, and shows no mesh.
    MaterialFlag flags = MaterialFlag::GeometryVisible; ///< Material rendering flags
    BlendMode blendMode = BlendMode::Opaque; ///< Alpha blend mode
    // Zeroed rather than left indeterminate: the parser fills every one of
    // these, but toStandardMaterial() builds a record from scratch, and a
    // default-initialised StandardMaterial handed straight to the renderer or
    // the writer otherwise carries stack junk -- an alphaTestThreshold of
    // 32765 turns an opaque surface into an alpha-keyed one.
    i32 priority = 0;                 ///< Render priority (lower = earlier)
    u32 rttChannels = 0;              ///< RTT channel mask
    f32 specularExponent = 0.0f;      ///< Specular highlight exponent
    f32 depthBlendFalloff = 0.0f;     ///< Depth blend falloff distance
    u32 alphaTestThreshold = 0;       ///< Alpha test cut-off value
    f32 hdrSpecularMultiplier = 0.0f; ///< HDR specular multiplier
    f32 hdrEmissiveMultiplier = 0.0f; ///< HDR emissive multiplier
    f32 hdrEnvironmentConstant = 0.0f;  ///< HDR environment constant (v20)
    f32 hdrEnvironmentDiffuse = 0.0f;   ///< HDR environment diffuse (v20)
    f32 hdrEnvironmentSpecular = 0.0f;  ///< HDR environment specular (v20)
    // Texture layers (13-18 depending on version)
    std::optional<TextureLayer> diffuseLayer;            ///< Diffuse / albedo texture
    std::optional<TextureLayer> decalLayer;              ///< Decal overlay texture
    std::optional<TextureLayer> specularLayer;           ///< Specular map texture
    std::optional<TextureLayer> glossLayer;              ///< Gloss map texture (v16+)
    std::optional<TextureLayer> emissiveLayer1;          ///< Emissive layer 1
    std::optional<TextureLayer> emissiveLayer2;          ///< Emissive layer 2
    std::optional<TextureLayer> environmentLayer;        ///< Environment reflection map
    std::optional<TextureLayer> environmentMaskLayer;    ///< Environment mask
    std::optional<TextureLayer> alphaLayer1;             ///< Alpha mask layer 1
    std::optional<TextureLayer> alphaLayer2;             ///< Alpha mask layer 2
    std::optional<TextureLayer> normalLayer;             ///< Normal / bump map
    std::optional<TextureLayer> heightLayer;             ///< Height / parallax map
    std::optional<TextureLayer> lightMapLayer;           ///< Light map
    std::optional<TextureLayer> ambientOcclusionLayer;   ///< Ambient occlusion map
    std::optional<TextureLayer> normalBlend1MaskLayer;   ///< Normal blend 1 mask (v19+)
    std::optional<TextureLayer> normalBlend2MaskLayer;   ///< Normal blend 2 mask (v19+)
    std::optional<TextureLayer> normalBlend1Layer;       ///< Normal blend 1 map (v19+)
    std::optional<TextureLayer> normalBlend2Layer;       ///< Normal blend 2 map (v19+)
    MaterialClass materialClass = MaterialClass::Unit;   ///< Material class (unit, building, etc.)
    // Add, not Mod, on all three: over 7,519 shipped materials the decal blend is
    // Add on 97.4%, emissive 1 on 96.8% (Add or its team-colour form) and emissive
    // 2 on 98.5%. Add is also the harmless op for a slot nobody wrote, where Mod is
    // the destructive one -- an unauthored Mod emissive MULTIPLIES the lit colour
    // by the layer, and an empty layer is black.
    LayerBlendOp layerBlendMode = LayerBlendOp::Add;     ///< Layer blend operation
    LayerBlendOp emissiveBlendMode1 = LayerBlendOp::Add; ///< Emissive layer 1 blend mode
    LayerBlendOp emissiveBlendMode2 = LayerBlendOp::Add; ///< Emissive layer 2 blend mode
    SpecularMode specularMode = SpecularMode::RGB;       ///< Specular computation mode
    AnimRef<f32> parallaxHeight;                         ///< Animated parallax height
    AnimRef<f32> motionBlurAmount;                       ///< Animated motion blur amount
    std::vector<AnimRef<f32>> normalBlendFactors;        ///< Normal blend factors (v19+)
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief DIS_ — Displacement material (v0–v4, 68 bytes)
 *
 * Applies vertex displacement via a normal map and animated strength.
 */
/// @wem rename=M3Displacement
struct DisplacementMaterial {
    std::string name;                        ///< Material name (Ref<CHAR>)
    u32 unknown = 0;                         ///< Unknown field
    AnimRef<f32> strength;                   ///< Animated displacement strength
    std::optional<TextureLayer> normalMap;   ///< Normal / displacement direction map
    std::optional<TextureLayer> strengthMap; ///< Strength mask texture
    Flag flags; ///< @wem as=u32, member=value — Displacement material flags
    u32 priority = 0;                        ///< Render priority
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief CMS_ — Composite material section (v0, 24 bytes)
 *
 * A single section within a composite material, referencing another material
 * index with an animated blend multiplier.
 */
/// @wem rename=M3CompositeSection
struct CompositeSection {
    u32 materialIndex = 0;      ///< Index into MATM array
    AnimRef<f32> mapMultiplier; ///< Animated blend weight
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief CMP_ — Composite material (v0–v2, 28 bytes)
 *
 * Blends multiple sub-materials via CompositeSection entries.
 */
/// @wem rename=M3Composite
struct CompositeMaterial {
    std::string name;                       ///< Material name (Ref<CHAR>)
    u32 priority = 0;                       ///< Render priority
    std::vector<CompositeSection> sections; ///< Sub-material sections (CMS_)
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief TER_ — Terrain material (v0–v1, 28 bytes)
 *
 * Simple terrain-specific material with a single texture layer.
 */
/// @wem rename=M3Terrain
struct TerrainMaterial {
    std::string name;                       ///< Material name (Ref<CHAR>)
    std::optional<TextureLayer> terrainMap; ///< Terrain texture layer
    u32 unknown = 0;                        ///< Unknown field
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief VOL_ — Volume material (v0, 84 bytes)
 *
 * Volumetric rendering material with density falloff, color map, and
 * two noise maps for procedural volumetric effects.
 */
/// @wem rename=M3Volume
struct VolumeMaterial {
    std::string name;                      ///< Material name (Ref<CHAR>)
    u32 blendMode = 0;                     ///< Blend mode
    VolumeFalloffType falloffType = VolumeFalloffType::Linear;         ///< Density falloff type
    AnimRef<f32> density;                  ///< Animated density
    std::optional<TextureLayer> colorMap;  ///< Color map texture
    std::optional<TextureLayer> noiseMap1; ///< Noise map 1
    std::optional<TextureLayer> noiseMap2; ///< Noise map 2
    u32 alphaThreshold = 0;                ///< Alpha test threshold
    Flag flags; ///< @wem as=u32, member=value — Volume material flags
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief HAI_ — Hair material (defunct, v0, 116 bytes)
 *
 * Anisotropic hair rendering material with specular shift and AO.
 * Always null in observed corpus data.
 */
struct HairMaterial {
    std::string name;                           ///< Material name (Ref<CHAR>)
    std::optional<TextureLayer> layerBase;      ///< Base color / diffuse texture
    std::optional<TextureLayer> layerSpecShift; ///< Anisotropic specular shift map
    std::optional<TextureLayer> layerSpecNoise; ///< Specular noise / break-up map
    std::optional<TextureLayer> layerAO;        ///< Ambient occlusion map
    f32 shiftPrimary = 0.0f;                    ///< Primary specular shift
    f32 shiftSecondary = 0.0f;                  ///< Secondary specular shift
    AnimRef<ColorBGRA> colorDiffuse;            ///< Animated diffuse tint
    AnimRef<ColorBGRA> colorSpec;               ///< Animated specular tint
    f32 specExponent0 = 0.0f;                   ///< Primary specular exponent
    f32 specExponent1 = 0.0f;                   ///< Secondary specular exponent
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief VON_ — Volume noise material (v0, 268 bytes)
 *
 * Volumetric noise-based rendering material with animated density, falloff,
 * scroll rate, position, scale, and rotation. Used for gas/smoke/cloud effects.
 */
/// @wem rename=M3VolumeNoise
struct VolumeNoiseMaterial {
    std::string name;                       ///< Material name (Ref<CHAR>)
    VolumeFalloffType falloffType = VolumeFalloffType::Linear;          ///< Density falloff type
    VolumeNoiseCameraMode drawTransparency = VolumeNoiseCameraMode::Outside; ///< Camera position mode (inside/outside)
    AnimRef<f32> density;                   ///< Animated density
    AnimRef<f32> nearPlane;                 ///< Animated near-plane clip
    AnimRef<f32> falloff;                   ///< Animated falloff distance
    std::optional<TextureLayer> colorMap;   ///< Color map texture
    std::optional<TextureLayer> noiseMap1;  ///< Noise map 1
    std::optional<TextureLayer> noiseMap2;  ///< Noise map 2
    AnimRef<Vector3f> scrollRate;           ///< Animated noise scroll rate
    AnimRef<Vector3f> position;             ///< Animated volume position
    AnimRef<Vector3f> scale;                ///< Animated volume scale
    AnimRef<Vector3f> rotation;             ///< Animated volume rotation
    u32 alphaThreshold = 0;                 ///< Alpha test threshold
    VolumeNoiseMaterialFlag flags = VolumeNoiseMaterialFlag::None;          ///< Volume noise material flags
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief CREP — Creep material (v0–v1, 28 bytes)
 *
 * Material for Zerg creep rendering with a mask map and creep-low parameter.
 */
/// @wem rename=M3Creep
struct CreepMaterial {
    std::string name;                    ///< Material name (Ref<CHAR>)
    std::optional<TextureLayer> maskMap; ///< Creep mask texture
    u32 creepLow = 0;                    ///< Creep low parameter
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief STBM — Splat terrain bake material (v0, 48 bytes)
 *
 * Material for baked terrain splat rendering with diffuse, normal, and
 * specular texture layers.
 */
/// @wem rename=M3Stb
struct STBMaterial {
    std::string name;                        ///< Material name (Ref<CHAR>)
    std::optional<TextureLayer> diffuseMap;  ///< Diffuse / albedo map
    std::optional<TextureLayer> normalMap;   ///< Normal map
    std::optional<TextureLayer> specularMap; ///< Specular map
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief REF_ — Reflection material (v0–v3, 84–160 bytes)
 *
 * Planar mirror: the scene rendered again mirrored in the model's own XY plane,
 * added over the surface, optionally bent by a normal map and blurred with
 * distance.
 */
/// @wem rename=M3Reflection
struct ReflectionMaterial {
    std::string name;                            ///< Material name (Ref<CHAR>)
    u32 unknown = 0;                             ///< Unknown field
    AnimRef<f32> reflectionStrength;             ///< Animated reflection strength (v2+)
    AnimRef<f32> displacementStrength;           ///< Animated displacement strength (v2+)
    AnimRef<f32> reflectionOffset;               ///< Animated mirror plane offset along local Z (v2+)
    AnimRef<f32> blurAngle;                      ///< Animated blur angle (v2+)
    AnimRef<f32> blurDistanceMax;                ///< Animated max blur distance (v2+)
    std::optional<TextureLayer> normalMap;       ///< Normal map that bends the mirror image
    std::optional<TextureLayer> strengthMap;     ///< Strength map (alpha)
    std::optional<TextureLayer> blurMask;        ///< Blur mask (alpha, v2+)
    ReflectionMaterialFlag flags = ReflectionMaterialFlag::None;                ///< Reflection flags (v2+)
    /// Index of the DataDrivenMaterial this was converted into, 0xFFFFFFFF if none (v3+).
    /// Written by the Heroes load-time conversion pass, not a material parameter;
    /// meaningless in a model that carries no MADD chunk. v3 exists only to hold it.
    /// Defaulted because an invented REF_ has no link to name, and a v3 record
    /// that says anything else points the Heroes loader at a MADD index.
    u32 unknown2 = 0xFFFFFFFFu;
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief LFSB — Sub-flare element (v0–v2, 56 bytes)
 *
 * A single flare element within a LensFlare material, with position,
 * size, scale, fade, color, and offset parameters.
 */
/// @wem rename=M3SubFlare
struct SubFlare {
    u32 index = 0;        ///< Atlas frame
    f32 position = 0.0f;  ///< Along the light-to-screen-centre axis; 1 = at the light
    Vector2f sizeXY{};    ///< Base size (width, height)
    Vector2f scaleXY{};   ///< Scale multiplier (width, height)
    Vector2f fadeIn{};    ///< Fade-in (start, 1 / (end − start), or 0)
    Vector2f fadeOut{};   ///< Fade-out (start, 1 / (end − start), or 0)
    ColorBGRA colorAlpha{}; ///< Flare color and alpha
    u32 faceCenter = 0;   ///< Whether to face the flare center
    Vector2f offset{};    ///< distance · (cos, sin)(angle)
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief LFLR — Lens flare material (v0–v3, 152 bytes)
 *
 * Lens flare effect with animated HDR scale, color, intensity, size, sub-flare
 * elements, and flipbook texture grid parameters.
 */
/// @wem rename=M3LensFlare
struct LensFlare {
    std::string name;                     ///< Flare name (Ref<CHAR>)
    std::optional<TextureLayer> flareMap; ///< Flare texture atlas
    std::optional<TextureLayer> maskMap;  ///< Dirty lens mask
    std::vector<SubFlare> subFlares;      ///< Sub-flare elements (LFSB)
    u32 columns = 0;                      ///< Flipbook grid columns
    u32 rows = 0;                         ///< Flipbook grid rows
    f32 distanceFade = 0.0f;              ///< Fade = distanceFade / view depth², at most 1
    std::string libName;                  ///< Library name (Ref<CHAR>)
    AnimRef<f32> hdrScale;                ///< Animated HDR scale
    AnimRef<ColorBGRA> color;             ///< Animated color
    AnimRef<f32> intensity;               ///< Animated intensity (v3+)
    AnimRef<f32> size;                    ///< Animated size
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief Shader family that prefixes a data-driven material's permutation name
 *
 * Selects the base token the renderer seeds the effect-name hash with, before
 * appending the fragment names.
 */
enum class MaterialShaderType : u8 {
    Material = 0,         ///< "Material"
    MaterialMedium = 1,   ///< "MaterialMedium"
    MaterialSimple = 2,   ///< "MaterialSimple"
    MaterialParticle = 3, ///< "MaterialParticle"
    MaterialSplat = 4,    ///< "MaterialSplat"
};

/**
 * @brief One decoded property of a data-driven material
 *
 * `data` is the raw value; its shape depends on `size`:
 * 4 = scalar (f32, u32 enum, or BGRA colour — depends on the property),
 * 8 = `{u32 index into DataDrivenMaterial::texturePaths, u32 texture source}`,
 * 12 = 3 floats, 16 = 4 floats,
 * 20 = `{u32 ColorChannelSelect, f32 multiply, f32 add, f32, u16 flags}`,
 * 32 = `{f32 offsetU/V, tilingU/V, angleU/V/W, u32 flags}`,
 * 48 = fresnel `{u32 FresnelMode, f32 exponent, min, max, rotation, mask}`.
 */
struct DataDrivenProperty {
    u32 nameHash = 0;    ///< crc32 of the property name
    std::string name;    ///< Resolved name, empty when the hash is unknown
    std::vector<u8> data; ///< @bind array_with_view — Raw value bytes
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief One shader fragment of a data-driven material, with its properties
 */
struct DataDrivenGroup {
    u32 nameHash = 0;                          ///< crc32 of the fragment name
    std::string name;                          ///< Resolved name, empty when unknown
    std::vector<DataDrivenProperty> properties; ///< Properties, in stored order
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief The decoded contents of DataDrivenMaterial::propertyBlob
 */
struct DataDrivenProperties {
    std::vector<DataDrivenGroup> groups; ///< Fragment groups, in stored order
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief Outcome of rebuilding a StandardMaterial from a DataDrivenMaterial
 *
 * Not every data-driven material has a standard equivalent: some were authored
 * directly against the shader-graph vocabulary, and others are the converted
 * form of a DisplacementMaterial or ReflectionMaterial. `blocker` says which.
 *
 * Conversion is lossy even when it succeeds, because the forward direction is:
 * variant fragments collapse onto one layer slot, several fragments are derived
 * from the model rather than the material, and per-field animation links are not
 * carried in the blob. `lossy` lists what was dropped for this material.
 */
struct StandardMaterialConversion {
    bool converted = false;         ///< Whether `material` was produced
    std::string blocker;            ///< Why not, when `converted` is false
    std::vector<std::string> lossy; ///< What the standard form cannot represent
    StandardMaterial material;      ///< Only meaningful when `converted`
    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief MADD — Data-driven material (v0–v3, 140–160 bytes)
 *
 * The engine's own name for this chunk is `SDataDrivenMaterialData`. It is not
 * "additional" data: at load the renderer converts every StandardMaterial (1),
 * DisplacementMaterial (2) and ReflectionMaterial (10) in the model into one of
 * these and rewrites the MaterialMap to MaterialType::DataDriven, so this is the
 * only material representation the renderer actually consumes.
 *
 * `fragmentHashes` names the shader fragments the material links, in order.
 * Concatenating `shaderType`'s token with those names gives the shader
 * permutation name, and its crc32 is the effect-cache lookup key.
 *
 * `propertyBlob` is a self-describing two-level dictionary keyed by crc32 of
 * unprefixed names — decode it with decodeProperties().
 *
 * @see M3_FILE_FORMAT_SPECIFICATION.md §11 Materials
 */
/// @bind methods, data
/// @wem rename=M3DataDriven
struct DataDrivenMaterial {
    std::string materialName;              ///< Material name (Ref<CHAR>)
    std::vector<u32> fragmentHashes;       ///< crc32 of each shader fragment name, in link order (U32_)
    std::vector<u32> extraHashes;          ///< Secondary hash list (U32_, v2+)
    std::vector<u8> propertyBlob;          ///< @bind array_with_view — Property dictionary (Ref<CHAR>)
    std::vector<std::string> texturePaths; ///< Texture paths, indexed by the Tex* properties (SCHR)
    f32 unknown108 = 0.0f;                 ///< 1.0, 1.5 or 2.0 across the corpus
    f32 unknown112 = 0.0f;                 ///< 1.0 in every known record
    f32 unknown116 = 0.0f;
    u32 effectNameHash = 0;  ///< crc32 of the shader permutation name; 0 = compute it at load
    u32 unknown124 = 0;
    u32 padding128 = 0;      ///< Zero in every known record
    i32 unknown132 = 0;
    u32 unknown136 = 0;      ///< Packed bit field
    u32 unknown140 = 0;
    u32 unknown144 = 0;
    u8 unknown148 = 0;
    u8 alphaFresnelFlags = 0;    ///< Derived cache the loader recomputes; do not trust over the blob
    MaterialShaderType shaderType = MaterialShaderType::Material; ///< Shader family prefix for the permutation name
    u8 unknown151 = 0;
    u32 effectNameHash2 = 0; ///< Second permutation hash, 0xFFFFFFFF = none (v3+)
    u32 effectNameHash3 = 0; ///< Third permutation hash, 0xFFFFFFFF = none (v3+)

    /** @brief Decode propertyBlob into fragment groups and named properties */
    DataDrivenProperties decodeProperties() const;

    /**
     * @brief Rebuild the StandardMaterial this was converted from, where possible
     *
     * The engine only converts in the other direction, and does so lossily, so
     * this reverses what it can and reports the rest. See
     * StandardMaterialConversion.
     */
    StandardMaterialConversion toStandardMaterial() const;

    /**
     * @brief Best-effort StandardMaterial for a material that has no exact one
     *
     * toStandardMaterial() refuses shader-graph materials, which were authored
     * in the node editor and never had a StandardMaterial form. This infers one
     * anyway, from the node types, the per-node names in extraHashes, and the
     * texture filenames. The blob stores nodes but not the edges between them,
     * so the graph topology cannot be recovered and the result is a likeness,
     * not a conversion — `lossy` always says so. Materials that are already
     * fixed-function are forwarded to toStandardMaterial() unchanged.
     */
    StandardMaterialConversion approximateStandardMaterial() const;

    M3_DEFINE_VERSION_ACCESSORS()
};

/**
 * @brief Look up a MADD property or fragment name by its crc32
 * @return The name, or nullptr when the hash is not in the recovered table
 */
const char* dataDrivenName(u32 hash);

} // namespace m3
} // namespace whiteout
