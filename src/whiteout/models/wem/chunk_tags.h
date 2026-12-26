// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <whiteout/models/wem/chunk_traits.h>
#include <whiteout/models/wem/document.h>
#include <whiteout/models/wem/materials/native.h>

#include <array>

namespace whiteout {
namespace models {
namespace wem {

/// The **container** — §11.1's "the M3-derived meta structure is kept, not
/// replaced". The index table, the inline `Reference` and the 32-byte header
/// come straight from `.m3`; what changed at v3 is what the chunks hold, not how
/// the file addresses them.
///
/// One registry, at `wem` scope: the generic visitors name *one* traits template,
/// and a per-generation registry would have meant a policy parameter on every
/// visitor or two copies of every basic-type tag.

constexpr u32 kWoemMagic = 0x4D454F57; // "WOEM" in little-endian

constexpr u32 kCurrentVersion = 3; // The format this build reads and writes

// ============================================================================
// Index table structures (on disk)
// ============================================================================

/// Index table entry (16 bytes). Located at header.indexOffset.
struct IndexEntry {
    u32 tag = 0;     ///< FourCC tag identifying the data type
    u32 offset = 0;  ///< Byte offset to data in file
    u32 count = 0;   ///< Number of items
    u32 version = 0; ///< Structure version
};

/// Reference to data via index table (12 bytes). Written inline within structures.
struct Reference {
    u32 entries = 0; ///< Number of elements (0 = null reference)
    u32 index = 0;   ///< Index into the index table
    u32 flags = 0;   ///< Reserved
};

/// File header (32 bytes, always at offset 0).
struct WEMHeader {
    u32 magic = 0;           ///< kWoemMagic
    u32 version = 0;         ///< `kCurrentVersion`
    u32 indexOffset = 0;     ///< Byte offset to index table
    u32 indexCount = 0;      ///< Number of IndexEntry records
    Reference documentRef{}; ///< Root chunk: `WDOC`
    u32 profileMask = 0;     ///< Bit per `ProfileId`.
};

static_assert(sizeof(IndexEntry) == 16, "IndexEntry must be 16 bytes");
static_assert(sizeof(Reference) == 12, "Reference must be 12 bytes");
static_assert(sizeof(WEMHeader) == 32, "WEMHeader must be 32 bytes");

// ============================================================================
// Chunk tag traits — associates each type with its FourCC tag and properties
// ============================================================================

// --- Basic types ---

template <>
struct ChunkTagTraits<char> {
    static constexpr u32 value = kTag("CHAR");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<u8> {
    static constexpr u32 value = kTag("U8__");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<u16> {
    static constexpr u32 value = kTag("U16_");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<u32> {
    static constexpr u32 value = kTag("U32_");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<u64> {
    static constexpr u32 value = kTag("U64_");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<i16> {
    static constexpr u32 value = kTag("I16_");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<i32> {
    static constexpr u32 value = kTag("I32_");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<f32> {
    static constexpr u32 value = kTag("REAL");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<Vector2f> {
    static constexpr u32 value = kTag("VEC2");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<Vector3f> {
    static constexpr u32 value = kTag("VEC3");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<Vector4f> {
    static constexpr u32 value = kTag("VEC4");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<Quaternion> {
    static constexpr u32 value = kTag("QUAT");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<Extent> {
    static constexpr u32 value = kTag("BNDS");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<std::array<u8, 4>> {
    static constexpr u32 value = kTag("BYT4");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

// ============================================================================
// v3 (§11.3)
// ============================================================================

/// Every type that is written as a chunk -- an element of a `v.field` vector, or
/// the referent of a `v.chunk`. A type that is only ever visited inline (a body
/// factor, a `TextureInput`, a `Transform` inside a `Node`'s pose run) needs no
/// tag, and deliberately does not get one: an index entry per such record would
/// double the index table to make addressable something nothing addresses.
///
/// `max_version` is 1 across the board because v3 is the first version of every
/// one of these. The field exists so a later build can add a `v.since(2)` field
/// and bump exactly the chunk it changed.

/// v2 adds `assetProfile`; v3 the reference planes, their setup inline.
template <>
struct ChunkTagTraits<Document> {
    static constexpr u32 value = kTag("WDOC");
    static constexpr u32 max_version = 3;
    static constexpr bool is_trivial = false;
};

/// v2 adds `NodeTree::rig`, which is reflected inline in the model's body; v3
/// the Skin workspace's `testPoses` (EDIT_MODE_SKIN_DESIGN.md §13.4); v4 the
/// `LodExport` setting (EDIT_MODE_MODELLING_DESIGN.md §8.2); v5 `tPose`, which
/// of those poses is the recovered T (EDIT_MODE_TPOSE_DESIGN.md §7); v6 the
/// track sets; v7 the pose stages; v8 the physics set (WEM_PHYSICS_DESIGN.md §3);
/// v9 the set's soft bodies, inline as the set is (EDIT_MODE_SOFTBODY_DESIGN.md §13);
/// v10 the saved poses (EDIT_MODE_ANIMATION_NEXT_PLAN.md P3); v11 the node
/// groups, inline as the tree is (EDIT_MODE_NODE_GROUPS_DESIGN.md).
template <>
struct ChunkTagTraits<Model> {
    static constexpr u32 value = kTag("MODL");
    static constexpr u32 max_version = 11;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<ProfileMaterialSet> {
    static constexpr u32 value = kTag("PROF");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<SlotBinding> {
    static constexpr u32 value = kTag("SBND");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<Mesh> {
    static constexpr u32 value = kTag("MESH");
    // v3: StarCraft II's `MSEC` records (EDIT_MODE_SC2_PROFILE_PLAN.md S1.5). v4: the
    // symmetry the mesh is kept in (EDIT_MODE_SYMMETRY_DESIGN.md).
    static constexpr u32 max_version = 4;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<MeshSection> {
    static constexpr u32 value = kTag("SECT");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<geom::AttrLayer> {
    static constexpr u32 value = kTag("ATTR");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<geom::Influence> {
    static constexpr u32 value = kTag("INFL");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<geom::VertexSplit> {
    static constexpr u32 value = kTag("VSPL");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<geom::FaceRecord> {
    static constexpr u32 value = kTag("FDRP");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<Transform> {
    static constexpr u32 value = kTag("XFRM");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// A pose matrix run (`Node::poseMatrices`). Trivial, unlike `Transform`: a
/// `Matrix44f` has no `reflect()` and 16 floats have nothing to name, so the run
/// is one memcpy rather than 16 fields per bone.
template <>
struct ChunkTagTraits<Matrix44f> {
    static constexpr u32 value = kTag("MTX4");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = true;
};

/// v2 adds `Node::poseMatrices` (§10.5's matrix poses); v3 the five emitter
/// system kinds and their payloads (§10.9); v4 a camera's target; v5 a bone's
/// `gateMesh`, migrated on read from the MDX bag pair an older chunk carried;
/// v6 the skin setup (EDIT_MODE_SKIN_DESIGN.md §13.4); v7 Reforged's `CORN` kind
/// and a light's shadow-casting range and distance falloff (MDX v1300/v1600);
/// v8 World of Warcraft's `M2Particle` kind; v9 its multi-texture layers' scale
/// and scroll; v10 the rig record (EDIT_MODE_AUTO_IK_DESIGN.md §3.3); v11 the
/// rest of the World of Warcraft particle record (inherit and follow, tumble,
/// the `EXPT` multipliers and the `EXP2` alpha cutoff); v12 `poseSources`,
/// where each of a node's saved deltas came from (EDIT_MODE_TPOSE_DESIGN.md
/// §7); v13 a camera's depth of field (MDX v1800's IDUF/ELAF/PTSF rests); v14
/// the `ForceField` and `VertexWarp` kinds (WEM_PHYSICS_DESIGN.md §3.8); v15 a
/// force field's own frame; v16 the node's profile mask; v17 a World of
/// Warcraft particle's model and trail model (GPID / RPID); v18 Warcraft III's
/// `Wc3FaceFx` kind (MDX `FAFX`); v19 an event's category and code, read out
/// of the name an older chunk kept them in; v20 the display record
/// (EDIT_MODE_RIGGING_DESIGN.md §2); v21 a helper's gizmo in it (§8); v22
/// StarCraft II's own records beside the nodes they ride -- its billboard, its
/// shadow box, a light's and a camera's `LITE` and `CAM_`, an attachment's
/// volumes and a hit test's role (EDIT_MODE_SC2_PROFILE_PLAN.md S1.3, S1.5);
/// v23 no field: an `.m3` bone's scale in WEM's axes, its X and Y traded, where
/// an older chunk kept the file's (the `Parser` trades it on read, with its
/// keys); v24 no field: a StarCraft II spline point's end tangent and end
/// offset were meant here, but the points are a chunk of their own and gate on
/// `S2RS` v2; v25
/// no field: an `.m3` light's kind from its `LITE` type, which an older chunk
/// took one off (the `Parser` re-types it on read); v26 a StarCraft II
/// particle system's model orientation variant, raw, which an older chunk kept
/// as a link to the ribbon it indexed (the `Parser` turns it back), and its
/// splat's projector as a node link, which an older chunk kept as the file's
/// `PROJ` index (the `Parser` turns it into the node); v27 a StarCraft II
/// event object's event and option (`EventPayload::sc2Event`, `sc2Option`);
/// v28 the node's group (EDIT_MODE_NODE_GROUPS_DESIGN.md); v29 a World of
/// Warcraft ribbon emitter, kind-gated like v3's. An
/// older chunk holds none of them, so it reads unchanged. A NEWER one does
/// not: records sit back to back, and nothing checks a chunk's version against
/// this, so a build older than a field misreads every node after the first
/// record that carries it.
template <>
struct ChunkTagTraits<Node> {
    static constexpr u32 value = kTag("NODE");
    static constexpr u32 max_version = 29;
    static constexpr bool is_trivial = false;
};

// --- The emitter payloads' lists (§10.9) ---
//
// A payload is written inline in its `NODE`, but a vector inside one is a chunk
// like every other vector, and its element type needs a tag.

/// Where one of those deltas came from. A byte, and trivial, for the same
/// reason `PoseDelta` is: there is nothing inside it to name.
template <>
struct ChunkTagTraits<TPoseSource> {
    static constexpr u32 value = kTag("TPSR");
    static constexpr u32 max_version = 0;
    static constexpr bool is_trivial = true;
};

/// The Skin workspace's saved setup (§13.4). A `PoseDelta` is seven floats
/// with nothing to name inside them, so it is trivial; a `TestPose` carries a
/// name and is not.
template <>
struct ChunkTagTraits<PoseDelta> {
    static constexpr u32 value = kTag("PDLT");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = true;
};

template <>
struct ChunkTagTraits<TestPose> {
    static constexpr u32 value = kTag("TPOS");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// `Sc2ParticleEmitterPayload::models`: model particles, by path.
template <>
struct ChunkTagTraits<AssetKey> {
    static constexpr u32 value = kTag("AKEY");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// `Sc2ParticleEmitterPayload::splinePoints`.
template <>
struct ChunkTagTraits<Sc2Property<Vector3f>> {
    static constexpr u32 value = kTag("S2P3");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// `Sc2RibbonEmitterPayload::splinePoints` (`SRIB`). v2 adds the end tangent
/// and end offset. The points are a chunk of their own, so their fields gate on
/// this version, not `NODE`'s: gated on `NODE` v24, a `.wem` read them back as
/// zero, though every writer since has emitted them.
template <>
struct ChunkTagTraits<Sc2RibbonSplinePoint> {
    static constexpr u32 value = kTag("S2RS");
    static constexpr u32 max_version = 2;
    static constexpr bool is_trivial = false;
};

/// v2 adds `NativeBag::Entry::text` — the string half a D3 sub-object's Maya
/// shape name needs.
template <>
struct ChunkTagTraits<NativeBag::Entry> {
    static constexpr u32 value = kTag("NBAG");
    static constexpr u32 max_version = 2;
    static constexpr bool is_trivial = false;
};

/// v2 adds `PoseSchema::storage`.
template <>
struct ChunkTagTraits<PoseSchema> {
    static constexpr u32 value = kTag("PSCH");
    static constexpr u32 max_version = 2;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<Material> {
    static constexpr u32 value = kTag("MATL");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<MaterialFeature> {
    static constexpr u32 value = kTag("MFEA");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<FresnelFeature> {
    static constexpr u32 value = kTag("FFRS");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<UvAnimationFeature> {
    static constexpr u32 value = kTag("FUVA");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<LayerShadingFeature> {
    static constexpr u32 value = kTag("FLSH");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<CompositeBody> {
    static constexpr u32 value = kTag("MKCP");
    static constexpr u32 max_version = 2;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<CompositeLayer> {
    static constexpr u32 value = kTag("MKCL");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<CombinersBody> {
    static constexpr u32 value = kTag("MKCB");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<CombinerStage> {
    static constexpr u32 value = kTag("MKCS");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<LegacyDeferredBody> {
    static constexpr u32 value = kTag("MKLD");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<PbrDeferredBody> {
    static constexpr u32 value = kTag("MKPB");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<TextureRef> {
    static constexpr u32 value = kTag("TEXR");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<Look> {
    static constexpr u32 value = kTag("LOOK");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// Tags that are claimed and will never be issued. P7 took the last of the
/// reservations, so what is left here is only the two P6 retired.
namespace reserved {
// `ACTR` and `EVNT` were reserved for an `Actor` record and its events. P6
// settled that there is no such record -- an actor is a join applied at
// conversion, not a type WEM stores (§9.1) -- so the two are left claimed and
// unused rather than recycled: a FourCC costs nothing, and a tag that once meant
// something else is worth never meaning anything again.
inline constexpr u32 kRetiredActor = kTag("ACTR");
inline constexpr u32 kRetiredActorEvent = kTag("EVNT");

} // namespace reserved

// --- Animation (§10.8) ---

template <>
struct ChunkTagTraits<AnimChannel> {
    static constexpr u32 value = kTag("ACHN");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// v2 adds `SubTrack::tcb`.
template <>
struct ChunkTagTraits<SubTrack> {
    static constexpr u32 value = kTag("STRK");
    static constexpr u32 max_version = 2;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<SubTrackContainer> {
    static constexpr u32 value = kTag("STCC");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<ClipEvent> {
    static constexpr u32 value = kTag("CLEV");
    // v2: the rest of an `.m3` event key (EDIT_MODE_SC2_PROFILE_PLAN.md S1.5).
    // v3: `native`, the trigger a Diablo III key plays by.
    static constexpr u32 max_version = 3;
    static constexpr bool is_trivial = false;
};

/// v2 adds `Clip::bounds` (§10.8's per-clip extent).
/// v3 `Clip::trackSets`.
/// v4 `Clip::readRule`.
/// v5 `Clip::physics`, the physics bake's settings (EDIT_MODE_PHYSICS_BAKE_DESIGN.md §9.2).
/// v6 `PhysicsBake`'s cloths (EDIT_MODE_PHYSICS_CLOTH_DESIGN.md §10.2).
/// v7 `PhysicsBake`'s soft bodies (EDIT_MODE_SOFTBODY_DESIGN.md §11.2).
/// v8 `PhysicsBake`'s stretches: where it keyed, so the clip's own keys stay (§8.4).
template <>
struct ChunkTagTraits<Clip> {
    static constexpr u32 value = kTag("CLIP");
    static constexpr u32 max_version = 8;
    static constexpr bool is_trivial = false;
};

/// A clip bake's wind or blast (`ClipPhysics::world`).
template <>
struct ChunkTagTraits<BakeWorldForce> {
    static constexpr u32 value = kTag("CPWF");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<TrackSet> {
    static constexpr u32 value = kTag("TSET");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// One of a model's pose stages (WEM_ANIMATION_RUNTIME_DESIGN.md §5.1).
template <>
struct ChunkTagTraits<PoseStage> {
    static constexpr u32 value = kTag("PSTG");
    // v3: StarCraft II's leg IK and turret blocks (EDIT_MODE_SC2_PROFILE_PLAN.md P1);
    // v4: a limb stage's `orient` (EDIT_MODE_ANIMATION_NEXT_PLAN.md K1);
    // v5: `restWeight` and `jointStiffness` (EDIT_MODE_LIMB_IK_DESIGN.md §8);
    // v6: a Spline's `holds` and an Aim's `aimLimit` (EDIT_MODE_IK_SOLVERS_DESIGN.md §7);
    // v7: a Spline's `alongCurve`, and an `NChainIk` is a `ChainIk` (§15);
    // v8: an IK chain's `give`, whether it stretches or springs (§17, §19);
    // v9: a limb's `steadyFacing` (EDIT_MODE_LIMB_IK_DESIGN.md §14).
    static constexpr u32 max_version = 9;
    static constexpr bool is_trivial = false;
};

/// A constraint's source, inside its stage.
template <>
struct ChunkTagTraits<StageSource> {
    static constexpr u32 value = kTag("PSRC");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// One of the editor's node groups (`NodeTree::groups`).
template <>
struct ChunkTagTraits<NodeGroup> {
    static constexpr u32 value = kTag("NGRP");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// A pose of the editor's pose library (`Model::poses`,
/// EDIT_MODE_ANIMATION_NEXT_PLAN.md P3).
template <>
struct ChunkTagTraits<SavedPose> {
    static constexpr u32 value = kTag("SPOS");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// One of the pictures the model is made over (`Document::references`).
template <>
struct ChunkTagTraits<ReferencePlane> {
    static constexpr u32 value = kTag("RPLN");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

// --- Physics (WEM_PHYSICS_DESIGN.md §3) ---

template <>
struct ChunkTagTraits<PhysicsBody> {
    static constexpr u32 value = kTag("PBDY");
    static constexpr u32 max_version = 3; // v2: the `wow` extension; v3: `locked`
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<PhysicsShape> {
    static constexpr u32 value = kTag("PSHP");
    static constexpr u32 max_version = 2; // v2: `gameFlags`
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<PhysicsJoint> {
    static constexpr u32 value = kTag("PJNT");
    static constexpr u32 max_version = 3; // v2: the motor and the reference translation; v3: `locked`
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<ClothCollider> {
    static constexpr u32 value = kTag("PCOL");
    static constexpr u32 max_version = 2; // v2: the shape it follows
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<Cloth> {
    static constexpr u32 value = kTag("CLTH");
    static constexpr u32 max_version = 2; // v2: the editor's recipe
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<ClothBinding> {
    static constexpr u32 value = kTag("CBND");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<PhysicsRig> {
    static constexpr u32 value = kTag("PRIG");
    // v2: the `wow` extension; v3: the ragdoll's recipe; v4: the fracture's; v5: its slices, start and filling;
    // v6: what it draws before its start; v7: its planes' reach, and the skeleton cut; v8: the ragdoll cut;
    // v9: its time scale
    static constexpr u32 max_version = 9;
    static constexpr bool is_trivial = false;
};

// --- Soft bodies (EDIT_MODE_SOFTBODY_DESIGN.md §13) ---

template <>
struct ChunkTagTraits<SoftBody> {
    static constexpr u32 value = kTag("SBDY");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<SoftLump> {
    static constexpr u32 value = kTag("SLMP");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// An effect, with its kind's settings inline.
template <>
struct ChunkTagTraits<SoftEffect> {
    static constexpr u32 value = kTag("SEFX");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// A mesh or a material's part of one: what a body keeps clear of, or carries rigidly.
template <>
struct ChunkTagTraits<SoftPart> {
    static constexpr u32 value = kTag("SPRT");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

/// v2 `ClipTrackSet::concurrent`.
template <>
struct ChunkTagTraits<ClipTrackSet> {
    static constexpr u32 value = kTag("CTSU");
    static constexpr u32 max_version = 2;
    static constexpr bool is_trivial = false;
};

/// One row of an `AnimSet`'s map. A chunk of its own because the set holds a
/// vector of them and every vector element type needs a tag.
template <>
struct ChunkTagTraits<AnimTag> {
    static constexpr u32 value = kTag("ATAG");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

template <>
struct ChunkTagTraits<AnimSet> {
    static constexpr u32 value = kTag("ASET");
    static constexpr u32 max_version = 1;
    static constexpr bool is_trivial = false;
};

// ============================================================================
// The runtime tag set
// ============================================================================

/// A tag the writer emits for an index slot it is holding open -- see the
/// writer's unknown-chunk handling. A reader skips it rather than preserving it,
/// or holes would breed on every round trip.
inline constexpr u32 kHoleTag = kTag("HOLE");

/// Every tag this build understands, for the one question a template cannot
/// answer: given an index entry, is this a chunk we know? §11.4 preservation is
/// the caller, and it runs before any record is parsed, so it has a tag and
/// nothing else.
///
/// Hand-maintained beside the specialisations above, because C++ gives no way to
/// enumerate the specialisations of a template. A tag missing from this list is
/// preserved as unknown *and* parsed as known -- it would be written twice -- so
/// `wem_unknown_chunk_test` asserts the two agree.
inline constexpr u32 kKnownChunkTags[] = {
    ChunkTagTraits<char>::value,
    ChunkTagTraits<u8>::value,
    ChunkTagTraits<u16>::value,
    ChunkTagTraits<u32>::value,
    ChunkTagTraits<u64>::value,
    ChunkTagTraits<i16>::value,
    ChunkTagTraits<i32>::value,
    ChunkTagTraits<f32>::value,
    ChunkTagTraits<Vector2f>::value,
    ChunkTagTraits<Vector3f>::value,
    ChunkTagTraits<Vector4f>::value,
    ChunkTagTraits<Quaternion>::value,
    ChunkTagTraits<Extent>::value,
    ChunkTagTraits<std::array<u8, 4>>::value,
    ChunkTagTraits<Document>::value,
    ChunkTagTraits<Model>::value,
    ChunkTagTraits<ProfileMaterialSet>::value,
    ChunkTagTraits<SlotBinding>::value,
    ChunkTagTraits<Mesh>::value,
    ChunkTagTraits<MeshSection>::value,
    ChunkTagTraits<geom::AttrLayer>::value,
    ChunkTagTraits<geom::Influence>::value,
    ChunkTagTraits<geom::VertexSplit>::value,
    ChunkTagTraits<geom::FaceRecord>::value,
    ChunkTagTraits<Transform>::value,
    ChunkTagTraits<Matrix44f>::value,
    ChunkTagTraits<Node>::value,
    ChunkTagTraits<PoseDelta>::value,
    ChunkTagTraits<TPoseSource>::value,
    ChunkTagTraits<TestPose>::value,
    ChunkTagTraits<AssetKey>::value,
    ChunkTagTraits<Sc2Property<Vector3f>>::value,
    ChunkTagTraits<Sc2RibbonSplinePoint>::value,
    ChunkTagTraits<NativeBag::Entry>::value,
    ChunkTagTraits<PoseSchema>::value,
    ChunkTagTraits<NodeGroup>::value,
    ChunkTagTraits<Material>::value,
    ChunkTagTraits<MaterialFeature>::value,
    ChunkTagTraits<FresnelFeature>::value,
    ChunkTagTraits<UvAnimationFeature>::value,
    ChunkTagTraits<LayerShadingFeature>::value,
    ChunkTagTraits<CompositeBody>::value,
    ChunkTagTraits<CompositeLayer>::value,
    ChunkTagTraits<CombinersBody>::value,
    ChunkTagTraits<CombinerStage>::value,
    ChunkTagTraits<LegacyDeferredBody>::value,
    ChunkTagTraits<PbrDeferredBody>::value,
    ChunkTagTraits<TextureRef>::value,
    ChunkTagTraits<Look>::value,
    ChunkTagTraits<native::MdxMaterial>::value,
    ChunkTagTraits<native::M2Material>::value,
    ChunkTagTraits<native::M3Material>::value,
    ChunkTagTraits<native::D3Material>::value,
    ChunkTagTraits<AnimChannel>::value,
    ChunkTagTraits<SubTrack>::value,
    ChunkTagTraits<SubTrackContainer>::value,
    ChunkTagTraits<ClipEvent>::value,
    ChunkTagTraits<Clip>::value,
    ChunkTagTraits<BakeWorldForce>::value,
    ChunkTagTraits<TrackSet>::value,
    ChunkTagTraits<PoseStage>::value,
    ChunkTagTraits<StageSource>::value,
    ChunkTagTraits<SavedPose>::value,
    ChunkTagTraits<ReferencePlane>::value,
    ChunkTagTraits<ClipTrackSet>::value,
    ChunkTagTraits<PhysicsBody>::value,
    ChunkTagTraits<PhysicsShape>::value,
    ChunkTagTraits<PhysicsJoint>::value,
    ChunkTagTraits<ClothCollider>::value,
    ChunkTagTraits<Cloth>::value,
    ChunkTagTraits<ClothBinding>::value,
    ChunkTagTraits<PhysicsRig>::value,
    ChunkTagTraits<SoftBody>::value,
    ChunkTagTraits<SoftLump>::value,
    ChunkTagTraits<SoftEffect>::value,
    ChunkTagTraits<SoftPart>::value,
    ChunkTagTraits<AnimTag>::value,
    ChunkTagTraits<AnimSet>::value,
    kWoemMagic, // slot 0 is the header's own entry, not a chunk
    kHoleTag,
};

inline bool IsKnownChunkTag(u32 tag) {
    for (const u32 known : kKnownChunkTags) {
        if (known == tag) {
            return true;
        }
    }
    return false;
}

// Convenience: retrieve tag for a type
template <typename T>
inline constexpr u32 chunkTag = ChunkTagTraits<T>::value;

} // namespace wem
} // namespace models
} // namespace whiteout
