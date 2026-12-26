// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/**
 * @file m2_converter.cpp
 * @brief `.m2` <-> `Document` (design §14, §10.7, §5.5).
 *
 * ### The vertex indirection is the import
 *
 * A `SkinProfile` does not own vertices. Its `vertices` array is an indirection
 * into the model's global vertex list, and its `indices` address *that* array,
 * not the global one. Import flattens both into a mesh-local space, which is
 * also what makes one `Mesh` per skin profile a self-contained thing an editor
 * can work on.
 *
 * ### A batch is a draw, a submesh is a section
 *
 * §5.5's convention is one `MeshSection` per `SkinSection`, and a batch names a
 * submesh plus everything about how it draws. Several batches can name the same
 * submesh — that is M2's multi-pass — and a face carries one section, so the
 * section binds the lowest-`materialLayer` batch and the later passes get slots
 * of their own that no section references. They are reported as
 * `MaterialSlotUnused` rather than dropped: the material is real, WEM's section
 * model just has nowhere to draw it from yet.
 *
 * ### Nodes hang off their bone
 *
 * §10.7: an attachment, light, event or camera record carries a `boneId` and a
 * position in **model space**. It becomes a child of that bone with the position
 * rebased through the bone's bind pose, so moving the bone moves the attachment,
 * which is what the game does and what a flat list of model-space points does
 * not.
 */

#include "whiteout/models/m2/writer.h"
#include "whiteout/models/wem/converters.h"
#include "whiteout/models/wem/geometry/builder.h"
#include "whiteout/models/wem/geometry/render_view.h"
#include "whiteout/models/wem/nodes/presence.h"
#include "whiteout/models/wem/skinning/quantize.h"

#include "../../../common/checksum.h"
#include "../materials/m2_core.h"
#include "m2_anim.h"
#include "m2_physics.h"
#include "skin_skeleton.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <numeric>
#include <string>
#include <unordered_set>
#include <variant>

namespace whiteout {
namespace models {
namespace wem {

namespace {

constexpr ProfileId kM2Profiles[] = {ProfileId::Wow};

Extent ToExtent(const m2::Extent& source) {
    Extent out;
    out.minimum = source.minimum;
    out.maximum = source.maximum;
    out.sphereRadius = source.sphereRadius;
    return out;
}

m2::Extent FromExtent(const Extent& source) {
    m2::Extent out;
    out.minimum = source.minimum;
    out.maximum = source.maximum;
    out.sphereRadius = source.sphereRadius;
    return out;
}

/// A submesh's first index into `skin.indices`.
///
/// `SkinSection::indexStart` is a u16 and a skin profile routinely holds more
/// than 65535 indices, so the format carries the missing high word in the
/// neighbouring `level` field rather than widening the struct. Reading
/// `indexStart` alone is *in bounds* -- it silently draws another submesh's
/// triangles -- which is why the symptom was a 113% manifold-repair rate rather
/// than a crash. `vertexStart` gets no such treatment: it tiles on its own and a
/// profile stays under 65536 vertices.
std::size_t IndexStart(const m2::SkinSection& section) {
    return (static_cast<std::size_t>(section.level) << 16) | section.indexStart;
}

std::string BatchSlotName(std::size_t skin, std::size_t batch) {
    return "batch_" + std::to_string(skin) + "_" + std::to_string(batch);
}

NodeFlags ToNodeFlags(u32 boneFlags) {
    NodeFlags out = NodeFlags::None;
    if (boneFlags & static_cast<u32>(m2::BoneFlag::IgnoreParentTranslate)) {
        out |= NodeFlags::DontInheritTranslation;
    }
    if (boneFlags & static_cast<u32>(m2::BoneFlag::IgnoreParentScale)) {
        out |= NodeFlags::DontInheritScale;
    }
    if (boneFlags & static_cast<u32>(m2::BoneFlag::IgnoreParentRotation)) {
        out |= NodeFlags::DontInheritRotation;
    }
    if (boneFlags & static_cast<u32>(m2::BoneFlag::SphericalBillboard)) {
        out |= NodeFlags::Billboarded;
    }
    if (boneFlags & static_cast<u32>(m2::BoneFlag::CylindricalBillboardX)) {
        out |= NodeFlags::BillboardLockX;
    }
    if (boneFlags & static_cast<u32>(m2::BoneFlag::CylindricalBillboardY)) {
        out |= NodeFlags::BillboardLockY;
    }
    if (boneFlags & static_cast<u32>(m2::BoneFlag::CylindricalBillboardZ)) {
        out |= NodeFlags::BillboardLockZ;
    }
    return out;
}

/// A track's value where the model rests: the first key of the first sequence
/// that keys it, or @p fallback.
template <class T>
T RestOf(const m2::AnimationTrack<T>& track, T fallback) {
    for (const std::vector<T>& keys : track.values) {
        if (!keys.empty()) {
            return keys.front();
        }
    }
    return fallback;
}

/// A lifetime block's times: the client's `fixed16`, raw / 32767 over 0..1
/// (`unorm16`'s own conversion halves them), or evenly spread where missing.
template <class Block>
std::vector<f32> LifetimeTimes(const Block& block) {
    std::vector<f32> times;
    const std::size_t n = block.values.size();
    for (std::size_t k = 0; k < n; ++k) {
        times.push_back(k < block.timestamps.size()
                            ? static_cast<f32>(block.timestamps[k].value) / 32767.0f
                            : (n > 1 ? static_cast<f32>(k) / static_cast<f32>(n - 1) : 0.0f));
    }
    return times;
}

M2ParticleEmitterPayload ImportParticle(const m2::Model& source, std::size_t index) {
    const m2::ParticleEmitter& e = source.particleEmitters[index];
    const u32 flags = static_cast<u32>(e.flags);
    const auto has = [flags](m2::ParticleFlag bit) { return (flags & static_cast<u32>(bit)) != 0; };
    const auto texture = [&](u32 id) {
        return id < source.textures.size() ? id : kInvalidIndex;
    };

    M2ParticleEmitterPayload p;
    p.particleId = static_cast<i32>(e.particleId);
    p.flags = flags;
    // A multi-texture record packs three 5-bit indices into the field; any
    // other indexes the texture array with all sixteen bits.
    if (has(m2::ParticleFlag::MultiTexture)) {
        p.texture = texture(e.textureId & 0x1Fu);
        p.texture2 = texture((e.textureId >> 5) & 0x1Fu);
        p.texture3 = texture((e.textureId >> 10) & 0x1Fu);
    } else {
        p.texture = texture(e.textureId);
    }
    p.blend = static_cast<u32>(e.blendingType);
    p.emitterType = static_cast<u32>(e.emitterType);
    p.colorIndex = e.particleColorIndex;
    p.rows = e.rows > 0 ? e.rows : 1;
    p.columns = e.columns > 0 ? e.columns : 1;
    p.priorityPlane = e.textureTilerotation;

    p.speed = RestOf(e.emissionSpeed, 0.0f);
    p.speedVariation = RestOf(e.speedVariation, 0.0f);
    p.verticalRange = RestOf(e.verticalRange, 0.0f);
    p.horizontalRange = RestOf(e.horizontalRange, 0.0f);
    p.gravity = m2_anim::ParticleGravity(RestOf(e.gravity, 0.0f),
                                         has(m2::ParticleFlag::CompressedGravity));
    p.lifespan = RestOf(e.lifespan, 1.0f);
    p.lifespanVariation = e.lifespanVariation;
    p.emissionRate = RestOf(e.emissionRate, 0.0f);
    p.emissionRateVariation = e.emissionRateVariation;
    p.width = RestOf(e.emissionAreaWidth, 0.0f);
    p.length = RestOf(e.emissionAreaLength, 0.0f);
    p.zSource = e.extension ? e.extension->zSource : RestOf(e.zSource, 0.0f);

    p.colorTimes = LifetimeTimes(e.colorTrack);
    for (const Vector3f& c : e.colorTrack.values) {
        p.colors.push_back({c.x / 255.0f, c.y / 255.0f, c.z / 255.0f}); // stored 0..255
    }
    p.alphaTimes = LifetimeTimes(e.alphaTrack);
    for (const unorm16& a : e.alphaTrack.values) {
        p.alphas.push_back(static_cast<f32>(a.value) / 32767.0f);
    }
    p.scaleTimes = LifetimeTimes(e.scaleTrack);
    p.scales = e.scaleTrack.values;
    p.scaleVariation = e.scaleVary;
    // Sprite-sheet cells, read as plain integers despite the block's type.
    p.headCellTimes = LifetimeTimes(e.headUVScroll);
    for (const unorm16& cell : e.headUVScroll.values) {
        p.headCells.push_back(cell.value);
    }
    p.tailCellTimes = LifetimeTimes(e.tailUVScroll);
    for (const unorm16& cell : e.tailUVScroll.values) {
        p.tailCells.push_back(cell.value);
    }

    p.tailLength = e.tailLength;
    p.twinkleSpeed = e.twinkleSpeed;
    p.twinklePercent = e.twinklePercent;
    p.twinkleScale = e.twinkleScale;
    p.drag = e.drag;
    p.baseSpin = e.baseSpin;
    p.baseSpinVariation = e.baseSpinVariation;
    p.spin = e.spinSpeed;
    p.spinVariation = e.spinSpeedVariation;
    // The static wind blows only while the record does not ask for the world's.
    if (!has(m2::ParticleFlag::DynamicWind)) {
        p.wind = e.windVector;
    }
    p.windTime = e.windTime;
    p.splinePoints = e.splinePoints;

    // The two extra layers' fixed point is the client's, not the container's:
    // the scale byte is unsigned b/32, and a scroll word is sign-magnitude,
    // bit 15 the sign over 6.9 fixed point. Read as the generic unsigned form,
    // a negative scroll would be a fast positive one.
    const auto scale = [](const fixed8_5& b) {
        return static_cast<f32>(static_cast<u8>(b.raw)) / 32.0f;
    };
    const auto scroll = [](const std::array<fixed16_9, 2>& w) {
        const auto value = [](u16 raw) {
            const f32 magnitude = static_cast<f32>(raw & 0x7FFFu) / 512.0f;
            return (raw & 0x8000u) != 0 ? -magnitude : magnitude;
        };
        return Vector2f{value(w[0].raw), value(w[1].raw)};
    };
    p.texture2Scale = scale(e.multiTexScale[0]);
    p.texture3Scale = scale(e.multiTexScale[1]);
    p.texture2ScrollMid = scroll(e.multiTexScrollMid[0]);
    p.texture3ScrollMid = scroll(e.multiTexScrollMid[1]);
    p.texture2ScrollRange = scroll(e.multiTexScrollRange[0]);
    p.texture3ScrollRange = scroll(e.multiTexScrollRange[1]);

    p.inheritVelocityScale = e.inheritVelocityScale;
    p.followSpeed1 = e.followSpeed1;
    p.followScale1 = e.followScale1;
    p.followSpeed2 = e.followSpeed2;
    p.followScale2 = e.followScale2;
    p.tumbleMin = e.tumble.minimum;
    p.tumbleMax = e.tumble.maximum;
    if (e.extension) {
        p.colorMult = e.extension->colorMult;
        p.alphaMult = e.extension->alphaMult;
        p.alphaCutoffTimes = LifetimeTimes(e.extension->alphaCutoff);
        for (const unorm16& a : e.extension->alphaCutoff.values) {
            p.alphaCutoffs.push_back(static_cast<f32>(a.value) / 32767.0f);
        }
    }
    // The models the record names: a fileDataID per emitter in GPID / RPID,
    // else the pre-Legion inline name, which keeps its terminator.
    const auto model = [&](const std::vector<u32>& ids, const std::string& name) {
        AssetKey key;
        if (index < ids.size() && ids[index] != 0) {
            key.id = ids[index];
            return key;
        }
        key.path = name.substr(0, name.find('\0'));
        return key;
    };
    p.particleModel = model(source.geometryParticleModelIds, e.particleModelFilename);
    p.trailModel = model(source.recursiveParticleModelIds, e.childEmittersModelFilename);
    return p;
}

M2RibbonEmitterPayload ImportRibbon(const m2::Model& source, const m2::RibbonEmitter& r) {
    M2RibbonEmitterPayload p;
    p.ribbonId = static_cast<i32>(r.ribbonId);
    u32* const textures[] = {&p.texture, &p.texture2, &p.texture3};
    for (std::size_t k = 0; k < std::size(textures) && k < r.textureIndices.size(); ++k) {
        if (r.textureIndices[k] < source.textures.size()) {
            *textures[k] = r.textureIndices[k];
        }
    }
    // One strip, one draw: the client reads the first material and no other.
    if (!r.materialIndices.empty() && r.materialIndices[0] < source.materials.size()) {
        const m2::Material& material = source.materials[r.materialIndices[0]];
        p.blend = material.blendingMode;
        p.materialFlags = material.flags;
    }
    p.rows = r.textureRows > 0 ? r.textureRows : 1;
    p.columns = r.textureCols > 0 ? r.textureCols : 1;
    p.priorityPlane = r.priorityPlane;
    p.colorIndex = r.ribbonColorIndex;
    p.heightAbove = RestOf(r.heightAbove, 0.0f);
    p.heightBelow = RestOf(r.heightBelow, 0.0f);
    p.alpha = static_cast<f32>(RestOf(r.alphaTrack, i16{0x7FFF})) / 32767.0f;
    p.color = RestOf(r.colorTrack, Vector3f{1, 1, 1});
    p.textureSlot = RestOf(r.texSlot, u16{0});
    p.edgesPerSecond = r.edgesPerSecond;
    p.lifetime = r.edgeLifetime;
    p.gravity = r.gravity;

    const bool transforms = (static_cast<u32>(source.globalFlags.value) &
                             static_cast<u32>(m2::GlobalFlag::RibbonTextureTransforms)) != 0;
    if (transforms) {
        Vector2f* const scales[] = {&p.textureScale, &p.texture2Scale, &p.texture3Scale};
        Vector2f* const scrolls[] = {&p.textureScroll, &p.texture2Scroll, &p.texture3Scroll};
        for (std::size_t k = 0; k < std::size(scales); ++k) {
            // The client reads the index unsigned, past the combos where there is none.
            const std::size_t at = static_cast<u8>(r.textureTransformIndex) + k;
            if (at >= source.textureTransformCombos.size() ||
                source.textureTransformCombos[at] >= source.textureTransforms.size()) {
                continue;
            }
            const m2::TextureTransform& t = source.textureTransforms[source.textureTransformCombos[at]];
            const Vector3f scale = RestOf(t.scaling, Vector3f{1, 1, 1});
            const Vector3f scroll = RestOf(t.translation, Vector3f{0, 0, 0});
            *scales[k] = {scale.x, scale.y};
            *scrolls[k] = {scroll.x, scroll.y};
        }
    }
    return p;
}

template <class T>
m2::AnimationTrack<T> Constant(const T& value) {
    m2::AnimationTrack<T> track;
    track.timestamps.push_back({0});
    track.values.push_back({value});
    return track;
}

template <class T, class U, class Fn>
m2::ParticleAnimationTrack<T> LifetimeBlock(const std::vector<f32>& times, const std::vector<U>& values, Fn&& value) {
    m2::ParticleAnimationTrack<T> block;
    for (std::size_t k = 0; k < values.size(); ++k) {
        const f32 time = k < times.size() ? std::clamp(times[k], 0.0f, 1.0f) : 1.0f;
        unorm16 at;
        at.value = static_cast<u16>(time * 32767.0f + 0.5f);
        block.timestamps.push_back(at);
        block.values.push_back(value(values[k]));
    }
    return block;
}

/// The inverse of @ref ImportRibbon, but for its texture transforms.
/// @p textures is `.m2` texture -> document texture.
m2::RibbonEmitter ExportRibbon(const M2RibbonEmitterPayload& p, const std::vector<u32>& textures,
                               m2::Model& out) {
    m2::RibbonEmitter r;
    r.ribbonId = static_cast<u32>(p.ribbonId);
    for (const u32 id : {p.texture, p.texture2, p.texture3}) {
        const auto found = std::find(textures.begin(), textures.end(), id);
        if (id == kInvalidIndex || found == textures.end()) {
            break;
        }
        r.textureIndices.push_back(static_cast<u16>(found - textures.begin()));
    }
    r.materialIndices.push_back(static_cast<u16>(out.materials.size()));
    out.materials.push_back({static_cast<u16>(p.materialFlags), static_cast<u16>(p.blend)});
    r.textureRows = static_cast<u16>(p.rows);
    r.textureCols = static_cast<u16>(p.columns);
    r.priorityPlane = static_cast<i16>(p.priorityPlane);
    r.ribbonColorIndex = static_cast<i8>(p.colorIndex);
    r.colorTrack = Constant(p.color);
    r.alphaTrack = Constant(static_cast<i16>(std::clamp(p.alpha, 0.0f, 1.0f) * 32767.0f + 0.5f));
    r.heightAbove = Constant(p.heightAbove);
    r.heightBelow = Constant(p.heightBelow);
    r.texSlot = Constant(static_cast<u16>(p.textureSlot));
    r.visibility = Constant(u8{1});
    r.edgesPerSecond = p.edgesPerSecond;
    r.edgeLifetime = p.lifetime;
    r.gravity = p.gravity;
    return r;
}

/// The layers' scales and scrolls as texture transforms. The client reads them
/// from a model with the flag alone, and then every ribbon's.
void ExportRibbonTransforms(const std::vector<const M2RibbonEmitterPayload*>& ribbons, m2::Model& out) {
    const auto still = [](const Vector2f& scale, const Vector2f& scroll) {
        return scale.x == 1.0f && scale.y == 1.0f && scroll.x == 0.0f && scroll.y == 0.0f;
    };
    const auto plain = [&](const M2RibbonEmitterPayload* p) {
        return still(p->textureScale, p->textureScroll) && still(p->texture2Scale, p->texture2Scroll) &&
               still(p->texture3Scale, p->texture3Scroll);
    };
    u32 flags = static_cast<u32>(out.globalFlags.value);
    flags &= ~static_cast<u32>(m2::GlobalFlag::RibbonTextureTransforms);
    if (!std::all_of(ribbons.begin(), ribbons.end(), plain)) {
        flags |= static_cast<u32>(m2::GlobalFlag::RibbonTextureTransforms);
        constexpr u16 kNone = 0xFFFF;
        // A batch may name a transform no track wrote.
        for (const u16 combo : out.textureTransformCombos) {
            if (combo != kNone && combo >= out.textureTransforms.size()) {
                out.textureTransforms.resize(combo + std::size_t{1});
            }
        }
        for (std::size_t r = 0; r < ribbons.size(); ++r) {
            const M2RibbonEmitterPayload& p = *ribbons[r];
            const std::pair<Vector2f, Vector2f> layers[] = {{p.textureScale, p.textureScroll},
                                                            {p.texture2Scale, p.texture2Scroll},
                                                            {p.texture3Scale, p.texture3Scroll}};
            const std::size_t first = out.textureTransformCombos.size();
            // The record's index is a byte.
            if (first > 0xFF) {
                break;
            }
            out.ribbonEmitters[r].textureTransformIndex = static_cast<i8>(first);
            for (const auto& [scale, scroll] : layers) {
                if (still(scale, scroll)) {
                    out.textureTransformCombos.push_back(kNone);
                    continue;
                }
                out.textureTransformCombos.push_back(static_cast<u16>(out.textureTransforms.size()));
                m2::TextureTransform transform;
                transform.translation = Constant(Vector3f{scroll.x, scroll.y, 0.0f});
                transform.scaling = Constant(Vector3f{scale.x, scale.y, 1.0f});
                out.textureTransforms.push_back(std::move(transform));
            }
        }
    }
    out.globalFlags.value = static_cast<m2::GlobalFlag>(flags);
}

/// The inverse of @ref ImportParticle. @p textures is `.m2` texture ->
/// document texture.
m2::ParticleEmitter ExportParticle(const M2ParticleEmitterPayload& p, const std::vector<u32>& textures, u32 node,
                                   Diagnostics& diagnostics) {
    const auto texture = [&](u32 id) {
        const auto found = std::find(textures.begin(), textures.end(), id);
        return id == kInvalidIndex || found == textures.end() ? u32{0xFFFF}
                                                              : static_cast<u32>(found - textures.begin());
    };
    const auto share = [](f32 value) {
        unorm16 out;
        out.value = static_cast<u16>(std::clamp(value, 0.0f, 1.0f) * 32767.0f + 0.5f);
        return out;
    };
    const auto cell = [](u32 value) {
        unorm16 out;
        out.value = static_cast<u16>(value);
        return out;
    };

    m2::ParticleEmitter e;
    e.particleId = static_cast<u32>(p.particleId);
    u32 flags = p.flags;
    // A plain gravity key is a magnitude down; any other way takes the packed form.
    if (std::abs(p.gravity.x) > 1e-5f || std::abs(p.gravity.y) > 1e-5f) {
        flags |= static_cast<u32>(m2::ParticleFlag::CompressedGravity);
    }
    e.flags = static_cast<m2::ParticleFlag>(flags);
    const auto has = [flags](m2::ParticleFlag bit) { return (flags & static_cast<u32>(bit)) != 0; };
    if (has(m2::ParticleFlag::MultiTexture)) {
        const std::array<u32, 3> layers = {texture(p.texture), texture(p.texture2), texture(p.texture3)};
        u32 packed = 0;
        for (std::size_t k = 0; k < layers.size(); ++k) {
            if (layers[k] > 0x1Fu && layers[k] != 0xFFFFu) {
                diagnostics.warn(DiagCode::IndexWidthExceeded,
                                 "a particle's layer " + std::to_string(k) + " is texture " +
                                     std::to_string(layers[k]) + ", past the 32 its record can name",
                                 ElementRef(ElementKind::Node, node), ProfileId::Wow);
            }
            packed |= (layers[k] & 0x1Fu) << (5 * k);
        }
        e.textureId = static_cast<u16>(packed);
    } else {
        e.textureId = static_cast<u16>(texture(p.texture));
    }
    e.blendingType = static_cast<m2::ParticleBlending>(p.blend);
    e.emitterType = static_cast<m2::ParticleEmitterType>(p.emitterType);
    e.particleColorIndex = static_cast<u16>(p.colorIndex);
    e.rows = static_cast<u16>(p.rows);
    e.columns = static_cast<u16>(p.columns);
    e.textureTilerotation = static_cast<i16>(p.priorityPlane);

    e.emissionSpeed = Constant(p.speed);
    e.speedVariation = Constant(p.speedVariation);
    e.verticalRange = Constant(p.verticalRange);
    e.horizontalRange = Constant(p.horizontalRange);
    e.gravity = Constant(m2_anim::PackParticleGravity(p.gravity, has(m2::ParticleFlag::CompressedGravity)));
    e.lifespan = Constant(p.lifespan);
    e.lifespanVariation = p.lifespanVariation;
    e.emissionRate = Constant(p.emissionRate);
    e.emissionRateVariation = p.emissionRateVariation;
    e.emissionAreaWidth = Constant(p.width);
    e.emissionAreaLength = Constant(p.length);
    e.zSource = Constant(p.zSource);

    const auto same = [](const auto& value) { return value; };
    e.colorTrack = LifetimeBlock<Vector3f>(p.colorTimes, p.colors, [](const Vector3f& c) {
        return Vector3f{c.x * 255.0f, c.y * 255.0f, c.z * 255.0f};
    });
    e.alphaTrack = LifetimeBlock<unorm16>(p.alphaTimes, p.alphas, share);
    e.scaleTrack = LifetimeBlock<Vector2f>(p.scaleTimes, p.scales, same);
    e.scaleVary = p.scaleVariation;
    e.headUVScroll = LifetimeBlock<unorm16>(p.headCellTimes, p.headCells, cell);
    e.tailUVScroll = LifetimeBlock<unorm16>(p.tailCellTimes, p.tailCells, cell);
    e.tailLength = p.tailLength;
    e.twinkleSpeed = p.twinkleSpeed;
    e.twinklePercent = p.twinklePercent;
    e.twinkleScale = p.twinkleScale;
    e.drag = p.drag;
    e.baseSpin = p.baseSpin;
    e.baseSpinVariation = p.baseSpinVariation;
    e.spinSpeed = p.spin;
    e.spinSpeedVariation = p.spinVariation;
    e.windVector = p.wind;
    e.windTime = p.windTime;
    e.splinePoints = p.splinePoints;

    const auto scale = [](f32 value) {
        return fixed8_5::from_raw(
            static_cast<i8>(static_cast<u8>(std::clamp(std::round(value * 32.0f), 0.0f, 255.0f))));
    };
    const auto scroll = [](const Vector2f& value) {
        const auto word = [](f32 v) {
            const u16 magnitude = static_cast<u16>(std::min(std::round(std::abs(v) * 512.0f), 32767.0f));
            return fixed16_9::from_raw(static_cast<u16>(magnitude | (v < 0.0f ? 0x8000u : 0u)));
        };
        return std::array<fixed16_9, 2>{word(value.x), word(value.y)};
    };
    e.multiTexScale = {scale(p.texture2Scale), scale(p.texture3Scale)};
    e.multiTexScrollMid = {scroll(p.texture2ScrollMid), scroll(p.texture3ScrollMid)};
    e.multiTexScrollRange = {scroll(p.texture2ScrollRange), scroll(p.texture3ScrollRange)};

    e.inheritVelocityScale = p.inheritVelocityScale;
    e.followSpeed1 = p.followSpeed1;
    e.followScale1 = p.followScale1;
    e.followSpeed2 = p.followSpeed2;
    e.followScale2 = p.followScale2;
    e.tumble.minimum = p.tumbleMin;
    e.tumble.maximum = p.tumbleMax;
    m2::ParticleEmitterExtension extension;
    extension.zSource = p.zSource;
    extension.colorMult = p.colorMult;
    extension.alphaMult = p.alphaMult;
    extension.alphaCutoff = LifetimeBlock<unorm16>(p.alphaCutoffTimes, p.alphaCutoffs, share);
    e.extension = std::move(extension);
    e.particleModelFilename = p.particleModel.path;
    e.childEmittersModelFilename = p.trailModel.path;
    return e;
}

/// How many bones a vertex, which names each by a byte, can reach.
constexpr u32 kVertexBones = 256;
constexpr u32 kNoBone = 0xFFFFu;

/// Which bone each node is written as.
struct BoneNumbers {
    const NodeTree& tree;
    std::vector<u32> nodes; ///< bone -> node
    std::vector<u32> of;    ///< node -> bone, or kNoBone

    /// A helper is a bone with nothing skinned to it, so what hangs under one
    /// follows it. In node order, unless there are more than a vertex can name:
    /// then those the vertices read and the ones above them come first, as in
    /// the game's own models (the Dracthyr's 345).
    explicit BoneNumbers(const Model& model) : tree(model.nodes), of(model.nodes.size(), kNoBone) {
        const auto isBone = [&](std::size_t n) {
            return tree.nodes[n].kind == NodeKind::Bone || tree.nodes[n].kind == NodeKind::Helper;
        };
        std::vector<bool> first(tree.size(), false);
        const std::size_t count = static_cast<std::size_t>(
            std::count_if(tree.nodes.begin(), tree.nodes.end(), [](const Node& node) {
                return node.kind == NodeKind::Bone || node.kind == NodeKind::Helper;
            }));
        if (count > kVertexBones) {
            const auto reach = [&](u32 n) {
                for (; n < first.size() && !first[n]; n = tree.nodes[n].parent) {
                    first[n] = true;
                }
            };
            for (const Mesh& mesh : model.meshes) {
                for (const geom::Influence& influence : mesh.skin.influences) {
                    reach(influence.bone);
                }
                for (const MeshSection& section : mesh.sections) {
                    reach(section.rigidNode.value_or(kInvalidNode));
                }
            }
        }
        for (const bool pass : {true, false}) {
            for (std::size_t n = 0; n < tree.size(); ++n) {
                if (isBone(n) && first[n] == pass) {
                    of[n] = static_cast<u32>(nodes.size());
                    nodes.push_back(static_cast<u32>(n));
                }
            }
        }
    }

    /// The bone @p node hangs under, over what no bone is written for.
    u32 above(u32 node) const {
        u32 n = tree.nodes[node].parent;
        while (n < of.size() && of[n] == kNoBone) {
            n = tree.nodes[n].parent;
        }
        return n < of.size() ? of[n] : kNoBone;
    }

    /// The bone a vertex on @p node names: the nearest one up it can.
    u32 forVertex(u32 node) const {
        while (node < of.size() && of[node] >= kVertexBones) {
            node = tree.nodes[node].parent;
        }
        return node < of.size() ? of[node] : 0u;
    }
};

/// Bones first, then every record that hangs off one.
///
/// The key bones' roles by id, spelled as the M2 spec's key-bone table spells
/// them. A key bone's `boneNameCRC` is the CRC32 of exactly this name
/// (measured on Corpus/WoW: every key bone's most common CRC is its role's),
/// so the name is known rather than guessed — and it is only used when the
/// bone's own CRC says so (EDIT_MODE_AUTO_IK_DESIGN.md §3.5). A wrong entry
/// here therefore costs nothing: its CRC fails and the bone keeps `bone_N`.
const char* KeyBoneName(i32 key) {
    static constexpr const char* kFirst[] = {
        "ArmL",          "ArmR",          "ShoulderL",    "ShoulderR",   "SpineLow",     "Waist",
        "Head",          "Jaw",           "IndexFingerR", "MiddleFingerR", "PinkyFingerR", "RingFingerR",
        "ThumbR",        "IndexFingerL",  "MiddleFingerL", "PinkyFingerL", "RingFingerL",  "ThumbL",
    };
    static constexpr const char* kWheels[] = {"Wheel1", "Wheel2", "Wheel3", "Wheel4",
                                              "Wheel5", "Wheel6", "Wheel7", "Wheel8"};
    // The later rigs' bones (wowdev.wiki M2, Key-Bone Lookup), 35 to 89; 46
    // and 47 are unlisted.
    static constexpr const char* kLater[] = {
        "FaceAttenuation",   "EXP_C1_Cape1",      "EXP_C1_Cape2",      "EXP_C1_Cape3",
        "EXP_C1_Cape4",      "EXP_C1_Cape5",      "EXP_C1_Tail1",      "EXP_C1_Tail2",
        "EXP_C1_LoinBk1",    "EXP_C1_LoinBk2",    "EXP_C1_LoinBk3",    nullptr,
        nullptr,             "EXP_C1_Spine2",     "EXP_C1_Neck1",      "EXP_C1_Neck2",
        "EXP_C1_Pelvis1",    "Buckle",            "Chest",             "Main",
        "EXP_R1_Leg1Twist1", "EXP_L1_Leg1Twist1", "EXP_R1_Leg2Twist1", "EXP_L1_Leg2Twist1",
        "FootL",             "FootR",             "ElbowR",            "ElbowL",
        "EXP_L1_Shield1",    "HandR",             "HandL",             "WeaponR",
        "WeaponL",           "SpellHandL",        "SpellHandR",        "EXP_R1_Leg1Twist3",
        "EXP_L1_Leg1Twist3", "EXP_R1_Arm1Twist2", "EXP_L1_Arm1Twist2", "EXP_R1_Arm1Twist3",
        "EXP_L1_Arm1Twist3", "EXP_R1_Arm2Twist2", "EXP_L1_Arm2Twist2", "EXP_R1_Arm2Twist3",
        "EXP_L1_Arm2Twist3", "ForearmR",          "ForearmL",          "EXP_R1_Arm1Twist1",
        "EXP_L1_Arm1Twist1", "EXP_R1_Arm2Twist1", "EXP_L1_Arm2Twist1", "EXP_R1_FingerClawA1",
        "EXP_R1_FingerClawB1", "EXP_L1_FingerClawA1", "EXP_L1_FingerClawB1",
    };
    if (key >= 0 && key < static_cast<i32>(std::size(kFirst))) {
        return kFirst[key];
    }
    if (key == 26) {
        return "Root";
    }
    if (key >= 27 && key <= 34) {
        return kWheels[key - 27];
    }
    if (key >= 35 && key < 35 + static_cast<i32>(std::size(kLater))) {
        return kLater[key - 35];
    }
    return nullptr;
}

/// Bone indices keep their source numbering because `Vertex::boneIndices` and
/// `boneCombos` both address that array; the attached records go after, so the
/// join survives.
NodeTree ImportNodes(const m2::Model& source) {
    NodeTree tree;
    tree.poseSchema.push_back(PoseSchema{});
    tree.authoritativePose = 0;
    tree.rig = RigConvention::PivotRelative;

    for (std::size_t b = 0; b < source.bones.size(); ++b) {
        const m2::Bone& bone = source.bones[b];
        Node node;
        node.name = "bone_" + std::to_string(b);
        node.kind = NodeKind::Bone;
        node.resetPayloadForKind();
        node.flags = ToNodeFlags(bone.flags);
        node.parent = bone.parentBoneId < 0 ? kInvalidNode : static_cast<u32>(bone.parentBoneId);
        node.native.set("keyBoneId", bone.keyBoneId);
        node.native.set("m2FlagBits", static_cast<i64>(bone.flags));
        node.native.set("submeshId", static_cast<i64>(bone.submeshId));
        node.native.set("boneNameCRC", static_cast<i64>(bone.boneNameCRC));

        // M2 pivots are absolute model space, like MDX's, so the local
        // translation is the difference from the parent's. A bone that ignores
        // its parent's translation keeps the pivot whole: `worldBind` composes
        // nothing of the parent's position onto it, and at rest the game puts
        // every bone on its pivot.
        Vector3f parentPivot{0, 0, 0};
        if (!hasFlag(node.flags, NodeFlags::DontInheritTranslation) &&
            node.parent != kInvalidNode && node.parent < tree.size()) {
            parentPivot = tree.nodes[node.parent].pivot;
        }
        node.pivot = bone.pivot;
        node.local.translation =
            Vector3f{bone.pivot.x - parentPivot.x, bone.pivot.y - parentPivot.y,
                     bone.pivot.z - parentPivot.z};
        node.poses.push_back(node.local);
        tree.add(std::move(node));
    }

    // A key bone is named by its role when its CRC says that is its name and
    // no other bone already has it; every other bone keeps `bone_N`. Export
    // writes the CRC back from `native`, so an M2 round trip is unchanged.
    std::unordered_set<std::string> taken;
    for (const Node& node : tree.nodes) {
        taken.insert(node.name);
    }
    for (std::size_t b = 0; b < source.bones.size(); ++b) {
        const char* name = KeyBoneName(source.bones[b].keyBoneId);
        if (name == nullptr || taken.count(name) != 0) {
            continue;
        }
        const u32 crc = ::whiteout::crc32(reinterpret_cast<const u8*>(name), std::strlen(name));
        if (crc != source.bones[b].boneNameCRC) {
            continue;
        }
        taken.erase(tree.nodes[b].name);
        tree.nodes[b].name = name;
        taken.insert(name);
    }

    const u32 boneCount = tree.size();
    const auto attach = [&](u32 boneId, const Vector3f& modelSpace, Node& node) {
        node.parent = boneId < boneCount ? boneId : kInvalidNode;
        Vector3f origin{0, 0, 0};
        if (node.parent != kInvalidNode) {
            origin = tree.nodes[node.parent].pivot;
        }
        // The pivot as well as the local, because in a pivot rig the pivot IS
        // the point the record names — that is what `.mdx` writes into `PIVT`
        // for the same node, and leaving it at zero put every `.m2` attachment
        // at the model origin on the way out to WC3.
        node.pivot = modelSpace;
        node.local.translation =
            Vector3f{modelSpace.x - origin.x, modelSpace.y - origin.y, modelSpace.z - origin.z};
        node.poses.push_back(node.local);
    };

    for (std::size_t a = 0; a < source.attachments.size(); ++a) {
        const m2::Attachment& attachment = source.attachments[a];
        Node node;
        node.name = "attachment_" + std::to_string(attachment.id);
        node.kind = NodeKind::Attachment;
        node.resetPayloadForKind();
        // The equip-slot key, which is the whole point of an M2 attachment.
        node.native.set("m2AttachmentId", static_cast<i64>(attachment.id));
        attach(attachment.boneId, attachment.position, node);
        tree.add(std::move(node));
    }

    for (std::size_t l = 0; l < source.lights.size(); ++l) {
        const m2::Light& light = source.lights[l];
        Node node;
        node.name = "light_" + std::to_string(l);
        node.kind = NodeKind::Light;
        node.resetPayloadForKind();
        auto& payload = std::get<LightPayload>(node.payload);
        payload.kind = light.type == 0 ? LightKind::Directional : LightKind::Omni;
        node.native.set("m2LightType", static_cast<i64>(light.type));
        attach(light.boneId < 0 ? 0xFFFFu : static_cast<u32>(light.boneId), light.position, node);
        tree.add(std::move(node));
    }

    for (std::size_t e = 0; e < source.events.size(); ++e) {
        const m2::Event& event = source.events[e];
        Node node;
        node.name = "event_" + std::to_string(e);
        node.kind = NodeKind::Event;
        node.resetPayloadForKind();
        std::get<EventPayload>(node.payload).id = event.identifier;
        node.native.set("eventData", static_cast<i64>(event.data));
        attach(event.boneId, event.position, node);
        tree.add(std::move(node));
    }

    for (std::size_t r = 0; r < source.ribbonEmitters.size(); ++r) {
        const m2::RibbonEmitter& ribbon = source.ribbonEmitters[r];
        Node node;
        node.name = "ribbon_" + std::to_string(r);
        node.kind = NodeKind::M2RibbonEmitter;
        node.payload = ImportRibbon(source, ribbon);
        attach(ribbon.boneId, ribbon.position, node);
        tree.add(std::move(node));
    }

    for (std::size_t c = 0; c < source.cameras.size(); ++c) {
        const m2::Camera& camera = source.cameras[c];
        Node node;
        node.name = "camera_" + std::to_string(c);
        node.kind = NodeKind::Camera;
        node.resetPayloadForKind();
        auto& payload = std::get<CameraPayload>(node.payload);
        payload.fov = camera.fieldOfView;
        payload.nearClip = camera.nearClip;
        payload.farClip = camera.farClip;
        payload.target = camera.targetPositionBase;
        node.native.set("cameraType", static_cast<i64>(camera.type));
        node.local.translation = camera.positionBase;
        node.poses.push_back(node.local);
        tree.add(std::move(node));
    }

    // After the cameras, so every base `m2_anim::NodeBases` names before them holds.
    for (std::size_t e = 0; e < source.particleEmitters.size(); ++e) {
        Node node;
        node.name = "particle_" + std::to_string(e);
        node.kind = NodeKind::M2ParticleEmitter;
        node.resetPayloadForKind();
        node.payload = ImportParticle(source, e);
        const m2::ParticleEmitter& emitter = source.particleEmitters[e];
        attach(emitter.boneId, emitter.position, node);
        tree.add(std::move(node));
    }

    return tree;
}

} // namespace

// ============================================================================
// fromM2
// ============================================================================

Result<Document> M2Converter::fromM2(const m2::Model& source, u32 sourceVersion) const {
    Result<Document> result;
    Document document;
    Diagnostics& diagnostics = result.diagnostics;

    document.name = source.modelName;
    document.bounds = ToExtent(source.bounding);
    document.space = CoordSpace::Blizzard;
    document.declare(ProfileId::Wow);
    document.defaultProfile = ProfileId::Wow;

    m2_core::Context context;
    context.sourceVersion = sourceVersion;
    document.textures.reserve(source.textures.size());
    for (std::size_t t = 0; t < source.textures.size(); ++t) {
        TextureRef ref;
        ref.path = source.textures[t].filename;
        ref.flags = source.textures[t].flags;
        // §7.4: WoW's texture *type* is the slot a skin or an item fills, and
        // a type-2 (or 11/12/13) reference is blank in the file on purpose.
        ref.slotType = static_cast<u8>(source.textures[t].type);
        ref.replaceableId = source.textures[t].type;
        if (t < source.texture_ids.size() && source.texture_ids[t] != 0) {
            ref.key = TextureFileDataId{source.texture_ids[t]};
        } else if (!ref.path.empty()) {
            ref.key = TexturePath{ref.path};
        }
        context.textureIndexMap.push_back(static_cast<u32>(document.textures.size()));
        document.textures.push_back(std::move(ref));
    }

    Model model;
    model.name = source.modelName;
    model.bounds = document.bounds;
    model.nodes = ImportNodes(source);

    m2_anim::Context animContext;
    animContext.bases = m2_anim::NodeBases::Of(source);
    animContext.slotOfBatch.resize(source.skinProfiles.size());

    ProfileMaterialSet set;
    set.profile = ProfileId::Wow;
    set.looks.looks.push_back(Look{});
    // The model header's own fields are profile-scoped (§6.3): they describe how
    // *this* game reads the model, and a second set would carry its own.
    set.native.set("globalFlags", static_cast<i64>(static_cast<u32>(source.globalFlags.value)));
    set.native.set("sourceVersion", static_cast<i64>(sourceVersion));

    // --- one mesh per skin profile -----------------------------------------
    //
    // A skin profile is not a level of detail: it can be a material or texture
    // variation of the model as much as a lower detail. Every one is kept, at
    // `lodLevel` 0, with its number on each of its sections as `m2SkinProfile`
    // (EDIT_MODE_MODELLING_DESIGN.md §8.1), so the drop never touches it.
    for (std::size_t s = 0; s < source.skinProfiles.size(); ++s) {
        const m2::SkinProfile& skin = source.skinProfiles[s];

        // A submesh's section index in this mesh, so a batch can find it.
        std::vector<u32> sectionOfSubmesh(skin.submeshes.size(), kInvalidIndex);
        // The batch each submesh draws with first — the one whose material the
        // section binds. `kInvalidIndex` means nothing draws it.
        std::vector<u32> baseBatchOfSubmesh(skin.submeshes.size(), kInvalidIndex);
        for (std::size_t b = 0; b < skin.batches.size(); ++b) {
            const m2::Batch& batch = skin.batches[b];
            if (batch.skinSectionIndex >= skin.submeshes.size()) {
                diagnostics.warn(DiagCode::IndexOutOfRange,
                                 "batch names submesh " + std::to_string(batch.skinSectionIndex) +
                                     ", past the end",
                                 ElementRef(ElementKind::Mesh, static_cast<u32>(s)));
                continue;
            }
            const u32 current = baseBatchOfSubmesh[batch.skinSectionIndex];
            if (current == kInvalidIndex ||
                batch.materialLayer < skin.batches[current].materialLayer) {
                baseBatchOfSubmesh[batch.skinSectionIndex] = static_cast<u32>(b);
            }
        }

        // Every batch becomes a slot and a material, in batch order, so the
        // set's arrays and the source's line up whatever the sections bind.
        std::vector<u32> slotOfBatch(skin.batches.size(), kInvalidIndex);
        for (std::size_t b = 0; b < skin.batches.size(); ++b) {
            const u32 slot = model.addSlot(BatchSlotName(s, b));
            slotOfBatch[b] = slot;
        }
        animContext.slotOfBatch[s] = slotOfBatch;

        geom::MeshBuilder builder;
        for (std::size_t sub = 0; sub < skin.submeshes.size(); ++sub) {
            const m2::SkinSection& submesh = skin.submeshes[sub];
            MeshSection section;
            section.name = "submesh_" + std::to_string(submesh.skinSectionId);
            section.selectionGroup = submesh.skinSectionId;
            section.native.set("skinSectionId", static_cast<i64>(submesh.skinSectionId));
            section.native.set("m2SkinProfile", static_cast<i64>(s));
            // `level` is deliberately not carried: it is not independent data,
            // it is the high word of `indexStart`, and export recomputes both
            // from the ranges it actually writes.
            const u32 base = baseBatchOfSubmesh[sub];
            if (base != kInvalidIndex) {
                section.materialSlot = slotOfBatch[base];
                section.native.set("batchFlags", static_cast<i64>(skin.batches[base].flags));
            } else {
                section.profiles = kNoProfiles;
                diagnostics.info(
                    DiagCode::SectionUndrawn, "submesh " + std::to_string(sub) + " has no batch",
                    ElementRef(ElementKind::Section, static_cast<u32>(sub)), ProfileId::Wow);
            }
            sectionOfSubmesh[sub] = builder.addSection(std::move(section));
        }

        // The skin's vertex indirection, flattened.
        std::vector<u32> globalOf(skin.vertices.size(), 0);
        for (std::size_t v = 0; v < skin.vertices.size(); ++v) {
            const u32 global = skin.vertices[v];
            globalOf[v] = global;
            const m2::Vertex& vertex =
                global < source.vertices.size() ? source.vertices[global] : m2::Vertex{};
            builder.addVertex(vertex.position);
            for (std::size_t k = 0; k < 4; ++k) {
                const f32 weight = static_cast<f32>(vertex.boneWeights[k]) / 255.0f;
                if (weight <= 0.0f) {
                    continue;
                }
                // Global, unlike `.m3`'s: the retail client indexes its bone
                // matrix array with this byte directly. The section-local twin
                // resolved through `boneCombos` lives in the `.skin`'s own
                // `bones` array and reaches the same bone.
                builder.addInfluence(geom::VertexId(static_cast<u32>(v)), vertex.boneIndices[k],
                                     weight);
            }
        }

        for (std::size_t sub = 0; sub < skin.submeshes.size(); ++sub) {
            const m2::SkinSection& submesh = skin.submeshes[sub];
            const std::size_t first = IndexStart(submesh);
            const std::size_t last = first + submesh.indexCount;
            for (std::size_t i = first; i + 2 < last && i + 2 < skin.indices.size(); i += 3) {
                const std::array<u32, 3> corners = {skin.indices[i + 0], skin.indices[i + 1],
                                                    skin.indices[i + 2]};
                if (corners[0] >= skin.vertices.size() || corners[1] >= skin.vertices.size() ||
                    corners[2] >= skin.vertices.size()) {
                    diagnostics.warn(DiagCode::IndexOutOfRange,
                                     "submesh index past the skin's vertex list",
                                     ElementRef(ElementKind::Mesh, static_cast<u32>(s)));
                    continue;
                }
                const geom::FaceId face =
                    builder.addTriangle(geom::VertexId(corners[0]), geom::VertexId(corners[1]),
                                        geom::VertexId(corners[2]), sectionOfSubmesh[sub]);
                for (u32 c = 0; c < 3; ++c) {
                    const u32 global = globalOf[corners[c]];
                    if (global >= source.vertices.size()) {
                        continue;
                    }
                    const m2::Vertex& vertex = source.vertices[global];
                    builder.setCornerAttr(face, c, geom::names::kNormal, vertex.normal);
                    builder.setCornerAttr(face, c, geom::names::uv(0), vertex.texCoords[0]);
                    builder.setCornerAttr(face, c, geom::names::uv(1), vertex.texCoords[1]);
                }
            }
        }

        geom::MeshBuilder::BuildOutcome outcome = builder.build();
        outcome.mesh.name = "skin_" + std::to_string(s);
        outcome.mesh.recomputeBounds();
        model.meshes.push_back(std::move(outcome.mesh));

        // The materials, after the mesh so a batch's diagnostics land with its
        // mesh in the report's order.
        for (std::size_t b = 0; b < skin.batches.size(); ++b) {
            Material material = m2_core::ImportBatch(source, skin.batches[b], context, diagnostics);
            material.name = BatchSlotName(s, b);
            set.resizeBindings(model.materialSlots.size());
            set.slotBindings[slotOfBatch[b]].byLook[0] = static_cast<u32>(set.materials.size());
            set.materials.push_back(std::move(material));
        }
        for (std::size_t b = 0; b < skin.batches.size(); ++b) {
            const u32 sub = skin.batches[b].skinSectionIndex;
            if (sub < baseBatchOfSubmesh.size() && baseBatchOfSubmesh[sub] != b) {
                diagnostics.info(DiagCode::MaterialSlotUnused,
                                 "batch " + std::to_string(b) + " is pass " +
                                     std::to_string(skin.batches[b].materialLayer) +
                                     " over submesh " + std::to_string(sub) +
                                     "; imported but no section draws it",
                                 ElementRef(ElementKind::Slot, slotOfBatch[b]), ProfileId::Wow);
            }
        }
    }

    set.resizeBindings(model.materialSlots.size());
    model.profileSets.push_back(std::move(set));

    // Bones are nodes 0..n-1, as `ImportNodes` numbers them.
    m2_physics::Import(source, model, diagnostics);

    const u32 modelIndex = static_cast<u32>(document.models.size());
    document.models.push_back(std::move(model));
    m2_anim::Import(source, animContext, document, modelIndex, diagnostics);

    result.value = std::move(document);
    return result;
}

// ============================================================================
// toM2
// ============================================================================

Result<m2::Model> M2Converter::toM2(const Document& document, ProfileId profile,
                                    u32 targetVersion) const {
    Result<m2::Model> result;
    if (!checkExportProfile(document, profile, result.diagnostics)) {
        return result;
    }
    checkRigConvention(document, profile, result.diagnostics);
    checkNodeKinds(document, profile, result.diagnostics);

    Diagnostics& diagnostics = result.diagnostics;
    m2::Model out;
    out.fileVersion = targetVersion;
    if (document.models.empty()) {
        result.value = std::move(out);
        return result;
    }

    const Model& model = document.models.front();
    out.modelName = document.name.empty() ? model.name : document.name;
    out.bounding = FromExtent(model.bounds);
    out.collision = out.bounding;
    const ProfileMaterialSet* set = model.setFor(profile);
    if (set != nullptr) {
        out.globalFlags.value =
            static_cast<m2::GlobalFlag>(static_cast<u32>(set->native.value("globalFlags")));
    }

    // --- textures -----------------------------------------------------------
    m2_core::Context context;
    context.sourceVersion = targetVersion;
    // A multi-texture particle names its three by five bits each, so past 32
    // textures those come first.
    context.textureIndexMap.resize(document.textures.size());
    std::iota(context.textureIndexMap.begin(), context.textureIndexMap.end(), 0u);
    if (document.textures.size() > 32) {
        std::vector<bool> layered(document.textures.size(), false);
        for (const Node& node : model.nodes.nodes) {
            const auto* particle = std::get_if<M2ParticleEmitterPayload>(&node.payload);
            if (particle != nullptr &&
                (particle->flags & static_cast<u32>(m2::ParticleFlag::MultiTexture)) != 0) {
                M2ParticleEmitterPayload::forEachTextureLink(*particle, [&](u32 texture) {
                    if (texture < layered.size()) {
                        layered[texture] = true;
                    }
                });
            }
        }
        std::stable_partition(context.textureIndexMap.begin(), context.textureIndexMap.end(),
                              [&](u32 texture) { return static_cast<bool>(layered[texture]); });
    }
    for (const u32 index : context.textureIndexMap) {
        const TextureRef& ref = document.textures[index];
        m2::Texture texture;
        texture.filename = ref.path;
        texture.flags = ref.flags;
        texture.type = ref.slotType;
        out.textures.push_back(std::move(texture));
        const auto* fileId = std::get_if<TextureFileDataId>(&ref.key);
        out.texture_ids.push_back(fileId == nullptr ? 0u : fileId->value);
    }

    // --- bones --------------------------------------------------------------
    //
    // Bones and helpers become bones (`BoneNumbers`). The attached kinds are
    // written from the same tree below, their local translation composed back
    // into model space.
    // Where each node lands, for the animation export below: an `.m2` keeps a
    // record's tracks ON the record, and only this walk knows which array a
    // node went into.
    m2_anim::ExportContext animContext;
    animContext.nodeSlots.assign(model.nodes.size(), m2_anim::ExportContext::NodeSlot{});

    const BoneNumbers bones(model);
    for (const u32 n : bones.nodes) {
        const Node& node = model.nodes.nodes[n];
        animContext.nodeSlots[n] = {m2_anim::ExportContext::Slot::Bone,
                                    static_cast<u32>(out.bones.size())};
        m2::Bone bone;
        bone.keyBoneId = static_cast<i32>(node.native.value("keyBoneId", -1));
        bone.flags = static_cast<u32>(node.native.value("m2FlagBits"));
        bone.submeshId = static_cast<u16>(node.native.value("submeshId"));
        bone.boneNameCRC = static_cast<u32>(node.native.value("boneNameCRC"));
        const u32 above = bones.above(n);
        bone.parentBoneId = above == kNoBone ? i16{-1} : static_cast<i16>(above);
        // A pivot rig states the rest as the pivot, which composing the local
        // offsets gives back only to the last bit (as `toMdx`'s `PIVT`).
        bone.pivot = model.nodes.rig == RigConvention::PivotRelative
                         ? node.pivot
                         : model.nodes.worldBind(n).translation;
        out.bones.push_back(std::move(bone));
    }

    std::vector<const M2RibbonEmitterPayload*> ribbons; // parallel to `out.ribbonEmitters`
    for (std::size_t n = 0; n < model.nodes.size(); ++n) {
        const Node& node = model.nodes.nodes[n];
        const Vector3f world = model.nodes.worldBind(static_cast<u32>(n)).translation;
        const u32 above = bones.above(static_cast<u32>(n));
        const u16 parentBone = above == kNoBone ? u16{0} : static_cast<u16>(above);
        switch (node.kind) {
        case NodeKind::Attachment: {
            m2::Attachment attachment;
            attachment.id = static_cast<u32>(node.native.value("m2AttachmentId"));
            attachment.boneId = parentBone;
            attachment.position = world;
            animContext.nodeSlots[n] = {m2_anim::ExportContext::Slot::Attachment,
                                        static_cast<u32>(out.attachments.size())};
            out.attachments.push_back(std::move(attachment));
            break;
        }
        case NodeKind::Light: {
            m2::Light light;
            light.type = static_cast<u16>(node.native.value("m2LightType"));
            light.boneId = static_cast<i16>(parentBone);
            light.position = world;
            animContext.nodeSlots[n] = {m2_anim::ExportContext::Slot::Light,
                                        static_cast<u32>(out.lights.size())};
            out.lights.push_back(std::move(light));
            break;
        }
        case NodeKind::Event: {
            m2::Event event;
            if (const auto* payload = std::get_if<EventPayload>(&node.payload)) {
                event.identifier = payload->id;
            }
            event.data = static_cast<u32>(node.native.value("eventData"));
            event.boneId = parentBone;
            event.position = world;
            animContext.nodeSlots[n] = {m2_anim::ExportContext::Slot::Event,
                                        static_cast<u32>(out.events.size())};
            out.events.push_back(std::move(event));
            break;
        }
        case NodeKind::Camera: {
            m2::Camera camera;
            camera.type = static_cast<u32>(node.native.value("cameraType"));
            if (const auto* payload = std::get_if<CameraPayload>(&node.payload)) {
                camera.fieldOfView = payload->fov;
                camera.nearClip = payload->nearClip;
                camera.farClip = payload->farClip;
                camera.targetPositionBase = payload->target;
            }
            camera.positionBase = world;
            animContext.nodeSlots[n] = {m2_anim::ExportContext::Slot::Camera,
                                        static_cast<u32>(out.cameras.size())};
            out.cameras.push_back(std::move(camera));
            break;
        }
        case NodeKind::M2ParticleEmitter: {
            const auto* payload = std::get_if<M2ParticleEmitterPayload>(&node.payload);
            if (payload == nullptr) {
                break;
            }
            m2::ParticleEmitter emitter =
                ExportParticle(*payload, context.textureIndexMap, static_cast<u32>(n), diagnostics);
            emitter.boneId = parentBone;
            emitter.position = world;
            animContext.nodeSlots[n] = {m2_anim::ExportContext::Slot::Particle,
                                        static_cast<u32>(out.particleEmitters.size())};
            out.particleEmitters.push_back(std::move(emitter));
            const auto idOf = [](const AssetKey& key) { return key.id == AssetKey::kNoId ? 0u : key.id; };
            out.geometryParticleModelIds.push_back(idOf(payload->particleModel));
            out.recursiveParticleModelIds.push_back(idOf(payload->trailModel));
            break;
        }
        case NodeKind::M2RibbonEmitter: {
            const auto* payload = std::get_if<M2RibbonEmitterPayload>(&node.payload);
            if (payload == nullptr) {
                break;
            }
            m2::RibbonEmitter ribbon = ExportRibbon(*payload, context.textureIndexMap, out);
            ribbon.boneId = parentBone;
            ribbon.position = world;
            animContext.nodeSlots[n] = {m2_anim::ExportContext::Slot::Ribbon,
                                        static_cast<u32>(out.ribbonEmitters.size())};
            out.ribbonEmitters.push_back(std::move(ribbon));
            ribbons.push_back(payload);
            break;
        }
        default:
            break;
        }
    }
    // One id per emitter, or no list.
    for (std::vector<u32>* ids : {&out.geometryParticleModelIds, &out.recursiveParticleModelIds}) {
        if (std::all_of(ids->begin(), ids->end(), [](u32 id) { return id == 0; })) {
            ids->clear();
        }
    }

    // --- physics ------------------------------------------------------------
    //
    // Written inline at version 6, with the two flags every shipped physics
    // model carries. A dynamic body's bone must be flagged kinematic for the
    // animation to leave it to the body; a bone from another game has no
    // flags to say so, and gets it.
    const auto boneOfNode = [&](u32 node) { return node < bones.of.size() ? bones.of[node] : kNoBone; };
    if (std::optional<m2::PhysicsData> physics = m2_physics::Export(model, profile, boneOfNode, diagnostics)) {
        for (const PhysicsBody& body : model.physics.bodies) {
            const u32 bone = boneOfNode(body.node);
            if (body.motion == BodyMotion::Dynamic && bone < out.bones.size() &&
                model.nodes.nodes[body.node].native.find("m2FlagBits") == nullptr) {
                out.bones[bone].flags |= static_cast<u32>(m2::BoneFlag::Kinematic);
            }
        }
        out.physics = std::move(physics);
        out.physicsFileId.reset();
        out.globalFlags.value = static_cast<m2::GlobalFlag>(static_cast<u32>(out.globalFlags.value) |
                                                            static_cast<u32>(m2::GlobalFlag::CreatePhysics) |
                                                            static_cast<u32>(m2::GlobalFlag::SuppressPhysicsFile));
    }

    // --- geometry + batches -------------------------------------------------
    //
    // One skin profile per `m2SkinProfile` value, ascending, which is the
    // inverse of import's one mesh per skin; a mesh without the key (one from
    // another game) is profile 0. A profile's meshes become its submeshes, in
    // mesh order, each over its own slice of the skin's vertex list. The global
    // vertex list is the concatenation of the meshes' and each skin's
    // indirection is the identity over its own slices — WEM has no shared
    // vertex pool to preserve, and building one would mean welding across
    // meshes that the import deliberately kept apart.
    geom::RenderMeshDesc desc;
    desc.attributes = {
        {geom::names::kPosition, utils::AttributeClass::Position, utils::AttributeEncoding::Float32,
         3, 0},
        {geom::names::kNormal, utils::AttributeClass::Normal, utils::AttributeEncoding::Float32, 3,
         0},
        {geom::names::uv(0), utils::AttributeClass::UV, utils::AttributeEncoding::Float32, 2, 0},
        {geom::names::uv(1), utils::AttributeClass::UV, utils::AttributeEncoding::Float32, 2, 0},
    };
    desc.includeSkin = true;
    desc.maxInfluences = Profile(profile).maxBoneInfluences;
    // Node indices, not bone slots: a byte wraps node 256 onto node 0 before
    // `BoneNumbers` ever sees it.
    desc.blendIndexEncoding = utils::AttributeEncoding::UInt16;
    desc.wantU16Indices = true;
    const SkinSkeleton skinSkeleton(model.nodes);
    skinSkeleton.describe(desc);

    std::map<i64, std::vector<u32>> meshesOfProfile;
    for (u32 m = 0; m < model.meshes.size(); ++m) {
        const Mesh& mesh = model.meshes[m];
        const i64 profileOf =
            mesh.sections.empty() ? 0 : mesh.sections[0].native.value("m2SkinProfile", 0);
        meshesOfProfile[profileOf].push_back(m);
    }

    const auto drawn = [&](const Mesh& mesh, u32 section) {
        return section >= mesh.sections.size() || (!hasFlag(mesh.sections[section].flags, SectionFlags::Hidden) &&
                                                   SectionDrawnIn(mesh.sections[section], profile));
    };
    std::vector<geom::RenderMesh> renders;
    std::size_t vertexCount = 0;
    for (const Mesh& mesh : model.meshes) {
        renders.push_back(geom::BuildRenderMesh(mesh, desc));
        diagnostics.append(renders.back().diagnostics);
        vertexCount += renders.back().vertices.getPositions().size();
    }
    // Every wardrobe piece a model has besides the ones it wears may be more
    // than an index reaches: then what nothing draws stays out.
    const bool drawnOnly = vertexCount > 0x10000u;
    if (drawnOnly) {
        diagnostics.info(DiagCode::SectionUndrawn,
                         "more than 65536 vertices: the sections nothing draws are left out", ElementRef(), profile);
    }

    bool bonePastByte = false;
    for (const auto& [skinProfile, meshes] : meshesOfProfile) {
        m2::SkinProfile skin;
        for (const u32 m : meshes) {
            const Mesh& mesh = model.meshes[m];
            const geom::RenderMesh& render = renders[m];

            const u32 vertexBase = static_cast<u32>(out.vertices.size());
            const u32 skinBase = static_cast<u32>(skin.vertices.size());
            const std::vector<Vector3f> positions = render.vertices.getPositions();
            const std::vector<Vector3f> normals = render.vertices.getNormals();
            const std::vector<Vector2f> uv0 = render.vertices.getUVs(0);
            const std::vector<Vector2f> uv1 = render.vertices.getUVs(1);
            const std::vector<std::array<u32, 4>> boneIndices = render.vertices.getBoneIndices();
            const std::vector<std::array<f32, 4>> boneWeights = render.vertices.getBoneWeights();

            std::vector<u32> written(positions.size(), drawnOnly ? kInvalidIndex : 0u);
            for (const geom::RenderRange& range : render.ranges) {
                for (u32 i = 0; drawnOnly && i < range.indexCount && drawn(mesh, range.section); ++i) {
                    written[render.indices[range.firstIndex + i]] = 0;
                }
            }
            u32 kept = 0;
            for (std::size_t v = 0; v < positions.size(); ++v) {
                if (written[v] == kInvalidIndex) {
                    continue;
                }
                written[v] = kept++;
                m2::Vertex vertex;
                vertex.position = positions[v];
                vertex.normal = v < normals.size() ? normals[v] : Vector3f{0, 0, 1};
                vertex.texCoords[0] = v < uv0.size() ? uv0[v] : Vector2f{0, 0};
                vertex.texCoords[1] = v < uv1.size() ? uv1[v] : Vector2f{0, 0};
                if (v < boneIndices.size() && v < boneWeights.size()) {
                    // One rounding for the four, so the bytes sum to 255.
                    std::array<f32, 4> shares{};
                    for (std::size_t k = 0; k < 4; ++k) {
                        const u32 node = boneIndices[v][k];
                        const u32 bone = bones.forVertex(node);
                        bonePastByte |= boneWeights[v][k] > 0.0f && node < bones.of.size() && bones.of[node] != bone;
                        vertex.boneIndices[k] = static_cast<u8>(bone);
                        shares[k] = std::clamp(boneWeights[v][k], 0.0f, 1.0f);
                    }
                    const std::array<u8, 4> bytes = skinning::QuantizeWeights(shares, 4);
                    for (std::size_t k = 0; k < 4; ++k) {
                        vertex.boneWeights[k] = bytes[k];
                    }
                }
                out.vertices.push_back(vertex);
                if (vertexBase + written[v] > 0xFFFFu) {
                    diagnostics.warn(DiagCode::IndexWidthExceeded,
                                     "more than 65535 vertices across all meshes",
                                     ElementRef(ElementKind::Mesh, static_cast<u32>(m)));
                }
                skin.vertices.push_back(static_cast<u16>(vertexBase + written[v]));
            }

            for (const geom::RenderRange& range : render.ranges) {
                // A cloth's cage is the simulation's, never drawn, and World
                // of Warcraft runs no cloth.
                if (range.section < mesh.sections.size() &&
                    hasFlag(mesh.sections[range.section].flags, SectionFlags::ClothSimulated)) {
                    continue;
                }
                const bool draws = drawn(mesh, range.section);
                if (drawnOnly && !draws) {
                    continue;
                }
                m2::SkinSection submesh;
                // The split form: low word in `indexStart`, high word in `level`.
                const std::size_t start = skin.indices.size();
                submesh.indexStart = static_cast<u16>(start & 0xFFFFu);
                submesh.level = static_cast<u16>(start >> 16);
                submesh.indexCount = static_cast<u16>(range.indexCount);
                submesh.vertexStart = static_cast<u16>(skinBase);
                submesh.vertexCount = static_cast<u16>(kept);
                if (range.section < mesh.sections.size()) {
                    const MeshSection& section = mesh.sections[range.section];
                    submesh.skinSectionId = static_cast<u16>(section.native.value(
                        "skinSectionId", static_cast<i64>(section.selectionGroup)));
                }
                Extent box;
                ResetExtent(box);
                for (u32 i = 0; i < range.indexCount; ++i) {
                    const u32 vertex = render.indices[range.firstIndex + i];
                    skin.indices.push_back(static_cast<u16>(skinBase + written[vertex]));
                    GrowExtent(box, positions[vertex]);
                }
                // Where the client sorts a translucent one from.
                if (range.indexCount != 0) {
                    FinishExtent(box);
                    submesh.centerPosition = submesh.sortCenterPosition = (box.minimum + box.maximum) * 0.5f;
                    submesh.sortRadius = box.sphereRadius;
                }

                // A submesh no batch names is one the client never draws.
                if (!draws) {
                    skin.submeshes.push_back(std::move(submesh));
                    continue;
                }
                const Material* material = range.materialSlot < model.materialSlots.size()
                                               ? Resolve(model, range.materialSlot, profile)
                                               : nullptr;
                m2::Batch batch;
                if (material != nullptr) {
                    batch = m2_core::ExportMaterial(*material, context, out, diagnostics);
                }
                batch.skinSectionIndex = static_cast<u16>(skin.submeshes.size());
                // The word is `flags2` from 0x112 on, and a geoset index before.
                if (targetVersion < 0x112) {
                    batch.geosetIndex = batch.skinSectionIndex;
                }
                skin.submeshes.push_back(std::move(submesh));
                skin.batches.push_back(batch);
            }
        }
        out.skinProfiles.push_back(std::move(skin));
    }
    out.numSkinProfiles = static_cast<u32>(out.skinProfiles.size());
    if (bonePastByte) {
        diagnostics.warn(DiagCode::IndexWidthExceeded,
                         "more than 256 skinned bones: the vertices of the rest follow the nearest one above",
                         ElementRef(), profile);
    }

    // Last, because a material track is placed through the native block's
    // resolved indices and the batches that carry them are written above.
    m2_anim::Export(document, 0, animContext, out, diagnostics);
    // After every index a batch and a track hold is taken.
    ExportRibbonTransforms(ribbons, out);

    result.value = std::move(out);
    return result;
}

// ============================================================================
// FormatConverter
// ============================================================================

std::string M2Converter::formatId() const {
    return "m2";
}

std::string M2Converter::formatName() const {
    return "World of Warcraft M2";
}

std::span<const ProfileId> M2Converter::profiles() const {
    return kM2Profiles;
}

bool M2Converter::supportsImport() const {
    return false;
}

bool M2Converter::supportsExport() const {
    return true;
}

u32 M2Converter::defaultExportVersion() const {
    return 274;
}

Result<std::vector<u8>> M2Converter::exportToBytes(const Document& document, ProfileId profile,
                                                   u32 version) const {
    Result<m2::Model> converted =
        toM2(document, profile, version == 0 ? defaultExportVersion() : version);
    Result<std::vector<u8>> result;
    result.diagnostics = std::move(converted.diagnostics);
    if (!converted.ok()) {
        return result;
    }
    // The base `.m2` only: the skins and the animation sidecars are separate
    // files, and a byte-level export has one return value.
    m2::Writer writer;
    m2::M2SerializeResult written = writer.write(*converted);
    for (const std::string& issue : writer.getIssues()) {
        result.diagnostics.warn(DiagCode::Unspecified, issue);
    }
    result.value = std::move(written.m2Data);
    return result;
}

} // namespace wem
} // namespace models
} // namespace whiteout
