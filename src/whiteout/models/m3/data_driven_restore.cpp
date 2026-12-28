// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// The MADD records a model's material maps name, rebuilt as the MAT_ or DIS_
// the game's converter made them from: the property blob through
// `toStandardMaterial()`, and what the record keeps beside the blob.

#include <whiteout/models/m3/engine_compat.h>

#include <array>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace whiteout {
namespace m3 {

namespace {

/// An AnimRef a track of this model answers: bound, and to the model's own
/// track (0x6 on all 15,633 shipped bone refs).
constexpr u16 kBoundToOwnTrack = 0x6u;
/// Nothing ships a MAT_ blend past this one.
constexpr u32 kLastBlendMode = 7u;

using LayerSlot = std::optional<TextureLayer> StandardMaterial::*;

/// Every layer of a StandardMaterial.
const std::array<LayerSlot, 14>& LayerSlots() {
    static const std::array<LayerSlot, 14> slots = {
        &StandardMaterial::diffuseLayer,        &StandardMaterial::decalLayer,
        &StandardMaterial::specularLayer,       &StandardMaterial::glossLayer,
        &StandardMaterial::emissiveLayer1,      &StandardMaterial::emissiveLayer2,
        &StandardMaterial::environmentLayer,    &StandardMaterial::environmentMaskLayer,
        &StandardMaterial::alphaLayer1,         &StandardMaterial::alphaLayer2,
        &StandardMaterial::normalLayer,         &StandardMaterial::heightLayer,
        &StandardMaterial::lightMapLayer,       &StandardMaterial::ambientOcclusionLayer};
    return slots;
}

/// The address mode, which the record does not reliably carry: it only names one
/// inside a per-layer UV transform, and most layers have none, so 5778 of the
/// 7015 restored layers (82%) come back with no wrap bit at all. Clamp is not
/// what that means -- shipped MAT_ content wraps on 14464 of 14534 StarCraft II
/// layers and 27664 of 28267 Heroes ones -- and a clamped layer whose UVs leave
/// [0,1] samples one edge column across the whole surface.
void WrapLayers(StandardMaterial& mat) {
    for (const LayerSlot slot : LayerSlots()) {
        if (auto& layer = mat.*slot; layer) {
            layer->flags |= TextureLayerFlag::UVWrapX | TextureLayerFlag::UVWrapY;
        }
    }
}

/// Blend ops and masks a shader graph never names, whose defaults are wrong
/// twice over: Mod darkens an emissive layer instead of lighting with it, and an
/// unmasked cubemap washes the surface out to the reflection's own colour.
void ApproximateLayerOps(StandardMaterial& mat) {
    mat.emissiveBlendMode1 = LayerBlendOp::Add;
    mat.emissiveBlendMode2 = LayerBlendOp::Add;
    if (mat.environmentLayer && !mat.environmentMaskLayer && mat.specularLayer) {
        mat.environmentMaskLayer = mat.specularLayer;
    }
}

/// The `LayerBlendOp` an `Envio` layer is applied with, or -1 when the record
/// names none.
i32 EnvioBlendOp(const DataDrivenMaterial& madd) {
    for (const auto& group : madd.decodeProperties().groups) {
        for (const auto& prop : group.properties) {
            if (prop.name != "EnvioControl" || prop.data.size() < sizeof(u32)) {
                continue;
            }
            u32 op = 0;
            std::memcpy(&op, prop.data.data(), sizeof(op));
            return static_cast<i32>(op);
        }
    }
    return -1;
}

/// Byte @p i of the MAT_ flags the converter packs at +136..+140.
u8 FlagByte(const DataDrivenMaterial& madd, u32 i) {
    return static_cast<u8>(i < 4 ? madd.unknown136 >> (8 * i) : madd.unknown140 >> (8 * (i - 4)));
}

/// The MAT_ fields the converter (sub_1027A2380) keeps outside the property
/// blob, which `toStandardMaterial()` reads alone: the HDR multipliers, motion
/// blur and priority it copies, and the flags it packs a bit at a time.
/// Without them a hero lost its vertex alpha (Imperius' wings drew as solid
/// sheets), its x2 glow and its draw order. NormalBlend (+140 bit 0) stays
/// off: the record keeps neither the blend layers nor their factors, and the
/// flag over an empty factor array crashes the Galaxy editor on export.
void RestoreRecordFields(StandardMaterial& mat, const DataDrivenMaterial& madd) {
    struct Bit {
        u8 byte, mask;
        MaterialFlag flag;
    };
    static constexpr Bit kBits[] = {
        {0, 0x01, MaterialFlag::DepthPrepass},
        {0, 0x04, MaterialFlag::NoShadowsCast},
        {0, 0x08, MaterialFlag::TransparentShadows},
        {0, 0x10, MaterialFlag::TwoSided},
        {0, 0x20, MaterialFlag::NoHitTest},
        {0, 0x40, MaterialFlag::AcceptSplats},
        {0, 0x80, MaterialFlag::AcceptSplatsOnly},
        {1, 0x08, MaterialFlag::DepthPrepassLowRequired},
        {1, 0x10, MaterialFlag::Unfogged},
        {1, 0x20, MaterialFlag::Unshaded},
        {1, 0x80, MaterialFlag::DecalLowRequired},
        {2, 0x01, MaterialFlag::EmisLowRequired},
        {2, 0x02, MaterialFlag::DecalLighting},
        {2, 0x04, MaterialFlag::BackgroundObject},
        {2, 0x10, MaterialFlag::NoHighlighting},
        {2, 0x20, MaterialFlag::DoubleLambert},
        {2, 0x40, MaterialFlag::NoShadowsReceive},
        {3, 0x02, MaterialFlag::TransparentDepthEffects},
        {4, 0x02, MaterialFlag::PixelForwardLighting},
    };
    if (madd.unknown108 > 0.0f) {
        mat.hdrEmissiveMultiplier = madd.unknown108;
    }
    if (madd.unknown112 > 0.0f) {
        mat.hdrSpecularMultiplier = madd.unknown112;
    }
    mat.motionBlurAmount.initValue = madd.unknown116;
    mat.priority = madd.unknown132;
    for (const Bit& b : kBits) {
        if ((FlagByte(madd, b.byte) & b.mask) != 0) {
            mat.flags |= b.flag;
        }
    }
    // Inverted: the converter marks a MAT_ that is NOT geometry-visible.
    if ((FlagByte(madd, 2) & 0x08) != 0) {
        mat.flags &= ~MaterialFlag::GeometryVisible;
    }
    if ((FlagByte(madd, 1) & 0x01) != 0) {
        mat.additionalFlags |= MaterialAdditionalFlag::VertexColor;
    }
    if ((FlagByte(madd, 1) & 0x02) != 0) {
        mat.additionalFlags |= MaterialAdditionalFlag::VertexAlpha;
    }
}

u32 Crc32(const std::string& s) {
    static const std::array<u32, 256> table = [] {
        std::array<u32, 256> t{};
        for (u32 i = 0; i < 256; ++i) {
            u32 c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            t[i] = c;
        }
        return t;
    }();
    u32 c = 0xFFFFFFFFu;
    for (const unsigned char ch : s) {
        c = table[(c ^ ch) & 0xFFu] ^ (c >> 8);
    }
    return ~c;
}

/// The emitter kind a record's tracks are named after (sub_10278EAC0): 5 when
/// a particle emitter draws its first MATM entry, 6 a projector or a ribbon, 3
/// anything else, reached directly or through a composite's section.
u32 BindingContext(const Model& model, u32 matm) {
    const auto uses = [&](u32 index) {
        if (index >= model.materialMaps.size()) {
            return false;
        }
        const MaterialMap& map = model.materialMaps[index];
        if (map.materialType != MaterialType::Composite) {
            return index == matm;
        }
        if (map.materialIndex >= model.compositeMaterials.size()) {
            return false;
        }
        for (const auto& section : model.compositeMaterials[map.materialIndex].sections) {
            if (section.materialIndex == matm) {
                return true;
            }
        }
        return false;
    };
    for (const auto& par : model.particleEmitters) {
        if (uses(par.materialIndex)) {
            return 5;
        }
    }
    for (const auto& proj : model.projections) {
        if (uses(proj.materialReferenceIndex)) {
            return 6;
        }
    }
    for (const auto& rib : model.ribbonEmitters) {
        if (uses(rib.materialIndex)) {
            return 6;
        }
    }
    return 3;
}

/// How the binder (sub_1027B12E0) names a record's tracks. Each animated
/// property is `<struct>_<material>_<id>[_<field>]_<layer>`, its track the
/// name's crc32 & 0x7FFFFFFF, with the material's id `kind + (context << 7)`
/// (kind 1 standard, 2 displacement) and a layer's that shifted by 10. A record
/// without +139 bit 2 binds nothing. 2489 shipped Heroes tracks resolve this
/// way; the binder keeps no interpolation, and Heroes draws every material
/// through it, so linear. A ref is marked bound only where the model holds the
/// track: the game's editor derives what animates from that mark.
struct TrackNames {
    std::string material; ///< The record's name, without the NUL it is stored with
    u32 id = 0;           ///< kind + (context << 7)
    const std::unordered_set<u32>& driven;

    TrackNames(const DataDrivenMaterial& madd, u32 kind, u32 context, const std::unordered_set<u32>& tracks)
        : material(madd.materialName), id(kind + (context << 7)), driven(tracks) {
        while (!material.empty() && material.back() == '\0') {
            material.pop_back();
        }
    }

    template <typename T>
    void bind(AnimRef<T>& ref, const std::string& name) const {
        ref.animId = Crc32(name) & 0x7FFFFFFFu;
        ref.interpType = 1;
        if (driven.count(ref.animId) != 0) {
            ref.flags = static_cast<u16>(ref.flags | kBoundToOwnTrack);
        }
    }
    template <typename T>
    void bindMaterial(AnimRef<T>& ref, const char* structName, const char* field) const {
        bind(ref, std::string(structName) + "_" + material + "_" + std::to_string(id) + "_" + field);
    }

    /// One layer under the binder's name for its slot. The UV transform and
    /// its flipbook cell bind on every layer; the rest only where the binder
    /// lists that layer.
    void bindLayer(TextureLayer& layer, const char* name, bool channel, bool color, bool triplanar) const {
        const std::string prefix = "SMaterialLayerData_" + material + "_" + std::to_string(id << 10) + "_";
        const auto field = [&](auto& ref, const char* what) { bind(ref, prefix + what + "_" + name); };
        field(layer.uvOffset, "uvTransform.translationTrack");
        field(layer.uvTiling, "uvTransform.scaleTrack");
        field(layer.uvAngle, "uvTransform.rotationTrack");
        field(layer.currentFrame, "flipbook.cellTrack");
        if (channel) {
            field(layer.rgbMultiply, "rgbMultiply");
            field(layer.rgbAdd, "rgbAdd");
            // Also a constant layer's `<family>Alpha`, under the same name.
            field(layer.mapAlpha, "alphaAnimation.alphaTrack");
        }
        if (color) {
            field(layer.color, "colorTrack");
        }
        if (triplanar) {
            field(layer.triplanarOffset, "triPlanarData.offsetTrack");
            field(layer.triplanarScale, "triPlanarData.scaleTrack");
        }
    }
};

/// Whether a record names its tracks at all (+139 bit 2).
bool BindsTracks(const DataDrivenMaterial& madd) {
    return (FlagByte(madd, 3) & 0x04) != 0;
}

void BindTracks(StandardMaterial& mat, const DataDrivenMaterial& madd, const TrackNames& names) {
    // +139 bits 5 and 4: the record's one emissive or alpha mask is the MAT_'s
    // second, and binds under that layer's name.
    const bool emissiveIsSecond = (FlagByte(madd, 3) & 0x20) != 0;
    const bool alphaIsSecond = (FlagByte(madd, 3) & 0x10) != 0;
    struct Layer {
        LayerSlot slot;
        const char* name;
        bool channel, color, triplanar;
    };
    const Layer layers[] = {
        {&StandardMaterial::diffuseLayer, "Diffuse", true, true, true},
        {&StandardMaterial::decalLayer, "Decal", false, false, false},
        {&StandardMaterial::specularLayer, "Specular", true, true, true},
        {&StandardMaterial::glossLayer, "SpecularExponent", true, true, false},
        {&StandardMaterial::emissiveLayer1, emissiveIsSecond ? "Emissive2" : "Emissive", true, true, true},
        {&StandardMaterial::emissiveLayer2, "Emissive2", true, true, false},
        {&StandardMaterial::environmentLayer, "Envio", true, true, false},
        {&StandardMaterial::environmentMaskLayer, "EnvioMask", true, true, false},
        {&StandardMaterial::alphaLayer1, alphaIsSecond ? "AlphaMask2" : "AlphaMask", true, true, !alphaIsSecond},
        {&StandardMaterial::alphaLayer2, "AlphaMask2", true, true, false},
        {&StandardMaterial::normalLayer, "Normal", false, false, true},
        {&StandardMaterial::heightLayer, "Heightmap", true, false, false},
        {&StandardMaterial::lightMapLayer, "Lightmap", true, true, false},
        {&StandardMaterial::ambientOcclusionLayer, "AmbientOcclusion", true, true, false},
    };
    for (const Layer& l : layers) {
        if (auto& layer = mat.*(l.slot); layer) {
            names.bindLayer(*layer, l.name, l.channel, l.color, l.triplanar);
        }
    }
    names.bindMaterial(mat.parallaxHeight, "SMaterialData", "parallaxHeight");
}

using Properties = std::unordered_map<std::string, const DataDrivenProperty*>;

const DataDrivenProperty* Find(const Properties& props, const std::string& name, std::size_t size) {
    const auto it = props.find(name);
    return it != props.end() && it->second->data.size() >= size ? it->second : nullptr;
}

/// One of a displacement record's two layers, `Normal` or `Strength`, from the
/// properties sub_10279D220 writes: a texture with its UV slot, transform and
/// channel select, or a constant. MADD's own channel numbering and UV-slot
/// codes, as `toStandardMaterial()` reads them for a standard record.
std::optional<TextureLayer> DisplacementLayer(const Properties& props, const DataDrivenMaterial& madd,
                                              const std::string& prefix) {
    TextureLayer layer;
    layer.mapAlpha.initValue = 1.0f;
    layer.rgbMultiply.initValue = 1.0f;
    layer.uvTiling.initValue = {1.0f, 1.0f};
    layer.flags = TextureLayerFlag::UVWrapX | TextureLayerFlag::UVWrapY;
    if (const auto* tex = Find(props, "Tex" + prefix, 8)) {
        u32 index = 0;
        std::memcpy(&index, tex->data.data(), sizeof index);
        std::memcpy(&layer.textureSource, tex->data.data() + 4, sizeof layer.textureSource);
        if (index >= madd.texturePaths.size()) {
            return std::nullopt;
        }
        layer.texturePath = madd.texturePaths[index];
    } else if (const auto* c = Find(props, prefix + "Constant", 4)) {
        u32 packed = 0;
        std::memcpy(&packed, c->data.data(), sizeof packed);
        layer.flags |= TextureLayerFlag::Color;
        layer.color.initValue = {static_cast<u8>(packed), static_cast<u8>(packed >> 8), static_cast<u8>(packed >> 16),
                                 static_cast<u8>(packed >> 24)};
        return layer;
    } else {
        return std::nullopt;
    }
    if (const auto* sel = Find(props, prefix + "UVSelection", 4)) {
        u32 slot = 0;
        std::memcpy(&slot, sel->data.data(), sizeof slot);
        static constexpr UVMappingMode kExplicit[] = {UVMappingMode::ExplicitUV0, UVMappingMode::ExplicitUV1,
                                                      UVMappingMode::ExplicitUV2, UVMappingMode::ExplicitUV3};
        static constexpr UVMappingMode kCode[] = {
            UVMappingMode::ExplicitUV0,  UVMappingMode::PlanarLocalX, UVMappingMode::PlanarLocalY,
            UVMappingMode::PlanarLocalZ, UVMappingMode::PlanarWorldX, UVMappingMode::PlanarWorldY,
            UVMappingMode::PlanarWorldZ, UVMappingMode::ScreenSpace,  UVMappingMode::TriPlanarWorldLocalZ,
            UVMappingMode::ParticleFlipbook};
        const u32 code = slot < 4 ? (madd.unknown144 >> (8 * slot)) & 0xFFu : 0xFFu;
        if (code == 0) {
            layer.uvMapping = kExplicit[slot];
        } else if (code < std::size(kCode)) {
            layer.uvMapping = kCode[code];
        }
    }
    if (const auto* xf = Find(props, prefix + "UVTransform", 32)) {
        f32 w[7];
        std::memcpy(w, xf->data.data(), sizeof w);
        layer.uvOffset.initValue = {w[0], w[1]};
        layer.uvTiling.initValue = {w[2], w[3]};
        layer.uvAngle.initValue = {w[4], w[5], w[6]};
    }
    if (const auto* ch = Find(props, prefix + "ChannelSelection", 20)) {
        static constexpr ColorChannelSelect kChannel[] = {ColorChannelSelect::RGBA,  ColorChannelSelect::RGB,
                                                          ColorChannelSelect::Red,   ColorChannelSelect::Green,
                                                          ColorChannelSelect::Blue,  ColorChannelSelect::Alpha};
        u32 selector = 0;
        std::memcpy(&selector, ch->data.data(), sizeof selector);
        if (selector < std::size(kChannel)) {
            layer.colorType = kChannel[selector];
        }
        std::memcpy(&layer.rgbMultiply.initValue, ch->data.data() + 4, sizeof(f32));
        std::memcpy(&layer.rgbAdd.initValue, ch->data.data() + 8, sizeof(f32));
        std::memcpy(&layer.mapAlpha.initValue, ch->data.data() + 12, sizeof(f32));
        // The bits the game reads the two under; the clamp needs one of them too.
        layer.flags |= TextureLayerFlag::ColorAdd | TextureLayerFlag::ColorMultiply;
        if (ch->data[16]) {
            layer.flags |= TextureLayerFlag::ColorInvert;
        }
        if (ch->data[17]) {
            layer.flags |= TextureLayerFlag::ColorClamp;
        }
    }
    return layer;
}

/// A record the converter made from a DIS_ (sub_10279D220), back as one. Its
/// flag bytes hold only what that converter writes: vertex colour and alpha
/// (+137 bits 0 and 1) and two-sided (+136 bit 4), the DIS_ flags 1, 2 and 8.
std::optional<DisplacementMaterial> Displacement(const DataDrivenMaterial& madd, u32 context,
                                                 const std::unordered_set<u32>& driven) {
    const DataDrivenProperties decoded = madd.decodeProperties();
    Properties props;
    bool displacement = false;
    for (const auto& group : decoded.groups) {
        displacement = displacement || group.name == "Displacement";
        for (const auto& prop : group.properties) {
            if (!prop.name.empty()) {
                props.emplace(prop.name, &prop);
            }
        }
    }
    if (!displacement) {
        return std::nullopt;
    }
    DisplacementMaterial dis;
    dis.name = madd.materialName;
    dis.strength.initValue = 1.0f;
    if (const auto* p = Find(props, "DisplacementStrengthMultiplier", 4)) {
        std::memcpy(&dis.strength.initValue, p->data.data(), sizeof(f32));
    }
    dis.normalMap = DisplacementLayer(props, madd, "Normal");
    dis.strengthMap = DisplacementLayer(props, madd, "Strength");
    dis.priority = static_cast<u32>(madd.unknown132);
    if ((FlagByte(madd, 1) & 0x01) != 0) {
        dis.flags.value |= 0x1u;
    }
    if ((FlagByte(madd, 1) & 0x02) != 0) {
        dis.flags.value |= 0x2u;
    }
    if ((FlagByte(madd, 0) & 0x10) != 0) {
        dis.flags.value |= 0x8u;
    }
    if (BindsTracks(madd)) {
        const TrackNames names(madd, 2, context, driven);
        names.bindMaterial(dis.strength, "SDisplacementMaterialData", "strength");
        if (dis.normalMap) {
            names.bindLayer(*dis.normalMap, "Normal", false, true, false);
        }
        if (dis.strengthMap) {
            names.bindLayer(*dis.strengthMap, "Strength", true, true, false);
        }
    }
    return dis;
}

std::string Label(const DataDrivenMaterial& material, std::size_t index) {
    std::string name = material.materialName;
    while (!name.empty() && name.back() == '\0') {
        name.pop_back();
    }
    return name.empty() ? "MADD[" + std::to_string(index) + ']' : name;
}

} // namespace

DataDrivenRestore restoreDataDrivenMaterials(Model& model, bool approximate) {
    DataDrivenRestore out;
    if (model.dataDrivenMaterials.empty()) {
        return out;
    }
    // A chunk's version is its first element's, so the rebuilt records match
    // what the model holds already, or else the cap Heroes enforces, which
    // StarCraft II also reads. A record built from scratch states none, and
    // the writer would spell that v0xFFFFFFFF.
    const i32 standardVersion =
        model.standardMaterials.empty() ? HOTS_MAX_STANDARD_MATERIAL_VERSION : model.standardMaterials.front().getVersion();
    // DIS_ is v0-v4 at one size in both games.
    const i32 displacementVersion =
        model.displacementMaterials.empty() ? 4 : model.displacementMaterials.front().getVersion();
    std::unordered_set<u32> driven;
    for (const SubTrackContainer& stc : model.subTrackCollections) {
        driven.insert(stc.animIds.begin(), stc.animIds.end());
    }

    // MADD -> the rebuilt material, or index -1 for a record with no form of
    // ours. Keyed because several MATM entries can name the same record and
    // the conversion is the expensive part.
    struct Rebuilt {
        MaterialType type = MaterialType::Standard;
        i64 index = -1;
    };
    std::unordered_map<u32, Rebuilt> rebuilt;
    for (u32 m = 0; m < model.materialMaps.size(); ++m) {
        MaterialMap& map = model.materialMaps[m];
        if (map.materialType != MaterialType::DataDriven || map.materialIndex >= model.dataDrivenMaterials.size()) {
            continue;
        }
        const auto [it, fresh] = rebuilt.try_emplace(map.materialIndex);
        if (fresh) {
            const DataDrivenMaterial& madd = model.dataDrivenMaterials[map.materialIndex];
            const std::string label = Label(madd, map.materialIndex);
            // The engine binds once, with the first entry that names the record.
            const u32 context = BindingContext(model, m);
            StandardMaterialConversion conv = madd.toStandardMaterial();
            const bool exact = conv.converted;
            std::optional<DisplacementMaterial> dis;
            if (!exact) {
                dis = Displacement(madd, context, driven);
                if (!dis && approximate) {
                    conv = madd.approximateStandardMaterial();
                }
            }
            if (dis) {
                dis->forceVersion(displacementVersion);
                it->second = {MaterialType::Displacement, static_cast<i64>(model.displacementMaterials.size())};
                model.displacementMaterials.push_back(std::move(*dis));
                ++out.displacements;
            } else if (conv.converted) {
                WrapLayers(conv.material);
                if (!exact) {
                    ApproximateLayerOps(conv.material);
                }
                RestoreRecordFields(conv.material, madd);
                const bool binds = exact && BindsTracks(madd);
                if (binds) {
                    BindTracks(conv.material, madd, TrackNames(madd, 1, context, driven));
                }
                // MAT_.blendMode survives the forward conversion in the field
                // the library calls `unknown124`, promoted the way the
                // converter promotes it (an opaque vertex-alpha material
                // blends).
                conv.material.blendMode = madd.unknown124 <= kLastBlendMode ? static_cast<BlendMode>(madd.unknown124)
                                                                            : BlendMode::AlphaBlend;
                // The op the reflection is applied with, which the conversion
                // misses because the record files it under `Envio` and the
                // layer under `EnvironmentMap`. Left at 0 = Mod it multiplies
                // a hero's skin to black; a graph names no op at all, and Add
                // is the likeness that does not.
                if (conv.material.environmentLayer) {
                    const i32 op = EnvioBlendOp(madd);
                    conv.material.layerBlendMode = op >= 0 && op <= static_cast<i32>(LayerBlendOp::AddNoAlpha)
                                                       ? static_cast<LayerBlendOp>(op)
                                                       : LayerBlendOp::Add;
                }
                for (std::string& reason : conv.lossy) {
                    // `toStandardMaterial()` binds nothing; the tracks just
                    // bound are what that line says is missing.
                    if (binds && reason.rfind("animation is bound by name", 0) == 0) {
                        continue;
                    }
                    out.lossy.push_back(label + ": " + reason);
                }
                conv.material.forceVersion(standardVersion);
                it->second = {MaterialType::Standard, static_cast<i64>(model.standardMaterials.size())};
                model.standardMaterials.push_back(std::move(conv.material));
                ++(exact ? out.restored : out.approximated);
            } else {
                out.refused.push_back(label + " (" + conv.blocker + ')');
            }
        }
        if (it->second.index >= 0) {
            map.materialType = it->second.type;
            map.materialIndex = static_cast<u32>(it->second.index);
        }
    }
    return out;
}

} // namespace m3
} // namespace whiteout
