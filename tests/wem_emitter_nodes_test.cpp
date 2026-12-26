// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// WEM §10.9 — the emitter-system node kinds.
///
/// Warcraft III's `PREM`/`PRE2`/`RIBB` and StarCraft II's `PAR_`/`PARC`/`RIB_`
/// are node kinds whose payloads are the systems whole, gated by the profiles of
/// the game that runs them. The cases are the four places that gate and those
/// payloads have to hold: the profile registry, `Validate`, each converter in
/// both directions, and the operations that edit a tree (compaction, rescale).

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <whiteout/models/cross/m2_wc3_billboards.h>
#include <whiteout/models/cross/m2_wc3_emitters.h>
#include <whiteout/models/m2/structures.h>
#include <whiteout/models/mdx/parser.h>
#include <whiteout/models/wem/converters.h>
#include <whiteout/models/wem/nodes/remove.h>
#include <whiteout/models/wem/parser.h>
#include <whiteout/models/wem/retarget.h>
#include <whiteout/models/wem/validate.h>
#include <whiteout/models/wem/writer.h>

using namespace whiteout;
using namespace whiteout::models::wem;
namespace cross = whiteout::models::cross;

namespace {

constexpr u32 Sub(Sc2ParticleProperty property, u32 element = 0) {
    return EmitterPropertySub(static_cast<u32>(property), element);
}

constexpr u32 Sub(Sc2RibbonProperty property, u32 element = 0) {
    return EmitterPropertySub(static_cast<u32>(property), element);
}

Node makeNode(const std::string& name, NodeKind kind, u32 parent = kInvalidNode) {
    Node node;
    node.name = name;
    node.kind = kind;
    node.parent = parent;
    node.resetPayloadForKind();
    return node;
}

/// A document with one model, one slot and @p profile declared, and nothing
/// else to validate.
Document makeDocument(ProfileId profile) {
    Document document;
    document.declare(profile);
    document.defaultProfile = profile;
    Model model;
    model.name = "fx";
    model.materialSlots.push_back("slot");
    model.nodes.add(makeNode("root", NodeKind::Bone));
    model.nodes.nodes[0].poses.push_back(Transform{});
    model.nodes.poseSchema.push_back(PoseSchema{});
    document.models.push_back(std::move(model));
    return document;
}

bool hasError(const Diagnostics& report, DiagCode code) {
    for (const Diagnostic& entry : report.byCode(code)) {
        if (entry.severity == Severity::Error) {
            return true;
        }
    }
    return false;
}

std::vector<u8> write(const Document& document) {
    Writer writer;
    return writer.write(document);
}

Document read(const std::vector<u8>& bytes) {
    Parser parser;
    std::optional<Document> document = parser.parse(std::span<const u8>(bytes.data(), bytes.size()));
    REQUIRE(document.has_value());
    return std::move(*document);
}

const AnimChannel* channelFor(const Model& model, u32 node, u32 sub) {
    for (const AnimChannel& channel : model.animChannels.channels) {
        if (channel.target.kind == TrackTarget::Kind::Node && channel.target.node == node &&
            channel.target.channel == Channel::EmitterProperty && channel.target.sub == sub) {
            return &channel;
        }
    }
    return nullptr;
}

// ---- fixtures: an .mdx and an .m3 with each system ---------------------------

mdx::Node mdxNode(const std::string& name, u32 objectId, u32 parentId) {
    mdx::Node node;
    node.name = name;
    node.objectId = objectId;
    node.parentId = parentId;
    return node;
}

template <class T>
mdx::Track<T> mdxTrack(std::vector<u32> times, std::vector<T> values) {
    mdx::Track<T> track;
    track.isUsed = true;
    track.interpolationType = mdx::InterpolationType::Linear;
    track.keyCount = times.size();
    track.timestamps = std::move(times);
    track.keys_data = std::move(values);
    return track;
}

mdx::Model makeMdx() {
    mdx::Model model;
    model.version = 800;
    model.modelName = "fx";

    mdx::Sequence stand;
    stand.name = "Stand";
    stand.intervalStart = 0;
    stand.intervalEnd = 1000;
    model.sequences.push_back(stand);

    mdx::Texture texture;
    texture.fileName = "textures/body.blp";
    model.textures.push_back(texture);
    mdx::Texture spark;
    spark.fileName = "textures/spark.blp";
    model.textures.push_back(spark);

    mdx::Material material;
    mdx::Layer layer;
    layer.textureId = 0;
    layer.textureAnimationId = 0xFFFFFFFF;
    material.layers.push_back(layer);
    model.materials.push_back(material);
    model.materials.push_back(material);

    mdx::Bone root;
    root.node = mdxNode("root", 0, mdx::Node::NO_PARENT);
    model.bones.push_back(root);

    mdx::ParticleEmitter prem;
    prem.node = mdxNode("prem", 1, 0);
    prem.node.flags = mdx::Node::NodeFlag::EmitterUsesMdl;
    prem.emissionRate = 3.0f;
    prem.gravity = -9.0f;
    prem.longitude = 0.25f;
    prem.latitude = 0.5f;
    prem.lifespan = 1.5f;
    prem.initialVelocity = 40.0f;
    prem.spawnModelFileName = "Abilities\\Spells\\Fire.mdl";
    prem.lifespanTracks = mdxTrack<f32>({0, 1000}, {1.5f, 2.5f});
    model.particleEmitters.push_back(prem);

    mdx::ParticleEmitter2 pre2;
    pre2.node = mdxNode("pre2", 2, 0);
    pre2.node.flags = mdx::Node::NodeFlag::Unshaded | mdx::Node::NodeFlag::LineEmitter |
                      mdx::Node::NodeFlag::XYQuad;
    pre2.speed = 120.0f;
    pre2.variation = 0.2f;
    pre2.latitude = 0.3f;
    pre2.gravity = 50.0f;
    pre2.lifespan = 0.8f;
    pre2.emissionRate = 25.0f;
    pre2.length = 10.0f;
    pre2.width = 12.0f;
    pre2.filterMode = 1;
    pre2.rows = 4;
    pre2.columns = 2;
    pre2.headOrTail = 2;
    pre2.tailLength = 1.5f;
    pre2.time = 0.4f;
    pre2.segmentColor = {Vector3f{1, 0, 0}, Vector3f{0, 1, 0}, Vector3f{0, 0, 1}};
    pre2.segmentAlpha = {255, 128, 0};
    pre2.segmentScaling = {5.0f, 10.0f, 20.0f};
    pre2.headInterval = {0, 3, 1};
    pre2.headDecayInterval = {4, 7, 2};
    pre2.tailInterval = {1, 2, 3};
    pre2.tailDecayInterval = {5, 6, 4};
    pre2.textureId = 1;
    pre2.squirt = 1;
    pre2.priorityPlane = -2;
    pre2.replaceableId = 0;
    pre2.speedTracks = mdxTrack<f32>({0, 500, 1000}, {120.0f, 60.0f, 0.0f});
    pre2.widthTracks = mdxTrack<f32>({0, 1000}, {12.0f, 24.0f});
    model.particleEmitters2.push_back(pre2);

    mdx::RibbonEmitter ribb;
    ribb.node = mdxNode("ribb", 3, 0);
    ribb.heightAbove = 15.0f;
    ribb.heightBelow = 5.0f;
    ribb.alpha = 0.75f;
    ribb.color = Vector3f{0.5f, 0.25f, 1.0f};
    ribb.lifespan = 0.6f;
    ribb.textureSlot = 2;
    ribb.emissionRate = 30;
    ribb.rows = 2;
    ribb.columns = 3;
    ribb.materialId = 1;
    ribb.gravity = 7.0f;
    ribb.heightAboveTracks = mdxTrack<f32>({0, 1000}, {15.0f, 30.0f});
    model.ribbonEmitters.push_back(ribb);

    model.pivotPoints = {Vector3f{0, 0, 0}, Vector3f{0, 0, 10}, Vector3f{0, 5, 0},
                         Vector3f{1, 2, 3}};
    return model;
}

/// A v1800 model with a PRE2, a PopcornFX emitter and a ribbon -- CORN between
/// the two, where Reforged numbers it -- and every CORN field and track set to
/// something its default is not. The colour keys are blue first, as the file
/// stores them.
/// @p times as the export writes them: Stand is laid out from 1000 ms.
std::vector<u32> laidOut(std::vector<u32> times) {
    for (u32& t : times) {
        t += 1000;
    }
    return times;
}

mdx::Model makeReforgedMdx() {
    mdx::Model model = makeMdx();
    model.version = 1800;
    model.particleEmitters.clear();
    model.particleEmitters2[0].node.objectId = 1;
    model.ribbonEmitters[0].node.objectId = 3;

    mdx::CornEmitter corn;
    corn.node = mdxNode("corn", 2, 0);
    // Unfogged without scaling, so reading either bit as the other shows.
    corn.node.flags = mdx::Node::NodeFlag::ParticleEmitter | mdx::Node::NodeFlag::Unshaded |
                      mdx::Node::NodeFlag::PopcornUnfogged;
    corn.lifeSpan = 1.5f;
    corn.emissionRate = 0.5f;
    corn.speed = 2.0f;
    corn.color = Vector3f{1.0f, 0.5f, 0.25f};
    corn.alpha = 0.75f;
    corn.replaceableId = 1;
    corn.path = "Abilities\\Spells\\Fire\\fire.pkb";
    corn.animVisibilityGuide = "Stand";
    corn.lifeSpanTracks = mdxTrack<f32>({0, 1000}, {1.5f, 3.0f});
    corn.emissionRateTracks = mdxTrack<f32>({0, 500}, {0.5f, 0.0f});
    corn.speedTracks = mdxTrack<f32>({0, 1000}, {2.0f, 1.0f});
    corn.colorTracks = mdxTrack<Vector3f>({0, 1000}, {Vector3f{0.25f, 0.5f, 1.0f},
                                                      Vector3f{0.0f, 0.0f, 1.0f}});
    corn.alphaTracks = mdxTrack<f32>({0, 1000}, {0.75f, 0.0f});
    corn.visibilityTracks = mdxTrack<f32>({0, 800}, {1.0f, 0.0f});
    corn.visibilityTracks.interpolationType = mdx::InterpolationType::None;
    model.cornEmitters.push_back(corn);

    model.pivotPoints = {Vector3f{0, 0, 0}, Vector3f{0, 5, 0}, Vector3f{0, 0, 20},
                         Vector3f{1, 2, 3}};
    return model;
}

template <class T>
m3::AnimRef<T> ref(u32 animId, const T& initValue, const T& nullValue = T{}) {
    m3::AnimRef<T> out;
    out.animId = animId;
    out.initValue = initValue;
    out.nullValue = nullValue;
    return out;
}

constexpr u32 Ref(u32 slot, u32 block) {
    return (slot << 16) | block;
}

constexpr u32 kRateId = 0x7001;
constexpr u32 kSquirtId = 0x7002;
constexpr u32 kActiveId = 0x7003;
constexpr u32 kCopyRateId = 0x7004;
constexpr u32 kUnkeyedId = 0x7005;
constexpr u32 kSplineId = 0x7006;

/// Two bones, two `PAR_` naming each other, one `PARC`, and a `RIB_` with an
/// `SRIB` riding the root -- every link the payloads carry, and one key in each
/// of the four streams an emitter property is written in.
m3::Model makeM3() {
    m3::Model model;
    model.name = "fx.m3";
    model.setVersion(29);

    m3::Sequence sequence;
    sequence.name = "Stand";
    sequence.startFrame = 0;
    sequence.endFrame = 1000;
    model.sequences.push_back(sequence);
    m3::AnimationGroup group;
    group.name = "Stand";
    group.subtrackIndices = {0};
    model.animationGroups.push_back(group);

    m3::SubTrackContainer stc;
    stc.name = "Stand";
    m3::AnimBlock<f32> rate;
    rate.timestamps = {0, 1000};
    rate.keys = {10.0f, 40.0f};
    stc.sdr3.push_back(rate);
    stc.animIds.push_back(kRateId);
    stc.animRefs.push_back(Ref(5, 0));
    m3::AnimBlock<f32> copyRate;
    copyRate.timestamps = {0, 500};
    copyRate.keys = {1.0f, 2.0f};
    stc.sdr3.push_back(copyRate);
    stc.animIds.push_back(kCopyRateId);
    stc.animRefs.push_back(Ref(5, 1));
    m3::AnimBlock<i16> squirt;
    squirt.timestamps = {0, 200};
    squirt.keys = {0, 12};
    stc.sds6.push_back(squirt);
    stc.animIds.push_back(kSquirtId);
    stc.animRefs.push_back(Ref(7, 0));
    m3::AnimBlock<m3::Flag> active;
    active.timestamps = {0, 800};
    active.keys = {m3::Flag{1}, m3::Flag{0}};
    stc.sdfg.push_back(active);
    stc.animIds.push_back(kActiveId);
    stc.animRefs.push_back(Ref(11, 0));
    m3::AnimBlock<Vector3f> spline;
    spline.timestamps = {0, 1000};
    spline.keys = {Vector3f{0, 0, 0}, Vector3f{0, 0, 9}};
    stc.sd3v.push_back(spline);
    stc.animIds.push_back(kSplineId);
    stc.animRefs.push_back(Ref(2, 0));
    model.subTrackCollections.push_back(stc);

    for (int b = 0; b < 2; ++b) {
        m3::Bone bone;
        bone.name = b == 0 ? "Root" : "Hand";
        bone.parentIndex = b == 0 ? 0xFFFFu : 0u;
        bone.rotation.initValue = Quaternion{0, 0, 0, 1};
        bone.scale.initValue = Vector3f{1, 1, 1};
        bone.visibility.initValue = 1u;
        model.bones.push_back(bone);
    }

    m3::MaterialMap map;
    map.materialType = m3::MaterialType::Standard;
    map.materialIndex = 0;
    model.materialMaps.push_back(map);
    m3::StandardMaterial material;
    material.name = "spark";
    model.standardMaterials.push_back(material);

    m3::ParticleEmitter first;
    first.boneIndex = 1;
    first.materialIndex = 0;
    first.emissionRate = ref(kRateId, 10.0f);
    first.squirtAmount = ref<u16>(kSquirtId, 0);
    first.initialSpeed = ref(kUnkeyedId, 3.5f, 0.0f);
    first.colorStart = ref(0, m3::ColorBGRA{10, 20, 30, 255});
    first.sizeAnimation = ref(0, Vector3f{1, 2, 3});
    first.uvTiling = ref(0, Vector2f{2, 2}, Vector2f{1, 1});
    first.lifetime = ref(0, 2.0f);
    first.pitchType = 3;
    first.pitchAmplitude = ref(0, 0.5f);
    first.emitterShape = m3::EmitterShape::Spline;
    first.splineLineData.push_back(ref(0, Vector3f{1, 0, 0}));
    first.splineLineData.push_back(ref(kSplineId, Vector3f{0, 0, 0}));
    first.shapeRegions = {0};
    first.instanceType = m3::ParticleInstanceType::Tail;
    first.flags = m3::ParticleFlag::Sort | m3::ParticleFlag::LitParts;
    first.additionalFlags = m3::ParticleAdditionalFlag::WorldSpace;
    first.trailLinkIndex = 1;
    first.trailChance = 0.5f;
    first.ribbonLinkIndex = 0;
    first.modelPaths = {std::string("Assets\\Rock.m3")};
    first.maxParticles = 64;
    first.gravity = -1.5f;
    first.killRadius = 30.0f;
    first.copyIndices = {0};
    model.particleEmitters.push_back(first);

    m3::ParticleEmitter second;
    second.boneIndex = 0;
    second.materialIndex = 0;
    second.collisionSpawnIndex = 0;
    second.emissionRate = ref(0, 5.0f);
    model.particleEmitters.push_back(second);

    m3::ParticleEmitterCopy copy;
    copy.boneIndex = 0;
    copy.emissionRate = ref(kCopyRateId, 1.0f);
    copy.squirtAmount = ref<u16>(0, 4);
    model.particleEmitterCopies.push_back(copy);

    m3::RibbonEmitter ribbon;
    ribbon.boneIndex = 1;
    ribbon.materialIndex = 0;
    ribbon.active = ref<u32>(kActiveId, 1u, 0u);
    ribbon.lifetime = ref(0, 0.7f);
    // The record's `emitterShape` is the cross-section, `ribbonType` the cull word.
    ribbon.emitterShape = static_cast<u32>(m3::RibbonType::Cylinder);
    ribbon.ribbonType = static_cast<m3::RibbonType>(1);
    ribbon.edges = 6;
    ribbon.divisions = 20.0f;
    ribbon.yawType = 2;
    ribbon.yawAmplitude = ref(0, 0.1f);
    m3::SplineRibbon point;
    point.boneIndex = 0;
    point.emissionOffset = Vector3f{0, 1, 0};
    point.endTangent = Vector3f{0, 0, 4.0f};
    point.endOffset = Vector3f{1.0f, 2.0f, 3.0f};
    point.yawType = 1;
    point.yawAmplitude = ref(0, 0.25f);
    ribbon.splineRibbons.push_back(point);
    model.ribbonEmitters.push_back(ribbon);
    return model;
}

Document fromM3(const m3::Model& model) {
    M3Converter converter;
    Result<Document> result = converter.fromM3(model, ProfileId::Sc2);
    REQUIRE(result.ok());
    return std::move(*result.value);
}

Document fromMdx(const mdx::Model& model) {
    MdxConverter converter;
    Result<Document> result = converter.fromMdx(model);
    REQUIRE(result.ok());
    return std::move(*result.value);
}

u32 nodeNamed(const Model& model, const std::string& name) {
    for (u32 n = 0; n < model.nodes.size(); ++n) {
        if (model.nodes.nodes[n].name == name) {
            return n;
        }
    }
    return kInvalidNode;
}

/// The key stream @p animId plays in, as `(slot << 16) | block`.
u32 streamOf(const m3::Model& model, u32 animId) {
    for (const m3::SubTrackContainer& stc : model.subTrackCollections) {
        for (std::size_t k = 0; k < stc.animIds.size(); ++k) {
            if (stc.animIds[k] == animId) {
                return stc.animRefs[k];
            }
        }
    }
    return kInvalidIndex;
}

} // namespace

// ============================================================================
// The gate
// ============================================================================

TEST_CASE("wem emitter systems are gated by the profile registry", "[wem][node][emitter]") {
    for (u32 p = 0; p < static_cast<u32>(ProfileId::Count); ++p) {
        const ProfileId profile = static_cast<ProfileId>(p);
        const bool warcraft = IsWc3(profile);
        const bool starcraft = profile == ProfileId::Sc2 || profile == ProfileId::Heroes;
        const bool wow = profile == ProfileId::Wow;
        INFO(ToString(profile));
        for (u32 k = 0; k < static_cast<u32>(NodeKind::Count); ++k) {
            const NodeKind kind = static_cast<NodeKind>(k);
            INFO(ToString(kind));
            const bool expected = HasNodeKind(kSharedNodeKinds, kind) ||
                                  (warcraft && HasNodeKind(kWc3NodeKinds | kWc3FaceKinds, kind)) ||
                                  (starcraft && HasNodeKind(kSc2NodeKinds | kSc2FieldKinds | kSc2SceneKinds, kind)) ||
                                  (wow && HasNodeKind(kWowNodeKinds, kind));
            CHECK(CarriesNodeKind(profile, kind) == expected);
        }
    }
    CHECK(ProfilesCarryingNodeKind(NodeKind::Wc3ParticleEmitter2) ==
          (ProfileBit(ProfileId::Wc3Classic) | ProfileBit(ProfileId::Wc3Reforged) |
           ProfileBit(ProfileId::Wc3Definitive)));
    CHECK(ProfilesCarryingNodeKind(NodeKind::Sc2RibbonEmitter) ==
          (ProfileBit(ProfileId::Sc2) | ProfileBit(ProfileId::Heroes)));
    // Generic has no exporter and no game: it carries the shared kinds alone.
    CHECK_FALSE(CarriesNodeKind(ProfileId::Generic, NodeKind::Sc2ParticleEmitter));
    CHECK(IsEmitterSystemKind(NodeKind::Wc3RibbonEmitter));
    CHECK_FALSE(IsEmitterSystemKind(NodeKind::RibbonEmitter));
    // Warcraft III's alone, and no emitter system.
    CHECK(ProfilesCarryingNodeKind(NodeKind::Wc3FaceFx) ==
          (ProfileBit(ProfileId::Wc3Classic) | ProfileBit(ProfileId::Wc3Reforged) |
           ProfileBit(ProfileId::Wc3Definitive)));
    CHECK_FALSE(IsEmitterSystemKind(NodeKind::Wc3FaceFx));
    CHECK(IsRibbonEmitterKind(NodeKind::Sc2RibbonEmitter));
    CHECK(IsParticleEmitterKind(NodeKind::Wc3ParticleEmitter1));
    CHECK(ProfilesCarryingNodeKind(NodeKind::M2ParticleEmitter) == ProfileBit(ProfileId::Wow));
    CHECK(IsEmitterSystemKind(NodeKind::M2ParticleEmitter));
    CHECK(IsParticleEmitterKind(NodeKind::M2ParticleEmitter));
    CHECK(ProfilesCarryingNodeKind(NodeKind::M2RibbonEmitter) == ProfileBit(ProfileId::Wow));
    CHECK(IsEmitterSystemKind(NodeKind::M2RibbonEmitter));
    CHECK(IsRibbonEmitterKind(NodeKind::M2RibbonEmitter));
}

TEST_CASE("wem every emitter system declares a closed property table", "[wem][node][emitter]") {
    CHECK(EmitterPropertyCount(NodeKind::Wc3ParticleEmitter1) ==
          static_cast<u32>(Wc3Particle1Property::Count));
    CHECK(EmitterPropertyCount(NodeKind::Wc3ParticleEmitter2) ==
          static_cast<u32>(Wc3Particle2Property::Count));
    CHECK(EmitterPropertyCount(NodeKind::Wc3RibbonEmitter) ==
          static_cast<u32>(Wc3RibbonProperty::Count));
    CHECK(EmitterPropertyCount(NodeKind::Wc3CornEmitter) ==
          static_cast<u32>(Wc3CornProperty::Count));
    CHECK(EmitterPropertyCount(NodeKind::Sc2ParticleEmitter) ==
          static_cast<u32>(Sc2ParticleProperty::Count));
    CHECK(EmitterPropertyCount(NodeKind::Sc2RibbonEmitter) ==
          static_cast<u32>(Sc2RibbonProperty::Count));
    CHECK(EmitterPropertyCount(NodeKind::M2ParticleEmitter) ==
          static_cast<u32>(M2ParticleProperty::Count));
    CHECK(EmitterPropertyCount(NodeKind::M2RibbonEmitter) ==
          static_cast<u32>(M2RibbonProperty::Count));
    // WoW's gravity keys a vector, and a rescale restates it.
    const EmitterPropertyDesc* gravity = FindEmitterProperty(
        NodeKind::M2ParticleEmitter, EmitterPropertySub(static_cast<u32>(M2ParticleProperty::Gravity)));
    REQUIRE(gravity != nullptr);
    CHECK(gravity->type == geom::AttrType::F32x3);
    CHECK(gravity->length);
    CHECK(EmitterPropertyCount(NodeKind::Bone) == 0u);
    CHECK(EmitterPropertyCount(NodeKind::ParticleEmitter) == 0u);

    const EmitterPropertyDesc* squirt =
        FindEmitterProperty(NodeKind::Sc2ParticleEmitter, Sub(Sc2ParticleProperty::SquirtAmount));
    REQUIRE(squirt != nullptr);
    CHECK(std::string(squirt->name) == "squirtAmount");
    CHECK(squirt->type == geom::AttrType::U32);
    const EmitterPropertyDesc* color =
        FindEmitterProperty(NodeKind::Sc2RibbonEmitter, Sub(Sc2RibbonProperty::ColorMid));
    REQUIRE(color != nullptr);
    CHECK(color->type == geom::AttrType::F32x4);
    // A CORN's properties multiply its effect's own, so none is a length.
    for (u32 p = 0; p < static_cast<u32>(Wc3CornProperty::Count); ++p) {
        const EmitterPropertyDesc* multiplier =
            FindEmitterProperty(NodeKind::Wc3CornEmitter, EmitterPropertySub(p));
        REQUIRE(multiplier != nullptr);
        CHECK(multiplier->type == geom::AttrType::F32);
        CHECK_FALSE(multiplier->length);
    }

    // An element is only a per-element property's to name.
    CHECK(FindEmitterProperty(NodeKind::Sc2ParticleEmitter,
                              Sub(Sc2ParticleProperty::SplinePoint, 7)) != nullptr);
    CHECK(FindEmitterProperty(NodeKind::Sc2ParticleEmitter,
                              Sub(Sc2ParticleProperty::EmissionRate, 1)) == nullptr);
    CHECK(FindEmitterProperty(NodeKind::Sc2ParticleEmitter,
                              static_cast<u32>(Sc2ParticleProperty::Count)) == nullptr);
    CHECK(FindEmitterProperty(NodeKind::Bone, 0) == nullptr);
}

// ============================================================================
// Validate
// ============================================================================

TEST_CASE("wem a system no declared profile carries is structural", "[wem][node][emitter]") {
    Document document = makeDocument(ProfileId::Sc2);
    document.models[0].nodes.add(makeNode("pre2", NodeKind::Wc3ParticleEmitter2, 0));
    CHECK(hasError(Validate(document, ValidateLevel::Structural), DiagCode::NodeKindNotCarried));

    // Declaring a game that runs it is what makes the node legal.
    document.declare(ProfileId::Wc3Classic);
    CHECK_FALSE(
        hasError(Validate(document, ValidateLevel::Structural), DiagCode::NodeKindNotCarried));
}

TEST_CASE("wem an emitter property channel answers to its node's table", "[wem][node][emitter]") {
    Document document = makeDocument(ProfileId::Sc2);
    Model& model = document.models[0];
    model.nodes.add(makeNode("par", NodeKind::Sc2ParticleEmitter, 0));

    AnimChannel good;
    good.id = 1;
    good.target.node = 1;
    good.target.channel = Channel::EmitterProperty;
    good.target.sub = Sub(Sc2ParticleProperty::ColorStart);
    good.valueType = geom::AttrType::F32x4;
    model.animChannels.add(good);
    CHECK_FALSE(hasError(Validate(document, ValidateLevel::Structural), DiagCode::IndexOutOfRange));
    CHECK_FALSE(
        hasError(Validate(document, ValidateLevel::Structural), DiagCode::AttributeCountMismatch));

    SECTION("a property keyed as the wrong type") {
        model.animChannels.channels[0].valueType = geom::AttrType::F32;
        CHECK(hasError(Validate(document, ValidateLevel::Structural),
                       DiagCode::AttributeCountMismatch));
    }
    SECTION("a property on a node that has no such table") {
        model.animChannels.channels[0].target.node = 0;
        CHECK(hasError(Validate(document, ValidateLevel::Structural), DiagCode::IndexOutOfRange));
    }
    SECTION("a property past the kind's enum") {
        model.animChannels.channels[0].target.sub =
            static_cast<u32>(Sc2ParticleProperty::Count) + 3;
        CHECK(hasError(Validate(document, ValidateLevel::Structural), DiagCode::IndexOutOfRange));
    }
}

TEST_CASE("wem an emitter's links name nodes of the kind they need", "[wem][node][emitter]") {
    Document document = makeDocument(ProfileId::Sc2);
    Model& model = document.models[0];
    model.nodes.add(makeNode("par", NodeKind::Sc2ParticleEmitter, 0));
    model.nodes.add(makeNode("rib", NodeKind::Sc2RibbonEmitter, 0));
    model.nodes.add(makeNode("copy", NodeKind::Sc2ParticleEmitter, 0));
    auto& copy = std::get<Sc2ParticleEmitterPayload>(model.nodes.nodes[3].payload);
    copy.copyOf = 1;
    auto& source = std::get<Sc2ParticleEmitterPayload>(model.nodes.nodes[1].payload);
    source.materialSlot = 0;
    CHECK_FALSE(
        hasError(Validate(document, ValidateLevel::Structural), DiagCode::DanglingNodeReference));

    SECTION("a copy of a ribbon") {
        copy.copyOf = 2;
        CHECK(hasError(Validate(document, ValidateLevel::Structural),
                       DiagCode::DanglingNodeReference));
    }
    SECTION("a copy of a copy") {
        source.copyOf = 3;
        CHECK(hasError(Validate(document, ValidateLevel::Structural),
                       DiagCode::DanglingNodeReference));
    }
    SECTION("a link past the tree") {
        source.trailLink = 40;
        CHECK(hasError(Validate(document, ValidateLevel::Structural),
                       DiagCode::DanglingNodeReference));
    }
    SECTION("a material slot past the model's") {
        source.materialSlot = 5;
        CHECK(hasError(Validate(document, ValidateLevel::Structural), DiagCode::IndexOutOfRange));
    }
}

// ============================================================================
// Serialization
// ============================================================================

TEST_CASE("wem every emitter payload survives the binary round trip", "[wem][node][emitter]") {
    Document document = makeDocument(ProfileId::Sc2);
    document.declare(ProfileId::Wc3Classic);
    Model& model = document.models[0];

    Node pre2 = makeNode("pre2", NodeKind::Wc3ParticleEmitter2, 0);
    auto& p2 = std::get<Wc3ParticleEmitter2Payload>(pre2.payload);
    p2.speed = 3.0f;
    p2.middle.color = Vector3f{0.1f, 0.2f, 0.3f};
    p2.tailDecay.repeat = 9;
    p2.xyQuad = true;
    model.nodes.add(std::move(pre2));

    Node prem = makeNode("prem", NodeKind::Wc3ParticleEmitter1, 0);
    std::get<Wc3ParticleEmitter1Payload>(prem.payload).spawnModel.path = "a.mdl";
    model.nodes.add(std::move(prem));

    Node ribb = makeNode("ribb", NodeKind::Wc3RibbonEmitter, 0);
    std::get<Wc3RibbonEmitterPayload>(ribb.payload).heightBelow = 4.0f;
    model.nodes.add(std::move(ribb));

    Node par = makeNode("par", NodeKind::Sc2ParticleEmitter, 0);
    auto& sp = std::get<Sc2ParticleEmitterPayload>(par.payload);
    sp.emissionRate.nullValue = 2.0f;
    sp.colorEnd.initValue = Vector4f{1, 0.5f, 0.25f, 1};
    sp.splinePoints.resize(2);
    sp.splinePoints[1].initValue = Vector3f{4, 5, 6};
    sp.models.push_back(AssetKey{AssetKey::kNoId, AssetKey::kNoId, "rock.m3"});
    sp.shapeSections = {2, 3};
    sp.horizontal.type = static_cast<Sc2WaveCurve>(7); // a word no curve names still crosses
    model.nodes.add(std::move(par));

    Node copy = makeNode("copy", NodeKind::Sc2ParticleEmitter, 0);
    std::get<Sc2ParticleEmitterPayload>(copy.payload).copyOf = 4;
    model.nodes.add(std::move(copy));

    Node rib = makeNode("rib", NodeKind::Sc2RibbonEmitter, 0);
    auto& sr = std::get<Sc2RibbonEmitterPayload>(rib.payload);
    sr.active.initValue = 1;
    sr.splinePoints.resize(1);
    sr.splinePoints[0].node = 0;
    sr.splinePoints[0].velocityVariation.frequency.initValue = 8.0f;
    model.nodes.add(std::move(rib));

    document.declare(ProfileId::Wow);
    Node m2 = makeNode("m2", NodeKind::M2ParticleEmitter, 0);
    auto& mp = std::get<M2ParticleEmitterPayload>(m2.payload);
    mp.flags = 0x60830431u;
    mp.gravity = Vector3f{0, 0.5f, -2};
    mp.alphaTimes = {0, 0.175f, 1};
    mp.alphas = {0, 0.787f, 0};
    mp.scales = {Vector2f{0.4f, 0.4f}};
    mp.headCells = {3};
    mp.splinePoints = {Vector3f{1, 2, 3}};
    model.nodes.add(std::move(m2));

    Node corn = makeNode("corn", NodeKind::Wc3CornEmitter, 0);
    auto& wc = std::get<Wc3CornEmitterPayload>(corn.payload);
    wc.emissionRate = 0.25f;
    wc.color = Vector3f{0.5f, 0.25f, 1.0f};
    wc.effect.path = "fx.pkb";
    wc.animVisibilityGuide = "Birth";
    wc.popcornScaling = true;
    model.nodes.add(std::move(corn));

    const std::vector<u8> bytes = write(document);
    const Document back = read(bytes);
    // A field the reader skipped would be written back as its default, so the
    // second write matching the first byte for byte is every field read.
    CHECK(write(back) == bytes);

    const NodeTree& tree = back.models[0].nodes;
    REQUIRE(tree.size() == model.nodes.size());
    for (u32 n = 0; n < tree.size(); ++n) {
        CHECK(tree.nodes[n].kind == model.nodes.nodes[n].kind);
        CHECK(tree.nodes[n].payloadMatchesKind());
    }
    const auto& rp2 = std::get<Wc3ParticleEmitter2Payload>(tree.nodes[1].payload);
    CHECK(rp2.middle.color.y == 0.2f);
    CHECK(rp2.tailDecay.repeat == 9u);
    CHECK(rp2.xyQuad);
    const auto& rsp = std::get<Sc2ParticleEmitterPayload>(tree.nodes[4].payload);
    CHECK(rsp.emissionRate.nullValue == 2.0f);
    REQUIRE(rsp.splinePoints.size() == 2u);
    CHECK(rsp.splinePoints[1].initValue.z == 6.0f);
    REQUIRE(rsp.models.size() == 1u);
    CHECK(rsp.models[0].path == "rock.m3");
    CHECK(rsp.shapeSections == std::vector<u32>{2, 3});
    CHECK(std::get<Sc2ParticleEmitterPayload>(tree.nodes[5].payload).copyOf == 4u);
    const auto& rsr = std::get<Sc2RibbonEmitterPayload>(tree.nodes[6].payload);
    REQUIRE(rsr.splinePoints.size() == 1u);
    CHECK(rsr.splinePoints[0].velocityVariation.frequency.initValue == 8.0f);
    const auto& rm2 = std::get<M2ParticleEmitterPayload>(tree.nodes[7].payload);
    CHECK(rm2.flags == 0x60830431u);
    CHECK(rm2.gravity.y == 0.5f);
    CHECK(rm2.alphas == std::vector<f32>{0, 0.787f, 0});
    REQUIRE(rm2.scales.size() == 1u);
    CHECK(rm2.scales[0].x == 0.4f);
    CHECK(rm2.headCells == std::vector<u32>{3});
    REQUIRE(rm2.splinePoints.size() == 1u);
    CHECK(rm2.splinePoints[0].z == 3.0f);
    const auto& rwc = std::get<Wc3CornEmitterPayload>(tree.nodes[8].payload);
    CHECK(rwc.emissionRate == 0.25f);
    CHECK(rwc.color.z == 1.0f);
    CHECK(rwc.effect.path == "fx.pkb");
    CHECK(rwc.animVisibilityGuide == "Birth");
    CHECK(rwc.popcornScaling);
    CHECK_FALSE(rwc.unfogged);
}

// ============================================================================
// Warcraft III
// ============================================================================

TEST_CASE("wem mdx carries all three Warcraft III systems both ways", "[wem][node][emitter]") {
    const mdx::Model source = makeMdx();
    const Document document = fromMdx(source);
    const Model& model = document.models[0];
    CHECK_FALSE(Validate(document, ValidateLevel::Profile).hasErrors());

    const u32 premNode = nodeNamed(model, "prem");
    const u32 pre2Node = nodeNamed(model, "pre2");
    const u32 ribbNode = nodeNamed(model, "ribb");
    REQUIRE(premNode != kInvalidNode);
    REQUIRE(pre2Node != kInvalidNode);
    REQUIRE(ribbNode != kInvalidNode);
    CHECK(model.nodes.nodes[premNode].kind == NodeKind::Wc3ParticleEmitter1);
    CHECK(model.nodes.nodes[pre2Node].kind == NodeKind::Wc3ParticleEmitter2);
    CHECK(model.nodes.nodes[ribbNode].kind == NodeKind::Wc3RibbonEmitter);

    const auto& p1 = std::get<Wc3ParticleEmitter1Payload>(model.nodes.nodes[premNode].payload);
    CHECK(p1.speed == 40.0f);
    CHECK(p1.spawnModel.path == "Abilities\\Spells\\Fire.mdl");
    CHECK(p1.usesMdl);
    CHECK_FALSE(p1.usesTga);
    const auto& p2 = std::get<Wc3ParticleEmitter2Payload>(model.nodes.nodes[pre2Node].payload);
    CHECK(p2.texture == 1u);
    CHECK(p2.filter == Wc3ParticleFilter::Additive);
    CHECK(p2.headOrTail == Wc3ParticleHeadOrTail::Both);
    CHECK(p2.middle.alpha == 128);
    CHECK(p2.tailLife.repeat == 3u);
    CHECK(p2.unshaded);
    CHECK(p2.lineEmitter);
    CHECK(p2.xyQuad);
    CHECK_FALSE(p2.unfogged);
    const auto& r = std::get<Wc3RibbonEmitterPayload>(model.nodes.nodes[ribbNode].payload);
    CHECK(r.materialSlot == 1u);
    CHECK(r.color.z == 1.0f);

    // Each keyed property is a channel of its own kind's table.
    CHECK(channelFor(model, pre2Node, EmitterPropertySub(static_cast<u32>(
                                          Wc3Particle2Property::Speed))) != nullptr);
    CHECK(channelFor(model, pre2Node, EmitterPropertySub(static_cast<u32>(
                                          Wc3Particle2Property::Width))) != nullptr);
    CHECK(channelFor(model, premNode, EmitterPropertySub(static_cast<u32>(
                                          Wc3Particle1Property::Lifespan))) != nullptr);
    CHECK(channelFor(model, ribbNode, EmitterPropertySub(static_cast<u32>(
                                          Wc3RibbonProperty::HeightAbove))) != nullptr);

    MdxConverter converter;
    Result<mdx::Model> back = converter.toMdx(document, ProfileId::Wc3Classic, 800);
    REQUIRE(back.ok());
    REQUIRE(back->particleEmitters.size() == 1u);
    REQUIRE(back->particleEmitters2.size() == 1u);
    REQUIRE(back->ribbonEmitters.size() == 1u);

    const mdx::ParticleEmitter& e1 = back->particleEmitters[0];
    const mdx::ParticleEmitter& s1 = source.particleEmitters[0];
    CHECK(e1.emissionRate == s1.emissionRate);
    CHECK(e1.gravity == s1.gravity);
    CHECK(e1.longitude == s1.longitude);
    CHECK(e1.latitude == s1.latitude);
    CHECK(e1.lifespan == s1.lifespan);
    CHECK(e1.initialVelocity == s1.initialVelocity);
    CHECK(e1.spawnModelFileName == s1.spawnModelFileName);
    CHECK(static_cast<u32>(e1.node.flags) == static_cast<u32>(s1.node.flags));
    CHECK(e1.lifespanTracks.timestamps == laidOut(s1.lifespanTracks.timestamps));
    CHECK(e1.lifespanTracks.keys_data == s1.lifespanTracks.keys_data);

    const mdx::ParticleEmitter2& e2 = back->particleEmitters2[0];
    const mdx::ParticleEmitter2& s2 = source.particleEmitters2[0];
    CHECK(e2.speed == s2.speed);
    CHECK(e2.variation == s2.variation);
    CHECK(e2.width == s2.width);
    CHECK(e2.length == s2.length);
    CHECK(e2.filterMode == s2.filterMode);
    CHECK(e2.rows == s2.rows);
    CHECK(e2.columns == s2.columns);
    CHECK(e2.headOrTail == s2.headOrTail);
    CHECK(e2.tailLength == s2.tailLength);
    CHECK(e2.time == s2.time);
    CHECK(e2.segmentColor[2].z == s2.segmentColor[2].z);
    CHECK(e2.segmentAlpha == s2.segmentAlpha);
    CHECK(e2.segmentScaling == s2.segmentScaling);
    CHECK(e2.headInterval == s2.headInterval);
    CHECK(e2.headDecayInterval == s2.headDecayInterval);
    CHECK(e2.tailInterval == s2.tailInterval);
    CHECK(e2.tailDecayInterval == s2.tailDecayInterval);
    CHECK(e2.textureId == s2.textureId);
    CHECK(e2.squirt == s2.squirt);
    CHECK(e2.priorityPlane == s2.priorityPlane);
    CHECK(static_cast<u32>(e2.node.flags) == static_cast<u32>(s2.node.flags));
    CHECK(e2.speedTracks.timestamps == laidOut(s2.speedTracks.timestamps));
    CHECK(e2.speedTracks.keys_data == s2.speedTracks.keys_data);
    CHECK(e2.widthTracks.keys_data == s2.widthTracks.keys_data);
    CHECK_FALSE(e2.lengthTracks.isUsed);

    const mdx::RibbonEmitter& er = back->ribbonEmitters[0];
    const mdx::RibbonEmitter& sr = source.ribbonEmitters[0];
    CHECK(er.heightAbove == sr.heightAbove);
    CHECK(er.heightBelow == sr.heightBelow);
    CHECK(er.alpha == sr.alpha);
    CHECK(er.color.y == sr.color.y);
    CHECK(er.lifespan == sr.lifespan);
    CHECK(er.textureSlot == sr.textureSlot);
    CHECK(er.emissionRate == sr.emissionRate);
    CHECK(er.rows == sr.rows);
    CHECK(er.columns == sr.columns);
    CHECK(er.materialId == sr.materialId);
    CHECK(er.gravity == sr.gravity);
    CHECK(er.heightAboveTracks.keys_data == sr.heightAboveTracks.keys_data);

    // MDX numbers nodes by chunk -- PREM before PRE2 before RIBB, the source's
    // own order.
    CHECK(e1.node.objectId < e2.node.objectId);
    CHECK(e2.node.objectId < er.node.objectId);
}

TEST_CASE("wem mdx writes no negative emission rate or lifespan", "[wem][node][emitter]") {
    // Warcraft III sizes a pool as rate x 1.15 x lifespan cast to unsigned, so a
    // negative one asks for four billion particles and the game dies on the
    // model. World of Warcraft ships them (boundfireelemental's rate keys reach
    // -11.45) and reads them as no emission.
    mdx::Model source = makeMdx();
    source.particleEmitters2[0].emissionRate = -11.5f;
    source.particleEmitters2[0].emissionRateTracks = mdxTrack<f32>({0, 1000}, {5.0f, -11.5f});
    source.particleEmitters[0].lifespanTracks = mdxTrack<f32>({0, 1000}, {1.5f, -2.0f});
    const Document document = fromMdx(source);

    MdxConverter converter;
    Result<mdx::Model> back = converter.toMdx(document, ProfileId::Wc3Classic, 800);
    REQUIRE(back.ok());
    // The loader's rule, kept with the others: every route to a file runs it
    // (`mdx::makeLoadable`), and an export says what it did.
    Diagnostics said;
    FinishMdxExport(*back, said);
    CHECK(said.countOf(DiagCode::Unspecified) >= 1u);
    REQUIRE(back->particleEmitters2.size() == 1u);
    REQUIRE(back->particleEmitters.size() == 1u);
    const auto noneBelowZero = [](const mdx::Track<f32>& track, f32 highest) {
        const auto keys = track.keys();
        REQUIRE_FALSE(keys.empty());
        CHECK(*std::min_element(keys.begin(), keys.end()) == 0.0f);
        CHECK(*std::max_element(keys.begin(), keys.end()) == highest);
    };
    CHECK(back->particleEmitters2[0].emissionRate == 0.0f);
    noneBelowZero(back->particleEmitters2[0].emissionRateTracks, 5.0f);
    noneBelowZero(back->particleEmitters[0].lifespanTracks, 1.5f);
}

TEST_CASE("wem mdx carries a PopcornFX emitter both ways", "[wem][node][emitter]") {
    // CORN imported as a generic reference holding only its path, and exported
    // as an empty PRE2: every Reforged effect an edit rebuilt was gone (1,374
    // of 1,382 shipped v1800 files lost every one).
    const mdx::Model source = makeReforgedMdx();
    const Document document = fromMdx(source);
    const Model& model = document.models[0];
    CHECK_FALSE(Validate(document, ValidateLevel::Profile).hasErrors());

    const u32 cornNode = nodeNamed(model, "corn");
    REQUIRE(cornNode != kInvalidNode);
    CHECK(model.nodes.nodes[cornNode].kind == NodeKind::Wc3CornEmitter);
    const auto& payload = std::get<Wc3CornEmitterPayload>(model.nodes.nodes[cornNode].payload);
    CHECK(payload.lifespan == 1.5f);
    CHECK(payload.emissionRate == 0.5f);
    CHECK(payload.speed == 2.0f);
    CHECK(payload.color.x == 1.0f);
    CHECK(payload.color.z == 0.25f);
    CHECK(payload.alpha == 0.75f);
    CHECK(payload.replaceableId == 1u);
    CHECK(payload.effect.path == source.cornEmitters[0].path);
    CHECK(payload.animVisibilityGuide == "Stand");
    CHECK(payload.unshaded);
    CHECK_FALSE(payload.sortPrimsFarZ);
    // 0x20000 and 0x40000 are CORN's own, not PRE2's `LineEmitter`/`Unfogged`.
    CHECK(payload.unfogged);
    CHECK_FALSE(payload.popcornScaling);

    // The three multipliers are its own properties; colour, alpha and
    // visibility the shared channels, the colour RGB like every other.
    for (const Wc3CornProperty property :
         {Wc3CornProperty::Lifespan, Wc3CornProperty::EmissionRate, Wc3CornProperty::Speed}) {
        CHECK(channelFor(model, cornNode, EmitterPropertySub(static_cast<u32>(property))) !=
              nullptr);
    }
    const AnimChannel* colour = nullptr;
    u32 shared = 0;
    for (const AnimChannel& channel : model.animChannels.channels) {
        if (channel.target.node != cornNode) {
            continue;
        }
        if (channel.target.channel == Channel::Color) {
            colour = &channel;
        }
        shared += channel.target.channel == Channel::Color ||
                          channel.target.channel == Channel::Alpha ||
                          channel.target.channel == Channel::Visibility
                      ? 1
                      : 0;
    }
    CHECK(shared == 3u);
    REQUIRE(colour != nullptr);
    const SubTrack* colourKeys = nullptr;
    for (const SubTrackContainer& container : document.clips[0].containers) {
        colourKeys = colourKeys != nullptr ? colourKeys : container.find(colour->id);
    }
    REQUIRE(colourKeys != nullptr);
    Vector3f first{};
    std::memcpy(&first, colourKeys->values.data(), sizeof(Vector3f));
    CHECK(first.x == 1.0f); // red first once it is WEM's
    CHECK(first.z == 0.25f);

    // Through the file and back out, record for record.
    const Document reread = read(write(document));
    MdxConverter converter;
    Result<mdx::Model> back = converter.toMdx(reread, ProfileId::Wc3Reforged, 1800);
    REQUIRE(back.ok());
    CHECK(back->particleEmitters2.size() == 1u); // no CORN written as a PRE2
    REQUIRE(back->cornEmitters.size() == 1u);
    const mdx::CornEmitter& out = back->cornEmitters[0];
    const mdx::CornEmitter& in = source.cornEmitters[0];
    CHECK(out.node.name == in.node.name);
    CHECK(static_cast<u32>(out.node.flags) == static_cast<u32>(in.node.flags));
    CHECK(out.lifeSpan == in.lifeSpan);
    CHECK(out.emissionRate == in.emissionRate);
    CHECK(out.speed == in.speed);
    CHECK(out.color == in.color);
    CHECK(out.alpha == in.alpha);
    CHECK(out.replaceableId == in.replaceableId);
    CHECK(out.path == in.path);
    CHECK(out.animVisibilityGuide == in.animVisibilityGuide);
    const auto sameTrack = [](const auto& a, const auto& b) {
        return a.isUsed == b.isUsed && a.timestamps == laidOut(b.timestamps) &&
               a.keys_data == b.keys_data && a.interpolationType == b.interpolationType;
    };
    CHECK(sameTrack(out.lifeSpanTracks, in.lifeSpanTracks));
    CHECK(sameTrack(out.emissionRateTracks, in.emissionRateTracks));
    CHECK(sameTrack(out.speedTracks, in.speedTracks));
    CHECK(sameTrack(out.colorTracks, in.colorTracks)); // blue first again
    CHECK(sameTrack(out.alphaTracks, in.alphaTracks));
    CHECK(sameTrack(out.visibilityTracks, in.visibilityTracks));

    // Numbered where Reforged numbers it: after PRE2, before RIBB.
    REQUIRE(back->ribbonEmitters.size() == 1u);
    CHECK(back->particleEmitters2[0].node.objectId < out.node.objectId);
    CHECK(out.node.objectId < back->ribbonEmitters[0].node.objectId);
    CHECK(back->pivotPoints[out.node.objectId] == source.pivotPoints[in.node.objectId]);

    // An edit to a typed flag wins over the raw word the import kept.
    Document edited = reread;
    Model& editedModel = edited.models[0];
    auto& flags =
        std::get<Wc3CornEmitterPayload>(editedModel.nodes.nodes[nodeNamed(editedModel, "corn")].payload);
    flags.unfogged = false;
    flags.popcornScaling = true;
    Result<mdx::Model> flipped = converter.toMdx(edited, ProfileId::Wc3Reforged, 1800);
    REQUIRE(flipped.ok());
    REQUIRE(flipped->cornEmitters.size() == 1u);
    const u32 bits = static_cast<u32>(flipped->cornEmitters[0].node.flags);
    CHECK((bits & static_cast<u32>(mdx::Node::NodeFlag::PopcornUnfogged)) == 0u);
    CHECK((bits & static_cast<u32>(mdx::Node::NodeFlag::PopcornScaling)) != 0u);
}

TEST_CASE("wem a v800 file writes a PopcornFX emitter as its placement", "[wem][node][emitter]") {
    // The classic game has no CORN chunk, and the writer wrote one at any
    // version: a classic export carried a chunk its reader does not know and
    // numbered the nodes after it past the ones the game counts.
    mdx::Model source = makeReforgedMdx();
    source.ribbonEmitters[0].node.parentId = 2; // hangs off the emitter
    const Document document = fromMdx(source);
    MdxConverter converter;

    // In memory the node stays: the SD look of a 3.0 model is drawn at 800.
    const Result<mdx::Model> view = converter.toMdx(document, ProfileId::Wc3Classic, 800);
    REQUIRE(view.ok());
    CHECK(view->cornEmitters.size() == 1u);

    const Result<std::vector<u8>> classic =
        converter.exportToBytes(document, ProfileId::Wc3Classic, 800);
    REQUIRE(classic.ok());
    CHECK(classic.diagnostics.countOf(DiagCode::NodeKindNotCarried) == 1u);
    // Its KPP tracks went with it, quietly: none is reported as dropped.
    CHECK(classic.diagnostics.countOf(DiagCode::AnimTrackDropped) == 0u);
    mdx::Parser parser;
    const mdx::Model back = parser.parse(*classic.value);
    CHECK(back.cornEmitters.empty());
    const mdx::Helper* helper = nullptr;
    for (const mdx::Helper& h : back.helpers) {
        helper = h.node.name == "corn" ? &h : helper;
    }
    REQUIRE(helper != nullptr);
    REQUIRE(back.ribbonEmitters.size() == 1u);
    CHECK(back.ribbonEmitters[0].node.parentId == helper->node.objectId);
    // Every id the file names is one it holds.
    CHECK(back.pivotPoints.size() == back.helpers.size() + back.bones.size() +
                                         back.particleEmitters2.size() +
                                         back.ribbonEmitters.size() + back.attachments.size() +
                                         back.lights.size() + back.eventObjects.size() +
                                         back.collisionShapes.size() +
                                         back.particleEmitters.size());

    // A Reforged file keeps it.
    const Result<std::vector<u8>> reforged =
        converter.exportToBytes(document, ProfileId::Wc3Reforged, 1800);
    REQUIRE(reforged.ok());
    CHECK(parser.parse(*reforged.value).cornEmitters.size() == 1u);
}

TEST_CASE("wem a PopcornFX emitter crosses to StarCraft II as its placement",
          "[wem][node][emitter]") {
    Document document = fromMdx(makeReforgedMdx());
    REQUIRE(DeriveProfile(document, ProfileId::Wc3Classic, ProfileId::Sc2).ok);
    M3Converter converter;
    Result<m3::Model> out = converter.toM3(document, ProfileId::Sc2);
    REQUIRE(out.ok());
    // StarCraft II runs no PopcornFX: the node is written as its placement,
    // said once for the kind, and none of its channels becomes a stream.
    bool named = false;
    for (const Diagnostic& entry : out.diagnostics.byCode(DiagCode::NodeKindNotCarried)) {
        named = named || entry.message.find("wc3_corn_emitter") != std::string::npos;
    }
    CHECK(named);
    const Model& model = document.models[0];
    const u32 cornNode = nodeNamed(model, "corn");
    for (const AnimChannel& channel : model.animChannels.channels) {
        if (channel.target.node == cornNode && channel.target.channel == Channel::EmitterProperty) {
            CHECK(streamOf(*out, channel.id) == kInvalidIndex);
        }
    }
}

// ============================================================================
// StarCraft II
// ============================================================================

TEST_CASE("wem an older PAR_ comes in as the client upgrades it", "[wem][node][emitter]") {
    using RF = m3::ParticleRotationFlag;
    const auto read = [](i32 version, bool random) {
        m3::Model source = makeM3();
        m3::ParticleEmitter& p = source.particleEmitters.at(0);
        p.setVersion(version);
        p.rotationRandomEnable = random ? 1u : 0u;
        p.rotationFlags = RF::None;
        p.instanceDistance = 3.0f;
        const Document document = fromM3(source);
        const Model& model = document.models[0];
        return std::get<Sc2ParticleEmitterPayload>(model.nodes.nodes[nodeNamed(model, "particle_0")].payload);
    };
    const auto has = [](const Sc2ParticleEmitterPayload& p, RF flag) {
        return (p.rotationFlags & static_cast<u32>(flag)) != 0;
    };
    CHECK(has(read(18, true), RF::Relative));
    CHECK_FALSE(has(read(18, false), RF::Relative));
    CHECK_FALSE(has(read(19, true), RF::Relative));
    CHECK(read(19, true).instanceDistance == 1.0f);
    CHECK(read(20, true).instanceDistance == 3.0f);
    CHECK(has(read(20, true), RF::Unknown6));
    CHECK_FALSE(has(read(21, true), RF::Unknown6));
    // Current, or of no stated version: left alone.
    CHECK(read(24, true).rotationFlags == 0u);
    CHECK(read(-1, true).rotationFlags == 0u);
}

TEST_CASE("wem m3 carries PAR_, PARC and RIB_ both ways", "[wem][node][emitter]") {
    const m3::Model source = makeM3();
    const Document document = fromM3(source);
    const Model& model = document.models[0];
    CHECK_FALSE(Validate(document, ValidateLevel::Profile).hasErrors());

    const u32 first = nodeNamed(model, "particle_0");
    const u32 second = nodeNamed(model, "particle_1");
    const u32 copyNode = nodeNamed(model, "particle_0_copy_1");
    const u32 ribbonNode = nodeNamed(model, "ribbon_0");
    REQUIRE(first != kInvalidNode);
    REQUIRE(second != kInvalidNode);
    REQUIRE(copyNode != kInvalidNode);
    REQUIRE(ribbonNode != kInvalidNode);

    // The placement is the bone the record names.
    CHECK(model.nodes.nodes[first].parent == 1u);
    CHECK(model.nodes.nodes[second].parent == 0u);
    CHECK(model.nodes.nodes[copyNode].parent == 0u);
    CHECK(model.nodes.nodes[ribbonNode].parent == 1u);

    const auto& p = std::get<Sc2ParticleEmitterPayload>(model.nodes.nodes[first].payload);
    CHECK(p.trailLink == second);
    // The variant word is carried raw, never read as a ribbon (L2).
    CHECK(p.modelOrientationVariant == 0);
    CHECK(p.ribbonLink == kInvalidNode);
    CHECK(p.materialSlot == 0u);
    CHECK(p.initialSpeed.initValue == 3.5f);
    CHECK(p.colorStart.initValue.x == Catch::Approx(30.0f / 255.0f));
    CHECK(p.uvTiling.nullValue.x == 1.0f);
    CHECK(p.pitch.type == Sc2WaveCurve::Sawtooth);
    CHECK(p.emitterShape == Sc2EmitterShape::Spline);
    REQUIRE(p.splinePoints.size() == 2u);
    CHECK(p.models.size() == 1u);
    CHECK(std::get<Sc2ParticleEmitterPayload>(model.nodes.nodes[second].payload).collisionSpawn ==
          first);
    const auto& c = std::get<Sc2ParticleEmitterPayload>(model.nodes.nodes[copyNode].payload);
    CHECK(c.copyOf == first);
    CHECK(c.squirtAmount.initValue == 4u);
    const auto& r = std::get<Sc2RibbonEmitterPayload>(model.nodes.nodes[ribbonNode].payload);
    REQUIRE(r.splinePoints.size() == 1u);
    CHECK(r.splinePoints[0].node == 0u);
    CHECK(r.active.initValue == 1u);
    CHECK(r.active.nullValue == 0u);
    // The cross-section is the record's +0x190 word, the cull method +0x194.
    CHECK(r.crossSection == Sc2RibbonType::Cylinder);
    CHECK(r.cullMethod == Sc2RibbonCull::Length);

    // Every AnimRef with an id is a channel, keyed or not, typed by its property.
    const AnimChannel* rate = channelFor(model, first, Sub(Sc2ParticleProperty::EmissionRate));
    REQUIRE(rate != nullptr);
    CHECK(rate->id == kRateId);
    const AnimChannel* squirt = channelFor(model, first, Sub(Sc2ParticleProperty::SquirtAmount));
    REQUIRE(squirt != nullptr);
    CHECK(squirt->valueType == geom::AttrType::U32);
    const AnimChannel* unkeyed = channelFor(model, first, Sub(Sc2ParticleProperty::InitialSpeed));
    REQUIRE(unkeyed != nullptr);
    CHECK(unkeyed->id == kUnkeyedId);
    CHECK(channelFor(model, first, Sub(Sc2ParticleProperty::SplinePoint, 1)) != nullptr);
    CHECK(channelFor(model, copyNode, Sub(Sc2ParticleProperty::EmissionRate)) != nullptr);
    const AnimChannel* active = channelFor(model, ribbonNode, Sub(Sc2RibbonProperty::Active));
    REQUIRE(active != nullptr);
    CHECK(active->valueType == geom::AttrType::F32);

    // The squirt keys decode out of SDS6 as the counts they are.
    const SubTrack* squirtKeys = document.clips[0].containers[0].find(kSquirtId);
    REQUIRE(squirtKeys != nullptr);
    REQUIRE(squirtKeys->values.size() == 2 * sizeof(u32));
    u32 last = 0;
    std::memcpy(&last, squirtKeys->values.data() + sizeof(u32), sizeof(u32));
    CHECK(last == 12u);

    M3Converter converter;
    Result<m3::Model> back = converter.toM3(document, ProfileId::Sc2);
    REQUIRE(back.ok());
    REQUIRE(back->particleEmitters.size() == 2u);
    REQUIRE(back->particleEmitterCopies.size() == 1u);
    REQUIRE(back->ribbonEmitters.size() == 1u);

    const m3::ParticleEmitter& e = back->particleEmitters[0];
    const m3::ParticleEmitter& s = source.particleEmitters[0];
    CHECK(e.boneIndex == 1u);
    CHECK(e.materialIndex == 0u);
    CHECK(e.trailLinkIndex == 1);
    CHECK(e.ribbonLinkIndex == 0);
    CHECK(e.trailChance == s.trailChance);
    CHECK(e.copyIndices == std::vector<u32>{0});
    CHECK(e.initialSpeed.initValue == s.initialSpeed.initValue);
    CHECK(e.colorStart.initValue.b == s.colorStart.initValue.b);
    CHECK(e.colorStart.initValue.r == s.colorStart.initValue.r);
    CHECK(e.uvTiling.nullValue.x == s.uvTiling.nullValue.x);
    CHECK(e.sizeAnimation.initValue.z == s.sizeAnimation.initValue.z);
    CHECK(e.pitchType == s.pitchType);
    CHECK(e.pitchAmplitude.initValue == s.pitchAmplitude.initValue);
    CHECK(e.emitterShape == s.emitterShape);
    CHECK(e.shapeRegions == s.shapeRegions);
    CHECK(e.instanceType == s.instanceType);
    CHECK(static_cast<u32>(e.flags) == static_cast<u32>(s.flags));
    CHECK(static_cast<u32>(e.additionalFlags) == static_cast<u32>(s.additionalFlags));
    CHECK(e.maxParticles == s.maxParticles);
    CHECK(e.killRadius == s.killRadius);
    CHECK(e.gravity == s.gravity);
    REQUIRE(e.modelPaths.size() == 1u);
    CHECK(e.modelPaths[0] == "Assets\\Rock.m3");
    REQUIRE(e.splineLineData.size() == 2u);
    CHECK(e.splineLineData[0].initValue.x == 1.0f);
    CHECK(back->particleEmitters[1].collisionSpawnIndex == 0);
    CHECK(back->particleEmitters[1].boneIndex == 0u);

    // Ids cross verbatim, keyed or not; a keyed one is bound and plays in the
    // stream its property is shipped in.
    CHECK(e.emissionRate.animId == kRateId);
    CHECK(e.emissionRate.flags == 0x6);
    CHECK(e.initialSpeed.animId == kUnkeyedId);
    CHECK(e.initialSpeed.flags == 0);
    CHECK(e.squirtAmount.animId == kSquirtId);
    CHECK(streamOf(*back, kRateId) >> 16 == 5u);
    CHECK(streamOf(*back, kSquirtId) >> 16 == 7u);
    CHECK(streamOf(*back, kActiveId) >> 16 == 11u);
    CHECK(streamOf(*back, kSplineId) >> 16 == 2u);
    CHECK(streamOf(*back, kCopyRateId) >> 16 == 5u);
    CHECK(e.splineLineData[1].animId == kSplineId);

    const m3::ParticleEmitterCopy& copy = back->particleEmitterCopies[0];
    CHECK(copy.boneIndex == 0u);
    CHECK(copy.emissionRate.animId == kCopyRateId);
    CHECK(copy.squirtAmount.initValue == 4u);

    const m3::RibbonEmitter& rib = back->ribbonEmitters[0];
    CHECK(rib.boneIndex == 1u);
    CHECK(rib.boneIndexFallback == 0u);
    CHECK(rib.active.animId == kActiveId);
    CHECK(rib.active.initValue == 1u);
    CHECK(rib.active.nullValue == 0u);
    CHECK(rib.emitterShape == static_cast<u32>(m3::RibbonType::Cylinder));
    CHECK(static_cast<u32>(rib.ribbonType) == 1u);
    CHECK(rib.edges == 6u);
    CHECK(rib.yawType == 2u);
    REQUIRE(rib.splineRibbons.size() == 1u);
    CHECK(rib.splineRibbons[0].boneIndex == 0u);
    CHECK(rib.splineRibbons[0].emissionOffset.y == 1.0f);
    CHECK(rib.splineRibbons[0].yawAmplitude.initValue == 0.25f);
    // The end vectors whole: the community layout's AnimRef kept three of six.
    CHECK(rib.splineRibbons[0].endTangent.z == 4.0f);
    CHECK(rib.splineRibbons[0].endOffset.x == 1.0f);
    CHECK(rib.splineRibbons[0].endOffset.y == 2.0f);
    CHECK(rib.splineRibbons[0].endOffset.z == 3.0f);
}

// ============================================================================
// Across profiles
// ============================================================================

TEST_CASE("wem an export writes a system its game does not run as its placement",
          "[wem][node][emitter]") {
    SECTION("StarCraft II systems into Warcraft III") {
        Document document = fromM3(makeM3());
        const DeriveResult derived =
            DeriveProfile(document, ProfileId::Sc2, ProfileId::Wc3Classic);
        REQUIRE(derived.ok);
        CHECK(derived.diagnostics.countOf(DiagCode::NodeKindNotCarried) == 1u);

        MdxConverter converter;
        Result<mdx::Model> out = converter.toMdx(document, ProfileId::Wc3Classic, 800);
        REQUIRE(out.ok());
        CHECK(out->particleEmitters.empty());
        CHECK(out->particleEmitters2.empty());
        CHECK(out->ribbonEmitters.empty());
        // Two bones, and every emitter node a helper: the tree keeps its shape.
        CHECK(out->helpers.size() == 4u);
        CHECK(out.diagnostics.countOf(DiagCode::NodeKindNotCarried) == 2u);
        CHECK(out.diagnostics.countOf(DiagCode::AnimTrackDropped) == 0u);
    }
    SECTION("Warcraft III systems into StarCraft II") {
        Document document = fromMdx(makeMdx());
        const DeriveResult derived =
            DeriveProfile(document, ProfileId::Wc3Classic, ProfileId::Sc2);
        REQUIRE(derived.ok);
        CHECK(derived.diagnostics.countOf(DiagCode::NodeKindNotCarried) == 1u);

        M3Converter converter;
        Result<m3::Model> out = converter.toM3(document, ProfileId::Sc2);
        REQUIRE(out.ok());
        CHECK(out->particleEmitters.empty());
        CHECK(out->ribbonEmitters.empty());
        CHECK(out.diagnostics.countOf(DiagCode::NodeKindNotCarried) == 3u);
        // Their property tracks key nothing StarCraft II holds, so none is
        // written as a stream no AnimRef reads.
        const Model& model = document.models[0];
        for (const AnimChannel& channel : model.animChannels.channels) {
            if (channel.target.channel == Channel::EmitterProperty) {
                CHECK(streamOf(*out, channel.id == 0 ? kInvalidIndex : channel.id) ==
                      kInvalidIndex);
            }
        }
    }
}

// ============================================================================
// Editing
// ============================================================================

TEST_CASE("wem removing a particle emitter takes its copies and clears its links",
          "[wem][node][emitter]") {
    Document document = fromM3(makeM3());
    Model& model = document.models[0];
    const u32 first = nodeNamed(model, "particle_0");
    const u32 second = nodeNamed(model, "particle_1");
    const u32 copyNode = nodeNamed(model, "particle_0_copy_1");
    const u32 ribbonNode = nodeNamed(model, "ribbon_0");

    NodeReferencers referencers;
    referencers.meshes = model.meshes;
    referencers.channels = &model.animChannels;
    referencers.clips = document.clips;
    const RemoveResult removed =
        RemoveNode(model.nodes, first, RemovePolicy::ReparentChildren, SkinPolicy::Refuse, true,
                   referencers);
    REQUIRE(removed.removed);
    CHECK(removed.removedNodes == std::vector<u32>{first, copyNode});

    Diagnostics out;
    const NodeRemaps remaps = CompactNodes(model.nodes, referencers, out);
    const u32 secondNow = remaps.nodes[second];
    const u32 ribbonNow = remaps.nodes[ribbonNode];
    REQUIRE(secondNow != kInvalidNode);
    REQUIRE(ribbonNow != kInvalidNode);
    CHECK(model.nodes.nodes[ribbonNow].kind == NodeKind::Sc2RibbonEmitter);
    // Its collision spawn was the emitter that went.
    CHECK(std::get<Sc2ParticleEmitterPayload>(model.nodes.nodes[secondNow].payload)
              .collisionSpawn == kInvalidNode);
    CHECK(out.countOf(DiagCode::DanglingNodeReference) == 1u);
    CHECK_FALSE(Validate(document, ValidateLevel::Structural).hasErrors());
}

TEST_CASE("wem a rescale restates an emitter's lengths and nothing else",
          "[wem][node][emitter]") {
    Document document = fromMdx(makeMdx());
    Model& model = document.models[0];
    const u32 pre2Node = nodeNamed(model, "pre2");
    const u32 speed = channelFor(model, pre2Node,
                                 EmitterPropertySub(static_cast<u32>(Wc3Particle2Property::Speed)))
                          ->id;

    REQUIRE(RescaleDocument(document, 2.0f).ok);
    const auto& p2 = std::get<Wc3ParticleEmitter2Payload>(model.nodes.nodes[pre2Node].payload);
    CHECK(p2.speed == 240.0f);
    CHECK(p2.width == 24.0f);
    CHECK(p2.end.scaling == 40.0f);
    CHECK(p2.latitude == 0.3f);
    CHECK(p2.emissionRate == 25.0f);
    CHECK(p2.variation == 0.2f);

    const SubTrack* keys = nullptr;
    for (const SubTrackContainer& container : document.clips[0].containers) {
        keys = keys != nullptr ? keys : container.find(speed);
    }
    REQUIRE(keys != nullptr);
    f32 first = 0;
    std::memcpy(&first, keys->values.data(), sizeof(f32));
    CHECK(first == 240.0f);
}

// ============================================================================
// World of Warcraft
// ============================================================================

namespace {

/// One bone, one triangle, and one particle emitter hung off the bone.
m2::Model makeM2WithEmitter() {
    m2::Model model;
    model.modelName = "fx";
    m2::Sequence stand;
    stand.duration = 1000;
    model.sequences.push_back(stand);
    m2::Bone bone;
    bone.parentBoneId = -1;
    bone.pivot = Vector3f{0, 0, 1};
    model.bones.push_back(bone);
    for (const char* name : {"body.blp", "fire.blp"}) {
        m2::Texture texture;
        texture.filename = name;
        model.textures.push_back(texture);
    }
    model.textureCombos = {0};
    model.textureWeightCombos = {0};
    model.textureTransformCombos = {0xFFFF};
    model.materials.push_back(m2::Material{});
    model.vertices.resize(3);
    for (std::size_t v = 0; v < 3; ++v) {
        model.vertices[v].position = Vector3f{static_cast<f32>(v), 0, 0};
        model.vertices[v].boneWeights = {255, 0, 0, 0};
    }
    m2::SkinProfile skin;
    skin.vertices = {0, 1, 2};
    skin.indices = {0, 1, 2};
    m2::SkinSection submesh;
    submesh.indexCount = 3;
    submesh.vertexCount = 3;
    skin.submeshes.push_back(submesh);
    m2::Batch batch;
    batch.textureCount = 1;
    skin.batches.push_back(batch);
    model.skinProfiles.push_back(std::move(skin));

    m2::ParticleEmitter emitter;
    emitter.flags = static_cast<m2::ParticleFlag>(0x10u | 0x20000u); // rides its emitter; head
    emitter.boneId = 0;
    emitter.position = Vector3f{0, 0, 3};
    emitter.textureId = 1;
    emitter.blendingType = static_cast<m2::ParticleBlending>(4); // SRC_ALPHA, ONE
    emitter.emitterType = m2::ParticleEmitterType::Plane;
    emitter.rows = 2;
    emitter.columns = 2;
    const auto track = [](f32 value) {
        m2::AnimationTrack<f32> t;
        t.timestamps = {{0}};
        t.values = {{value}};
        return t;
    };
    emitter.emissionSpeed = track(0.5f);
    emitter.verticalRange = track(0.5f);
    emitter.gravity = track(2.0f);
    emitter.lifespan = track(2.0f);
    emitter.emissionRate = track(25.0f);
    emitter.emissionAreaWidth = track(1.0f);
    emitter.emissionAreaLength = track(3.0f);
    emitter.colorTrack.timestamps = {unorm16::from_raw(0), unorm16::from_raw(16383),
                                     unorm16::from_raw(32767)};
    emitter.colorTrack.values = {Vector3f{255, 0, 0}, Vector3f{0, 255, 0}, Vector3f{0, 0, 255}};
    emitter.alphaTrack.timestamps = {unorm16::from_raw(0), unorm16::from_raw(5734),
                                     unorm16::from_raw(32767)};
    emitter.alphaTrack.values = {unorm16::from_raw(0), unorm16::from_raw(32767),
                                 unorm16::from_raw(0)};
    emitter.scaleTrack.timestamps = {unorm16::from_raw(0)};
    emitter.scaleTrack.values = {Vector2f{0.4f, 0.4f}};
    emitter.headUVScroll.timestamps = {unorm16::from_raw(0), unorm16::from_raw(32767)};
    emitter.headUVScroll.values = {unorm16::from_raw(1), unorm16::from_raw(3)};
    emitter.twinkleScale = Vector2f{1.2f, 1.2f};
    model.particleEmitters.push_back(emitter);
    return model;
}

u32 m2EmitterNode(const Model& model) {
    for (u32 n = 0; n < model.nodes.size(); ++n) {
        if (IsParticleEmitterKind(model.nodes.nodes[n].kind)) {
            return n;
        }
    }
    return kInvalidNode;
}

} // namespace

TEST_CASE("wem m2 an emitter is a node on its bone, its record whole", "[wem][node][emitter]") {
    // Before: fromM2 read no emitter at all, and a WoW creature's fire and
    // sparkles never reached any export.
    M2Converter converter;
    Result<Document> converted = converter.fromM2(makeM2WithEmitter(), 272);
    REQUIRE(converted.ok());
    const Model& model = converted.value->models[0];
    const u32 n = m2EmitterNode(model);
    REQUIRE(n != kInvalidNode);
    const Node& node = model.nodes.nodes[n];
    CHECK(node.kind == NodeKind::M2ParticleEmitter);
    CHECK(node.parent == 0u);
    CHECK(node.pivot.z == 3.0f);
    const auto& p = std::get<M2ParticleEmitterPayload>(node.payload);
    CHECK(p.texture == 1u);
    CHECK(p.blend == 4u);
    CHECK(p.rows == 2u);
    CHECK(p.gravity.z == -2.0f); // a plain key pulls down -Z
    CHECK(p.emissionRate == 25.0f);
    // Lifetime blocks: fixed16 times, 0..255 colours, raw cells.
    REQUIRE(p.colors.size() == 3u);
    CHECK(p.colors[1].y == 1.0f);
    REQUIRE(p.alphaTimes.size() == 3u);
    CHECK(p.alphaTimes[1] == Catch::Approx(0.175f).margin(0.001f));
    CHECK(p.alphas[1] == 1.0f);
    CHECK(p.headCells == std::vector<u32>{1, 3});
    // Keyed properties are the kind's own channels.
    CHECK(channelFor(model, n, EmitterPropertySub(static_cast<u32>(M2ParticleProperty::Speed))) !=
          nullptr);
    const AnimChannel* gravity =
        channelFor(model, n, EmitterPropertySub(static_cast<u32>(M2ParticleProperty::Gravity)));
    REQUIRE(gravity != nullptr);
    CHECK(gravity->valueType == geom::AttrType::F32x3);
    // Only World of Warcraft runs it, and the document declares it.
    CHECK_FALSE(hasError(Validate(*converted.value, ValidateLevel::Structural),
                         DiagCode::NodeKindNotCarried));
}

TEST_CASE("wem m2 an extended emitter's dead zSource track is not imported",
          "[wem][node][emitter]") {
    // With EXPT/EXP2 the record's zSource is stamped with the sentinel 255 and
    // the extension holds the value. Keyed, the channel beat the payload and
    // every particle flew away from a source 255 units overhead.
    m2::Model source = makeM2WithEmitter();
    m2::ParticleEmitter& e = source.particleEmitters[0];
    e.zSource.timestamps = {{0}};
    e.zSource.values = {{255.0f}};
    const auto zSourceChannel = [](const Model& model) {
        return channelFor(model, m2EmitterNode(model),
                          EmitterPropertySub(static_cast<u32>(M2ParticleProperty::ZSource)));
    };
    M2Converter converter;
    {
        // No extension: the record's track is the live one.
        Result<Document> converted = converter.fromM2(source, 272);
        REQUIRE(converted.ok());
        CHECK(zSourceChannel(converted.value->models[0]) != nullptr);
    }
    e.extension = m2::ParticleEmitterExtension{};
    e.extension->zSource = 0.5f;
    Result<Document> converted = converter.fromM2(source, 272);
    REQUIRE(converted.ok());
    const Model& model = converted.value->models[0];
    CHECK(zSourceChannel(model) == nullptr);
    CHECK(std::get<M2ParticleEmitterPayload>(model.nodes.nodes[m2EmitterNode(model)].payload)
              .zSource == 0.5f);
}

TEST_CASE("wem m2 a multi-texture emitter keeps its layers' scale and scroll",
          "[wem][node][emitter]") {
    // The client's fixed point, not the container's: the scale byte is b/32
    // (unsigned), a scroll word sign-magnitude 6.9. Before, neither reached
    // WEM, and an export could not know how the layers move.
    m2::Model source = makeM2WithEmitter();
    m2::ParticleEmitter& e = source.particleEmitters[0];
    e.multiTexScale = {fixed8_5::from_raw(static_cast<i8>(static_cast<u8>(0xA0))), // 160 / 32
                       fixed8_5::from_raw(16)};                                    // 0.5
    e.multiTexScrollMid[0] = {fixed16_9::from_raw(0x8080), fixed16_9::from_raw(0x0100)};
    e.multiTexScrollRange[1] = {fixed16_9::from_raw(0x0040), fixed16_9::from_raw(0x8200)};
    M2Converter converter;
    Result<Document> converted = converter.fromM2(source, 272);
    REQUIRE(converted.ok());
    const Model& model = converted.value->models[0];
    const auto& p =
        std::get<M2ParticleEmitterPayload>(model.nodes.nodes[m2EmitterNode(model)].payload);
    CHECK(p.texture2Scale == 5.0f);
    CHECK(p.texture3Scale == 0.5f);
    CHECK(p.texture2ScrollMid.x == -0.25f); // bit 15 is the sign
    CHECK(p.texture2ScrollMid.y == 0.5f);
    CHECK(p.texture3ScrollRange.x == 0.125f);
    CHECK(p.texture3ScrollRange.y == -1.0f);

    // And through a file: NODE v9.
    const Document back = read(write(*converted.value));
    const auto& q = std::get<M2ParticleEmitterPayload>(
        back.models[0].nodes.nodes[m2EmitterNode(back.models[0])].payload);
    CHECK(q.texture2Scale == 5.0f);
    CHECK(q.texture2ScrollMid.x == -0.25f);
    CHECK(q.texture3ScrollRange.y == -1.0f);
}

TEST_CASE("wem m2 an emitter keeps the rest of its record", "[wem][node][emitter]") {
    // NODE v10: what a PopcornFX export needs that PRE2 had no field for.
    m2::Model source = makeM2WithEmitter();
    m2::ParticleEmitter& e = source.particleEmitters[0];
    e.inheritVelocityScale = 0.25f;
    e.followSpeed1 = 2.0f;
    e.followScale1 = 0.5f;
    e.followSpeed2 = 6.0f;
    e.followScale2 = 1.0f;
    e.tumble.minimum = {-1.0f, -2.0f, -3.0f};
    e.tumble.maximum = {1.0f, 2.0f, 3.0f};
    M2Converter converter;
    {
        // No extension: the multipliers are 1 and there is no cutoff.
        Result<Document> converted = converter.fromM2(source, 272);
        REQUIRE(converted.ok());
        const Model& model = converted.value->models[0];
        const auto& p =
            std::get<M2ParticleEmitterPayload>(model.nodes.nodes[m2EmitterNode(model)].payload);
        CHECK(p.colorMult == 1.0f);
        CHECK(p.alphaMult == 1.0f);
        CHECK(p.alphaCutoffs.empty());
    }
    e.extension = m2::ParticleEmitterExtension{};
    e.extension->colorMult = 2.0f;
    e.extension->alphaMult = 0.5f;
    e.extension->alphaCutoff.timestamps = {unorm16::from_raw(0), unorm16::from_raw(32767)};
    e.extension->alphaCutoff.values = {unorm16::from_raw(0), unorm16::from_raw(16384)};
    Result<Document> converted = converter.fromM2(source, 272);
    REQUIRE(converted.ok());
    const auto check = [](const M2ParticleEmitterPayload& p) {
        CHECK(p.inheritVelocityScale == 0.25f);
        CHECK(p.followSpeed1 == 2.0f);
        CHECK(p.followScale1 == 0.5f);
        CHECK(p.followSpeed2 == 6.0f);
        CHECK(p.followScale2 == 1.0f);
        CHECK(p.tumbleMin.y == -2.0f);
        CHECK(p.tumbleMax.z == 3.0f);
        CHECK(p.colorMult == 2.0f);
        CHECK(p.alphaMult == 0.5f);
        REQUIRE(p.alphaCutoffTimes.size() == 2u);
        CHECK(p.alphaCutoffTimes[1] == 1.0f);
        REQUIRE(p.alphaCutoffs.size() == 2u);
        CHECK(p.alphaCutoffs[1] == 16384.0f / 32767.0f);
    };
    const Model& model = converted.value->models[0];
    check(std::get<M2ParticleEmitterPayload>(model.nodes.nodes[m2EmitterNode(model)].payload));

    // And through a file: NODE v10.
    const Document back = read(write(*converted.value));
    check(std::get<M2ParticleEmitterPayload>(
        back.models[0].nodes.nodes[m2EmitterNode(back.models[0])].payload));
}

TEST_CASE("wem an m2 emitter crosses to a PRE2 in place", "[wem][node][emitter]") {
    M2Converter converter;
    Result<Document> converted = converter.fromM2(makeM2WithEmitter(), 272);
    REQUIRE(converted.ok());
    Document& document = *converted.value;
    Model& model = document.models[0];
    const u32 n = m2EmitterNode(model);
    REQUIRE(n != kInvalidNode);
    const u32 latitude =
        channelFor(model, n, EmitterPropertySub(static_cast<u32>(M2ParticleProperty::VerticalRange)))
            ->id;
    const u32 lifespan =
        channelFor(model, n, EmitterPropertySub(static_cast<u32>(M2ParticleProperty::Lifespan)))->id;

    const cross::M2EmitterReport report = cross::CrossM2Emitters(document);
    CHECK(report.particles == 1u);

    const Node& node = model.nodes.nodes[n];
    REQUIRE(node.kind == NodeKind::Wc3ParticleEmitter2);
    CHECK(node.parent == 0u);
    const auto& p = std::get<Wc3ParticleEmitter2Payload>(node.payload);
    CHECK(p.filter == Wc3ParticleFilter::Additive);
    CHECK(p.speed == 0.5f);
    CHECK(p.latitude == Catch::Approx(28.6479f));
    CHECK(p.gravity == 2.0f);
    // WoW turns the record a quarter about Z: its width is PRE2's length.
    CHECK(p.width == 3.0f);
    CHECK(p.length == 1.0f);
    CHECK(p.texture == 1u);
    CHECK(p.rows == 2u);
    CHECK(p.headOrTail == Wc3ParticleHeadOrTail::Head);
    // The middle segment is alpha's middle key, where the particle peaks.
    CHECK(p.time == Catch::Approx(0.175f).margin(0.001f));
    CHECK(p.middle.alpha == 255);
    CHECK(p.start.alpha == 0);
    // Twinkle's constant multiplier rides the size.
    CHECK(p.start.scaling == Catch::Approx(0.48f));
    CHECK(p.headLife.start == 1u);
    CHECK(p.headDecay.end == 3u);
    // File bit 0x10 rides the emitter: PRE2's model space, the local its world.
    CHECK(hasFlag(node.flags, NodeFlags::ModelSpace));
    CHECK(node.local.translation.z == node.pivot.z);

    // Channels: renamed and restated, or gone with their keys.
    const AnimChannel* lat = model.animChannels.find(latitude);
    REQUIRE(lat != nullptr);
    CHECK(lat->target.sub == EmitterPropertySub(static_cast<u32>(Wc3Particle2Property::Latitude)));
    f32 key = 0;
    for (const Clip& clip : document.clips) {
        for (const SubTrackContainer& container : clip.containers) {
            if (const SubTrack* track = container.find(latitude)) {
                std::memcpy(&key, track->values.data(), sizeof(f32));
            }
            CHECK(container.find(lifespan) == nullptr);
        }
    }
    CHECK(key == Catch::Approx(28.6479f));
    CHECK(model.animChannels.find(lifespan) == nullptr);
    const AnimChannel* gravity = channelFor(
        model, n, EmitterPropertySub(static_cast<u32>(Wc3Particle2Property::Gravity)));
    REQUIRE(gravity != nullptr);
    CHECK(gravity->valueType == geom::AttrType::F32);
}

namespace {

/// The fixture imported, its emitter's record handed to @p edit, then crossed.
Wc3ParticleEmitter2Payload crossEdited(const std::function<void(M2ParticleEmitterPayload&)>& edit,
                                       const cross::M2EmitterOptions& options = {},
                                       Document* keep = nullptr) {
    M2Converter converter;
    Result<Document> converted = converter.fromM2(makeM2WithEmitter(), 272);
    REQUIRE(converted.ok());
    Document& document = keep != nullptr ? (*keep = *converted.value) : *converted.value;
    Model& model = document.models[0];
    const u32 n = m2EmitterNode(model);
    REQUIRE(n != kInvalidNode);
    edit(std::get<M2ParticleEmitterPayload>(model.nodes.nodes[n].payload));
    CHECK(cross::CrossM2Emitters(document, options).particles == 1u);
    return std::get<Wc3ParticleEmitter2Payload>(model.nodes.nodes[n].payload);
}

} // namespace

namespace {

/// Two sequences, one bone, one three-texture ribbon: its height keyed in both,
/// its alpha in the first alone, its second layer scaled and scrolling.
m2::Model makeM2WithRibbon() {
    m2::Model model = makeM2WithEmitter();
    model.particleEmitters.clear();
    while (model.sequences.size() < 2) {
        model.sequences.push_back(model.sequences.front());
    }
    while (model.textures.size() < 3) {
        m2::Texture texture;
        texture.filename = "layer" + std::to_string(model.textures.size()) + ".blp";
        model.textures.push_back(texture);
        model.texture_ids.push_back(0u);
    }
    m2::TextureTransform transform;
    transform.scaling.timestamps = {{0}};
    transform.scaling.values = {{Vector3f{2, 0.5f, 1}}};
    transform.translation.timestamps = {{0}};
    transform.translation.values = {{Vector3f{-1, 0.25f, 0}}};
    model.textureTransforms = {transform};
    model.textureTransformCombos = {0xFFFF, 0, 0xFFFF};
    model.globalFlags.value = m2::GlobalFlag::RibbonTextureTransforms;
    model.materials.push_back({static_cast<u16>(m2::MaterialFlag::TwoSided), 4});

    m2::RibbonEmitter ribbon;
    ribbon.ribbonId = 7;
    ribbon.position = Vector3f{0, 0, 1};
    ribbon.textureIndices = {0, 1, 2};
    ribbon.materialIndices = {static_cast<u16>(model.materials.size() - 1)};
    ribbon.heightAbove.timestamps = {{0, 100}, {0}};
    ribbon.heightAbove.values = {{0.5f, 1.0f}, {0.25f}};
    ribbon.heightBelow.timestamps = {{0}};
    ribbon.heightBelow.values = {{0.125f}};
    ribbon.alphaTrack.timestamps = {{0}, {}};
    ribbon.alphaTrack.values = {{i16{16384}}, {}};
    ribbon.texSlot.timestamps = {{0}};
    ribbon.texSlot.values = {{u16{0}}};
    ribbon.edgesPerSecond = 15.0f;
    ribbon.edgeLifetime = 0.5f;
    ribbon.gravity = 2.0f;
    ribbon.priorityPlane = 3;
    ribbon.textureTransformIndex = 0;
    model.ribbonEmitters.push_back(ribbon);
    return model;
}

u32 ribbonNode(const Model& model) {
    for (u32 n = 0; n < model.nodes.size(); ++n) {
        if (IsRibbonEmitterKind(model.nodes.nodes[n].kind)) {
            return n;
        }
    }
    return kInvalidNode;
}

} // namespace

TEST_CASE("wem m2 a ribbon is a node on its bone, its record whole", "[wem][node][emitter]") {
    M2Converter converter;
    Result<Document> converted = converter.fromM2(makeM2WithRibbon(), 272);
    REQUIRE(converted.ok());
    const auto check = [](const Document& document) {
        const Model& model = document.models[0];
        const u32 n = ribbonNode(model);
        REQUIRE(n != kInvalidNode);
        REQUIRE(model.nodes.nodes[n].kind == NodeKind::M2RibbonEmitter);
        const auto& p = std::get<M2RibbonEmitterPayload>(model.nodes.nodes[n].payload);
        CHECK(p.ribbonId == 7);
        CHECK(p.texture == 0u);
        CHECK(p.texture2 == 1u);
        CHECK(p.texture3 == 2u);
        CHECK(p.blend == 4u);
        CHECK(p.materialFlags == static_cast<u32>(m2::MaterialFlag::TwoSided));
        CHECK(p.priorityPlane == 3);
        CHECK(p.heightAbove == 0.5f);
        CHECK(p.heightBelow == 0.125f);
        CHECK(p.alpha == Catch::Approx(0.5f).margin(1e-3f));
        CHECK(p.edgesPerSecond == 15.0f);
        CHECK(p.lifetime == 0.5f);
        CHECK(p.gravity == 2.0f);
        CHECK(p.textureScale.x == 1.0f);
        CHECK(p.texture2Scale.x == 2.0f);
        CHECK(p.texture2Scale.y == 0.5f);
        CHECK(p.texture2Scroll.x == -1.0f);
        CHECK(p.texture2Scroll.y == 0.25f);
        CHECK(p.texture3Scroll.x == 0.0f);
        const AnimChannel* above = channelFor(
            model, n, EmitterPropertySub(static_cast<u32>(M2RibbonProperty::HeightAbove)));
        REQUIRE(above != nullptr);
        u32 keyed = 0;
        for (const Clip& clip : document.clips) {
            keyed += clip.containers[0].find(above->id) != nullptr;
        }
        CHECK(keyed == 2u);
        CHECK_FALSE(hasError(Validate(document, ValidateLevel::Structural), DiagCode::NodeKindNotCarried));
    };
    check(*converted.value);
    check(read(write(*converted.value))); // NODE v29

    // And back through an `.m2`.
    Result<m2::Model> back = converter.toM2(*converted.value, ProfileId::Wow, 272);
    REQUIRE(back.ok());
    REQUIRE(back->ribbonEmitters.size() == 1u);
    CHECK(back->ribbonEmitters[0].heightAbove.values.at(0).at(1) == 1.0f);
    CHECK(back->ribbonEmitters[0].position.z == converted.value->models[0].nodes.nodes[ribbonNode(converted.value->models[0])].pivot.z);
    Result<Document> again = converter.fromM2(*back, 272);
    REQUIRE(again.ok());
    check(*again.value);
}

TEST_CASE("wem an m2 ribbon crosses to a RIBB with a material of its own", "[wem][node][emitter]") {
    for (const ProfileId profile : {ProfileId::Wc3Classic, ProfileId::Wc3Reforged}) {
        INFO(ToString(profile));
        M2Converter converter;
        m2::Model source = makeM2WithRibbon();
        source.ribbonEmitters.push_back(source.ribbonEmitters[0]);
        source.ribbonEmitters.push_back(source.ribbonEmitters[0]);
        source.materials.push_back({0, 2});
        source.ribbonEmitters[2].materialIndices = {static_cast<u16>(source.materials.size() - 1)};
        Result<Document> converted = converter.fromM2(source, 272);
        REQUIRE(converted.ok());
        Document& document = *converted.value;
        document.declare(profile);
        REQUIRE(DeriveProfile(document, ProfileId::Wow, profile).ok);

        const cross::M2EmitterReport report = cross::CrossM2Emitters(document);
        CHECK(report.ribbons == 3u);
        CHECK(report.particles == 0u);
        const Result<mdx::Model> exported = MdxConverter().toMdx(document, profile);
        REQUIRE(exported.ok());
        REQUIRE(exported->ribbonEmitters.size() == 3u);
        const mdx::RibbonEmitter& r = exported->ribbonEmitters[0];
        CHECK(r.lifespan == 0.5f);
        CHECK(r.emissionRate == 30u); // the client lays an edge every update
        CHECK(r.gravity == -3.0f);    // up by 1.5 g t^2, where RIBB falls by g t^2
        CHECK(r.rows == 1u);
        CHECK(r.textureSlotTracks.keys().empty());
        CHECK_FALSE(r.heightAboveTracks.keys().empty());
        // The second animation keys no alpha: 1 in WoW, 0 in Warcraft III.
        REQUIRE(r.alphaTracks.keys().size() >= 2u);
        CHECK(r.alphaTracks.keys().front() == Catch::Approx(0.5f).margin(1e-3f));
        CHECK(r.alphaTracks.keys().back() == 1.0f);

        // One material a look of a ribbon, shared by the ribbons that have it.
        CHECK(exported->ribbonEmitters[1].materialId == r.materialId);
        CHECK(exported->ribbonEmitters[2].materialId != r.materialId);
        REQUIRE(r.materialId < exported->materials.size());
        const mdx::Material& material = exported->materials[r.materialId];
        CHECK(material.priorityPlane == 3);
        REQUIRE(material.layers.size() == 1u);
        const mdx::Layer& layer = material.layers[0];
        CHECK(layer.filterMode == mdx::Layer::FilterMode::Additive);
        using Flag = mdx::Layer::ShadingFlag;
        CHECK(layer.shadingFlags == (Flag::Unshaded | Flag::Unfogged | Flag::TwoSided));
        CHECK(exported->materials[exported->ribbonEmitters[2].materialId].layers.at(0).filterMode ==
              mdx::Layer::FilterMode::Blend);
        if (profile == ProfileId::Wc3Classic) {
            CHECK(layer.textureId == 0u);
        } else {
            CHECK(layer.shader == mdx::Layer::ShaderType::SDOnHD);
            REQUIRE(layer.subTextures.size() == 1u);
            CHECK(layer.subTextures[0].textureId == 0u);
        }
    }
}

TEST_CASE("wem m2 a cell track interpolates and rounds as the client does",
          "[wem][node][emitter]") {
    // Retail InterpolateTrackU16: linear between the keys FindTrackKeys picks,
    // then cvtss2si -- nearest, ties to even.
    const std::vector<f32> two = {0.0f, 1.0f};
    const std::vector<u32> ramp = {0, 3};
    CHECK(cross::M2CellAt(two, ramp, 0.0f) == 0);
    CHECK(cross::M2CellAt(two, ramp, 0.15f) == 0); // 0.45
    CHECK(cross::M2CellAt(two, ramp, 0.2f) == 1);  // 0.6: truncation said 0
    CHECK(cross::M2CellAt(two, ramp, 0.5f) == 2);  // 1.5, ties to even
    CHECK(cross::M2CellAt(two, ramp, 0.9f) == 3);  // 2.7
    // Two keys read t as is, whatever their times say.
    CHECK(cross::M2CellAt({0.0f, 0.5f}, ramp, 0.5f) == 2);
    // Three split at the middle key.
    const std::vector<f32> three = {0.0f, 0.25f, 1.0f};
    const std::vector<u32> up = {0, 4, 8};
    CHECK(cross::M2CellAt(three, up, 0.125f) == 2);
    CHECK(cross::M2CellAt(three, up, 0.625f) == 6);
    // More search; Dimensius' 0 4 12 30 63 sweeps the sheet rather than
    // holding five cells.
    const std::vector<f32> five = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
    const std::vector<u32> dimensius = {0, 4, 12, 30, 63};
    CHECK(cross::M2CellAt(five, dimensius, 0.375f) == 8);
    CHECK(cross::M2CellAt(five, dimensius, 0.875f) == 46); // 46.5, ties to even
    CHECK(cross::M2CellAt(five, dimensius, 1.0f) == 63);
    CHECK(cross::M2CellAt({0.0f}, {5}, 0.7f) == 5);
    CHECK(cross::M2CellAt({}, {}, 0.7f) == 0);

    // The crossing's PRE2 runs are the sweep's ends, not the keys inside.
    const Wc3ParticleEmitter2Payload p = crossEdited([&](M2ParticleEmitterPayload& m) {
        m.rows = 8;
        m.columns = 8;
        m.headCellTimes = five;
        m.headCells = dimensius;
        m.alphaTimes = {0.0f, 0.5f, 1.0f};
    });
    CHECK(p.headLife.start == 0u);
    CHECK(p.headLife.end == 12u); // just short of the middle key
    CHECK(p.headDecay.start == 12u);
    CHECK(p.headDecay.end == 63u);
}

TEST_CASE("wem an m2 particle lying along its velocity crosses as a PRE2 tail",
          "[wem][node][emitter]") {
    // Dimensius' needles: velocity-oriented (0x4) and far longer than wide. A
    // PRE2 head is a square facing the camera, and they came out as wide
    // sparkles; PRE2's tail is the quad that lies along the velocity.
    const Wc3ParticleEmitter2Payload p = crossEdited([](M2ParticleEmitterPayload& m) {
        m.flags |= static_cast<u32>(m2::ParticleFlag::VelocityOrient);
        m.scaleTimes = {0.0f};
        m.scales = {Vector2f{2.0f, 0.2f}};
    });
    CHECK(p.headOrTail == Wc3ParticleHeadOrTail::Tail);
    // As wide as the particle (twinkle 1.2 on top), and as long: the speed
    // times the tail length is its whole length, both halves.
    CHECK(p.middle.scaling == Catch::Approx(0.2f * 1.2f));
    CHECK(p.speed * p.tailLength == Catch::Approx(2.0f * 2.0f * 1.2f));
    // The tail draws the head's cells.
    CHECK(p.tailLife.start == p.headLife.start);
    CHECK(p.tailDecay.end == p.headDecay.end);
}

TEST_CASE("wem an m2 particle that is not square keeps its area in PRE2",
          "[wem][node][emitter]") {
    // Not velocity-oriented, so it stays a head: the side that keeps its area
    // keeps its light. By its width, Dimensius' flat eye flare was a square
    // four times too large.
    const Wc3ParticleEmitter2Payload p = crossEdited([](M2ParticleEmitterPayload& m) {
        m.scaleTimes = {0.0f};
        m.scales = {Vector2f{0.8f, 0.2f}};
    });
    CHECK(p.headOrTail == Wc3ParticleHeadOrTail::Head);
    CHECK(p.middle.scaling == Catch::Approx(0.4f * 1.2f));
}

TEST_CASE("wem an imploding m2 sphere crosses as its time reverse", "[wem][node][emitter]") {
    // Inward (a negative speed) with the implosion filter: each particle dies
    // at the centre. PRE2 only shoots outward, so the reverse -- a burst from
    // the centre over the inward flight, the curves read backwards.
    Document document;
    const Wc3ParticleEmitter2Payload p = crossEdited(
        [](M2ParticleEmitterPayload& m) {
            m.emitterType = 2;
            m.flags |= static_cast<u32>(m2::ParticleFlag::ImplosionFilter);
            m.speed = -4.0f;
            m.width = 1.0f; // the sphere's radii
            m.length = 3.0f;
            m.lifespan = 2.0f;
        },
        {}, &document);
    CHECK(p.speed == 4.0f);
    CHECK(p.width == 0.0f);
    CHECK(p.length == 0.0f);
    CHECK(p.latitude == 180.0f);
    // Out to the outer radius: 3 / 4 of a second, 0.375 of the WoW life.
    CHECK(p.lifespan == Catch::Approx(0.75f));
    // Birth at the centre is the WoW particle's arrival; death at the rim is
    // its birth (red, invisible). Colour runs red -> green -> blue over life.
    CHECK(p.end.color.x == Catch::Approx(1.0f));
    CHECK(p.end.alpha == 0);
    CHECK(p.start.color.x == Catch::Approx(0.25f).margin(0.001f)); // fixed16 key times
    CHECK(p.start.color.y == Catch::Approx(0.75f).margin(0.001f));
    // Alpha's middle key (0.175) inside the flight, reversed.
    CHECK(p.time == Catch::Approx(1.0f - 0.175f / 0.375f).margin(0.002f));
    // The keyed speed flies outward too.
    const Model& model = document.models[0];
    const AnimChannel* speed = channelFor(
        model, m2EmitterNode(model), EmitterPropertySub(static_cast<u32>(Wc3Particle2Property::Speed)));
    REQUIRE(speed != nullptr);
    f32 key = 0;
    for (const Clip& clip : document.clips) {
        for (const SubTrackContainer& container : clip.containers) {
            if (const SubTrack* track = container.find(speed->id)) {
                std::memcpy(&key, track->values.data(), sizeof(f32));
            }
        }
    }
    CHECK(key == -0.5f);
}

TEST_CASE("wem an m2 colour curve past three keys meets PRE2 at its visible mean",
          "[wem][node][emitter]") {
    // Dimensius' eye flare runs pale blue to red, and the middle sample kept
    // only the red. The middle segment takes what the particle shows while it
    // is visible: here, alpha constant, the plain mean of the curve.
    const Wc3ParticleEmitter2Payload p = crossEdited([](M2ParticleEmitterPayload& m) {
        m.colorTimes = {0.0f, 0.25f, 0.5f, 1.0f};
        m.colors = {Vector3f{0, 0, 0}, Vector3f{0, 0, 1}, Vector3f{1, 0, 0}, Vector3f{0, 0, 0}};
        m.alphaTimes = {0.0f};
        m.alphas = {1.0f};
    });
    CHECK(p.middle.color.x == Catch::Approx(0.375f));
    CHECK(p.middle.color.y == Catch::Approx(0.0f).margin(1e-6));
    CHECK(p.middle.color.z == Catch::Approx(0.25f));
}

TEST_CASE("wem an m2 multi-texture particle folds its other maps in as their mean",
          "[wem][node][emitter]") {
    // `texColor = t0*t1*t2*4` with three colours, `texAlpha = t0.a*t1.a*t2.a*2`
    // without Modx4. PRE2 samples t0 alone; t1 and t2 arrive as their means.
    cross::M2EmitterOptions options;
    options.textureMean = [](const TextureRef& ref) -> std::optional<Vector4f> {
        if (ref.path.find("body") != std::string::npos) {
            return Vector4f{0.5f, 0.5f, 0.5f, 0.5f};
        }
        return Vector4f{0.25f, 1.0f, 1.0f, 1.0f};
    };
    const auto multi = [](M2ParticleEmitterPayload& m) {
        m.flags |= static_cast<u32>(m2::ParticleFlag::MultiTexture) |
                   static_cast<u32>(m2::ParticleFlag::MultitexUse3Colors);
        m.texture2 = 0; // body.blp
        m.texture3 = 1; // fire.blp
    };
    const Wc3ParticleEmitter2Payload plain = crossEdited(multi);
    const Wc3ParticleEmitter2Payload p = crossEdited(multi, options);
    // Colour times 4 * (0.5 * 0.25, 0.5, 0.5), clamped at 1; alpha times 2 * 0.5.
    CHECK(p.start.color.x == Catch::Approx(plain.start.color.x * 0.5f));
    CHECK(p.middle.color.y == Catch::Approx(std::min(plain.middle.color.y * 2.0f, 1.0f)));
    CHECK(p.end.color.z == Catch::Approx(1.0f));
    CHECK(p.middle.alpha == plain.middle.alpha);
    // Without a host to read the maps, nothing folds.
    CHECK(plain.middle.color.x == Catch::Approx(0.65f).margin(0.01f));
}

TEST_CASE("wem a rescale restates an m2 emitter's lengths", "[wem][node][emitter]") {
    M2Converter converter;
    Result<Document> converted = converter.fromM2(makeM2WithEmitter(), 272);
    REQUIRE(converted.ok());
    REQUIRE(RescaleDocument(*converted.value, 100.0f).ok);
    const Model& model = converted.value->models[0];
    const auto& p =
        std::get<M2ParticleEmitterPayload>(model.nodes.nodes[m2EmitterNode(model)].payload);
    CHECK(p.speed == 50.0f);
    CHECK(p.gravity.z == -200.0f);
    CHECK(p.length == 300.0f);
    CHECK(p.scales[0].x == Catch::Approx(40.0f));
    CHECK(p.lifespan == 2.0f);
    CHECK(p.verticalRange == 0.5f);
}

TEST_CASE("wem an m2 axis lock faces the same side to the camera in Warcraft III",
          "[wem][node][emitter]") {
    const bool lockX = GENERATE(true, false);
    m2::Model source = makeM2WithEmitter();
    m2::Sequence walk;
    walk.id = 4;
    walk.duration = 500;
    source.sequences.push_back(walk);
    m2::Bone& root = source.bones[0];
    root.flags = lockX ? 0x10u : 0x20u;
    root.translation.timestamps = {{0}, {0}};
    root.translation.values = {{Vector3f{1, 2, 3}}, {Vector3f{4, 5, 6}}};
    root.scale.timestamps = {{0}, {0}};
    root.scale.values = {{Vector3f{1, 2, 3}}, {Vector3f{1, 2, 3}}};
    m2::Bone below;
    below.parentBoneId = 0;
    below.pivot = Vector3f{0, 0, 2};
    source.bones.push_back(below);

    M2Converter converter;
    Result<Document> converted = converter.fromM2(source, 272);
    REQUIRE(converted.ok());
    Document& document = *converted.value;
    Model& model = document.models[0];
    REQUIRE(cross::CarriesM2AxisLocks(document));
    CHECK(cross::CrossM2Billboards(document).bones == 1u);
    CHECK_FALSE(cross::CarriesM2AxisLocks(document));

    const auto named = [&](const std::string& name) {
        for (u32 n = 0; n < model.nodes.size(); ++n) {
            if (model.nodes.nodes[n].name == name) {
                return n;
            }
        }
        return kInvalidNode;
    };
    // An X lock lies across the helper that has the keys, as a Y lock.
    const u32 facing = named("bone_0_billboard");
    const u32 helper = lockX ? named("bone_0_place") : facing;
    const u32 bone = named("bone_0");
    REQUIRE(facing != kInvalidNode);
    REQUIRE(helper != kInvalidNode);
    REQUIRE(bone != kInvalidNode);
    CHECK(model.nodes.parentsPrecedeChildren());
    const Node& above = model.nodes.nodes[helper];
    const Node& split = model.nodes.nodes[bone];
    CHECK(above.kind == NodeKind::Helper);
    CHECK(above.parent == kInvalidNode);
    CHECK(model.nodes.nodes[facing].flags == NodeFlags::BillboardLockY);
    CHECK(model.nodes.nodes[facing].pivot.z == 1.0f);
    if (lockX) {
        CHECK(above.flags == NodeFlags::None);
        CHECK(model.nodes.nodes[facing].parent == helper);
    }
    CHECK(above.pivot.z == 1.0f);
    CHECK(split.parent == facing);
    CHECK(split.flags == NodeFlags::None);
    CHECK(split.pivot.z == 1.0f);
    CHECK(model.nodes.worldBind(bone).translation.z == 1.0f);
    // What named the bone still does.
    CHECK(model.nodes.nodes[named("bone_1")].parent == bone);
    CHECK(model.nodes.nodes[m2EmitterNode(model)].parent == bone);
    REQUIRE(!model.meshes.empty());
    for (const geom::Influence& influence : model.meshes[0].skin.influences) {
        CHECK((influence.weight == 0 || influence.bone == bone));
    }

    // The place is the helper's to key, the stretch and the turn the bone's.
    const auto keyOf = [&](u32 node, Channel channel) -> const AnimChannel* {
        for (const AnimChannel& c : model.animChannels.channels) {
            if (c.target.kind == TrackTarget::Kind::Node && c.target.node == node &&
                c.target.channel == channel) {
                return &c;
            }
        }
        return nullptr;
    };
    CHECK(keyOf(helper, Channel::Translation) != nullptr);
    CHECK(keyOf(helper, Channel::Scale) == nullptr);
    CHECK(keyOf(bone, Channel::Translation) == nullptr);
    CHECK(keyOf(bone, Channel::Scale) != nullptr);
    const auto heldTurn = [&](u32 node) {
        const AnimChannel* turn = keyOf(node, Channel::Rotation);
        REQUIRE(turn != nullptr);
        Quaternion q{};
        u32 held = 0;
        for (const Clip& clip : document.clips) {
            if (hasFlag(clip.flags, ClipFlags::WorldClocked)) {
                continue;
            }
            const SubTrack* track = clip.containers.at(0).find(turn->id);
            REQUIRE(track != nullptr);
            REQUIRE(track->wellSized(turn->valueType));
            std::memcpy(&q, track->values.data(), sizeof(q));
            ++held;
        }
        CHECK(held == 2u);
        Transform turned;
        turned.rotation = q;
        return ToMatrix(turned);
    };
    const auto row = [](const Matrix44f& m, int r, const Vector3f& x, const Vector3f& y, const Vector3f& z) {
        return x * m.data[r][0] + y * m.data[r][1] + z * m.data[r][2];
    };

    // Seen square on, and at a slant to the kept axis, where a mirrored frame
    // shows. World of Warcraft's: the axis kept, Z away from the camera as far
    // as that allows, and a right-handed frame.
    const Vector3f kept = lockX ? Vector3f{1, 0, 0} : Vector3f{0, 1, 0};
    for (const Vector3f& toCamera : {Vector3f{0, 0, 1}, Vector3f{0.5f, 0.5f, 0.70710678f}}) {
        Vector3f lying = kept;
        if (lockX) {
            lying = row(heldTurn(facing), 1, {1, 0, 0}, {0, 1, 0}, {0, 0, 1});
        }
        // Warcraft III's Y lock (`RotateViewYAxisBillboarded`).
        const Vector3f z = whiteout::cross(toCamera, lying).normalized();
        const Vector3f x = whiteout::cross(lying, z);
        const Matrix44f m = heldTurn(bone);
        const Vector3f got[3] = {row(m, 0, x, lying, z), row(m, 1, x, lying, z), row(m, 2, x, lying, z)};
        const Vector3f away = x * -1.0f;
        CHECK((got[lockX ? 0 : 1] - kept).length() < 1e-5f);
        CHECK((got[2] - away).length() < 1e-5f);
        CHECK((whiteout::cross(got[0], got[1]) - got[2]).length() < 1e-5f);
    }
}

TEST_CASE("wem an m2 bone that faces the camera and spins does both in StarCraft II",
          "[wem][node][emitter]") {
    m2::Model source = makeM2WithEmitter();
    m2::Bone glow;
    glow.parentBoneId = 0;
    glow.pivot = Vector3f{0, 0, 2};
    glow.flags = 0x8; // faces it on every axis
    glow.rotation.timestamps = {{0, 500}};
    glow.rotation.values = {{m2::CompatQuaternion::fromFloats(0, 0, 0, 1),
                             m2::CompatQuaternion::fromFloats(0.7071f, 0, 0, 0.7071f)}};
    source.bones.push_back(glow);
    m2::Bone post;
    post.parentBoneId = 0;
    post.flags = 0x40; // stands on its Z
    source.bones.push_back(post);

    M2Converter converter;
    Result<Document> converted = converter.fromM2(source, 272);
    REQUIRE(converted.ok());
    Document& document = *converted.value;
    Model& model = document.models[0];
    CHECK(cross::CrossM2Billboards(document).spinning == 0u); // Warcraft III keeps the turn
    const cross::M2BillboardReport report = cross::CrossM2Billboards(document, true);
    CHECK(report.spinning == 1u);
    CHECK(report.bones == 0u);
    CHECK(cross::CrossM2Billboards(document, true).spinning == 0u);

    REQUIRE(DeriveProfile(document, ProfileId::Wow, ProfileId::Sc2).ok);
    M3Converter starcraft;
    const Result<m3::Model> out = starcraft.toM3(document, ProfileId::Sc2);
    REQUIRE(out.ok());
    const auto facing = [&](const std::string& name) -> const m3::BillboardBehavior* {
        for (const m3::BillboardBehavior& record : out->billboardBehaviors) {
            if (out->bones.at(record.boneIndex).name == name) {
                return &record;
            }
        }
        return nullptr;
    };
    CHECK(out->billboardBehaviors.size() == 2u);
    CHECK(facing("bone_1") == nullptr);
    REQUIRE(facing("bone_1_billboard") != nullptr);
    CHECK(facing("bone_1_billboard")->billboardType == 6);
    REQUIRE(facing("bone_2") != nullptr);
    CHECK(facing("bone_2")->billboardType == 2);
    // The turn stayed with the bone the card hangs from.
    bool turns = false;
    for (const AnimChannel& c : model.animChannels.channels) {
        if (c.target.kind == TrackTarget::Kind::Node && c.target.channel == Channel::Rotation) {
            CHECK(model.nodes.nodes[c.target.node].name == "bone_1");
            turns = true;
        }
    }
    CHECK(turns);
}
