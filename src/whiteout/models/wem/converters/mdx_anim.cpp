// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "mdx_anim.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

#include <whiteout/models/wem/anim/clip.h>
#include <whiteout/models/wem/anim/detach.h>
#include <whiteout/models/wem/anim/mdx_uv.h>

#include "mdx_track_slicer.h"
#include "../materials/mdx_core.h"

namespace whiteout {
namespace models {
namespace wem {
namespace mdx_anim {

// A default-constructed extent is all zeros, and `Extent::valid()` answers
// "min <= max", which all zeros satisfies — so the question a caller means by
// "did the source give me one" is volume, not validity. Nor is a box inside
// out one (a file's sentinel for "none" is FLT_MAX in the minimum), nor one
// holding a NaN: written on, each reaches the game as a bound it culls by.
bool HasExtent(const Extent& extent) {
    const f32 values[] = {extent.sphereRadius, extent.minimum.x, extent.minimum.y, extent.minimum.z,
                          extent.maximum.x,    extent.maximum.y, extent.maximum.z};
    if (!std::all_of(std::begin(values), std::end(values),
                     [](f32 value) { return std::isfinite(value); }) ||
        extent.minimum.x > extent.maximum.x || extent.minimum.y > extent.maximum.y ||
        extent.minimum.z > extent.maximum.z) {
        return false;
    }
    return extent.sphereRadius > 0.0f || extent.maximum.x > extent.minimum.x ||
           extent.maximum.y > extent.minimum.y || extent.maximum.z > extent.minimum.z;
}

namespace {

constexpr u32 kNoGlobalSequence = mdx::Track<f32>::kNoGlobalSequence;

/// Whether every float of @p value is a number: a key's value is a float, a
/// vector or a quaternion, each a run of floats.
template <class T>
bool FiniteValue(const T& value) {
    f32 floats[sizeof(T) / sizeof(f32)];
    std::memcpy(floats, &value, sizeof(floats));
    return std::all_of(std::begin(floats), std::end(floats),
                       [](f32 f) { return std::isfinite(f); });
}

/// @p track without the keys that hold a NaN or an infinity, in a value or a
/// tangent: built in @p scratch, and @p track itself when every key is a
/// number. @p dropped counts the keys left out.
template <class T>
const mdx::Track<T>& FiniteKeys(const mdx::Track<T>& track, u32 perKey, mdx::Track<T>& scratch,
                                u32& dropped) {
    dropped = 0;
    if constexpr (std::is_same_v<T, u32>) {
        return track;
    } else {
        const std::size_t keys = track.timestamps.size();
        const auto finite = [&](std::size_t key) {
            for (u32 v = 0; v < perKey; ++v) {
                if (!FiniteValue(track.keys_data[key * perKey + v])) {
                    return false;
                }
            }
            return true;
        };
        std::size_t first = 0;
        while (first < keys && finite(first)) {
            ++first;
        }
        if (first == keys) {
            return track;
        }
        scratch = track;
        scratch.timestamps.clear();
        scratch.keys_data.clear();
        for (std::size_t key = 0; key < keys; ++key) {
            if (!finite(key)) {
                ++dropped;
                continue;
            }
            scratch.timestamps.push_back(track.timestamps[key]);
            scratch.keys_data.insert(
                scratch.keys_data.end(),
                track.keys_data.begin() + static_cast<std::ptrdiff_t>(key * perKey),
                track.keys_data.begin() + static_cast<std::ptrdiff_t>((key + 1) * perKey));
        }
        scratch.keyCount = scratch.timestamps.size();
        return scratch;
    }
}

/// MDX counts in milliseconds; WEM counts in seconds.
///
/// A division, not a multiply by 1e-3: `1500 * 0.001f` is 1.5000001 and
/// `1500 / 1000.0f` is exactly 1.5, and a key at a round frame should land on a
/// round second.
constexpr f32 kMillisecondsPerSecond = 1000.0f;

constexpr f32 Seconds(f32 milliseconds) {
    return milliseconds / kMillisecondsPerSecond;
}

using mdx_slice::InterpOf;
using mdx_slice::ValueTrait;

/// A colour track with red and blue exchanged, tangents and all.
///
/// Warcraft III stores every keyed colour -- KGAC, KLAC, KLBC, KRCO and KPPC --
/// blue first, and the static colour beside it red first; WEM's colour channels are
/// RGB. Blizzard's own StarCraft II conversions name the exchanged key on all
/// 222 keyed geoset colours they carry and the plain static on all 604 static
/// ones. Lights have no such witness (Blizzard dropped 167 of 168), but the day
/// and night suns read only one way: Lordaeron's midnight key (0.80, 0.53, 0.31)
/// is moonlight blue exchanged, and its noon ambient (0.98, 0.84, 0.84) a
/// sky-blue fill rather than pink. No shipped ribbon keys its colour. The native
/// renderer reads all four the same way (`mdx_model_adapter.cpp`). No shipped
/// CORN keys its colour, but 3.0's reader treats KPPC exactly as KRCO: both
/// reverse the static colour into memory and keep the keys as read
/// (`ReadBinParticleEmitterPopcorn`, `ReadBinRibbonEmitter`). The exchange
/// is its own inverse, so the import and the export call the one function.
mdx::Track<Vector3f> SwapRedBlue(mdx::Track<Vector3f> track) {
    for (Vector3f& value : track.keys_data) {
        std::swap(value.x, value.z);
    }
    return track;
}

/// The `Fresnel` or `UvAnimation` feature on @p ordinal, creating a
/// `UvAnimation` if the material has none.
///
/// Through `InitCommon`, which is the one edit that does not make the native
/// block stale (§7.1): this is still the import deriving common from native, and
/// a keyed UV transform is precisely the feature §7.2.5 says a keyed source
/// leaves with zero rates for the sub-tracks to drive.
u32 FeatureIdFor(Material& material, FeatureKind kind, u32 ordinal) {
    CommonMaterial& common = material.InitCommon();
    for (const MaterialFeature& feature : common.features) {
        if (feature.kind() == kind && feature.layer == ordinal) {
            return feature.id;
        }
    }
    if (kind != FeatureKind::UvAnimation) {
        return kInvalidIndex;
    }
    MaterialFeature feature;
    feature.id = NextFeatureId(common.features);
    feature.layer = ordinal;
    feature.payload = UvAnimationFeature{};
    common.features.push_back(feature);
    return feature.id;
}

class Builder {
public:
    Builder(const mdx::Model& source, const Context& context, Document& document, u32 modelIndex,
            Diagnostics& out)
        : source_(source), context_(context), document_(document),
          model_(document.models[modelIndex]), modelIndex_(modelIndex), out_(out) {}

    void run() {
        buildSequenceClips();
        addNodeTracks();
        addKindTracks();
        addLayerTracks();
        addGeosetAnimationTracks();
        addEvents();
        addEmitterPropertyTracks();
        commit();
    }

private:
    /// One sequence's window on the global timeline, and the clip it became.
    using Window = mdx_slice::Window;

    void buildSequenceClips() {
        windows_.reserve(source_.sequences.size());
        for (const mdx::Sequence& sequence : source_.sequences) {
            Clip clip;
            clip.name = sequence.name;
            clip.model = modelIndex_;
            clip.duration =
                Seconds(static_cast<f32>(sequence.intervalEnd - sequence.intervalStart));
            clip.looping = !mdx::hasFlag(sequence.flags, mdx::Sequence::Flag::NonLooping);
            clip.native.set("intervalStart", static_cast<i64>(sequence.intervalStart));
            clip.native.set("intervalEnd", static_cast<i64>(sequence.intervalEnd));
            SetClipMoveSpeed(clip, sequence.moveSpeed);
            SetClipRarity(clip, sequence.rarity);
            clip.native.set("syncPoint", static_cast<i64>(sequence.syncPoint));
            // The model's one blend time, which Warcraft III switches into
            // every sequence over; `toMdx` writes it back from these.
            SetClipBlendIn(clip, source_.blendTime);
            // The sequence's own extent, which is the one bound WEM stores
            // rather than recomputes: it is the posed model over this clip, and
            // nothing in the file lets it be derived back.
            clip.bounds.minimum = sequence.extent.minimum;
            clip.bounds.maximum = sequence.extent.maximum;
            clip.bounds.sphereRadius = sequence.extent.boundsRadius;
            clip.containers.push_back(baseContainer());

            Window window;
            window.start = static_cast<f32>(sequence.intervalStart);
            window.end = static_cast<f32>(sequence.intervalEnd);
            window.clip = static_cast<u32>(clips_.size());
            windows_.push_back(window);
            clips_.push_back(std::move(clip));
        }
    }

    static SubTrackContainer baseContainer() {
        SubTrackContainer container;
        container.name = "base";
        container.priority = 0;
        container.concurrent = false; // MDX has one layer, and one layer is opaque.
        return container;
    }

    /// The auto-play clip for @p globalSequenceId, made on first use.
    u32 globalClipFor(u32 globalSequenceId) {
        for (const auto& entry : globalClips_) {
            if (entry.first == globalSequenceId) {
                return entry.second;
            }
        }
        if (globalSequenceId >= source_.globalSequences.size()) {
            return kInvalidIndex;
        }
        Clip clip;
        clip.name = "globalSequence_" + std::to_string(globalSequenceId);
        clip.model = modelIndex_;
        clip.duration = Seconds(static_cast<f32>(source_.globalSequences[globalSequenceId]));
        clip.looping = true;
        // The three-format unification: a global sequence, an `.m2` global
        // sequence and M3's SEQS flag 0x2 are all a loop the model runs itself.
        clip.flags = ClipFlags::AutoPlay | ClipFlags::WorldClocked;
        clip.native.set("globalSequenceId", static_cast<i64>(globalSequenceId));
        // Concurrent, unlike the sequence clips' opaque base: a global
        // sequence plays over whatever animation is active, so its container
        // must abstain on the channels it does not key — opaque, it loses
        // the equal-priority tie to the full-body play and its channels
        // freeze at rest (see m2_anim's twin; StarCraft II ships every
        // AlwaysGlobal container runsConcurrent=1).
        SubTrackContainer container = baseContainer();
        container.concurrent = true;
        clip.containers.push_back(std::move(container));

        const u32 index = static_cast<u32>(clips_.size());
        clips_.push_back(std::move(clip));
        globalClips_.emplace_back(globalSequenceId, index);
        return index;
    }

    /// One track, into every clip that plays part of it.
    template <class T>
    void addTrack(const mdx::Track<T>& source, const TrackTarget& target) {
        if (!source.isUsed || source.timestamps.empty()) {
            return;
        }
        constexpr geom::AttrType kType = ValueTrait<T>::kType;
        const Interpolation interp = InterpOf(source.interpolationType, kType);
        const u32 perKey = ValuesPerKey(interp);
        if (source.keys_data.size() < source.timestamps.size() * perKey) {
            out_.warn(DiagCode::AnimTrackDropped,
                      std::string("a ") + ToString(interp) + " track holds " +
                          std::to_string(source.keys_data.size()) + " values for " +
                          std::to_string(source.timestamps.size()) + " keys",
                      ElementRef(ElementKind::Track, kInvalidIndex));
            return;
        }
        // A key that is not a number is not taken. Kept, it does not stay
        // where it is: every blend, bake and reduction it enters comes out
        // not a number too, and a file read with two such tracks was written
        // with three.
        mdx::Track<T> scratch;
        u32 dropped = 0;
        const mdx::Track<T>& track = FiniteKeys(source, perKey, scratch, dropped);
        if (dropped != 0) {
            out_.warn(DiagCode::AnimTrackApproximated,
                      "a track holds " + std::to_string(dropped) +
                          " key(s) that are not numbers; they are left out",
                      ElementRef(ElementKind::Track, kInvalidIndex));
        }
        if (track.timestamps.empty()) {
            return;
        }

        // Reserved rather than committed: a channel nothing drives is noise in a
        // format whose whole animation model is "the table declares, the tracks
        // move". `nextFreeId` is pure, so not committing costs nothing.
        const u32 id = model_.animChannels.nextFreeId();
        bool used = false;

        if (track.globalSequenceId != kNoGlobalSequence) {
            const u32 clip = globalClipFor(track.globalSequenceId);
            if (clip == kInvalidIndex) {
                out_.warn(DiagCode::AnimTrackDropped,
                          "a track names global sequence " +
                              std::to_string(track.globalSequenceId) + ", which the model lacks",
                          ElementRef(ElementKind::Track, kInvalidIndex));
                return;
            }
            clips_[clip].containers[0].subTracks.push_back(mdx_slice::WholeTrack(track, id));
            used = true;
        } else {
            for (const Window& window : windows_) {
                SubTrack sub;
                if (mdx_slice::SliceWindow(track, id, window, sub)) {
                    clips_[window.clip].containers[0].subTracks.push_back(std::move(sub));
                    used = true;
                }
            }
        }

        if (!used) {
            return;
        }
        AnimChannel channel;
        channel.id = id;
        channel.target = target;
        channel.valueType = kType;
        model_.animChannels.add(channel);
    }

    u32 nodeOf(u32 objectId) const {
        if (context_.byObjectId == nullptr) {
            return kInvalidNode;
        }
        const auto found = context_.byObjectId->find(objectId);
        return found == context_.byObjectId->end() ? kInvalidNode : found->second;
    }

    static TrackTarget nodeTarget(u32 node, Channel channel, u32 sub = 0) {
        TrackTarget target;
        target.kind = TrackTarget::Kind::Node;
        target.node = node;
        target.channel = channel;
        target.sub = sub;
        return target;
    }

    /// The TRS every node kind carries.
    void addNodeTracks() {
        const auto visit = [this](const mdx::Node& node) {
            const u32 index = nodeOf(node.objectId);
            if (index == kInvalidNode) {
                return;
            }
            addTrack(node.translationTracks, nodeTarget(index, Channel::Translation));
            addTrack(node.rotationTracks, nodeTarget(index, Channel::Rotation));
            addTrack(node.scalingTracks, nodeTarget(index, Channel::Scale));
        };
        for (const mdx::Bone& item : source_.bones) {
            visit(item.node);
        }
        for (const mdx::Helper& item : source_.helpers) {
            visit(item.node);
        }
        for (const mdx::Light& item : source_.lights) {
            visit(item.node);
        }
        for (const mdx::Attachment& item : source_.attachments) {
            visit(item.node);
        }
        for (const mdx::ParticleEmitter& item : source_.particleEmitters) {
            visit(item.node);
        }
        for (const mdx::ParticleEmitter2& item : source_.particleEmitters2) {
            visit(item.node);
        }
        for (const mdx::CornEmitter& item : source_.cornEmitters) {
            visit(item.node);
        }
        for (const mdx::RibbonEmitter& item : source_.ribbonEmitters) {
            visit(item.node);
        }
        for (const mdx::EventObject& item : source_.eventObjects) {
            visit(item.node);
        }
        for (const mdx::CollisionShape& item : source_.collisionShapes) {
            visit(item.node);
        }
    }

    /// What each node kind animates beyond its transform. An emitter's own
    /// properties are `addEmitterPropertyTracks`'.
    void addKindTracks() {
        for (const mdx::Light& light : source_.lights) {
            const u32 node = nodeOf(light.node.objectId);
            if (node == kInvalidNode) {
                continue;
            }
            addTrack(SwapRedBlue(light.colorTracks), nodeTarget(node, Channel::Color));
            addTrack(light.intensityTracks, nodeTarget(node, Channel::Intensity));
            addTrack(light.attenuationStartTracks, nodeTarget(node, Channel::AttenuationStart));
            addTrack(light.attenuationEndTracks, nodeTarget(node, Channel::AttenuationEnd));
            addTrack(light.visibilityTracks, nodeTarget(node, Channel::Visibility));
            // A WC3 light carries a second colour and intensity for its ambient
            // term. Same channel, `sub` 1 — which is what `sub` is for on a node.
            addTrack(SwapRedBlue(light.ambientColorTracks), nodeTarget(node, Channel::Color, 1));
            addTrack(light.ambientIntensityTracks, nodeTarget(node, Channel::Intensity, 1));
            // 3.0's shadow range (v1300) and distance falloff (v1600).
            addTrack(light.shadowCastingStartTracks, nodeTarget(node, Channel::ShadowCastingStart));
            addTrack(light.shadowCastingEndTracks, nodeTarget(node, Channel::ShadowCastingEnd));
            addTrack(light.quadraticFalloffTracks, nodeTarget(node, Channel::QuadraticFalloff));
            addTrack(light.linearFalloffTracks, nodeTarget(node, Channel::LinearFalloff));
            addTrack(light.dampingTracks, nodeTarget(node, Channel::Damping));
        }
        for (const mdx::Attachment& attachment : source_.attachments) {
            const u32 node = nodeOf(attachment.node.objectId);
            if (node != kInvalidNode) {
                addTrack(attachment.visibilityTracks, nodeTarget(node, Channel::Visibility));
            }
        }
        for (const mdx::ParticleEmitter& emitter : source_.particleEmitters) {
            const u32 node = nodeOf(emitter.node.objectId);
            if (node != kInvalidNode) {
                addTrack(emitter.visibilityTracks, nodeTarget(node, Channel::Visibility));
            }
        }
        for (const mdx::ParticleEmitter2& emitter : source_.particleEmitters2) {
            const u32 node = nodeOf(emitter.node.objectId);
            if (node != kInvalidNode) {
                addTrack(emitter.visibilityTracks, nodeTarget(node, Channel::Visibility));
            }
        }
        for (const mdx::RibbonEmitter& ribbon : source_.ribbonEmitters) {
            const u32 node = nodeOf(ribbon.node.objectId);
            if (node == kInvalidNode) {
                continue;
            }
            addTrack(SwapRedBlue(ribbon.colorTracks), nodeTarget(node, Channel::Color));
            addTrack(ribbon.alphaTracks, nodeTarget(node, Channel::Alpha));
            addTrack(ribbon.textureSlotTracks, nodeTarget(node, Channel::TextureIndex));
            addTrack(ribbon.visibilityTracks, nodeTarget(node, Channel::Visibility));
        }
        for (std::size_t c = 0; c < source_.cameras.size(); ++c) {
            if (c >= context_.cameraNodes.size() || context_.cameraNodes[c] == kInvalidNode) {
                continue;
            }
            const mdx::Camera& camera = source_.cameras[c];
            const u32 node = context_.cameraNodes[c];
            addTrack(camera.positionTracks, nodeTarget(node, Channel::Translation));
            addTrack(camera.targetPositionTracks, nodeTarget(node, Channel::Target));
            addTrack(camera.targetRotationTracks, nodeTarget(node, Channel::Roll));
            addTrack(camera.visibilityTracks, nodeTarget(node, Channel::Visibility));
            // 3.0's depth of field, keyed only: the payload keeps the game's rests.
            addTrack(camera.focusDistanceTracks, nodeTarget(node, Channel::FocusDistance));
            addTrack(camera.focalLengthTracks, nodeTarget(node, Channel::FocalLength));
            addTrack(camera.fStopTracks, nodeTarget(node, Channel::FStop));
        }
    }

    /// Per-layer material tracks, once per profile the layer belongs to.
    void addLayerTracks() {
        for (const Context::ProfileLayers& profileLayers : context_.layerOrdinals) {
            ProfileMaterialSet* set = model_.setFor(profileLayers.profile);
            if (set == nullptr) {
                continue;
            }
            for (std::size_t m = 0; m < source_.materials.size(); ++m) {
                if (m >= profileLayers.byMaterial.size() || m >= set->slotBindings.size()) {
                    continue;
                }
                const u32 material = set->slotBindings[m].byLook.empty()
                                         ? kInvalidIndex
                                         : set->slotBindings[m].byLook[0];
                if (material >= set->materials.size()) {
                    continue;
                }
                addOneMaterial(source_.materials[m], profileLayers.byMaterial[m],
                               profileLayers.profile, static_cast<u32>(m),
                               set->materials[material]);
            }
        }
    }

    void addOneMaterial(const mdx::Material& source, const std::vector<u32>& ordinals,
                        ProfileId profile, u32 slot, Material& material) {
        for (std::size_t l = 0; l < source.layers.size() && l < ordinals.size(); ++l) {
            const u32 ordinal = ordinals[l];
            if (ordinal == kInvalidIndex) {
                continue;
            }
            const mdx::Layer& layer = source.layers[l];

            TrackTarget target;
            target.kind = TrackTarget::Kind::MaterialLayer;
            target.material.profile = profile;
            target.material.slot = slot;
            target.material.look = 0;
            target.sub = ordinal;

            target.channel = Channel::Alpha;
            addTrack(layer.alphaTracks, target);
            target.channel = Channel::TextureIndex;
            addTrack(FlipbookOf(layer), target);
            addSlotFlipbooks(layer, target);
            target.channel = Channel::Emissive;
            addTrack(layer.emissiveGainTracks, target);

            addFresnelTracks(layer, profile, slot, ordinal, material);
            addUvTracks(layer, profile, slot, ordinal, material);
        }
    }

    /// A layer's flipbook, where the parser left it. A v800 layer keys its own
    /// KMTF; the parser moves a v900–1000 layer's onto its sub-textures
    /// (`upgradeMaterials`) and reads a v1100 layer's there directly. Slot 0 is
    /// the colour map, which is what the layer's texture is.
    static const mdx::Track<u32>& FlipbookOf(const mdx::Layer& layer) {
        if (layer.textureIdTracks.isUsed || layer.subTextures.empty()) {
            return layer.textureIdTracks;
        }
        return layer.subTextures[0].tracks;
    }

    /// An HD layer can flipbook its other slots too (normal, ORM, emissive,
    /// team colour, reflections), each on its own channel
    /// (`LayerTextureChannel`). The slots are read by position, as the
    /// renderer reads them; one past the sixth has no channel and is reported.
    void addSlotFlipbooks(const mdx::Layer& layer, TrackTarget target) {
        std::string dropped;
        for (std::size_t s = 1; s < layer.subTextures.size(); ++s) {
            if (!layer.subTextures[s].tracks.isUsed) {
                continue;
            }
            target.channel = LayerTextureChannel(static_cast<u32>(s));
            if (target.channel == Channel::Count) {
                dropped += (dropped.empty() ? "" : ", ") + std::to_string(s);
                continue;
            }
            addTrack(layer.subTextures[s].tracks, target);
        }
        if (!dropped.empty()) {
            out_.warn(DiagCode::AnimTrackDropped,
                      "layer " + std::to_string(target.sub) + " flipbooks texture slot(s) " +
                          dropped + ", which no layer track names",
                      ElementRef(ElementKind::Slot, target.material.slot),
                      target.material.profile);
        }
    }

    void addFresnelTracks(const mdx::Layer& layer, ProfileId profile, u32 slot, u32 ordinal,
                          Material& material) {
        const bool keyed = layer.fresnelColorTracks.isUsed || layer.fresnelAlphaTracks.isUsed ||
                           layer.fresnelTeamColorTracks.isUsed;
        if (!keyed) {
            return;
        }
        // The material import makes a fresnel feature only where the static
        // strength is non-zero; one keyed from zero gets its feature here, at
        // the layer's statics as that import states them (`addFresnel`), so the
        // export writes the keys back.
        u32 feature = FeatureIdFor(material, FeatureKind::Fresnel, ordinal);
        if (feature == kInvalidIndex) {
            CommonMaterial& common = material.InitCommon();
            FresnelFeature fresnel;
            fresnel.color = layer.fresnelColor;
            fresnel.exponent = 2.0f;
            fresnel.outMin = 0.0f;
            fresnel.outMax = layer.fresnelOpacity;
            fresnel.teamColor = layer.fresnelTeamColor;
            MaterialFeature made;
            made.id = NextFeatureId(common.features);
            made.layer = ordinal;
            made.payload = fresnel;
            common.features.push_back(made);
            feature = made.id;
        }
        TrackTarget target;
        target.kind = TrackTarget::Kind::MaterialFeature;
        target.material.profile = profile;
        target.material.slot = slot;
        target.material.look = 0;
        target.sub = feature;

        target.channel = Channel::Color;
        addTrack(layer.fresnelColorTracks, target);
        target.channel = Channel::Alpha;
        addTrack(layer.fresnelAlphaTracks, target);
        target.channel = Channel::Weight;
        addTrack(layer.fresnelTeamColorTracks, target);
    }

    void addUvTracks(const mdx::Layer& layer, ProfileId profile, u32 slot, u32 ordinal,
                     Material& material) {
        if (layer.textureAnimationId >= source_.textureAnimations.size()) {
            return; // Including MDX's own -1 for "none".
        }
        const mdx::TextureAnimation& animation =
            source_.textureAnimations[layer.textureAnimationId];
        if (!animation.translationTracks.isUsed && !animation.rotationTracks.isUsed &&
            !animation.scalingTracks.isUsed) {
            return;
        }
        const u32 feature = FeatureIdFor(material, FeatureKind::UvAnimation, ordinal);

        TrackTarget target;
        target.kind = TrackTarget::Kind::MaterialFeature;
        target.material.profile = profile;
        target.material.slot = slot;
        target.material.look = 0;
        target.sub = feature;

        target.channel = Channel::UvTranslate;
        addTrack(animation.translationTracks, target);
        target.channel = Channel::UvRotate;
        addTrack(animation.rotationTracks, target);
        target.channel = Channel::UvScale;
        addTrack(animation.scalingTracks, target);
    }

    /// `GeosetAnimation` keys a **geoset**, which is a section (§5.5). This
    /// converter makes one mesh per geoset, so the mesh index is the geoset id
    /// and the section is its only one.
    void addGeosetAnimationTracks() {
        for (const mdx::GeosetAnimation& animation : source_.geosetAnimations) {
            if (animation.geosetId >= model_.meshes.size() ||
                model_.meshes[animation.geosetId].sections.empty()) {
                out_.warn(DiagCode::AnimTrackDropped,
                          "a geoset animation names geoset " + std::to_string(animation.geosetId) +
                              ", which the model does not have",
                          ElementRef(ElementKind::Mesh, animation.geosetId));
                continue;
            }
            TrackTarget target;
            target.kind = TrackTarget::Kind::Section;
            target.mesh = animation.geosetId;
            target.sub = 0;

            target.channel = Channel::Alpha;
            addTrack(animation.alphaTracks, target);
            target.channel = Channel::Color;
            addTrack(SwapRedBlue(animation.colorTracks), target);
        }
    }

    /// An `EventObject`'s KEVT times, sorted into the clip whose window holds
    /// each one. The node is the where, the key is the when (§10.8).
    void addEvents() {
        for (const mdx::EventObject& event : source_.eventObjects) {
            const u32 node = nodeOf(event.node.objectId);
            if (node == kInvalidNode) {
                continue;
            }
            if (event.globalSequenceId != kNoGlobalSequence) {
                const u32 clip = globalClipFor(event.globalSequenceId);
                if (clip == kInvalidIndex) {
                    continue;
                }
                for (u32 time : event.eventTrackTimes) {
                    clips_[clip].events.push_back(
                        ClipEvent{Seconds(static_cast<f32>(time)), node, event.node.name, 0});
                }
                continue;
            }
            for (u32 time : event.eventTrackTimes) {
                for (const Window& window : windows_) {
                    if (static_cast<f32>(time) < window.start ||
                        static_cast<f32>(time) > window.end) {
                        continue;
                    }
                    clips_[window.clip].events.push_back(ClipEvent{
                        Seconds(static_cast<f32>(time) - window.start), node, event.node.name, 0});
                }
            }
        }
    }

    /// The Warcraft III emitter systems' own property tracks (§10.9), as
    /// `EmitterProperty` channels on their nodes.
    ///
    /// Last, and in this order, because a global sequence only these key gets
    /// its auto-play clip here: every clip the tracks above made keeps its
    /// place, and the clips these make land where the pass that only reserved
    /// them -- before the systems were WEM's -- put them.
    void addEmitterPropertyTracks() {
        const auto target = [](u32 node, auto property) {
            return nodeTarget(node, Channel::EmitterProperty,
                              EmitterPropertySub(static_cast<u32>(property)));
        };
        for (const mdx::ParticleEmitter& emitter : source_.particleEmitters) {
            const u32 node = nodeOf(emitter.node.objectId);
            if (node == kInvalidNode) {
                continue;
            }
            using P = Wc3Particle1Property;
            addTrack(emitter.emissionRateTracks, target(node, P::EmissionRate));
            addTrack(emitter.gravityTracks, target(node, P::Gravity));
            addTrack(emitter.longitudeTracks, target(node, P::Longitude));
            addTrack(emitter.latitudeTracks, target(node, P::Latitude));
            addTrack(emitter.lifespanTracks, target(node, P::Lifespan));
            addTrack(emitter.speedTracks, target(node, P::Speed));
        }
        for (const mdx::ParticleEmitter2& emitter : source_.particleEmitters2) {
            const u32 node = nodeOf(emitter.node.objectId);
            if (node == kInvalidNode) {
                continue;
            }
            using P = Wc3Particle2Property;
            addTrack(emitter.speedTracks, target(node, P::Speed));
            addTrack(emitter.variationTracks, target(node, P::Variation));
            addTrack(emitter.latitudeTracks, target(node, P::Latitude));
            addTrack(emitter.gravityTracks, target(node, P::Gravity));
            addTrack(emitter.emissionRateTracks, target(node, P::EmissionRate));
            addTrack(emitter.lengthTracks, target(node, P::Length));
            addTrack(emitter.widthTracks, target(node, P::Width));
        }
        for (const mdx::RibbonEmitter& ribbon : source_.ribbonEmitters) {
            const u32 node = nodeOf(ribbon.node.objectId);
            if (node == kInvalidNode) {
                continue;
            }
            addTrack(ribbon.heightAboveTracks, target(node, Wc3RibbonProperty::HeightAbove));
            addTrack(ribbon.heightBelowTracks, target(node, Wc3RibbonProperty::HeightBelow));
        }
        // A PopcornFX emitter's multipliers, and the three it shares a channel
        // for. Its tracks were not imported at all before its kind existed, so
        // appending them here moves no earlier clip.
        for (const mdx::CornEmitter& emitter : source_.cornEmitters) {
            const u32 node = nodeOf(emitter.node.objectId);
            if (node == kInvalidNode) {
                continue;
            }
            using P = Wc3CornProperty;
            addTrack(emitter.lifeSpanTracks, target(node, P::Lifespan));
            addTrack(emitter.emissionRateTracks, target(node, P::EmissionRate));
            addTrack(emitter.speedTracks, target(node, P::Speed));
            addTrack(SwapRedBlue(emitter.colorTracks), nodeTarget(node, Channel::Color));
            addTrack(emitter.alphaTracks, nodeTarget(node, Channel::Alpha));
            addTrack(emitter.visibilityTracks, nodeTarget(node, Channel::Visibility));
        }
    }

    void commit() {
        for (Clip& clip : clips_) {
            document_.clips.push_back(std::move(clip));
        }
    }

    const mdx::Model& source_;
    const Context& context_;
    Document& document_;
    Model& model_;
    u32 modelIndex_;
    Diagnostics& out_;

    std::vector<Clip> clips_;
    std::vector<Window> windows_;
    std::vector<std::pair<u32, u32>> globalClips_;
};

} // namespace

void Import(const mdx::Model& source, const Context& context, Document& document, u32 model,
            Diagnostics& out) {
    if (model >= document.models.size()) {
        return;
    }
    Builder(source, context, document, model, out).run();
}

// ============================================================================
// Export — clips onto MDX's one global timeline (§10.8.3)
//
// Laid out afresh, whatever the clips were imported with: the animations in
// list order, 1000 ms apart, and the global loops numbered as listed. A clip
// plays the same anywhere on the timeline, because the game reads only the
// keys inside a sequence's own window; so an imported clip writes those and
// leaves the bracket keys of its neighbours behind, and every other clip is
// keyed at its edges with what it shows there.
// ============================================================================

bool IsGlobalLoop(const Clip& clip) {
    // The three-format unification, read backwards: an auto-play clip on a
    // clock that is not the host play's is what a global sequence is.
    return hasFlag(clip.flags, ClipFlags::AutoPlay) && hasFlag(clip.flags, ClipFlags::WorldClocked);
}

std::vector<u32> ClipSequences(const Document& document, u32 model) {
    std::vector<u32> sequence(document.clips.size(), kInvalidIndex);
    u32 next = 0;
    for (std::size_t c = 0; c < document.clips.size(); ++c) {
        const Clip& clip = document.clips[c];
        if (clip.model == model && !IsGlobalLoop(clip)) {
            sequence[c] = next++;
        }
    }
    return sequence;
}

namespace {

constexpr f32 kMilliseconds = 1000.0f;

/// The order a written track's times are in: signed (`mdx::keyTime`).
bool EarlierKey(u32 a, u32 b) {
    return mdx::keyTime(a) < mdx::keyTime(b);
}

u32 Milliseconds(f32 seconds) {
    const f32 ms = seconds * kMilliseconds;
    return ms <= 0.0f ? 0u : static_cast<u32>(ms + 0.5f);
}

mdx::InterpolationType MdxInterp(Interpolation interp) {
    switch (interp) {
    case Interpolation::Step:
        return mdx::InterpolationType::None;
    case Interpolation::Hermite:
        return mdx::InterpolationType::Hermite;
    case Interpolation::Bezier:
        return mdx::InterpolationType::Bezier;
    case Interpolation::Linear:
    case Interpolation::Slerp:
    case Interpolation::Count:
        break;
    }
    // A quaternion's Linear IS a shortest-arc slerp in the engine, which is why
    // the import collapsed the two — this is that statement read backwards.
    return mdx::InterpolationType::Linear;
}

/// One channel's keys, gathered off every clip that drives it and rebased onto
/// the global timeline.
struct MergedTrack {
    bool used = false;
    Interpolation interp = Interpolation::Linear;
    u32 globalSequenceId = mdx::Track<f32>::kNoGlobalSequence;
    /// Absolute milliseconds, ascending, unique. Signed, as the game reads a
    /// key's time (`mdx::keyTime`): a key before 0 stays before it.
    std::vector<i32> times;
    std::vector<const u8*> keys; ///< One pointer per key, into the sub-track's bytes.
    u32 valuesPerKey = 1;
    std::size_t valueSize = 0;

    /// Claim @p time for @p key. The FIRST claim wins: a clip that keys one
    /// millisecond twice writes it once.
    void add(i32 time, const u8* key) {
        pending.emplace_back(time, key);
    }

    /// Ascending by time, one key per time. Stable, so "first claim wins" means
    /// the clip that appeared first in the document.
    void finish() {
        std::stable_sort(pending.begin(), pending.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
        times.clear();
        keys.clear();
        for (const auto& [time, key] : pending) {
            if (!times.empty() && times.back() == time) {
                continue;
            }
            times.push_back(time);
            keys.push_back(key);
        }
        used = !times.empty();
    }

    /// A key the export made up rather than found -- a window edge -- sized
    /// for `valuesPerKey`, its tangents zero. Stable addresses, so `keys` may
    /// point into it.
    const u8* own(std::vector<u8> value) {
        value.resize(valuesPerKey * valueSize, 0);
        synthesized.push_back(std::move(value));
        return synthesized.back().data();
    }

    std::vector<std::pair<i32, const u8*>> pending;
    std::deque<std::vector<u8>> synthesized;
};

/// @p track's value at @p time (seconds) the way its source plays it: the
/// first key held before it and the last past it, stepped or lerped between
/// (a quaternion the short way round, a tangent stream on its values alone).
std::vector<u8> SampleValue(const SubTrack& track, geom::AttrType type, f32 time) {
    const std::size_t size = geom::AttrTypeSize(type);
    const std::size_t stride = ValuesPerKey(track.interp) * size;
    const auto at = [&](std::size_t key) { return track.values.data() + key * stride; };

    std::size_t after = 0;
    while (after < track.times.size() && track.times[after] <= time) {
        ++after;
    }
    if (after == 0) {
        return std::vector<u8>(at(0), at(0) + size);
    }
    const std::size_t before = after - 1;
    if (after >= track.times.size() || track.interp == Interpolation::Step) {
        return std::vector<u8>(at(before), at(before) + size);
    }
    const f32 span = track.times[after] - track.times[before];
    const f32 alpha = span > 0.0f ? (time - track.times[before]) / span : 0.0f;
    std::vector<u8> out(at(before), at(before) + size);
    switch (type) {
    case geom::AttrType::F32:
    case geom::AttrType::F32x2:
    case geom::AttrType::F32x3:
    case geom::AttrType::F32x4: {
        for (std::size_t i = 0; i < size / sizeof(f32); ++i) {
            f32 a = 0, b = 0;
            std::memcpy(&a, at(before) + i * sizeof(f32), sizeof(f32));
            std::memcpy(&b, at(after) + i * sizeof(f32), sizeof(f32));
            const f32 v = a + (b - a) * alpha;
            std::memcpy(out.data() + i * sizeof(f32), &v, sizeof(f32));
        }
        break;
    }
    case geom::AttrType::Quat: {
        f32 a[4], b[4], v[4];
        std::memcpy(a, at(before), sizeof(a));
        std::memcpy(b, at(after), sizeof(b));
        const f32 sign = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3] < 0.0f ? -1.0f : 1.0f;
        f32 length = 0.0f;
        for (int i = 0; i < 4; ++i) {
            v[i] = a[i] + (sign * b[i] - a[i]) * alpha;
            length += v[i] * v[i];
        }
        length = std::sqrt(length);
        for (int i = 0; i < 4; ++i) {
            v[i] = length > 0.0f ? v[i] / length : v[i];
        }
        std::memcpy(out.data(), v, sizeof(v));
        break;
    }
    default:
        break;
    }
    return out;
}

/// A channel that says its UV state the way an `.m3` layer does
/// (`mdx_uv::IsMdxSpelling` says which), restated in MDX's spelling key by key
/// through `mdx_uv::DecodeKey`, which holds the mapping.
///
/// Without this the merged bytes reached `Emit` unread and were decoded as
/// whatever the destination track holds: a two-float offset as a `Vector3f`
/// and a three-float angle as a `Quaternion`, both four bytes past the end of
/// the key. A Heroes crystal exported a texture rotation of
/// (0, 6.28, 0, -7.9e11) -- degenerate, and unnormalisable -- and every
/// crossed scroll left its last key with a junk z.
MergedTrack MdxUvTrack(const MergedTrack& source, const AnimChannel& channel) {
    MergedTrack out;
    out.used = source.used;
    // No `.m3` stream carries tangents, so a converted track is never smooth;
    // a source that says otherwise loses them rather than pairing a quaternion
    // with an euler tangent.
    out.interp = ValuesPerKey(source.interp) > 1 ? Interpolation::Linear : source.interp;
    out.globalSequenceId = source.globalSequenceId;
    out.times = source.times;
    out.valuesPerKey = 1;
    const Channel kind = channel.target.channel;
    const geom::AttrType written =
        kind == Channel::UvRotate ? geom::AttrType::Quat : geom::AttrType::F32x3;
    out.valueSize = geom::AttrTypeSize(written);
    for (const u8* key : source.keys) {
        out.keys.push_back(out.own(
            mdx_uv::EncodeKey(kind, written, mdx_uv::DecodeKey(kind, channel.valueType, key))));
    }
    return out;
}

/// Writes a merged track into `dst`, decoding `T` out of the raw value bytes.
template <class T>
void Emit(const MergedTrack& merged, mdx::Track<T>& dst) {
    if (!merged.used || merged.times.empty()) {
        return;
    }
    dst.isUsed = true;
    dst.interpolationType = MdxInterp(merged.interp);
    dst.globalSequenceId = merged.globalSequenceId;
    dst.timestamps.assign(merged.times.begin(), merged.times.end()); // the bit pattern
    dst.keyCount = merged.times.size();
    dst.keys_data.clear();
    dst.keys_data.reserve(merged.times.size() * merged.valuesPerKey);
    for (const u8* key : merged.keys) {
        for (u32 v = 0; v < merged.valuesPerKey; ++v) {
            T value{};
            std::memcpy(&value, key + v * sizeof(T), sizeof(T));
            dst.keys_data.push_back(value);
        }
    }
}

class Exporter {
public:
    Exporter(const Document& document, u32 modelIndex, ProfileId profile,
             const ExportContext& context, mdx::Model& out, Diagnostics& diagnostics)
        : document_(document), model_(document.models[modelIndex]), modelIndex_(modelIndex),
          profile_(profile), context_(context), out_(out), diagnostics_(diagnostics) {}

    void run() {
        releaseTextureAnimationIds();
        buildWindows();
        buildVisibilityGates();
        claimKeyedUvLayers();
        for (const AnimChannel& channel : model_.animChannels.channels) {
            // A stage's own channels are the editor's; an export's bake consumes them.
            if (!IsStageChannel(channel.target)) {
                emitChannel(channel);
            }
        }
        emitStandingVisibilityGates();
        emitStandingUvTransforms();
        emitBindOrientations();
        emitEvents();
    }

private:
    /// Where one clip sits on the global timeline, or which global sequence it
    /// IS. Exactly one of the two.
    struct Window {
        u32 clip = kInvalidIndex;
        /// What it plays: the document's clip, or for a global loop the copy
        /// with its ends keyed.
        const Clip* played = nullptr;
        u32 start = 0; ///< Milliseconds. Meaningless for a global-sequence clip.
        u32 end = 0;   ///< Milliseconds, inclusive. Same.
        u32 globalSequenceId = mdx::Track<f32>::kNoGlobalSequence;
    };

    /// Between two sequences on the timeline, and before the first.
    static constexpr u32 kTimelineGap = 1000;

    /// The TXAN table is built here, from the UV features: the document keeps
    /// no copy of the source file's. A material written from its native block
    /// still names the SOURCE ids, and everything below reads an id under the
    /// table's size as an entry this export already handed out — so a kept id
    /// joined whatever landed there first: another layer's scroll, or the entry
    /// its own feature was handed, which it then wrote into.
    void releaseTextureAnimationIds() {
        for (mdx::Material& material : out_.materials) {
            for (mdx::Layer& layer : material.layers) {
                layer.textureAnimationId = mdx_core::kNoTextureAnimation;
            }
        }
    }

    void buildWindows() {
        // The timeline is the export's to lay out: every animation in list
        // order, the first at 1000 ms and each next one 1000 ms past the end of
        // the one before; every global loop numbered as it is listed. Nothing a
        // clip was imported with places it, so a list reordered, a clip
        // stretched or one made in an editor writes the same way.
        const std::vector<u32>& sequenceOf = context_.clipSequence;
        u32 sequenceCount = 0;
        for (const u32 sequence : sequenceOf) {
            if (sequence != kInvalidIndex) {
                sequenceCount = std::max(sequenceCount, sequence + 1u);
            }
        }
        out_.sequences.resize(sequenceCount);

        u32 next = kTimelineGap;
        for (std::size_t c = 0; c < document_.clips.size(); ++c) {
            const Clip& clip = document_.clips[c];
            if (clip.model != modelIndex_) {
                continue;
            }
            Window window;
            window.clip = static_cast<u32>(c);
            window.played = &clip;

            if (IsGlobalLoop(clip)) {
                // Its whole cycle stated, ends keyed: what it plays does not
                // hang on how a reader wraps a loop it was not numbered in.
                loops_.push_back(clip);
                KeyLoopEnds(model_.animChannels, loops_.back());
                window.played = &loops_.back();
                window.globalSequenceId = static_cast<u32>(out_.globalSequences.size());
                out_.globalSequences.push_back(Milliseconds(clip.duration));
                windows_.push_back(window);
                continue;
            }
            if (c >= sequenceOf.size() || sequenceOf[c] >= out_.sequences.size()) {
                continue; // The map gives it no sequence.
            }

            mdx::Sequence sequence;
            sequence.name = clip.name;
            sequence.intervalStart = next;
            sequence.intervalEnd = next + Milliseconds(clip.duration);
            next = sequence.intervalEnd + kTimelineGap;
            if (!clip.looping) {
                sequence.flags = mdx::Sequence::Flag::NonLooping;
            }
            sequence.moveSpeed = ClipMoveSpeed(clip);
            sequence.rarity = ClipRarity(clip);
            sequence.syncPoint = static_cast<u32>(clip.native.value("syncPoint", 0));
            // The clip's own extent when it has one, and the model's when it
            // does not — a clip from another format, or one an editor made.
            // Conservative either way, which is the direction a bound may err.
            if (HasExtent(clip.bounds)) {
                sequence.extent.minimum = clip.bounds.minimum;
                sequence.extent.maximum = clip.bounds.maximum;
                sequence.extent.boundsRadius = clip.bounds.sphereRadius;
            } else {
                sequence.extent = out_.modelExtent; // the model's, as `toMdx` wrote it
            }

            window.start = sequence.intervalStart;
            window.end = sequence.intervalEnd;
            windows_.push_back(window);
            out_.sequences[sequenceOf[c]] = std::move(sequence);
        }
    }

    /// Every sub-track driving `channel`, merged onto the timeline.
    MergedTrack gather(const AnimChannel& channel) const {
        MergedTrack merged;
        merged.valueSize = geom::AttrTypeSize(channel.valueType);

        struct Part {
            const Window* window;
            const Clip* clip;
            const SubTrack* track;
        };
        std::vector<Part> parts;
        for (const Window& window : windows_) {
            const Clip& clip = *window.played;
            for (const SubTrackContainer& container : clip.containers) {
                const SubTrack* track = container.find(channel.id);
                if (track == nullptr || track->times.empty()) {
                    continue;
                }
                if (!track->wellSized(channel.valueType)) {
                    diagnostics_.warn(DiagCode::AnimTrackDropped,
                                      "a sub-track of clip '" + clip.name +
                                          "' is not sized for its channel",
                                      ElementRef(ElementKind::Track, channel.id), profile_);
                    continue;
                }
                parts.push_back(Part{&window, &clip, track});
            }
        }
        if (parts.empty()) {
            return merged;
        }

        // One MDX track runs on one clock. A StarCraft II loop may key what the
        // animations key too, and it plays under them, so theirs are written:
        // the loop's own times would land inside whichever sequence is there.
        const auto clockOf = [](const Part& part) { return part.window->globalSequenceId; };
        const bool played = std::any_of(parts.begin(), parts.end(), [&](const Part& part) {
            return clockOf(part) == kNoGlobalSequence;
        });
        const u32 clock = played ? kNoGlobalSequence : clockOf(parts.front());
        std::erase_if(parts, [&](const Part& part) {
            if (clockOf(part) == clock) {
                return false;
            }
            diagnostics_.warn(DiagCode::AnimTrackDropped,
                              "loop '" + part.clip->name +
                                  "' keys a channel that plays on another clock; its keys are left out",
                              ElementRef(ElementKind::Track, channel.id), profile_);
            return true;
        });

        // One MDX track has one interpolation type, so clips that disagree
        // cannot all be written. The first clip that MOVES between its keys
        // names it: a step written over a ramp turns every key into a jolt,
        // where a ramp written over a step only softens a hold -- and "the
        // first clip wins" held most of the Thor through every sequence it
        // moved in, because a bone at rest in `Stand` stepped there. A
        // tangent stream survives only when every clip carries one. The rest
        // are named.
        merged.interp = parts.front().track->interp;
        for (const Part& part : parts) {
            if (part.track->interp != Interpolation::Step) {
                merged.interp = part.track->interp;
                break;
            }
        }
        for (const Part& part : parts) {
            if (ValuesPerKey(part.track->interp) < ValuesPerKey(merged.interp)) {
                merged.interp = Interpolation::Linear;
                break;
            }
        }
        merged.valuesPerKey = ValuesPerKey(merged.interp);
        merged.globalSequenceId = clock;
        for (const Part& part : parts) {
            if (MdxInterp(part.track->interp) != MdxInterp(merged.interp)) {
                diagnostics_.warn(DiagCode::AnimTrackApproximated,
                                  "clip '" + part.clip->name +
                                      "' interpolates a shared channel as " +
                                      ToString(part.track->interp) + "; written as " +
                                      ToString(merged.interp),
                                  ElementRef(ElementKind::Track, channel.id), profile_);
            }
        }
        // MDX has no TCB. The tangents the parameters produced are what is
        // written, so the curve survives and only how it was chosen does not.
        for (const Part& part : parts) {
            if (part.track->tcb.empty()) {
                continue;
            }
            diagnostics_.info(DiagCode::AnimTcbBaked,
                              "clip '" + part.clip->name +
                                  "' keys a channel with TCB; written as the Hermite tangents it gives",
                              ElementRef(ElementKind::Track, channel.id), profile_);
            break;
        }

        for (const Part& part : parts) {
            const Window& window = *part.window;
            const Clip& clip = *part.clip;
            const SubTrack& track = *part.track;
            const u32 stride = ValuesPerKey(track.interp) * static_cast<u32>(merged.valueSize);
            const bool global = window.globalSequenceId != kNoGlobalSequence;
            const u32 start = global ? 0u : window.start;
            const u32 end = global ? Milliseconds(clip.duration) : window.end;
            const auto at = [&](std::size_t k) { return track.values.data() + k * stride; };

            if (KeepsWindow(clip)) {
                // An `.mdx` clip's keys are what the game plays, and it reads
                // only those inside the playing window
                // (`CKeyFrameTrackBase::SetSequenceIndices`): they go where the
                // clip is placed now, and the bracket keys the import kept of
                // its neighbours stay behind. A loop's ends were keyed above.
                for (std::size_t k = 0; k < track.times.size(); ++k) {
                    const i32 ms =
                        static_cast<i32>(std::floor(track.times[k] * kMillisecondsPerSecond + 0.5f));
                    if (ms >= 0 && ms <= static_cast<i32>(end - start)) {
                        merged.add(static_cast<i32>(start) + ms, at(k));
                    }
                }
                continue;
            }

            // Any other source holds outside its keys and plays nothing past
            // its clip. Warcraft III reads every key inside a window as that
            // window's and has no default before the first or after the last,
            // so it gets the keys inside the window plus the value the source
            // shows at each edge the track does not key -- the start and end
            // key every Warcraft III track has to have. A key past the clip
            // is dropped: on the one timeline it lands in the next window and
            // plays there (the Thor's `Attack` keys ran six seconds past its
            // 3.7 s clip, through `Morph`).
            bool keyedStart = false;
            bool keyedEnd = false;
            std::vector<std::pair<u32, std::size_t>> inside; ///< (time, key)
            for (std::size_t k = 0; k < track.times.size(); ++k) {
                const f32 t = track.times[k];
                if (t < -1e-4f || t > clip.duration + 1e-4f) {
                    continue;
                }
                const u32 time = std::clamp(
                    start + static_cast<u32>(std::max(t, 0.0f) * kMillisecondsPerSecond + 0.5f),
                    start, end);
                keyedStart = keyedStart || time == start;
                keyedEnd = keyedEnd || time == end;
                inside.emplace_back(time, k);
            }

            // A made-up edge is the hold the source plays there, so on a
            // tangent stream it is written flat -- and so is the side of its
            // real neighbour that faces it, the one tangent that drives only
            // the made-up span. Zero tangents there would keep the neighbour's
            // own slope (a Hermite overshoot), bend a Bezier toward the origin
            // and send a squad toward a zero quaternion.
            const bool smooth = merged.valuesPerKey == 3u;
            const bool derivative =
                merged.interp == Interpolation::Hermite && channel.valueType != geom::AttrType::Quat;
            for (std::size_t i = 0; i < inside.size(); ++i) {
                const auto [time, k] = inside[i];
                const bool flatIn = smooth && !keyedStart && i == 0;
                const bool flatOut = smooth && !keyedEnd && i + 1 == inside.size();
                if (!flatIn && !flatOut) {
                    merged.add(static_cast<i32>(time), at(k));
                    continue;
                }
                merged.add(static_cast<i32>(time),
                           merged.own(Flattened(std::vector<u8>(at(k), at(k) + stride),
                                                merged.valueSize, derivative, flatIn, flatOut)));
            }
            const auto edge = [&](f32 t) {
                std::vector<u8> value = SampleValue(track, channel.valueType, t);
                return merged.own(smooth ? Flattened(std::move(value), merged.valueSize, derivative,
                                                     true, true)
                                         : std::move(value));
            };
            if (!keyedStart) {
                merged.add(static_cast<i32>(start), edge(0.0f));
            }
            if (!keyedEnd) {
                merged.add(static_cast<i32>(end), edge(clip.duration));
            }
        }
        // An `.mdx` track keyed outside every window is still a track: the game
        // plays its caller's default in each sequence, not the static field
        // (`InterpolateRetained`), and so does the sampler (`RestsOf`). Its one
        // key goes in the lead-in no window reaches, so the file says so too
        // (EmeraldRanger's geoset alphas, keyed once at 0 before Stand's 500).
        if (merged.pending.empty() && parts.front().window->globalSequenceId == kNoGlobalSequence &&
            KeepsWindow(*parts.front().clip) && !parts.front().track->values.empty()) {
            const SubTrack& track = *parts.front().track;
            const std::size_t size = std::min(track.values.size(), merged.valueSize);
            merged.add(0, merged.own(std::vector<u8>(track.values.begin(), track.values.begin() + size)));
        }
        merged.finish();
        return merged;
    }

    /// @p key, laid out `{value, inTan, outTan}`, with the named tangents made
    /// flat: zero when they are derivatives (@p derivative), and the key's own
    /// value when they are positions -- a Bezier handle, or a quaternion's
    /// squad control point, which is what both smooth modes are on a rotation.
    static std::vector<u8> Flattened(std::vector<u8> key, std::size_t valueSize, bool derivative,
                                     bool in, bool out) {
        key.resize(3 * valueSize, 0);
        const auto flatten = [&](std::size_t slot) {
            u8* tangent = key.data() + slot * valueSize;
            if (derivative) {
                std::fill(tangent, tangent + valueSize, u8{0});
            } else {
                std::copy(key.data(), key.data() + valueSize, tangent);
            }
        };
        if (in) {
            flatten(1);
        }
        if (out) {
            flatten(2);
        }
        return key;
    }

    void emitChannel(const AnimChannel& channel) {
        MergedTrack merged = gather(channel);
        if (!merged.used) {
            return;
        }
        switch (channel.target.kind) {
        case TrackTarget::Kind::Node:
            emitNodeChannel(channel, merged);
            break;
        case TrackTarget::Kind::MaterialLayer:
            emitLayerChannel(channel, merged);
            break;
        case TrackTarget::Kind::MaterialFeature:
            emitFeatureChannel(channel, merged);
            break;
        case TrackTarget::Kind::Section:
            emitSectionChannel(channel, merged);
            break;
        case TrackTarget::Kind::Physics: // the export bakes physics (WEM_PHYSICS_DESIGN.md §7)
        case TrackTarget::Kind::Native:  // an `.m3` record's own stream
        case TrackTarget::Kind::Count:
            break;
        }
    }

    // ---- node ---------------------------------------------------------------

    mdx::Node* nodeRecord(u32 wemNode) {
        if (wemNode >= context_.nodeSlots.size()) {
            return nullptr;
        }
        const ExportContext::NodeSlot& slot = context_.nodeSlots[wemNode];
        const u32 i = slot.index;
        switch (slot.slot) {
        case ExportContext::Slot::Bone:
            return i < out_.bones.size() ? &out_.bones[i].node : nullptr;
        case ExportContext::Slot::Helper:
            return i < out_.helpers.size() ? &out_.helpers[i].node : nullptr;
        case ExportContext::Slot::Light:
            return i < out_.lights.size() ? &out_.lights[i].node : nullptr;
        case ExportContext::Slot::Attachment:
            return i < out_.attachments.size() ? &out_.attachments[i].node : nullptr;
        case ExportContext::Slot::ParticleEmitter:
            return i < out_.particleEmitters.size() ? &out_.particleEmitters[i].node : nullptr;
        case ExportContext::Slot::ParticleEmitter2:
            return i < out_.particleEmitters2.size() ? &out_.particleEmitters2[i].node : nullptr;
        case ExportContext::Slot::RibbonEmitter:
            return i < out_.ribbonEmitters.size() ? &out_.ribbonEmitters[i].node : nullptr;
        case ExportContext::Slot::CornEmitter:
            return i < out_.cornEmitters.size() ? &out_.cornEmitters[i].node : nullptr;
        case ExportContext::Slot::EventObject:
            return i < out_.eventObjects.size() ? &out_.eventObjects[i].node : nullptr;
        case ExportContext::Slot::CollisionShape:
            return i < out_.collisionShapes.size() ? &out_.collisionShapes[i].node : nullptr;
        case ExportContext::Slot::Camera:
        case ExportContext::Slot::None:
            break;
        }
        return nullptr;
    }

    void emitNodeChannel(const AnimChannel& channel, const MergedTrack& merged) {
        const u32 wemNode = channel.target.node;
        if (wemNode >= context_.nodeSlots.size()) {
            return;
        }
        const ExportContext::NodeSlot& slot = context_.nodeSlots[wemNode];

        // A camera's tracks are not on a node chunk, because a camera is not one.
        if (slot.slot == ExportContext::Slot::Camera) {
            if (slot.index >= out_.cameras.size()) {
                return;
            }
            mdx::Camera& camera = out_.cameras[slot.index];
            switch (channel.target.channel) {
            case Channel::Translation:
                Emit(merged, camera.positionTracks);
                break;
            case Channel::Target:
                Emit(merged, camera.targetPositionTracks);
                break;
            case Channel::Roll:
                Emit(merged, camera.targetRotationTracks);
                break;
            case Channel::Visibility:
                Emit(merged, camera.visibilityTracks);
                break;
            case Channel::FocusDistance:
                Emit(merged, camera.focusDistanceTracks);
                break;
            case Channel::FocalLength:
                Emit(merged, camera.focalLengthTracks);
                break;
            case Channel::FStop:
                Emit(merged, camera.fStopTracks);
                break;
            default:
                break;
            }
            return;
        }

        // A section whose draw M3 gates on this bone becomes a geoset
        // animation, which is where a bone's visibility ends up in a format
        // that has no per-bone one.
        if (channel.target.channel == Channel::Visibility) {
            if (VisibilityGate* gate = gateFor(wemNode)) {
                emitGate(*gate, channel, merged);
                return;
            }
        }

        if (mdx::Node* node = nodeRecord(wemNode)) {
            switch (channel.target.channel) {
            case Channel::Translation:
                Emit(merged, node->translationTracks);
                return;
            case Channel::Rotation:
                Emit(merged, node->rotationTracks);
                return;
            case Channel::Scale:
                Emit(merged, node->scalingTracks);
                return;
            default:
                break;
            }
        }

        // Everything else is a property of the record the node became.
        switch (slot.slot) {
        case ExportContext::Slot::Light: {
            if (slot.index >= out_.lights.size()) {
                return;
            }
            mdx::Light& light = out_.lights[slot.index];
            // `sub` 1 is the ambient half of the same pair — the one place a
            // node animates two things of the same name.
            const bool ambient = channel.target.sub == 1;
            switch (channel.target.channel) {
            case Channel::Color: {
                mdx::Track<Vector3f>& color = ambient ? light.ambientColorTracks : light.colorTracks;
                Emit(merged, color);
                color = SwapRedBlue(std::move(color));
                return;
            }
            case Channel::Intensity:
                Emit(merged, ambient ? light.ambientIntensityTracks : light.intensityTracks);
                return;
            case Channel::AttenuationStart:
                Emit(merged, light.attenuationStartTracks);
                return;
            case Channel::AttenuationEnd:
                Emit(merged, light.attenuationEndTracks);
                return;
            case Channel::Visibility:
                Emit(merged, light.visibilityTracks);
                return;
            // Written from v1300/v1600 only (`mdx/writer.cpp`), like the
            // fields they key.
            case Channel::ShadowCastingStart:
                Emit(merged, light.shadowCastingStartTracks);
                return;
            case Channel::ShadowCastingEnd:
                Emit(merged, light.shadowCastingEndTracks);
                return;
            case Channel::QuadraticFalloff:
                Emit(merged, light.quadraticFalloffTracks);
                return;
            case Channel::LinearFalloff:
                Emit(merged, light.linearFalloffTracks);
                return;
            case Channel::Damping:
                Emit(merged, light.dampingTracks);
                return;
            default:
                break;
            }
            break;
        }
        case ExportContext::Slot::Attachment:
            if (channel.target.channel == Channel::Visibility &&
                slot.index < out_.attachments.size()) {
                Emit(merged, out_.attachments[slot.index].visibilityTracks);
                return;
            }
            break;
        case ExportContext::Slot::ParticleEmitter: {
            if (slot.index >= out_.particleEmitters.size()) {
                return;
            }
            mdx::ParticleEmitter& emitter = out_.particleEmitters[slot.index];
            if (channel.target.channel == Channel::Visibility) {
                Emit(merged, emitter.visibilityTracks);
                return;
            }
            if (channel.target.channel == Channel::EmitterProperty) {
                using P = Wc3Particle1Property;
                switch (static_cast<P>(EmitterPropertyOf(channel.target.sub))) {
                case P::EmissionRate:
                    Emit(merged, emitter.emissionRateTracks);
                    return;
                case P::Gravity:
                    Emit(merged, emitter.gravityTracks);
                    return;
                case P::Longitude:
                    Emit(merged, emitter.longitudeTracks);
                    return;
                case P::Latitude:
                    Emit(merged, emitter.latitudeTracks);
                    return;
                case P::Lifespan:
                    Emit(merged, emitter.lifespanTracks);
                    return;
                case P::Speed:
                    Emit(merged, emitter.speedTracks);
                    return;
                case P::Count:
                    break;
                }
            }
            break;
        }
        case ExportContext::Slot::ParticleEmitter2: {
            if (slot.index >= out_.particleEmitters2.size()) {
                return;
            }
            mdx::ParticleEmitter2& emitter = out_.particleEmitters2[slot.index];
            if (channel.target.channel == Channel::Visibility) {
                Emit(merged, emitter.visibilityTracks);
                return;
            }
            if (channel.target.channel == Channel::EmitterProperty) {
                using P = Wc3Particle2Property;
                switch (static_cast<P>(EmitterPropertyOf(channel.target.sub))) {
                case P::Speed:
                    Emit(merged, emitter.speedTracks);
                    return;
                case P::Variation:
                    Emit(merged, emitter.variationTracks);
                    return;
                case P::Latitude:
                    Emit(merged, emitter.latitudeTracks);
                    return;
                case P::Gravity:
                    Emit(merged, emitter.gravityTracks);
                    return;
                case P::EmissionRate:
                    Emit(merged, emitter.emissionRateTracks);
                    return;
                case P::Width:
                    Emit(merged, emitter.widthTracks);
                    return;
                case P::Length:
                    Emit(merged, emitter.lengthTracks);
                    return;
                case P::Count:
                    break;
                }
            }
            break;
        }
        case ExportContext::Slot::RibbonEmitter: {
            if (slot.index >= out_.ribbonEmitters.size()) {
                return;
            }
            mdx::RibbonEmitter& ribbon = out_.ribbonEmitters[slot.index];
            if (channel.target.channel == Channel::EmitterProperty) {
                switch (static_cast<Wc3RibbonProperty>(EmitterPropertyOf(channel.target.sub))) {
                case Wc3RibbonProperty::HeightAbove:
                    Emit(merged, ribbon.heightAboveTracks);
                    return;
                case Wc3RibbonProperty::HeightBelow:
                    Emit(merged, ribbon.heightBelowTracks);
                    return;
                case Wc3RibbonProperty::Count:
                    break;
                }
            }
            switch (channel.target.channel) {
            case Channel::Color:
                Emit(merged, ribbon.colorTracks);
                ribbon.colorTracks = SwapRedBlue(std::move(ribbon.colorTracks));
                return;
            case Channel::Alpha:
                Emit(merged, ribbon.alphaTracks);
                return;
            case Channel::TextureIndex:
                Emit(merged, ribbon.textureSlotTracks);
                return;
            case Channel::Visibility:
                Emit(merged, ribbon.visibilityTracks);
                return;
            default:
                break;
            }
            break;
        }
        case ExportContext::Slot::CornEmitter: {
            if (slot.index >= out_.cornEmitters.size()) {
                return;
            }
            mdx::CornEmitter& emitter = out_.cornEmitters[slot.index];
            if (channel.target.channel == Channel::EmitterProperty) {
                switch (static_cast<Wc3CornProperty>(EmitterPropertyOf(channel.target.sub))) {
                case Wc3CornProperty::Lifespan:
                    Emit(merged, emitter.lifeSpanTracks);
                    return;
                case Wc3CornProperty::EmissionRate:
                    Emit(merged, emitter.emissionRateTracks);
                    return;
                case Wc3CornProperty::Speed:
                    Emit(merged, emitter.speedTracks);
                    return;
                case Wc3CornProperty::Count:
                    break;
                }
            }
            switch (channel.target.channel) {
            case Channel::Color:
                Emit(merged, emitter.colorTracks);
                emitter.colorTracks = SwapRedBlue(std::move(emitter.colorTracks));
                return;
            case Channel::Alpha:
                Emit(merged, emitter.alphaTracks);
                return;
            case Channel::Visibility:
                Emit(merged, emitter.visibilityTracks);
                return;
            default:
                break;
            }
            break;
        }
        default:
            break;
        }

        // A system this profile does not carry went out as its placement, and
        // `checkNodeKinds` already said so once for all of its properties. So
        // did an emitter that only names a system (`toMdx`).
        if (channel.target.channel == Channel::EmitterProperty && wemNode < model_.nodes.size()) {
            const NodeKind kind = model_.nodes.nodes[wemNode].kind;
            if (!CarriesNodeKind(profile_, kind) || kind == NodeKind::ParticleEmitter ||
                kind == NodeKind::RibbonEmitter) {
                return;
            }
        }
        // A node the profile does not hold went out as a placement or not at
        // all, which is what its mask asked for.
        if (slot.slot == ExportContext::Slot::None ||
            (wemNode < model_.nodes.size() &&
             !HasProfile(model_.nodes.nodes[wemNode].profiles, profile_))) {
            return;
        }
        diagnostics_.warn(DiagCode::AnimTrackDropped,
                          std::string("no MDX record animates ") +
                              ToString(channel.target.channel) + " on this node",
                          ElementRef(ElementKind::Node, wemNode), profile_);
    }

    // ---- materials ----------------------------------------------------------

    mdx::Layer* layerRecord(const MaterialChannelRef& ref, u32 ordinal) {
        if (ref.profile != profile_ || ref.slot >= out_.materials.size()) {
            return nullptr;
        }
        mdx::Material& material = out_.materials[ref.slot];
        u32 layer = ordinal;
        if (ref.slot < context_.layerOfOrdinal.size()) {
            const std::vector<u32>& map = context_.layerOfOrdinal[ref.slot];
            if (ordinal < map.size()) {
                layer = map[ordinal];
            }
        }
        return layer < material.layers.size() ? &material.layers[layer] : nullptr;
    }

    /// A track that multiplies the whole material rather than one of its layers
    /// — `kWholeMaterial`, which §10.8 introduces for exactly one case: WoW's
    /// `M2Color`, a colour and an alpha over a whole batch.
    ///
    /// MDX has no per-material tint. Its only per-draw one is `GeosetAnimation`,
    /// which keys a GEOSET, so the curve is written onto every geoset the slot
    /// draws — the same record a hidden section already uses, and the same
    /// meaning: Warcraft III multiplies it into the geoset exactly as World of
    /// Warcraft multiplies `M2Color` into the batch.
    ///
    /// Not a layer track. `Layer::alphaTracks` scales one pass, and this scales
    /// all of them; routing it through `emitLayerChannel` found no ordinal
    /// `kWholeMaterial` and dropped it, which is how a lich's two effect batches
    /// — each hidden by a single alpha key of zero — came through as a glow and
    /// a black plane over the model.
    void emitWholeMaterialChannel(const AnimChannel& channel, const MergedTrack& merged) {
        const MaterialChannelRef& ref = channel.target.material;
        if (ref.profile != profile_) {
            return;
        }
        if (channel.target.channel != Channel::Alpha && channel.target.channel != Channel::Color) {
            diagnostics_.warn(DiagCode::AnimTrackDropped,
                              std::string("a whole-material track is ") +
                                  ToString(channel.target.channel) +
                                  ", and a geoset animation carries only colour and alpha",
                              ElementRef(ElementKind::Slot, ref.slot), profile_);
            return;
        }
        bool drawn = false;
        for (std::size_t g = 0; g < out_.geosets.size(); ++g) {
            if (out_.geosets[g].materialId != ref.slot) {
                continue;
            }
            drawn = true;
            mdx::GeosetAnimation& animation = geosetAnimationFor(static_cast<u32>(g));
            if (channel.target.channel == Channel::Alpha) {
                Emit(merged, animation.alphaTracks);
            } else {
                Emit(merged, animation.colorTracks);
                animation.colorTracks = SwapRedBlue(std::move(animation.colorTracks));
            }
        }
        if (!drawn) {
            diagnostics_.warn(DiagCode::AnimTrackDropped,
                              "no geoset draws this material slot, so its whole-material " +
                                  std::string(ToString(channel.target.channel)) +
                                  " track has nowhere to go",
                              ElementRef(ElementKind::Slot, ref.slot), profile_);
        }
    }

    void emitLayerChannel(const AnimChannel& channel, const MergedTrack& merged) {
        if (channel.target.sub == kWholeMaterial) {
            emitWholeMaterialChannel(channel, merged);
            return;
        }
        mdx::Layer* layer = layerRecord(channel.target.material, channel.target.sub);
        if (layer == nullptr) {
            // Not this profile's set, or a layer this export filtered out. The
            // first is normal — a document with two sets has tracks for both.
            if (channel.target.material.profile == profile_) {
                diagnostics_.warn(
                    DiagCode::AnimTrackDropped,
                    "a layer track names ordinal " + std::to_string(channel.target.sub) +
                        ", which this material "
                        "did not write",
                    ElementRef(ElementKind::Slot, channel.target.material.slot), profile_);
            }
            return;
        }
        switch (channel.target.channel) {
        case Channel::Alpha:
            Emit(merged, layer->alphaTracks);
            return;
        case Channel::TextureIndex:
            // Where the writer reads it for the version written: from v1100 a
            // layer's KMTF lives on each sub-texture and the layer's own is not
            // written (`writer.cpp`). Slot 0 is the colour map, as on import.
            if (out_.version >= 1100 && !layer->subTextures.empty()) {
                Emit(merged, layer->subTextures[0].tracks);
            } else {
                Emit(merged, layer->textureIdTracks);
            }
            return;
        case Channel::Emissive:
            Emit(merged, layer->emissiveGainTracks);
            return;
        default:
            break;
        }
        // A slot past the colour map: on the sub-texture, where the layer the
        // export wrote has one and the version written keeps a track there.
        if (const u32 slot = LayerTextureSlot(channel.target.channel);
            slot != kInvalidIndex && out_.version >= 1100 && slot < layer->subTextures.size()) {
            Emit(merged, layer->subTextures[slot].tracks);
            return;
        }
        diagnostics_.warn(DiagCode::AnimTrackDropped,
                          std::string("an MDX layer has no ") + ToString(channel.target.channel) +
                              " track",
                          ElementRef(ElementKind::Slot, channel.target.material.slot), profile_);
    }

    /// A feature is either the layer's fresnel — which lives on the layer — or
    /// its UV animation, which lives in a `TextureAnimation` the layer names.
    void emitFeatureChannel(const AnimChannel& channel, const MergedTrack& merged) {
        const MaterialChannelRef& ref = channel.target.material;
        if (ref.profile != profile_) {
            return;
        }
        const Material* material = Resolve(model_, ref.slot, ref.profile, ref.look);
        if (material == nullptr) {
            return;
        }
        const MaterialFeature* feature = nullptr;
        for (const MaterialFeature& candidate : material->Common().features) {
            if (candidate.id == channel.target.sub) {
                feature = &candidate;
                break;
            }
        }
        if (feature == nullptr) {
            diagnostics_.warn(DiagCode::AnimTrackDropped,
                              "a feature track names feature " +
                                  std::to_string(channel.target.sub) +
                                  ", which the material "
                                  "does not carry",
                              ElementRef(ElementKind::Slot, ref.slot), profile_);
            return;
        }
        // A rim over the whole material is written on its one HD layer.
        const bool wholeRim =
            feature->kind() == FeatureKind::Fresnel && feature->layer == kWholeMaterial;
        mdx::Layer* layer = layerRecord(ref, wholeRim ? 0 : feature->layer);
        if (layer == nullptr || (wholeRim && !layer->is_hd)) {
            return;
        }

        if (feature->kind() == FeatureKind::Fresnel) {
            switch (channel.target.channel) {
            case Channel::Color:
                Emit(merged, layer->fresnelColorTracks);
                return;
            case Channel::Alpha:
                Emit(merged, layer->fresnelAlphaTracks);
                return;
            case Channel::Weight:
                Emit(merged, layer->fresnelTeamColorTracks);
                return;
            default:
                break;
            }
            return;
        }
        if (feature->kind() != FeatureKind::UvAnimation) {
            return;
        }

        // A drawn layer has one texture matrix. Where several ordinals became
        // this layer, one of them holds it (`claimKeyedUvLayers`), and another's
        // tracks would write over that one's.
        if (const auto owner = uvOwners_.find(layer);
            owner != uvOwners_.end() && owner->second != feature->layer) {
            diagnostics_.warn(DiagCode::AnimTrackDropped,
                              "another map of this layer holds its texture animation, and an MDX "
                              "layer has one texture matrix",
                              ElementRef(ElementKind::Layer, ref.slot, feature->layer), profile_);
            return;
        }
        uvOwners_[layer] = feature->layer;

        // The layer names a TXAN, or gets one: MDX keeps UV motion in a shared
        // table rather than on the layer, and a keyed feature is exactly what
        // needs an entry.
        if (layer->textureAnimationId >= out_.textureAnimations.size()) {
            layer->textureAnimationId = static_cast<u32>(out_.textureAnimations.size());
            out_.textureAnimations.emplace_back();
        }
        mdx::TextureAnimation& animation = out_.textureAnimations[layer->textureAnimationId];
        // An `.m3`-sourced channel keys the layer's own offset/angle/tiling and
        // has to be restated; one that already came from a `TextureAnimation`
        // is written as it stands.
        const bool restate = !mdx_uv::IsMdxSpelling(channel.target.channel, channel.valueType);
        const MergedTrack converted = restate ? MdxUvTrack(merged, channel) : MergedTrack{};
        const MergedTrack& uv = restate ? converted : merged;
        switch (channel.target.channel) {
        case Channel::UvTranslate:
            Emit(uv, animation.translationTracks);
            return;
        case Channel::UvRotate:
            Emit(uv, animation.rotationTracks);
            return;
        case Channel::UvScale:
            Emit(uv, animation.scalingTracks);
            return;
        default:
            break;
        }
    }

    // ---- visibility gates ---------------------------------------------------
    //
    // M3 does not hide a geoset, it hides a BONE: a batch names one
    // (`visibilityBone`, section 5.5) and the submit loop skips the batch while
    // that bone's visibility flag is clear. Warcraft III has no such thing --
    // its one per-geoset visibility is a geoset animation's alpha -- so the gate
    // has to be resolved on the way out, from the bone the section names onto
    // the geosets that section became.
    //
    // It is not a rare shape: 18,778 of StarCraft II's 75,031 shipped batches
    // are gated and 6,901 of Heroes' 36,712, and 37% of those gates are clear at
    // rest. Left unresolved every one of them draws, which is why a Murky
    // exported with a shark and a conch shell hanging off him.

    /// One gated section, resolved to the geosets it became.
    struct VisibilityGate {
        u32 node = kInvalidNode;
        std::vector<u32> geosets;
        bool driven = false; ///< A clip keyed it, so the rest value is not the answer.
    };

    VisibilityGate* gateFor(u32 node) {
        for (VisibilityGate& gate : gates_) {
            if (gate.node == node) {
                return &gate;
            }
        }
        return nullptr;
    }

    void buildVisibilityGates() {
        for (std::size_t m = 0; m < model_.meshes.size() && m < context_.geosetsOfMesh.size();
             ++m) {
            if (m >= context_.sectionOfGeoset.size()) {
                break;
            }
            const Mesh& mesh = model_.meshes[m];
            const std::vector<u32>& geosets = context_.geosetsOfMesh[m];
            const std::vector<u32>& sections = context_.sectionOfGeoset[m];
            for (std::size_t g = 0; g < geosets.size() && g < sections.size(); ++g) {
                if (sections[g] >= mesh.sections.size()) {
                    continue;
                }
                // Never drawn beats drawn-while-visible: a gate track written
                // here would overrule the static alpha of zero the hidden
                // section already earned, because a used track wins over the
                // record's own alpha.
                if (hasFlag(mesh.sections[sections[g]].flags, SectionFlags::Hidden)) {
                    continue;
                }
                // 0xFFFF is the source's own "always drawn"; the key is absent
                // on every section no M3 import wrote.
                const i64 node =
                    mesh.sections[sections[g]].native.value(kSectionVisibilityNode, -1);
                if (node < 0 || node == kSectionAlwaysDrawn ||
                    node >= static_cast<i64>(model_.nodes.size())) {
                    continue;
                }
                VisibilityGate* gate = gateFor(static_cast<u32>(node));
                if (gate == nullptr) {
                    VisibilityGate created;
                    created.node = static_cast<u32>(node);
                    gates_.push_back(std::move(created));
                    gate = &gates_.back();
                }
                gate->geosets.push_back(geosets[g]);
            }
        }
    }

    /// The channel that drives @p node's visibility, for its rest value.
    const AnimChannel* visibilityChannelOf(u32 node) const {
        for (const AnimChannel& channel : model_.animChannels.channels) {
            if (channel.target.kind == TrackTarget::Kind::Node && channel.target.node == node &&
                channel.target.channel == Channel::Visibility) {
                return &channel;
            }
        }
        return nullptr;
    }

    /// A visibility flag written as a geoset alpha.
    ///
    /// Always as a **step**, whatever the source's AnimRef says: the step bit is
    /// set on 0 of StarCraft II's 18,778 gates and on 31 of Heroes' 6,901, and a
    /// linear ramp between 0 and 1 is a fade. The engine has no midpoint to fade
    /// through -- it samples these through the override blender, where the first
    /// contributor wins outright -- so a flag crosses as a flag.
    ///
    /// **A sequence that keys nothing gets a key anyway**, holding the rest
    /// value, because that is what such a sequence samples in M3 and MDX has one
    /// timeline where it had many: without it the previous sequence's answer
    /// leaks into the next. Only 6,068 of StarCraft II's 18,199 animated gates
    /// are keyed in every one of their model's sequences; 9,318 in some of them.
    void emitGate(VisibilityGate& gate, const AnimChannel& channel, const MergedTrack& merged) {
        gate.driven = true;

        f32 rest = 1.0f;
        if (channel.hasInitValue()) {
            std::memcpy(&rest, channel.initValue.data(), sizeof(f32));
        }
        u8 restBytes[sizeof(f32)];
        std::memcpy(restBytes, &rest, sizeof(f32));

        MergedTrack stepped = merged;
        stepped.interp = Interpolation::Step;
        if (merged.globalSequenceId == kNoGlobalSequence) {
            for (const Window& window : windows_) {
                if (window.globalSequenceId != kNoGlobalSequence) {
                    continue;
                }
                const bool keyed =
                    std::any_of(merged.times.begin(), merged.times.end(), [&](i32 t) {
                        return t >= static_cast<i32>(window.start) &&
                               t <= static_cast<i32>(window.end);
                    });
                if (!keyed) {
                    stepped.add(static_cast<i32>(window.start), restBytes);
                }
            }
            stepped.finish();
        }

        for (const u32 geoset : gate.geosets) {
            if (geoset < out_.geosets.size()) {
                Emit(stepped, geosetAlphas_[geoset].gate);
                writeGeosetAlpha(geoset);
            }
        }
    }

    /// A gate no clip ever drove: its rest value is the whole answer, and a
    /// static alpha of zero is how MDX says "this geoset does not draw" -- the
    /// same thing a hidden section becomes. 2,813 of StarCraft II's gates are
    /// keyed by no sequence at all.
    void emitStandingVisibilityGates() {
        for (const VisibilityGate& gate : gates_) {
            if (gate.driven) {
                continue;
            }
            const AnimChannel* channel = visibilityChannelOf(gate.node);
            if (channel == nullptr || !channel->hasInitValue()) {
                continue;
            }
            f32 rest = 1.0f;
            std::memcpy(&rest, channel->initValue.data(), sizeof(f32));
            if (rest != 0.0f) {
                continue;
            }
            for (const u32 geoset : gate.geosets) {
                if (geoset < out_.geosets.size()) {
                    geosetAnimationFor(geoset).alpha = 0.0f;
                }
            }
        }
    }

    // ---- sections -----------------------------------------------------------

    /// A `GeosetAnimation` keys a geoset. One record per geoset, created on
    /// first use — alpha and colour are two channels sharing it, and a hidden
    /// section already made one before the animation export ran.
    mdx::GeosetAnimation& geosetAnimationFor(u32 geoset) {
        for (mdx::GeosetAnimation& existing : out_.geosetAnimations) {
            if (existing.geosetId == geoset) {
                return existing;
            }
        }
        mdx::GeosetAnimation created;
        created.geosetId = geoset;
        created.flags = mdx::GeosetAnimation::Flag::Color;
        out_.geosetAnimations.push_back(std::move(created));
        return out_.geosetAnimations.back();
    }

    /// A geoset's alpha has two sources and the file one track for both: its
    /// section's own alpha, and the gate its section is drawn behind.
    struct GeosetAlpha {
        mdx::Track<f32> own;
        mdx::Track<f32> gate; ///< Stepped (`emitGate`).
    };

    /// What geoset @p geoset's record plays: the one track it has, or with
    /// both its own alpha while the gate is open and 0 while it is shut.
    /// Whichever was written last used to stand, so a fracture's pieces, hidden
    /// until they break, lost the fade their mesh had.
    void writeGeosetAlpha(u32 geoset) {
        const GeosetAlpha& alpha = geosetAlphas_[geoset];
        mdx::Track<f32>& written = geosetAnimationFor(geoset).alphaTracks;
        if (alpha.own.isUsed && alpha.gate.isUsed) {
            written = gated(alpha.own, alpha.gate, geoset);
        } else {
            written = alpha.gate.isUsed ? alpha.gate : alpha.own;
        }
    }

    /// @p own while @p gate is open and 0 while it is shut, sequence by
    /// sequence. The gate steps, so @p own's curve is cut where it opens or
    /// shuts: a curve that ramps takes a key a millisecond before each cut and
    /// one at the sequence's end, and a tangent stream is written as the ramp
    /// between its values. A sequence @p own does not key plays 1, as Warcraft
    /// III plays an alpha another sequence keys.
    mdx::Track<f32> gated(const mdx::Track<f32>& own, const mdx::Track<f32>& gate, u32 geoset) {
        // A global sequence is a clock of its own, which the other's keys
        // cannot cut: the gate alone says whether the geoset draws.
        if (own.globalSequenceId != kNoGlobalSequence || gate.globalSequenceId != kNoGlobalSequence) {
            diagnostics_.warn(DiagCode::AnimTrackApproximated,
                              "geoset " + std::to_string(geoset) +
                                  " keys its alpha and its gate on different clocks; the gate is written",
                              ElementRef(ElementKind::Mesh, geoset), profile_);
            return gate;
        }
        const bool stepped = own.interpolationType == mdx::InterpolationType::None;
        if (mdx::isSmoothInterpolation(own.interpolationType)) {
            diagnostics_.warn(DiagCode::AnimTrackApproximated,
                              "geoset " + std::to_string(geoset) +
                                  " keys its alpha with tangents behind a gate; written as Linear",
                              ElementRef(ElementKind::Mesh, geoset), profile_);
        }
        // The keys of a track inside a window, and one's value: each key's
        // first float, tangents left out.
        const auto span = [](const mdx::Track<f32>& track, u32 start, u32 end) {
            const auto first = std::lower_bound(track.timestamps.begin(), track.timestamps.end(),
                                                start, EarlierKey);
            const auto last = std::upper_bound(first, track.timestamps.end(), end, EarlierKey);
            return std::pair<std::size_t, std::size_t>(first - track.timestamps.begin(),
                                                       last - track.timestamps.begin());
        };
        const auto valueOf = [](const mdx::Track<f32>& track, std::size_t key) {
            const std::size_t width =
                track.timestamps.empty() ? 1 : std::max<std::size_t>(track.keys_data.size() / track.timestamps.size(), 1);
            return key * width < track.keys_data.size() ? track.keys_data[key * width] : 0.0f;
        };

        std::map<u32, f32> keys;
        for (const Window& window : windows_) {
            if (window.globalSequenceId != kNoGlobalSequence) {
                continue;
            }
            const auto [ownFirst, ownLast] = span(own, window.start, window.end);
            const auto [gateFirst, gateLast] = span(gate, window.start, window.end);
            // Held before its first key and past its last, as the engine holds it.
            const auto ownAt = [&](u32 time) {
                if (ownFirst == ownLast) {
                    return 1.0f;
                }
                std::size_t after = ownFirst;
                while (after < ownLast && own.timestamps[after] <= time) {
                    ++after;
                }
                if (after == ownFirst) {
                    return valueOf(own, ownFirst);
                }
                const std::size_t before = after - 1;
                if (after == ownLast || stepped) {
                    return valueOf(own, before);
                }
                const f32 length = static_cast<f32>(own.timestamps[after] - own.timestamps[before]);
                const f32 along = length > 0.0f ? static_cast<f32>(time - own.timestamps[before]) / length : 0.0f;
                return valueOf(own, before) + (valueOf(own, after) - valueOf(own, before)) * along;
            };
            // The gate's runs: where it opens and shuts, from the window's start.
            std::vector<std::pair<u32, bool>> runs;
            for (std::size_t g = gateFirst; g < gateLast; ++g) {
                const bool open = valueOf(gate, g) >= 0.5f;
                if (runs.empty()) {
                    runs.emplace_back(window.start, open);
                } else if (runs.back().second != open) {
                    runs.emplace_back(gate.timestamps[g], open);
                }
            }
            if (runs.empty()) {
                runs.emplace_back(window.start, true);
            }
            for (std::size_t r = 0; r < runs.size(); ++r) {
                const u32 from = runs[r].first;
                const bool open = runs[r].second;
                const bool last = r + 1 == runs.size();
                const u32 until = last ? window.end : runs[r + 1].first; // The next run's first key.
                keys.emplace(from, open ? ownAt(from) : 0.0f);
                if (open) {
                    for (std::size_t k = ownFirst; k < ownLast; ++k) {
                        const u32 time = own.timestamps[k];
                        if (time > from && (last ? time <= until : time < until)) {
                            keys.emplace(time, valueOf(own, k));
                        }
                    }
                }
                if (stepped) {
                    continue;
                }
                // A ramp would run on into the cut, or on to the next sequence.
                if (!last && until - 1 > from) {
                    keys.emplace(until - 1, open ? ownAt(until - 1) : 0.0f);
                } else if (last && until > from) {
                    keys.emplace(until, open ? ownAt(until) : 0.0f);
                }
            }
        }
        mdx::Track<f32> out;
        out.isUsed = !keys.empty();
        out.interpolationType = stepped ? mdx::InterpolationType::None : mdx::InterpolationType::Linear;
        for (const auto& [time, value] : keys) {
            out.timestamps.push_back(time);
            out.keys_data.push_back(value);
        }
        out.keyCount = out.timestamps.size();
        return out;
    }

    /// A section channel names a MESH, and a mesh is now several geosets — so
    /// the curve is written onto each of them. Equal on a document that came
    /// from `.mdx`, where a mesh is one geoset by construction.
    void emitSectionChannel(const AnimChannel& channel, const MergedTrack& merged) {
        if (channel.target.mesh >= context_.geosetsOfMesh.size()) {
            return;
        }
        for (const u32 geoset : context_.geosetsOfMesh[channel.target.mesh]) {
            if (geoset >= out_.geosets.size()) {
                continue;
            }
            mdx::GeosetAnimation& animation = geosetAnimationFor(geoset);
            switch (channel.target.channel) {
            case Channel::Alpha:
                Emit(merged, geosetAlphas_[geoset].own);
                writeGeosetAlpha(geoset);
                break;
            case Channel::Color:
                Emit(merged, animation.colorTracks);
                animation.colorTracks = SwapRedBlue(std::move(animation.colorTracks));
                break;
            default:
                break;
            }
        }
    }

    // ---- UV state the document does not key -------------------------------
    //
    // A layer's fixed UV transform, and a constant rate. MDX holds neither on
    // the layer -- its UV state is a `TextureAnimation`, which is keys -- so
    // both are written here, after the keyed features have taken the TXANs
    // they need.

    /// The `UvAnimation` feature on @p ordinal that states a RATE, if any.
    static const UvAnimationFeature* constantRateUv(const CommonMaterial& common, u32 ordinal) {
        for (const MaterialFeature& feature : common.features) {
            if (feature.kind() != FeatureKind::UvAnimation || feature.layer != ordinal) {
                continue;
            }
            const auto* body = std::get_if<UvAnimationFeature>(&feature.payload);
            if (body != nullptr && body->isConstantRate()) {
                return body;
            }
        }
        return nullptr;
    }

    /// The global sequence of @p milliseconds, made on first use.
    ///
    /// A global sequence *is* a period, so two layers scrolling at the same rate
    /// share one rather than each adding a row to a chunk every reader walks.
    u32 globalSequenceOf(u32 milliseconds) {
        for (std::size_t i = 0; i < out_.globalSequences.size(); ++i) {
            if (out_.globalSequences[i] == milliseconds) {
                return static_cast<u32>(i);
            }
        }
        out_.globalSequences.push_back(milliseconds);
        return static_cast<u32>(out_.globalSequences.size() - 1);
    }

    /// The clock a one-key track rides when no rate gave the layer one: any
    /// global sequence with a length, since one key reads the same on all of
    /// them, and a new one when the file has none.
    u32 heldClock() {
        for (std::size_t i = 0; i < out_.globalSequences.size(); ++i) {
            if (out_.globalSequences[i] != 0) {
                return static_cast<u32>(i);
            }
        }
        return globalSequenceOf(1000);
    }

    /// Whether any clip the export places keys @p channel: `gather`'s own
    /// question, asked without merging.
    bool keyedInWindows(const AnimChannel& channel) const {
        for (const Window& window : windows_) {
            for (const SubTrackContainer& container : window.played->containers) {
                const SubTrack* track = container.find(channel.id);
                if (track != nullptr && !track->times.empty() &&
                    track->wellSized(channel.valueType)) {
                    return true;
                }
            }
        }
        return false;
    }

    /// Which ordinal holds each drawn layer's `TextureAnimation`, where the
    /// document keys one: the lowest keyed ordinal of the layer.
    ///
    /// A layer has one texture matrix, and a material with no MDX block can put
    /// several ordinals on one layer (a Reforged material's maps all become
    /// its one HD layer). Decided before any track is written, so the answer
    /// does not depend on the order of the channel table.
    void claimKeyedUvLayers() {
        for (const AnimChannel& channel : model_.animChannels.channels) {
            const TrackTarget& target = channel.target;
            if (target.kind != TrackTarget::Kind::MaterialFeature ||
                target.material.profile != profile_ ||
                (target.channel != Channel::UvTranslate && target.channel != Channel::UvRotate &&
                 target.channel != Channel::UvScale) ||
                !keyedInWindows(channel)) {
                continue;
            }
            const Material* material =
                Resolve(model_, target.material.slot, target.material.profile, target.material.look);
            if (material == nullptr) {
                continue;
            }
            for (const MaterialFeature& feature : material->Common().features) {
                if (feature.id != target.sub || feature.kind() != FeatureKind::UvAnimation) {
                    continue;
                }
                if (const mdx::Layer* layer = layerRecord(target.material, feature.layer)) {
                    const auto [owner, added] = uvOwners_.emplace(layer, feature.layer);
                    if (!added) {
                        owner->second = std::min(owner->second, feature.layer);
                    }
                }
            }
        }
    }

    /// One key on @p clock holding @p value: a fixed component, stepped.
    template <class T>
    static void holdOn(mdx::Track<T>& track, u32 clock, const T& value) {
        track.isUsed = true;
        track.interpolationType = mdx::InterpolationType::None;
        track.globalSequenceId = clock;
        track.timestamps = {0};
        track.keys_data = {value};
        track.keyCount = 1;
    }

    /// A key holding @p value at the start of every sequence in which @p track
    /// has none.
    ///
    /// Warcraft III gives a sequence only the keys inside its own window, and
    /// plays the identity where a keyed track has none there. The document's
    /// rest for a texture animation is the layer's fixed transform instead
    /// (`RestsOf`), so the file has to say it wherever a sequence does not.
    /// One key is a hold: past a sequence's last key the game wraps to its
    /// first. Tangents are written flat, as a made-up edge's are (`Flattened`).
    template <class T>
    void holdWhereUnkeyed(mdx::Track<T>& track, const T& value, bool quaternion) {
        if (!track.isUsed || track.globalSequenceId != kNoGlobalSequence) {
            return;
        }
        const bool smooth = track.interpolationType == mdx::InterpolationType::Hermite ||
                            track.interpolationType == mdx::InterpolationType::Bezier;
        const bool derivative =
            track.interpolationType == mdx::InterpolationType::Hermite && !quaternion;
        const std::size_t perKey = smooth ? 3 : 1;
        if (track.keys_data.size() != track.timestamps.size() * perKey) {
            return;
        }
        for (const mdx::Sequence& sequence : out_.sequences) {
            const auto first = std::lower_bound(track.timestamps.begin(), track.timestamps.end(),
                                                sequence.intervalStart, EarlierKey);
            if (first != track.timestamps.end() && *first <= sequence.intervalEnd) {
                continue;
            }
            const std::ptrdiff_t at = first - track.timestamps.begin();
            track.timestamps.insert(first, sequence.intervalStart);
            const T tangent = derivative ? T{} : value;
            const T key[3] = {value, tangent, tangent};
            track.keys_data.insert(track.keys_data.begin() + at * static_cast<std::ptrdiff_t>(perKey),
                                   key, key + perKey);
        }
        track.keyCount = track.timestamps.size();
    }

    // ---- Bind orientations (EDIT_MODE_BIND_ORIENTATION_DESIGN.md §3) ----------

    /// A record the game reads no `BPOS` frame of (§8.1): an attachment, an
    /// emitter, a light, an event or a collision shape.
    static bool CarrierSlot(ExportContext::Slot slot) {
        switch (slot) {
        case ExportContext::Slot::Light:
        case ExportContext::Slot::Attachment:
        case ExportContext::Slot::ParticleEmitter:
        case ExportContext::Slot::ParticleEmitter2:
        case ExportContext::Slot::RibbonEmitter:
        case ExportContext::Slot::CornEmitter:
        case ExportContext::Slot::EventObject:
        case ExportContext::Slot::CollisionShape:
            return true;
        default:
            return false;
        }
    }

    template <class F>
    void forEachRecord(F&& visit) {
        const auto all = [&](auto& records) {
            for (auto& record : records) {
                visit(record.node);
            }
        };
        all(out_.bones);
        all(out_.helpers);
        all(out_.lights);
        all(out_.attachments);
        all(out_.particleEmitters);
        all(out_.particleEmitters2);
        all(out_.ribbonEmitters);
        all(out_.cornEmitters);
        all(out_.eventObjects);
        all(out_.collisionShapes);
    }

    Vector3f pivotOf(const mdx::Node& record) const {
        return record.objectId < out_.pivotPoints.size() ? out_.pivotPoints[record.objectId]
                                                         : Vector3f{0, 0, 0};
    }

    /// @p map applied to every key and tangent of a rotation track: a key's
    /// tangents are quaternions a fixed turn on either side carries as it
    /// carries the key, since a slerp is. A window the animations' clock keys
    /// nothing in plays the identity, so it holds the identity mapped; a node
    /// with no track holds it on a global sequence.
    template <class Map>
    void turnTrack(mdx::Track<Quaternion>& track, Map&& map) {
        const Quaternion hold = map(Quaternion{0, 0, 0, 1});
        if (!track.isUsed) {
            holdOn(track, heldClock(), hold);
            return;
        }
        for (Quaternion& q : track.keys_data) {
            q = map(q);
        }
        holdWhereUnkeyed(track, hold, true);
    }

    /// `t -> t.T + offset` on a translation track, `T` the turn by @p turn:
    /// keys and Bezier control points take all of it, a Hermite derivative
    /// only the turn. Unkeyed, the offset is held.
    void moveTrack(mdx::Track<Vector3f>& track, const Quaternion& turn, const Vector3f& offset) {
        if (!track.isUsed) {
            if (offset.length() > 1e-6f) {
                holdOn(track, heldClock(), offset);
            }
            return;
        }
        const bool smooth = track.interpolationType == mdx::InterpolationType::Hermite ||
                            track.interpolationType == mdx::InterpolationType::Bezier;
        const bool derivative = track.interpolationType == mdx::InterpolationType::Hermite;
        for (std::size_t k = 0; k < track.keys_data.size(); ++k) {
            Vector3f& v = track.keys_data[k];
            v = turn.rotate_vector(v);
            if (!(smooth && derivative && k % 3 != 0)) {
                v = v + offset;
            }
        }
        holdWhereUnkeyed(track, offset, false);
    }

    /// A carrier's bind turn `O`, as keys: in a rotation key `M(r)` it is
    /// applied first, `M(r') = O . M(r)`, which for `M(q) = R(q)^T` (the
    /// matrix `ComposeNode` turns by, and WEM's `ToMatrix`) is `r' = r * o`.
    /// Each node hung under it keeps its frame: writing `R` for the turn by
    /// `O^-1` about the carrier's pivot, its rotation keys take `O^-1` on the
    /// other side, `o^-1 * r`, and its translation keys `t -> t.O^-1 +
    /// (p_d.R - p_d)`. Exact; a child that is a carrier too composes its own
    /// turn on the far side, and the two commute.
    void emitBindOrientations() {
        const NodeTree& tree = model_.nodes;
        if (tree.rig != RigConvention::PivotRelative || tree.bindFrameEntry() == kInvalidIndex) {
            return;
        }
        constexpr u32 kBillboards = static_cast<u32>(mdx::Node::NodeFlag::Billboarded) |
                                    static_cast<u32>(mdx::Node::NodeFlag::BillboardedLockX) |
                                    static_cast<u32>(mdx::Node::NodeFlag::BillboardedLockY) |
                                    static_cast<u32>(mdx::Node::NodeFlag::BillboardedLockZ) |
                                    static_cast<u32>(mdx::Node::NodeFlag::CameraAnchored);
        for (u32 c = 0; c < tree.size() && c < context_.nodeSlots.size(); ++c) {
            if (!CarrierSlot(context_.nodeSlots[c].slot)) {
                continue;
            }
            mdx::Node* record = nodeRecord(c);
            if (record == nullptr) {
                continue;
            }
            const Matrix44f frame = tree.bindFrame(c);
            bool turned = false;
            for (u32 r = 0; r < 3; ++r) {
                for (u32 k = 0; k < 3; ++k) {
                    turned = turned || std::fabs(frame.data[r][k] - (r == k ? 1.0f : 0.0f)) > 1e-6f;
                }
            }
            if (!turned) {
                continue;
            }
            const ElementRef where(ElementKind::Node, c);
            if ((static_cast<u32>(record->flags) & kBillboards) != 0) {
                diagnostics_.warn(DiagCode::FeatureDropped,
                                  "the game turns a billboarded node to the camera; its bind turn "
                                  "is not written",
                                  where, profile_);
                continue;
            }
            const Quaternion o = FromMatrix(frame).rotation;
            const Quaternion back = o.inverse();
            turnTrack(record->rotationTracks, [&](const Quaternion& r) { return r * o; });

            const mdx::Track<Vector3f>& scaling = record->scalingTracks;
            const bool smoothScale = scaling.interpolationType == mdx::InterpolationType::Hermite ||
                                     scaling.interpolationType == mdx::InterpolationType::Bezier;
            for (std::size_t k = 0; scaling.isUsed && k < scaling.keys_data.size(); ++k) {
                const Vector3f& s = scaling.keys_data[k];
                if ((!smoothScale || k % 3 == 0) &&
                    (std::fabs(s.x - s.y) > 1e-4f || std::fabs(s.y - s.z) > 1e-4f)) {
                    diagnostics_.warn(DiagCode::AnimTrackApproximated,
                                      "a bind turn under a non-uniform scale track is played "
                                      "after the scale",
                                      where, profile_);
                    break;
                }
            }

            const Vector3f carrierPivot = pivotOf(*record);
            const u32 id = record->objectId;
            forEachRecord([&](mdx::Node& child) {
                if (child.parentId != id || &child == record) {
                    return;
                }
                const u32 flags = static_cast<u32>(child.flags);
                if ((flags & static_cast<u32>(mdx::Node::NodeFlag::DontInheritTranslation)) != 0) {
                    diagnostics_.warn(DiagCode::AnimTrackApproximated,
                                      "a node that does not inherit its parent's translation "
                                      "keeps no exact place under a turned carrier",
                                      where, profile_);
                    return;
                }
                // A node that does not inherit the turn has nothing to undo
                // in its own; its place still rides the turned frame.
                if ((flags & static_cast<u32>(mdx::Node::NodeFlag::DontInheritRotation)) == 0) {
                    turnTrack(child.rotationTracks, [&](const Quaternion& r) { return back * r; });
                }
                const Vector3f delta = pivotOf(child) - carrierPivot;
                moveTrack(child.translationTracks, back, back.rotate_vector(delta) - delta);
            });
        }
    }

    void emitStandingUvTransforms() {
        for (u32 slot = 0; slot < static_cast<u32>(model_.materialSlots.size()); ++slot) {
            const Material* material = Resolve(model_, slot, profile_, 0);
            if (material == nullptr) {
                continue;
            }
            MaterialChannelRef ref;
            ref.profile = profile_;
            ref.slot = slot;
            ref.look = 0;

            const CommonMaterial& common = material->Common();
            for (u32 ordinal = 0; ordinal < common.ordinalCount(); ++ordinal) {
                mdx::Layer* layer = layerRecord(ref, ordinal);
                if (layer == nullptr) {
                    continue;
                }
                // Another ordinal holds this layer's one texture matrix: a keyed
                // one, or the first that had anything to write.
                if (const auto owner = uvOwners_.find(layer);
                    owner != uvOwners_.end() && owner->second != ordinal) {
                    continue;
                }
                const TextureInput* input = common.inputAt(ordinal);
                const UvAnimationFeature* rate = constantRateUv(common, ordinal);
                if (input == nullptr || (input->uvTransform.isIdentity() && rate == nullptr)) {
                    continue;
                }
                const std::optional<mdx_uv::UvState> standing =
                    mdx_uv::StandingUv(input->uvTransform);
                if (!standing.has_value()) {
                    diagnostics_.warn(DiagCode::AnimTrackDropped,
                                      "a UV transform with shear has no MDX spelling",
                                      ElementRef(ElementKind::Layer, slot, ordinal), profile_);
                    continue;
                }
                emitOneUvAnimation(*layer, *standing, rate, slot, ordinal);
            }
        }
    }

    /// What the document does not key of one layer's UV state
    /// (EDIT_MODE_TVANIM_DESIGN.md §1.6), into the TXAN its keyed tracks made
    /// or one of its own.
    ///
    /// A track nothing keys takes the rate's keys, else the fixed component as
    /// one key on a global sequence, which plays under every animation. A
    /// track keyed on the animations' clock gets the fixed component at the
    /// start of each sequence it does not key. A component at the identity
    /// writes nothing, which is every layer an `.mdx` brought.
    ///
    /// A rate's keys ride a GLOBAL SEQUENCE because the source's clock is not the
    /// clip's: `ActorModel_ResolveSubObjectMaterials` steps the scroll off world
    /// time with a literal 1/60 s, and hanging it on a looping clip would snap
    /// every scrolling layer back at the loop point.
    void emitOneUvAnimation(mdx::Layer& layer, const mdx_uv::UvState& standing,
                            const UvAnimationFeature* rate, u32 slot, u32 ordinal) {
        const bool existing = layer.textureAnimationId < out_.textureAnimations.size();
        mdx::TextureAnimation animation =
            existing ? out_.textureAnimations[layer.textureAnimationId] : mdx::TextureAnimation{};
        const bool keyedTranslation = animation.translationTracks.isUsed;
        const bool keyedRotation = animation.rotationTracks.isUsed;
        const bool keyedScale = animation.scalingTracks.isUsed;

        const Vector3f start = mdx_uv::TranslationFor(standing, standing.column);
        mdx_uv::UvValues fixed;
        fixed.translation = Vector2f{start.x, start.y};
        fixed.angle = standing.angle;
        fixed.scale = standing.scale;

        const auto rateUnderKeys = [&](const char* what) {
            diagnostics_.warn(DiagCode::AnimTrackDropped,
                              std::string("a UV ") + what +
                                  " RATE is dropped: the document keys that track",
                              ElementRef(ElementKind::Layer, slot, ordinal), profile_);
        };

        u32 clock = kNoGlobalSequence;
        if (rate != nullptr) {
            if (rate->scaleRate.x != 0.0f || rate->scaleRate.y != 0.0f) {
                // A scale that grows without bound has no period, so no global
                // sequence can hold it.
                diagnostics_.warn(DiagCode::AnimTrackDropped,
                                  "a UV scale RATE has no MDX spelling; only the standing scale "
                                  "was written",
                                  ElementRef(ElementKind::Layer, slot, ordinal), profile_);
            }
            const mdx_uv::ScrollKeys scroll = mdx_uv::ScrollKeysOf(standing, rate->scrollRate);
            if (scroll.milliseconds > 0 && keyedTranslation) {
                rateUnderKeys("scroll");
            } else if (scroll.milliseconds > 0) {
                clock = globalSequenceOf(scroll.milliseconds);
                animation.translationTracks.isUsed = true;
                animation.translationTracks.interpolationType = mdx::InterpolationType::Linear;
                animation.translationTracks.globalSequenceId = clock;
                animation.translationTracks.timestamps = {0, scroll.milliseconds};
                animation.translationTracks.keys_data = {scroll.start, scroll.end};
                animation.translationTracks.keyCount = 2;
            }
            if (rate->rotateRate != 0.0f && keyedRotation) {
                rateUnderKeys("turn");
            } else if (rate->rotateRate != 0.0f) {
                emitUvRotation(animation, rate->rotateRate, standing.angle, clock);
                clock = animation.rotationTracks.globalSequenceId;
            }
        }

        const auto fixedClock = [&] {
            if (clock == kNoGlobalSequence) {
                clock = heldClock();
            }
            return clock;
        };
        // A standing turn: 5981 StarCraft II layers and 15218 Heroes ones set
        // one, and MDX has nowhere but a rotation track to keep it.
        const Vector3f fixedScale{fixed.scale.x, fixed.scale.y, 1.0f};
        const Quaternion fixedTurn = mdx_uv::TurnAboutZ(fixed.angle);
        if (!mdx_uv::AtRest(Channel::UvScale, fixed)) {
            if (keyedScale) {
                holdWhereUnkeyed(animation.scalingTracks, fixedScale, false);
            } else {
                holdOn(animation.scalingTracks, fixedClock(), fixedScale);
            }
        }
        if (!mdx_uv::AtRest(Channel::UvRotate, fixed)) {
            if (keyedRotation) {
                holdWhereUnkeyed(animation.rotationTracks, fixedTurn, true);
            } else if (!animation.rotationTracks.isUsed) {
                holdOn(animation.rotationTracks, fixedClock(), fixedTurn);
            }
        }
        if (!mdx_uv::AtRest(Channel::UvTranslate, fixed)) {
            if (keyedTranslation) {
                holdWhereUnkeyed(animation.translationTracks, start, false);
            } else if (!animation.translationTracks.isUsed) {
                holdOn(animation.translationTracks, fixedClock(), start);
            }
        }

        if (!animation.translationTracks.isUsed && !animation.scalingTracks.isUsed &&
            !animation.rotationTracks.isUsed) {
            return;
        }
        uvOwners_[&layer] = ordinal;
        if (existing) {
            out_.textureAnimations[layer.textureAnimationId] = std::move(animation);
            return;
        }
        layer.textureAnimationId = static_cast<u32>(out_.textureAnimations.size());
        out_.textureAnimations.push_back(std::move(animation));
    }

    /// A turning UV, keyed at the quarter turns a slerp needs
    /// (`mdx_uv::TurnKeysOf`). The turn shares the period the scroll chose
    /// when it makes a whole number of turns in it, and otherwise takes one
    /// whole turn's: rounding it onto the scroll's would change its speed.
    void emitUvRotation(mdx::TextureAnimation& animation, f32 radiansPerSecond, f32 standingAngle,
                        u32 globalSequence) {
        if (globalSequence != kNoGlobalSequence) {
            const f32 turns = mdx_uv::TurnsIn(radiansPerSecond, out_.globalSequences[globalSequence]);
            if (turns < 0.5f || std::abs(turns - std::round(turns)) > 0.02f * turns) {
                globalSequence = kNoGlobalSequence;
            }
        }
        if (globalSequence == kNoGlobalSequence) {
            globalSequence = globalSequenceOf(mdx_uv::TurnPeriod(radiansPerSecond));
        }
        const mdx_uv::TurnKeys keys = mdx_uv::TurnKeysOf(radiansPerSecond, standingAngle,
                                                         out_.globalSequences[globalSequence]);
        animation.rotationTracks.isUsed = true;
        animation.rotationTracks.interpolationType = mdx::InterpolationType::Linear;
        animation.rotationTracks.globalSequenceId = globalSequence;
        animation.rotationTracks.timestamps.assign(keys.times.begin(), keys.times.end());
        animation.rotationTracks.keys_data.clear();
        for (const f32 angle : keys.angles) {
            animation.rotationTracks.keys_data.push_back(mdx_uv::TurnAboutZ(angle));
        }
        animation.rotationTracks.keyCount = animation.rotationTracks.timestamps.size();
    }

    // ---- events -------------------------------------------------------------

    void emitEvents() {
        for (const Window& window : windows_) {
            const Clip& clip = document_.clips[window.clip];
            for (const ClipEvent& event : clip.events) {
                if (event.node >= context_.nodeSlots.size()) {
                    continue;
                }
                const ExportContext::NodeSlot& slot = context_.nodeSlots[event.node];
                // A node the profile does not hold fires nothing in its file.
                if (slot.slot == ExportContext::Slot::None) {
                    continue;
                }
                if (slot.slot != ExportContext::Slot::EventObject ||
                    slot.index >= out_.eventObjects.size()) {
                    // The node's kind is not fixed across formats (§10.8): an
                    // `.m3` names the bone its SDEV key sits on. MDX has only
                    // the EventObject, so anything else has nowhere to land.
                    diagnostics_.warn(DiagCode::AnimTrackDropped,
                                      "event '" + event.name +
                                          "' fires at a node that is not an MDX event object",
                                      ElementRef(ElementKind::Node, event.node), profile_);
                    continue;
                }
                // Past its clip it would fire in the gap, or in the next one.
                if (event.time < 0.0f || Milliseconds(event.time) > Milliseconds(clip.duration)) {
                    continue;
                }
                mdx::EventObject& object = out_.eventObjects[slot.index];
                object.globalSequenceId = window.globalSequenceId;
                const f32 absolute = event.time * kMilliseconds + static_cast<f32>(window.start);
                object.eventTrackTimes.push_back(
                    absolute <= 0.0f ? 0u : static_cast<u32>(absolute + 0.5f));
            }
        }
        for (mdx::EventObject& object : out_.eventObjects) {
            std::sort(object.eventTrackTimes.begin(), object.eventTrackTimes.end());
            object.eventTrackTimes.erase(
                std::unique(object.eventTrackTimes.begin(), object.eventTrackTimes.end()),
                object.eventTrackTimes.end());
        }
    }

    const Document& document_;
    const Model& model_;
    u32 modelIndex_;
    ProfileId profile_;
    const ExportContext& context_;
    mdx::Model& out_;
    Diagnostics& diagnostics_;
    std::vector<Window> windows_;
    /// The global loops as written, ends keyed; a deque so `Window::played`
    /// stays put.
    std::deque<Clip> loops_;
    std::vector<VisibilityGate> gates_;
    /// The ordinal that holds each drawn layer's one texture matrix.
    std::map<const mdx::Layer*, u32> uvOwners_;
    std::map<u32, GeosetAlpha> geosetAlphas_; ///< By geoset.
};

} // namespace

void Export(const Document& document, u32 model, ProfileId profile, const ExportContext& context,
            mdx::Model& out, Diagnostics& diagnostics) {
    if (model >= document.models.size()) {
        return;
    }
    Exporter(document, model, profile, context, out, diagnostics).run();
}

} // namespace mdx_anim
} // namespace wem
} // namespace models
} // namespace whiteout
