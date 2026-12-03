// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file threemf.h
 * @brief A 3MF package in memory: 3MF Core 1.4 and the Materials and
 *        Properties Extension 1.2 (PRINT_EXPORT_DESIGN §2, §13).
 *
 * The struct keeps the file's own model. Resources share one id space, as the
 * format's do, and a triangle names a property group (`pid`) and one index of
 * it per corner (`p1` `p2` `p3`) — WEM's corner attributes, as OBJ's index
 * triples are. Coordinates are in the package's unit and 3MF's frame (+Z up,
 * right-handed); converting either is the converter's business.
 *
 * Parts of the package beyond the model (textures, the thumbnail) are carried
 * as bytes under their part names.
 */

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace whiteout {
namespace models {
namespace threemf {

inline constexpr u32 kNone = 0xFFFFFFFFu;

inline constexpr const char* kCoreNamespace =
    "http://schemas.microsoft.com/3dmanufacturing/core/2015/02";
inline constexpr const char* kMaterialNamespace =
    "http://schemas.microsoft.com/3dmanufacturing/material/2015/02";
inline constexpr const char* kProductionNamespace =
    "http://schemas.microsoft.com/3dmanufacturing/production/2015/06";
inline constexpr const char* kModelRelationship =
    "http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel";
inline constexpr const char* kTextureRelationship =
    "http://schemas.microsoft.com/3dmanufacturing/2013/01/3dtexture";
inline constexpr const char* kThumbnailRelationship =
    "http://schemas.openxmlformats.org/package/2006/relationships/metadata/thumbnail";
inline constexpr const char* kModelContentType =
    "application/vnd.ms-package.3dmanufacturing-3dmodel+xml";
inline constexpr const char* kRelationshipsContentType =
    "application/vnd.openxmlformats-package.relationships+xml";

enum class Unit : u8 { Micron, Millimeter, Centimeter, Inch, Foot, Meter };

/// The unit's name as the `unit` attribute spells it.
const char* UnitName(Unit unit);
std::optional<Unit> UnitFromName(std::string_view name);
/// Millimetres in one @p unit.
f64 MillimetresPer(Unit unit);

/// An sRGB colour with straight alpha, as `#RRGGBB` or `#RRGGBBAA` spells it.
struct Color {
    u8 r = 255;
    u8 g = 255;
    u8 b = 255;
    u8 a = 255;

    bool operator==(const Color&) const = default;
};

std::string FormatColor(const Color& color);
std::optional<Color> ParseColor(std::string_view text);

/// A row-vector affine transform: `p' = p * M`, the last row the translation,
/// as 3MF's twelve numbers list it (m00 m01 m02 m10 … m32).
struct Transform {
    std::array<f32, 12> m{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};

    bool isIdentity() const;
    Vector3f apply(const Vector3f& p) const;
    /// `this` then @p next.
    Transform then(const Transform& next) const;
};

// --- property resources ------------------------------------------------------

struct Base {
    std::string name;
    Color display;
};

/// `<basematerials>`: what a part is made of, one `base` a material.
struct BaseMaterials {
    u32 id = 0;
    std::vector<Base> bases;
};

/// `<m:colorgroup>`.
struct ColorGroup {
    u32 id = 0;
    std::vector<Color> colors;
};

enum class TileStyle : u8 { Wrap, Mirror, Clamp, None };
enum class TextureFilter : u8 { Auto, Linear, Nearest };

/// `<m:texture2d>`: an image part of the package.
struct Texture2D {
    u32 id = 0;
    std::string path; ///< The part name, with its leading slash: `/3D/Textures/colour.png`.
    std::string contentType = "image/png";
    TileStyle tileU = TileStyle::Wrap;
    TileStyle tileV = TileStyle::Wrap;
    TextureFilter filter = TextureFilter::Auto;
};

/// `<m:texture2dgroup>`: texture coordinates, origin at the image's bottom left.
struct Texture2DGroup {
    u32 id = 0;
    u32 texture = 0;
    std::vector<Vector2f> coords;
    /// `displaypropertiesid`, or `kNone`.
    u32 displayProperties = kNone;
};

/// `<m:pbmetallictexturedisplayproperties>`: how a viewer shades a texture
/// group. Printing ignores it, by the specification.
struct MetallicTextureDisplay {
    u32 id = 0;
    std::string name;
    u32 metallicTexture = kNone;
    u32 roughnessTexture = kNone;
    f32 metallicFactor = 1.0f;
    f32 roughnessFactor = 1.0f;
};

// --- objects --------------------------------------------------------------------

struct Triangle {
    std::array<u32, 3> v{0, 0, 0};
    u32 pid = kNone;
    /// One property index per corner; `p[1]` and `p[2]` may be `kNone`, which
    /// means `p[0]` for the whole triangle.
    std::array<u32, 3> p{kNone, kNone, kNone};
    /// The per-triangle paint PrusaSlicer and Bambu Studio read
    /// (`paint_color`); empty when none.
    std::string paint;
};

struct Mesh {
    std::vector<Vector3f> vertices;
    std::vector<Triangle> triangles;
};

struct Component {
    u32 object = 0;
    Transform transform;
    /// The Production extension's `p:path`: another model part of the
    /// package the object lives in. Empty for this part.
    std::string path;
};

enum class ObjectType : u8 { Model, SolidSupport, Support, Surface, Other };

const char* ObjectTypeName(ObjectType type);

struct Object {
    u32 id = 0;
    ObjectType type = ObjectType::Model;
    std::string name;
    std::string partNumber;
    /// The default property for triangles that name none.
    u32 pid = kNone;
    u32 pindex = kNone;
    /// A mesh, or components; never both.
    std::optional<Mesh> mesh;
    std::vector<Component> components;
};

struct Item {
    u32 object = 0;
    Transform transform;
    std::string partNumber;
    /// As `Component::path`.
    std::string path;
};

struct Metadata {
    std::string name;
    std::string value;
};

/// One model part: what `3D/3dmodel.model` holds, or a part the Production
/// extension's components point to.
struct ModelPart {
    Unit unit = Unit::Millimeter;
    std::string language = "en-US";
    std::vector<Metadata> metadata;
    std::vector<BaseMaterials> baseMaterials;
    std::vector<ColorGroup> colorGroups;
    std::vector<Texture2D> textures;
    std::vector<Texture2DGroup> textureGroups;
    std::vector<MetallicTextureDisplay> metallicDisplays;
    std::vector<Object> objects;
    std::vector<Item> build;

    const Object* findObject(u32 id) const;
    /// The highest resource id in use, 0 when none.
    u32 highestId() const;
};

/// A part of the package that is not a model: an image under its part name.
struct Attachment {
    std::string path; ///< With its leading slash.
    std::string contentType = "image/png";
    std::vector<u8> bytes;
};

struct Package {
    ModelPart model;
    /// Further model parts by path (the Production extension), as read.
    std::vector<std::pair<std::string, ModelPart>> parts;
    /// Textures, named by the model's `Texture2D::path`.
    std::vector<Attachment> attachments;
    /// The package thumbnail; empty for none.
    std::optional<Attachment> thumbnail;

    const Attachment* findAttachment(std::string_view path) const;
    const ModelPart* findPart(std::string_view path) const;
};

} // namespace threemf
} // namespace models
} // namespace whiteout
