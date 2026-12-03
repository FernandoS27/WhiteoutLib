// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/**
 * @file threemf_converter.cpp
 * @brief `Document` ⇄ 3MF (PRINT_EXPORT_DESIGN §11, §13).
 *
 * The basis is a signed permutation (`AxisPreset::ZUpMax` by default, 3MF's
 * own frame with the model facing the front), applied here and nowhere else.
 * Texture coordinates flip V: 3MF counts from the bottom of the image, WEM from
 * the top.
 */

#include "whiteout/models/wem/threemf_converter.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

#include "whiteout/models/threemf/parser.h"
#include "whiteout/models/threemf/writer.h"
#include "whiteout/models/wem/geometry/builder.h"
#include "whiteout/models/wem/geometry/kernel.h"

#include "interchange_mesh.h"

namespace whiteout {
namespace models {
namespace wem {

namespace {

constexpr ProfileId kThreeMfProfiles[] = {ProfileId::Generic};
constexpr const char* kTextureFolder = "/3D/Textures/";

f32 LinearToSrgb(f32 c) {
    c = std::clamp(c, 0.0f, 1.0f);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

f32 SrgbToLinear(f32 c) {
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

u8 Byte(f32 v) {
    return static_cast<u8>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

threemf::Color FactorColor(const Vector4f& linear) {
    return {Byte(LinearToSrgb(linear.x)), Byte(LinearToSrgb(linear.y)), Byte(LinearToSrgb(linear.z)),
            Byte(linear.w)};
}

threemf::Color FromBytes(const std::array<u8, 4>& c) {
    return {c[0], c[1], c[2], c[3]};
}

u64 BitsOf(const Vector2f& v) {
    u32 a;
    u32 b;
    std::memcpy(&a, &v.x, 4);
    std::memcpy(&b, &v.y, 4);
    return (static_cast<u64>(a) << 32) | b;
}

u32 ColorKey(const threemf::Color& c) {
    return static_cast<u32>(c.r) | (static_cast<u32>(c.g) << 8) | (static_cast<u32>(c.b) << 16) |
           (static_cast<u32>(c.a) << 24);
}

/// One texture group a document texture fills, its coordinates pooled.
struct TextureGroupSlot {
    u32 texture = kInvalidIndex; ///< The document texture.
    std::size_t group = 0;       ///< Into `ModelPart::textureGroups`.
    std::unordered_map<u64, u32> index;
};

class ExportState {
public:
    ExportState(const Document& document, const ThreeMfWriteOptions& options,
                threemf::ModelPart& part, Diagnostics& diagnostics)
        : document_(document), options_(options), part_(part), diagnostics_(diagnostics),
          names_(document) {}

    u32 nextId() {
        return next_++;
    }

    /// The base material group every face without a texture or colour of its
    /// own names; base 0 is the object's default.
    threemf::BaseMaterials& materials() {
        if (materials_ == kInvalidIndex) {
            threemf::BaseMaterials group;
            group.id = nextId();
            threemf::Base fallback;
            fallback.name = "Default";
            group.bases.push_back(fallback);
            part_.baseMaterials.push_back(std::move(group));
            materials_ = static_cast<u32>(part_.baseMaterials.size() - 1);
        }
        return part_.baseMaterials[materials_];
    }

    /// The base for a material slot's flat colour.
    u32 baseFor(const FlatSurface* surface, const std::string& name) {
        threemf::BaseMaterials& group = materials();
        const threemf::Color color =
            surface != nullptr ? FactorColor(surface->baseColorFactor) : threemf::Color{};
        if (!defaultColored_) {
            group.bases[0].display = color;
            defaultColored_ = true;
        }
        for (u32 i = 1; i < group.bases.size(); ++i) {
            if (group.bases[i].display == color && group.bases[i].name == name) {
                return i;
            }
        }
        threemf::Base base;
        base.name = name.empty() ? "Material" : name;
        base.display = color;
        group.bases.push_back(std::move(base));
        return static_cast<u32>(group.bases.size() - 1);
    }

    /// The texture group for document texture @p input, created on first use.
    TextureGroupSlot& textureFor(const TextureInput& input) {
        for (TextureGroupSlot& slot : textures_) {
            if (slot.texture == input.texture) {
                return slot;
            }
        }
        threemf::Texture2D texture;
        texture.id = nextId();
        texture.path = std::string(kTextureFolder) + names_.nameFor(input.texture);
        texture.contentType = "image/png";
        texture.tileU = input.wrapU == WrapMode::Clamp ? threemf::TileStyle::Clamp : threemf::TileStyle::Wrap;
        texture.tileV = input.wrapV == WrapMode::Clamp ? threemf::TileStyle::Clamp : threemf::TileStyle::Wrap;
        threemf::Texture2DGroup group;
        group.id = nextId();
        group.texture = texture.id;
        part_.textures.push_back(std::move(texture));
        part_.textureGroups.push_back(std::move(group));
        TextureGroupSlot slot;
        slot.texture = input.texture;
        slot.group = part_.textureGroups.size() - 1;
        textures_.push_back(std::move(slot));
        return textures_.back();
    }

    u32 coordFor(TextureGroupSlot& slot, const Vector2f& uv) {
        threemf::Texture2DGroup& group = part_.textureGroups[slot.group];
        const auto found = slot.index.find(BitsOf(uv));
        if (found != slot.index.end()) {
            return found->second;
        }
        group.coords.push_back(uv);
        const u32 index = static_cast<u32>(group.coords.size() - 1);
        slot.index.emplace(BitsOf(uv), index);
        return index;
    }

    threemf::ColorGroup& colors() {
        if (colors_ == kInvalidIndex) {
            threemf::ColorGroup group;
            group.id = nextId();
            part_.colorGroups.push_back(std::move(group));
            colors_ = static_cast<u32>(part_.colorGroups.size() - 1);
        }
        return part_.colorGroups[colors_];
    }

    u32 colorFor(const threemf::Color& color) {
        threemf::ColorGroup& group = colors();
        const auto found = colorIndex_.find(ColorKey(color));
        if (found != colorIndex_.end()) {
            return found->second;
        }
        group.colors.push_back(color);
        const u32 index = static_cast<u32>(group.colors.size() - 1);
        colorIndex_.emplace(ColorKey(color), index);
        return index;
    }

    /// The filament palette as base materials, made once.
    threemf::BaseMaterials& filaments() {
        if (filaments_ == kInvalidIndex) {
            threemf::BaseMaterials group;
            group.id = nextId();
            const std::size_t count = std::max<std::size_t>(options_.filaments.size(), 1);
            for (std::size_t i = 0; i < count; ++i) {
                threemf::Base base;
                base.name = "Filament " + std::to_string(i + 1);
                base.display = i < options_.filaments.size() ? FromBytes(options_.filaments[i])
                                                             : threemf::Color{};
                group.bases.push_back(std::move(base));
            }
            part_.baseMaterials.push_back(std::move(group));
            filaments_ = static_cast<u32>(part_.baseMaterials.size() - 1);
        }
        return part_.baseMaterials[filaments_];
    }

    std::vector<InterchangeImage> takeImages() {
        return names_.take();
    }

    const Document& document_;
    const ThreeMfWriteOptions& options_;
    threemf::ModelPart& part_;
    Diagnostics& diagnostics_;

private:
    InterchangeImageNames names_;
    u32 next_ = 1;
    u32 materials_ = kInvalidIndex;
    u32 colors_ = kInvalidIndex;
    u32 filaments_ = kInvalidIndex;
    bool defaultColored_ = false;
    std::vector<TextureGroupSlot> textures_;
    std::unordered_map<u32, u32> colorIndex_;
};

/// The filament a face of @p posed names, 0-based and clamped to the palette.
u32 FilamentOf(const PosedMesh& posed, u32 triangle, std::span<const u32> layer, u32 count) {
    const u32 slot = posed.faceSlot[triangle];
    const u32 filament = slot < layer.size() ? layer[slot] : 0;
    return std::min(filament, count == 0 ? 0 : count - 1);
}

Vector2f FileUv(const TextureInput& input, Vector2f uv) {
    if (!input.uvTransform.isIdentity()) {
        const auto& m = input.uvTransform.m;
        uv = Vector2f{m[0][0] * uv.x + m[0][1] * uv.y + m[0][2],
                      m[1][0] * uv.x + m[1][1] * uv.y + m[1][2]};
    }
    return Vector2f{uv.x, 1.0f - uv.y};
}

// ---------------------------------------------------------------------------
// Import
// ---------------------------------------------------------------------------

struct Instance {
    const threemf::ModelPart* part = nullptr;
    const threemf::Object* object = nullptr;
    threemf::Transform transform;
};

void Expand(const threemf::Package& package, const threemf::ModelPart& part, u32 objectId,
            const threemf::Transform& transform, u32 depth, std::vector<Instance>& out,
            Diagnostics& diagnostics) {
    const threemf::Object* object = part.findObject(objectId);
    if (object == nullptr) {
        diagnostics.warn(DiagCode::Unspecified,
                         "a build item or component names object " + std::to_string(objectId) +
                             ", which is not defined");
        return;
    }
    if (depth > 16) {
        diagnostics.warn(DiagCode::Unspecified, "components nest deeper than 16 levels; cut there");
        return;
    }
    if (object->mesh.has_value()) {
        if (object->type == threemf::ObjectType::Support) {
            return;
        }
        out.push_back({&part, object, transform});
        return;
    }
    for (const threemf::Component& component : object->components) {
        const threemf::ModelPart* target = &part;
        if (!component.path.empty()) {
            target = package.findPart(component.path.front() == '/' ? component.path
                                                                    : "/" + component.path);
            if (target == nullptr) {
                diagnostics.warn(DiagCode::Unspecified,
                                 "a component names model part " + component.path +
                                     ", which the package does not hold");
                continue;
            }
        }
        Expand(package, *target, component.object, component.transform.then(transform), depth + 1,
               out, diagnostics);
    }
}

f32 Determinant(const threemf::Transform& t) {
    const auto& m = t.m;
    return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) +
           m[2] * (m[3] * m[7] - m[4] * m[6]);
}

} // namespace

std::string PaintCodeForFilament(u32 filament) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    if (filament == 0) {
        return {};
    }
    if (filament < 3) {
        return std::string(1, kHex[filament << 2]);
    }
    // State 3 says "three or more"; the nibbles after it count on, an F adding
    // fifteen and continuing. Written last nibble first.
    std::vector<u8> nibbles{0xC};
    u32 rest = filament - 3;
    while (rest >= 15) {
        nibbles.push_back(15);
        rest -= 15;
    }
    nibbles.push_back(static_cast<u8>(rest));
    std::string out;
    for (auto it = nibbles.rbegin(); it != nibbles.rend(); ++it) {
        out.push_back(kHex[*it]);
    }
    return out;
}

std::string ThreeMfConverter::formatId() const {
    return "3mf";
}

std::string ThreeMfConverter::formatName() const {
    return "3D Manufacturing Format";
}

std::span<const ProfileId> ThreeMfConverter::profiles() const {
    return kThreeMfProfiles;
}

bool ThreeMfConverter::supportsImport() const {
    return true;
}

bool ThreeMfConverter::supportsExport() const {
    return true;
}

u32 ThreeMfConverter::defaultExportVersion() const {
    return 0;
}

Result<Document> ThreeMfConverter::importFromBytes(std::span<const u8> data) const {
    const threemf::ParseOutcome parsed = threemf::Parser::FromBytes(data);
    Result<Document> result;
    if (!parsed.ok()) {
        result.diagnostics.error(DiagCode::UnsupportedVersion, parsed.error);
        return result;
    }
    Result<ThreeMfImport> imported = fromThreeMf(*parsed.package);
    result.diagnostics = std::move(imported.diagnostics);
    for (const std::string& warning : parsed.warnings) {
        result.diagnostics.warn(DiagCode::Unspecified, warning);
    }
    if (imported.ok()) {
        result.value = std::move(imported.value->document);
    }
    return result;
}

Result<std::vector<u8>> ThreeMfConverter::exportToBytes(const Document& document, ProfileId profile,
                                                        u32 /*version*/) const {
    ThreeMfWriteOptions options;
    options.colour = PrintColour::None;
    Result<ThreeMfExport> converted = toThreeMf(document, profile, options);
    Result<std::vector<u8>> result;
    result.diagnostics = std::move(converted.diagnostics);
    if (!converted.ok()) {
        return result;
    }
    result.value = threemf::Writer::ToBytes(converted.value->package);
    return result;
}

Result<ThreeMfExport> ThreeMfConverter::toThreeMf(const Document& document, ProfileId profile,
                                                  const ThreeMfWriteOptions& options) const {
    Result<ThreeMfExport> result;
    if (!document.carries(profile)) {
        result.diagnostics.error(DiagCode::ProfileNotCarried,
                                 "the document does not carry profile " +
                                     std::string(ToString(profile)),
                                 {}, profile);
        return result;
    }
    ThreeMfExport out;
    threemf::ModelPart& part = out.package.model;
    part.unit = threemf::Unit::Millimeter;
    const std::string title = !options.title.empty() ? options.title
                              : !document.name.empty() ? document.name
                                                       : std::string("model");
    part.metadata.push_back({"Title", title});
    if (!options.application.empty()) {
        part.metadata.push_back({"Application", options.application});
    }

    const AxisBasis axes = AxisBasis::FromPreset(options.axes);
    const bool mirrored = axes.determinant() < 0.0f;
    const f32 scale = static_cast<f32>(CentimetresPer(options.documentUnit) * 10.0);
    ExportState state(document, options, part, result.diagnostics);

    const bool bodies = options.colour == PrintColour::Bodies;
    std::vector<threemf::Object> objects;
    threemf::Mesh whole;
    u32 noUv = 0;

    ForEachPosedMesh(document, profile, options.pose, options.bakeChildModels, result.diagnostics,
                     [&](const PosedMesh& posed) {
        const Mesh& mesh = *posed.source;
        threemf::Mesh body;
        threemf::Mesh& target = bodies ? body : whole;
        std::vector<u32> remap(posed.positions.size(), kInvalidIndex);

        const std::span<const Vector2f> uvs =
            mesh.attributes.get<Vector2f>(geom::names::uv(0), geom::Domain::Halfedge);
        const std::span<const std::array<u8, 4>> colors =
            mesh.attributes.get<std::array<u8, 4>>(geom::names::color(0), geom::Domain::Halfedge);
        const std::span<const u32> filamentLayer =
            mesh.attributes.get<u32>(kPrintFilamentLayer, geom::Domain::Face);
        const u32 filamentCount = static_cast<u32>(std::max<std::size_t>(options.filaments.size(), 1));

        const std::size_t count = posed.triangles.size() / 3;
        for (std::size_t t = 0; t < count; ++t) {
            threemf::Triangle triangle;
            for (u32 k = 0; k < 3; ++k) {
                const u32 v = posed.triangles[t * 3 + k];
                if (remap[v] == kInvalidIndex) {
                    remap[v] = static_cast<u32>(target.vertices.size());
                    target.vertices.push_back(axes.toFile(posed.positions[v]) * scale);
                }
                triangle.v[k] = remap[v];
            }
            // The file's corner order: turned when the basis mirrors.
            const u32 order[3] = {0, mirrored ? 2u : 1u, mirrored ? 1u : 2u};
            const std::array<u32, 3> v = triangle.v;
            for (u32 k = 0; k < 3; ++k) {
                triangle.v[k] = v[order[k]];
            }

            const u32 section = posed.section[t];
            const u32 materialSlot =
                section < mesh.sections.size() ? mesh.sections[section].materialSlot : kInvalidIndex;
            const FlatSurface* surface =
                materialSlot < posed.surfaces->size() && (*posed.surfaces)[materialSlot].has_value()
                    ? &*(*posed.surfaces)[materialSlot]
                    : nullptr;
            const Model& model = document.models[posed.model];
            const std::string slotName =
                materialSlot < model.materialSlots.size() ? model.materialSlots[materialSlot] : "";

            switch (options.colour) {
            case PrintColour::Texture: {
                const SurfaceBinding* binding =
                    surface != nullptr ? surface->find(SurfaceRole::BaseColor) : nullptr;
                const bool textured = binding != nullptr && binding->input.uvSet == 0 &&
                                      TextureExportable(document, binding->input);
                if (textured && uvs.size() > 0) {
                    TextureGroupSlot& group = state.textureFor(binding->input);
                    triangle.pid = part.textureGroups[group.group].id;
                    for (u32 k = 0; k < 3; ++k) {
                        const u32 h = posed.corners[t * 3 + order[k]];
                        const Vector2f uv = h < uvs.size() ? uvs[h] : Vector2f{0.0f, 0.0f};
                        triangle.p[k] = state.coordFor(group, FileUv(binding->input, uv));
                    }
                } else {
                    noUv += textured ? 1 : 0;
                    triangle.pid = state.materials().id;
                    triangle.p[0] = state.baseFor(surface, slotName);
                }
                break;
            }
            case PrintColour::VertexColours:
                if (!colors.empty()) {
                    triangle.pid = state.colors().id;
                    for (u32 k = 0; k < 3; ++k) {
                        const u32 h = posed.corners[t * 3 + order[k]];
                        const threemf::Color color =
                            h < colors.size() ? FromBytes(colors[h]) : threemf::Color{};
                        triangle.p[k] = state.colorFor(color);
                    }
                } else {
                    triangle.pid = state.materials().id;
                    triangle.p[0] = state.baseFor(surface, slotName);
                }
                break;
            case PrintColour::Filaments: {
                const u32 filament = FilamentOf(posed, static_cast<u32>(t), filamentLayer, filamentCount);
                triangle.pid = state.filaments().id;
                triangle.p[0] = filament;
                if (options.slicerPaint) {
                    triangle.paint = PaintCodeForFilament(filament + 1);
                }
                break;
            }
            case PrintColour::Bodies:
            case PrintColour::None:
                break;
            }
            target.triangles.push_back(std::move(triangle));
        }

        if (bodies && !body.triangles.empty()) {
            threemf::Object object;
            object.id = state.nextId();
            object.name = !mesh.name.empty() ? mesh.name : ("body " + std::to_string(objects.size() + 1));
            const u32 filament = FilamentOf(posed, 0, filamentLayer, filamentCount);
            object.pid = state.filaments().id;
            object.pindex = filament;
            object.mesh = std::move(body);
            objects.push_back(std::move(object));
        }
    });

    if (noUv != 0) {
        result.diagnostics.info(DiagCode::Unspecified,
                                std::to_string(noUv) +
                                    " textured triangle(s) have no UV layer; written in their "
                                    "material's flat colour");
    }

    if (bodies) {
        threemf::Object assembly;
        assembly.id = state.nextId();
        assembly.name = title;
        for (const threemf::Object& object : objects) {
            assembly.components.push_back({object.id, {}, {}});
        }
        for (threemf::Object& object : objects) {
            part.objects.push_back(std::move(object));
        }
        if (!assembly.components.empty()) {
            part.build.push_back({assembly.id, {}, {}, {}});
            part.objects.push_back(std::move(assembly));
        }
    } else if (!whole.triangles.empty()) {
        threemf::Object object;
        object.id = state.nextId();
        object.name = title;
        const bool properties =
            std::any_of(whole.triangles.begin(), whole.triangles.end(),
                        [](const threemf::Triangle& t) { return t.pid != threemf::kNone; });
        if (properties) {
            // The specification asks an object whose triangles carry
            // properties for a default: base 0 of the first base group.
            object.pid = options.colour == PrintColour::Filaments ? state.filaments().id
                                                                  : state.materials().id;
            object.pindex = 0;
        }
        object.mesh = std::move(whole);
        part.build.push_back({object.id, {}, {}, {}});
        part.objects.push_back(std::move(object));
    }
    if (part.objects.empty()) {
        result.diagnostics.warn(DiagCode::Unspecified, "nothing drawn to write: the 3MF holds no object");
    }
    out.images = state.takeImages();
    result.value = std::move(out);
    return result;
}

Result<ThreeMfImport> ThreeMfConverter::fromThreeMf(const threemf::Package& package,
                                                    const ThreeMfReadOptions& options) const {
    Result<ThreeMfImport> result;
    Diagnostics& diagnostics = result.diagnostics;
    const AxisBasis axes = AxisBasis::FromPreset(options.axes);

    ThreeMfImport out;
    Document& document = out.document;
    document.declare(ProfileId::Generic);
    document.defaultProfile = ProfileId::Generic;
    for (const threemf::Metadata& entry : package.model.metadata) {
        if (entry.name == "Title") {
            document.name = entry.value;
        }
    }

    Model model;
    model.name = document.name.empty() ? "3mf" : document.name;
    model.nodes.rig = RigConvention::ExplicitBind;
    ProfileMaterialSet set;
    set.profile = ProfileId::Generic;
    set.looks = LookTable::Single();

    // One material slot per flat base, per texture, and one for colour groups.
    struct SlotKey {
        const void* resource = nullptr;
        u32 index = 0;
        bool operator==(const SlotKey&) const = default;
    };
    std::vector<std::pair<SlotKey, u32>> slots;
    const auto slotFor = [&](SlotKey key, auto&& make) {
        for (const auto& [known, slot] : slots) {
            if (known == key) {
                return slot;
            }
        }
        Material material = make();
        const u32 slot = model.addSlot(material.name);
        set.materials.push_back(std::move(material));
        slots.emplace_back(key, slot);
        return slot;
    };
    const auto flat = [&](const std::string& name, const threemf::Color& color) {
        Material material;
        material.name = name;
        CommonMaterial& common = material.InitCommon();
        common.setKind(MaterialKind::PBRDeferred);
        PbrDeferredBody& body = *common.pbr();
        body.baseColorFactor = Vector4f{SrgbToLinear(color.r / 255.0f), SrgbToLinear(color.g / 255.0f),
                                        SrgbToLinear(color.b / 255.0f), color.a / 255.0f};
        body.metallicFactor = 0.0f;
        body.roughnessFactor = 0.8f;
        if (color.a < 255) {
            common.blend = BlendMode::AlphaBlend;
        }
        return material;
    };
    std::vector<std::pair<const threemf::Texture2D*, u32>> documentTextures;
    const auto textureFor = [&](const threemf::Texture2D& texture) {
        for (const auto& [known, index] : documentTextures) {
            if (known == &texture) {
                return index;
            }
        }
        TextureRef ref;
        ref.key = TexturePath{texture.path};
        ref.path = texture.path;
        ref.declaredSpace = ColorSpace::Srgb;
        document.textures.push_back(std::move(ref));
        const u32 index = static_cast<u32>(document.textures.size() - 1);
        documentTextures.emplace_back(&texture, index);
        if (const threemf::Attachment* attachment = package.findAttachment(texture.path)) {
            out.media.push_back({index, attachment->bytes});
        } else {
            diagnostics.warn(DiagCode::TextureUnresolved,
                             "texture " + texture.path + " is not in the package");
        }
        return index;
    };

    std::vector<Instance> instances;
    for (const threemf::Item& item : package.model.build) {
        const threemf::ModelPart* part = &package.model;
        if (!item.path.empty()) {
            part = package.findPart(item.path.front() == '/' ? item.path : "/" + item.path);
            if (part == nullptr) {
                diagnostics.warn(DiagCode::Unspecified,
                                 "a build item names model part " + item.path +
                                     ", which the package does not hold");
                continue;
            }
        }
        Expand(package, *part, item.object, item.transform, 0, instances, diagnostics);
    }

    u32 ordinal = 0;
    for (const Instance& instance : instances) {
        const threemf::ModelPart& part = *instance.part;
        const threemf::Object& object = *instance.object;
        const threemf::Mesh& source = *object.mesh;
        const f32 scale = static_cast<f32>(threemf::MillimetresPer(part.unit) / 10.0);
        const bool flip = (Determinant(instance.transform) < 0.0f) != (axes.determinant() < 0.0f);

        geom::MeshBuilder builder;
        std::vector<geom::VertexId> vertices;
        vertices.reserve(source.vertices.size());
        for (const Vector3f& p : source.vertices) {
            vertices.push_back(builder.addVertex(axes.fromFile(instance.transform.apply(p)) * scale));
        }
        std::vector<u32> sectionOfSlot;
        const auto sectionFor = [&](u32 slot) {
            if (slot >= sectionOfSlot.size()) {
                sectionOfSlot.resize(slot + 1, kInvalidIndex);
            }
            if (sectionOfSlot[slot] == kInvalidIndex) {
                MeshSection section;
                section.name = model.materialSlots[slot];
                section.materialSlot = slot;
                sectionOfSlot[slot] = builder.addSection(std::move(section));
            }
            return sectionOfSlot[slot];
        };

        bool anyUv = false;
        bool anyColor = false;
        for (const threemf::Triangle& t : source.triangles) {
            const u32 pid = t.pid != threemf::kNone ? t.pid : object.pid;
            anyUv = anyUv || std::any_of(part.textureGroups.begin(), part.textureGroups.end(),
                                         [&](const threemf::Texture2DGroup& g) { return g.id == pid; });
            anyColor = anyColor || std::any_of(part.colorGroups.begin(), part.colorGroups.end(),
                                               [&](const threemf::ColorGroup& g) { return g.id == pid; });
        }

        for (const threemf::Triangle& t : source.triangles) {
            const u32 pid = t.pid != threemf::kNone ? t.pid : object.pid;
            const u32 p1 = t.pid != threemf::kNone && t.p[0] != threemf::kNone
                               ? t.p[0]
                               : (object.pindex != threemf::kNone ? object.pindex : 0);
            std::array<u32, 3> p = {p1, t.p[1] != threemf::kNone ? t.p[1] : p1,
                                    t.p[2] != threemf::kNone ? t.p[2] : p1};
            if (t.pid == threemf::kNone) {
                p = {p1, p1, p1};
            }

            u32 slot = kInvalidIndex;
            const threemf::Texture2DGroup* textureGroup = nullptr;
            const threemf::ColorGroup* colorGroup = nullptr;
            for (const threemf::BaseMaterials& group : part.baseMaterials) {
                if (group.id == pid && p1 < group.bases.size()) {
                    const threemf::Base& base = group.bases[p1];
                    slot = slotFor(SlotKey{&group, p1}, [&] {
                        return flat(base.name.empty() ? "base " + std::to_string(p1) : base.name,
                                    base.display);
                    });
                }
            }
            for (const threemf::Texture2DGroup& group : part.textureGroups) {
                if (group.id != pid) {
                    continue;
                }
                const threemf::Texture2D* texture = nullptr;
                for (const threemf::Texture2D& candidate : part.textures) {
                    if (candidate.id == group.texture) {
                        texture = &candidate;
                    }
                }
                if (texture == nullptr) {
                    break;
                }
                textureGroup = &group;
                slot = slotFor(SlotKey{texture, 0}, [&] {
                    Material material = flat(texture->path, threemf::Color{});
                    TextureInput input;
                    input.texture = textureFor(*texture);
                    input.colorSpace = ColorSpace::Srgb;
                    if (texture->tileU == threemf::TileStyle::Clamp) {
                        input.wrapU = WrapMode::Clamp;
                    }
                    if (texture->tileV == threemf::TileStyle::Clamp) {
                        input.wrapV = WrapMode::Clamp;
                    }
                    material.InitCommon().pbr()->set(PbrSlot::BaseColor, input);
                    return material;
                });
            }
            for (const threemf::ColorGroup& group : part.colorGroups) {
                if (group.id == pid) {
                    colorGroup = &group;
                    slot = slotFor(SlotKey{&part.colorGroups, 0},
                                   [&] { return flat("vertex colours", threemf::Color{}); });
                }
            }
            if (slot == kInvalidIndex) {
                slot = slotFor(SlotKey{nullptr, 0}, [&] { return flat("default", threemf::Color{}); });
            }

            const geom::VertexId corners[3] = {vertices[t.v[0]], vertices[t.v[flip ? 2 : 1]],
                                               vertices[t.v[flip ? 1 : 2]]};
            if (corners[0] == corners[1] || corners[1] == corners[2] || corners[0] == corners[2]) {
                continue;
            }
            const geom::FaceId face = builder.addFace(corners, sectionFor(slot));
            const u32 from[3] = {0, flip ? 2u : 1u, flip ? 1u : 2u};
            for (u32 k = 0; k < 3; ++k) {
                const u32 index = p[from[k]];
                if (anyUv) {
                    Vector2f uv{0.0f, 0.0f};
                    if (textureGroup != nullptr && index < textureGroup->coords.size()) {
                        uv = textureGroup->coords[index];
                    }
                    builder.setCornerAttr(face, k, geom::names::uv(0), Vector2f{uv.x, 1.0f - uv.y});
                }
                if (anyColor) {
                    threemf::Color color;
                    if (colorGroup != nullptr && index < colorGroup->colors.size()) {
                        color = colorGroup->colors[index];
                    }
                    builder.setCornerAttr(face, k, geom::names::color(0),
                                          std::array<u8, 4>{color.r, color.g, color.b, color.a});
                }
            }
        }
        geom::MeshBuilder::BuildOutcome built = builder.build();
        if (built.mesh.faceCount() == 0) {
            continue;
        }
        Mesh& mesh = built.mesh;
        geom::RecomputeNormals(mesh);
        mesh.name = !object.name.empty() ? object.name : ("object " + std::to_string(object.id));
        if (ordinal++ != 0 || instances.size() > 1) {
            mesh.name += " #" + std::to_string(ordinal);
        }
        mesh.recomputeBounds();
        model.meshes.push_back(std::move(mesh));
    }

    set.resizeBindings(model.materialSlots.size());
    for (std::size_t slot = 0; slot < model.materialSlots.size(); ++slot) {
        set.slotBindings[slot].byLook[0] = static_cast<u32>(slot);
    }
    model.profileSets.push_back(std::move(set));
    ResetExtent(model.bounds);
    for (const Mesh& mesh : model.meshes) {
        GrowExtent(model.bounds, mesh.bounds.minimum);
        GrowExtent(model.bounds, mesh.bounds.maximum);
    }
    if (model.meshes.empty()) {
        model.bounds = Extent{};
        diagnostics.warn(DiagCode::Unspecified, "the package builds no mesh object");
    } else {
        FinishExtent(model.bounds);
    }
    document.bounds = model.bounds;
    document.models.push_back(std::move(model));
    result.value = std::move(out);
    return result;
}

} // namespace wem
} // namespace models
} // namespace whiteout
