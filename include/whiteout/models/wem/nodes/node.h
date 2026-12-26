// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file node.h
 * @brief The node (WEM v3, design §10.1, §10.2).
 *
 * **One node model instead of a skeleton plus satellites.** MDX already is this
 * design — a literal generic `Node` with 12 kinds, parent ids and per-kind flag
 * bits. M2, M3 and D3 store the same graph as one bone array plus satellite
 * arrays carrying bone indices, which is a *flattened encoding of parenting*.
 * WEM adopts the MDX shape and the converters flatten and unflatten:
 * **everything with a transform and a place in the hierarchy is a Node**; a bone
 * is the kind of node skin can bind to, not a separate concept.
 *
 * A node is **self-contained by requirement**: removing, copying or reparenting
 * one moves everything that is *about* it, with no parallel array to edit in
 * sync. That is why the bind poses live here (§10.5) and why the payload is
 * inline rather than an index into a per-kind table.
 *
 * **Animated per-node channels are not stored on the node.** A light's colour
 * track, an attachment's visibility track, MDX's per-node KGTR/KGRT/KGSC — all of
 * it becomes sub-tracks driving the node's channels (§10.8). The node holds the
 * static bind value; the channel table declares the property; the clip holds the
 * motion. One rule, no per-kind track fields.
 *
 * **Emitter systems are node kinds of their own, one per game (§10.9).** The
 * Warcraft III and StarCraft II particle and ribbon systems share too little to
 * be one generic record, so each is a kind whose payload is that system whole
 * (`emitters.h`), and a kind is carried only by the profiles of the game that
 * runs it (`ProfileDesc::nodeKinds`).
 */

#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/compatibility.h>
#include <whiteout/models/wem/reflect.h>
#include <whiteout/vector_types.h>

#include "../asset_key.h"
#include "../bounds.h"
#include "../native/m3_native.h"
#include "../native_bag.h"
#include "../skinning/setup.h"
#include "../profile.h"
#include "../rigging/record.h"
#include "display.h"
#include "emitters.h"
#include "fields.h"

namespace whiteout {
namespace models {
namespace wem {

// ============================================================================
// Transform
// ============================================================================

/// TRS everywhere in WEM. Nothing stores a matrix that a TRS can express.
struct Transform {
    Vector3f translation{0, 0, 0};
    Quaternion rotation{0, 0, 0, 1};
    Vector3f scale{1, 1, 1};

    static Transform identity() {
        return Transform{};
    }

    template <class V>
    void reflect(V& v) {
        v.field("translation", translation);
        v.field("rotation", rotation);
        v.field("scale", scale);
    }
};

/// @p parent composed with @p child, child applied first — the same composition
/// D3's `Skeleton_ComposeWorldPose` performs.
Transform Compose(const Transform& parent, const Transform& child);

/// The transform that undoes @p transform. Exact for a uniform scale; for a
/// non-uniform one the inverse of the scale is componentwise, which is what every
/// TRS pipeline assumes.
Transform Inverse(const Transform& transform);

Vector3f TransformPoint(const Transform& transform, const Vector3f& point);

/**
 * @brief @p transform as a matrix, in the convention every bind and skinning
 *        matrix in WEM uses: **row vectors**, `p * S * R + translation`, with
 *        the translation in `data[3]`.
 *
 * That is the map `TransformPoint` performs and the one `Compose` chains, and
 * it is the layout an `.m3` `IREF` and a D3 `tTransform4` arrive in, so a
 * product composes child-first: `ToMatrix(child) * ToMatrix(parent)`.
 *
 * **Not `Matrix44f::compose`**, which pairs a *column*-vector 3x3 with a
 * row-slot translation and applies the three in the opposite order. The two are
 * self-consistent with `Matrix44f::extract_*` and equal for a pure translation,
 * which is why the pivot formats never noticed.
 */
Matrix44f ToMatrix(const Transform& transform);

/// The inverse of @ref ToMatrix, exact for a matrix that is one. A 3x3 carrying
/// shear decomposes to the nearest scale-rotation, which is what a TRS can hold.
Transform FromMatrix(const Matrix44f& matrix);

// ============================================================================
// Kinds and flags
// ============================================================================

/// Appended, never reordered: the value is what a `NODE` chunk stores.
enum class NodeKind : u8 {
    Helper = 0, ///< Transform only (MDX Helper).
    Bone,       ///< Skinnable.
    Attachment, ///< MDX/M2/M3 attachment, D3 hardpoint.
    Light,
    Camera,
    ParticleEmitter, ///< Placement + a reference to a system WEM does not hold (§18).
    RibbonEmitter,   ///< The same, for a trail.
    Event,           ///< A named anchor clips fire at (MDX EventObject, M2 Event).
    CollisionShape,
    // --- emitter systems, each carried by its own game's profiles (§10.9) ---
    Wc3ParticleEmitter1, ///< MDX `PREM`: every particle is a copy of a model.
    Wc3ParticleEmitter2, ///< MDX `PRE2`: textured quads with a head and a tail.
    Wc3RibbonEmitter,    ///< MDX `RIBB`.
    Sc2ParticleEmitter,  ///< M3 `PAR_`, and each `PARC` copy of one.
    Sc2RibbonEmitter,    ///< M3 `RIB_` with its `SRIB` spline.
    Wc3CornEmitter,      ///< MDX `CORN`: a PopcornFX effect (Reforged). `NODE` v7.
    M2ParticleEmitter,   ///< M2 `M2Particle`. `NODE` v8.
    ForceField,          ///< M3 `FOR_` (WEM_PHYSICS_DESIGN.md §3.8). `NODE` v14.
    VertexWarp,          ///< M3 `WRP_`. `NODE` v14.
    Wc3FaceFx,           ///< MDX `FAFX`: the FaceFX actor a model names (Reforged). `NODE` v18.
    Projector,           ///< M3 `PROJ`: a decal projected from its bone. `NODE` v22.
    M2RibbonEmitter,     ///< M2 `M2Ribbon`. `NODE` v29.
    Count
};

const char* ToString(NodeKind kind);

constexpr NodeKindMask NodeKindBit(NodeKind kind) {
    return static_cast<NodeKindMask>(1u) << static_cast<u32>(kind);
}

constexpr bool HasNodeKind(NodeKindMask mask, NodeKind kind) {
    return (mask & NodeKindBit(kind)) != 0;
}

/// The kinds every profile carries: placements whose meaning the formats share.
inline constexpr NodeKindMask kSharedNodeKinds =
    NodeKindBit(NodeKind::Helper) | NodeKindBit(NodeKind::Bone) |
    NodeKindBit(NodeKind::Attachment) | NodeKindBit(NodeKind::Light) |
    NodeKindBit(NodeKind::Camera) | NodeKindBit(NodeKind::ParticleEmitter) |
    NodeKindBit(NodeKind::RibbonEmitter) | NodeKindBit(NodeKind::Event) |
    NodeKindBit(NodeKind::CollisionShape);

/// Warcraft III's four emitter systems — `Wc3Classic` and `Wc3Reforged`.
///
/// `CORN` is Reforged's, but not the HD look's alone: 3.0's SD assets carry it
/// too (823 of the 841 SD v1800 models sampled), so both profiles
/// run it, as both read the one `.mdx` emitter set.
inline constexpr NodeKindMask kWc3NodeKinds =
    NodeKindBit(NodeKind::Wc3ParticleEmitter1) | NodeKindBit(NodeKind::Wc3ParticleEmitter2) |
    NodeKindBit(NodeKind::Wc3RibbonEmitter) | NodeKindBit(NodeKind::Wc3CornEmitter);

/// Warcraft III's FaceFX actor — `Wc3Classic` and `Wc3Reforged`. Not an
/// emitter system, but carried by the same two profiles alone.
inline constexpr NodeKindMask kWc3FaceKinds = NodeKindBit(NodeKind::Wc3FaceFx);

/// StarCraft II's two — `Sc2` and `Heroes`.
inline constexpr NodeKindMask kSc2NodeKinds =
    NodeKindBit(NodeKind::Sc2ParticleEmitter) | NodeKindBit(NodeKind::Sc2RibbonEmitter);

/// StarCraft II's force fields and vertex warps — `Sc2` and `Heroes`. Not
/// emitter systems, but carried by the same two profiles alone.
inline constexpr NodeKindMask kSc2FieldKinds =
    NodeKindBit(NodeKind::ForceField) | NodeKindBit(NodeKind::VertexWarp);

/// StarCraft II's projectors — `Sc2` and `Heroes`, as the fields are.
inline constexpr NodeKindMask kSc2SceneKinds = NodeKindBit(NodeKind::Projector);

/// World of Warcraft's two — `Wow`.
inline constexpr NodeKindMask kWowNodeKinds =
    NodeKindBit(NodeKind::M2ParticleEmitter) | NodeKindBit(NodeKind::M2RibbonEmitter);

/// Whether @p profile carries a node of @p kind — the §10.9 gate, read off
/// `ProfileDesc::nodeKinds`.
bool CarriesNodeKind(ProfileId profile, NodeKind kind);

/// Every profile that carries @p kind.
ProfileMask ProfilesCarryingNodeKind(NodeKind kind);

/// A particle system of any family: the generic reference or a game's own.
constexpr bool IsParticleEmitterKind(NodeKind kind) {
    return kind == NodeKind::ParticleEmitter || kind == NodeKind::Wc3ParticleEmitter1 ||
           kind == NodeKind::Wc3ParticleEmitter2 || kind == NodeKind::Sc2ParticleEmitter ||
           kind == NodeKind::Wc3CornEmitter || kind == NodeKind::M2ParticleEmitter;
}

/// A ribbon system of any family.
constexpr bool IsRibbonEmitterKind(NodeKind kind) {
    return kind == NodeKind::RibbonEmitter || kind == NodeKind::Wc3RibbonEmitter ||
           kind == NodeKind::Sc2RibbonEmitter || kind == NodeKind::M2RibbonEmitter;
}

constexpr bool IsEmitterKind(NodeKind kind) {
    return IsParticleEmitterKind(kind) || IsRibbonEmitterKind(kind);
}

/// A kind whose bind frame (`BPOS`) the game never reads: every numbered kind
/// but a bone and a helper (EDIT_MODE_BIND_ORIENTATION_DESIGN.md §8.1). Its
/// orientation reaches an `.mdx` as keys, and only so.
constexpr bool IsBindFrameCarrier(NodeKind kind) {
    return kind != NodeKind::Bone && kind != NodeKind::Helper && kind != NodeKind::Camera &&
           kind != NodeKind::Wc3FaceFx;
}

/// A kind whose payload is a game's whole emitter system — the gated eight.
constexpr bool IsEmitterSystemKind(NodeKind kind) {
    return HasNodeKind(kWc3NodeKinds | kSc2NodeKinds | kWowNodeKinds, kind);
}

/**
 * @brief What at least two formats mean the same way.
 *
 * The inherit bits and the billboard family are MDX's vocabulary, and M3's
 * `BoneFlag` carries the same concepts. Everything else rides in `native`.
 */
/// @bind flags
enum class NodeFlags : u32 {
    None = 0,
    Hidden = 0x0001,
    DontInheritTranslation = 0x0002,
    DontInheritRotation = 0x0004,
    DontInheritScale = 0x0008,
    Billboarded = 0x0010,
    BillboardLockX = 0x0020,
    BillboardLockY = 0x0040,
    BillboardLockZ = 0x0080,
    ModelSpace = 0x0100, ///< The node's transform is authored in model space.
};

constexpr NodeFlags operator|(NodeFlags a, NodeFlags b) {
    return static_cast<NodeFlags>(static_cast<u32>(a) | static_cast<u32>(b));
}
constexpr NodeFlags operator&(NodeFlags a, NodeFlags b) {
    return static_cast<NodeFlags>(static_cast<u32>(a) & static_cast<u32>(b));
}
constexpr NodeFlags operator~(NodeFlags a) {
    return static_cast<NodeFlags>(~static_cast<u32>(a));
}
inline NodeFlags& operator|=(NodeFlags& a, NodeFlags b) {
    a = a | b;
    return a;
}
constexpr bool hasFlag(NodeFlags value, NodeFlags bit) {
    return (static_cast<u32>(value) & static_cast<u32>(bit)) != 0;
}

// ============================================================================
// Payloads
// ============================================================================

struct Sphere {
    Vector3f center{0, 0, 0};
    f32 radius = 0;

    template <class V>
    void reflect(V& v) {
        v.field("center", center);
        v.field("radius", radius);
    }
};

enum class LightKind : u8 { Omni, Directional, Spot, Ambient };

/// Empty for a Helper; the alternatives below are one per kind. Both empty
/// payloads still reflect: an empty body writes nothing, and having one keeps
/// every alternative visitable without the payload switch special-casing two.
struct HelperPayload {
    template <class V>
    void reflect(V&) {}
};

struct BonePayload {
    Extent bounds; ///< D3 ships both a box and a sphere, per bone.
    Sphere sphere;
    /// MDX's bone -> geoset link: the mesh whose geoset animation gates this
    /// bone (its subtree is hidden while the mesh's alpha is 0) and, when that
    /// mesh is `SectionFlags::ProjectedShadow`, places it as a drop shadow.
    /// `kInvalidIndex`: none. `NODE` v5; an older chunk's link is migrated on
    /// read (`Node::migrateBoneGate`).
    u32 gateMesh = kInvalidIndex;

    template <class V>
    void reflect(V& v) {
        v.field("bounds", bounds);
        v.field("sphere", sphere);
        v.since(5).field("gateMesh", gateMesh);
    }
};

/**
 * @brief An attach point, and what is riding it.
 *
 * The placement is the node — that is the whole of an MDX or `.m2` attachment,
 * and of a D3 hardpoint, which is skeleton-relative data shipped with the
 * skeleton. The equip-slot key (M2's attachment `id`, the hardpoint's own name)
 * lives in `native`.
 *
 * What rides it is the other half, and it is here rather than in a parallel list
 * for §10.2's reason: removing or reparenting the node has to move everything
 * that is *about* it, and a side table of `{node, child}` pairs would be one more
 * referencer §10.6 has to invalidate.
 *
 * Both halves are optional and independent. `asset` is what the source named —
 * an effect WEM does not contain (§18), or a model it does. `model` is filled
 * when that name resolved to something the document now holds, which is how a D3
 * child actor arrives: it converts to a `Model` of its own and the attach point
 * points at it.
 */
struct AttachmentPayload {
    AssetKey asset;            ///< What the source named, resolved or not.
    u32 model = kInvalidIndex; ///< -> `Document::models[]` once it resolved.
    /// StarCraft II's attachment volumes (`ATVL`) on this point's bone, as read.
    /// `NODE` v22.
    std::vector<native::M3AttachmentVolume> sc2Volumes{};
    /// Each volume's two MODL addons as read, the first in the low half: the
    /// volume's bone and place in most files, zeros in older ones. Parallel to
    /// `sc2Volumes`, or empty to write the bone and the place.
    std::vector<u32> sc2VolumeAddons{};

    template <class V>
    void reflect(V& v) {
        v.field("asset", asset);
        v.field("model", model);
        v.since(22).inlineList("sc2Volumes", sc2Volumes);
        v.since(22).field("sc2VolumeAddons", sc2VolumeAddons);
    }
};

struct LightPayload {
    LightKind kind = LightKind::Omni;
    Vector3f color{1, 1, 1};
    f32 intensity = 1;
    f32 attenuationStart = 0;
    f32 attenuationEnd = 0;
    f32 hotSpot = 0; ///< Spot cone inner angle.
    f32 falloff = 0; ///< Spot cone outer angle.

    // Warcraft III 3.0's own terms, under the World Editor's MDL keywords.
    // `NODE` v7; an older chunk reads the defaults, which is what the game
    // substitutes for a light that predates them.

    /// MDX v1300: the light casts shadows, over `shadowCastingStart` ..
    /// `shadowCastingEnd` from it — its shadow cube's near and far.
    bool shadowCasting = false;
    f32 shadowCastingStart = 0;
    f32 shadowCastingEnd = 0;
    /// MDX v1600: the distance falloff, a factor of
    /// `exp(-damping d²) / (1 + linearFalloff d + quadraticFalloff d²)` —
    /// unrelated to the spot cone's `falloff`.
    f32 quadraticFalloff = 0.0005f;
    f32 linearFalloff = 0;
    f32 damping = 0.00001f;

    /// The `LITE` a StarCraft II light was read from, whole: what the fields
    /// above do not say -- its LOD cuts, specular colour and multiplier, range
    /// and every AnimRef's own header. An export starts from it and writes the
    /// fields above over it. `NODE` v22.
    std::optional<native::M3Light> sc2{};

    template <class V>
    void reflect(V& v) {
        v.field("kind", kind);
        v.field("color", color);
        v.field("intensity", intensity);
        v.field("attenuationStart", attenuationStart);
        v.field("attenuationEnd", attenuationEnd);
        v.field("hotSpot", hotSpot);
        v.field("falloff", falloff);
        v.since(7).field("shadowCasting", shadowCasting);
        v.since(7).field("shadowCastingStart", shadowCastingStart);
        v.since(7).field("shadowCastingEnd", shadowCastingEnd);
        v.since(7).field("quadraticFalloff", quadraticFalloff);
        v.since(7).field("linearFalloff", linearFalloff);
        v.since(7).field("damping", damping);
        v.since(22).optional("sc2", sc2);
    }
};

struct CameraPayload {
    f32 fov = 0;
    f32 nearClip = 0;
    f32 farClip = 0;
    /// Where the camera looks, in model space. MDX and M2 store one; M3 and glTF
    /// aim a camera by its node's orientation instead, and leave this at the
    /// origin — which is also what a v3 `NODE` reads as. `Channel::Target` keys
    /// offset it, as `Translation` keys offset the node.
    Vector3f target{0, 0, 0};
    /// Warcraft III 3.0's depth of field; 0 is unset. The game blurs only where
    /// all three have a value (`AnimateCamera`), and MDX stores no rests for
    /// them, only the IDUF/ELAF/PTSF keys.
    f32 focusDistance = 0;
    f32 focalLength = 0; ///< Millimetres.
    f32 fStop = 0;
    /// The `CAM_` a StarCraft II camera was read from, whole: its vertical FOV,
    /// depth of field, shadow clip, focus and bokeh. An export starts from it
    /// and writes the fields above over it. `NODE` v22.
    std::optional<native::M3Camera> sc2{};

    template <class V>
    void reflect(V& v) {
        v.field("fov", fov);
        v.field("nearClip", nearClip);
        v.field("farClip", farClip);
        v.since(4).field("target", target);
        v.since(13).field("focusDistance", focusDistance);
        v.since(13).field("focalLength", focalLength);
        v.since(13).field("fStop", fStop);
        v.since(22).optional("sc2", sc2);
    }
};

/**
 * @brief `FAFX`: the FaceFX actor Warcraft III 3.0 plays on the model.
 *
 * In the file it is a model-level entry — a name and the actor's path, with no
 * transform and no object id. It is a node here so that it is made, named,
 * removed and masked by profile the way everything else a model carries is;
 * where it stands means nothing to the game, as a camera's parent does not. The
 * entry's name is the node's (every shipped one is "Node"), and the game opens
 * the first entry alone (`ProcessFacialAnimation`): the first such node in tree
 * order.
 */
struct Wc3FaceFxPayload {
    AssetKey actor; ///< The actor, by path as the `.mdx` stores it — a `.facefx`.

    template <class V>
    void reflect(V& v) {
        v.field("actor", actor);
    }
};

struct ParticlePayload {
    AssetKey system; ///< WHAT runs here, never how (§18).

    template <class V>
    void reflect(V& v) {
        v.field("system", system);
    }
};

struct RibbonPayload {
    AssetKey system;

    template <class V>
    void reflect(V& v) {
        v.field("system", system);
    }
};

/**
 * @brief What a Warcraft III event object does where it fires.
 *
 * The game reads it off the object's name (`EventCallback`, 3.0): the first
 * three letters are one of these seven, the fourth is any character — it only
 * tells two objects of one event apart — and the rest names a row of the
 * category's table. No other prefix does anything.
 */
enum class EventCategory : u8 {
    None,       ///< Not said: the node's name is the event, as its file spells it.
    Sound,      ///< `SND`: a row of the animation sound tables, by `AnimationEventCode`.
    Splat,      ///< `SPL`: a row of `SplatData.slk`.
    Footprint,  ///< `FPT`: the same rows, left only where the ground takes a print.
    UberSplat,  ///< `UBR`: a row of `UberSplatData.slk`.
    SpawnModel, ///< `SPN`: a row of `SpawnData.slk`.
    MorphShow,  ///< `MRF`: the numbered cape morph of the Arthas and Illidan duel.
    MorphHide,  ///< `MRD`: that morph taken away.
    Count
};

/// The three letters Warcraft III names @p category by; empty for `None`.
std::string_view EventCategoryTag(EventCategory category);

struct EventPayload {
    /// World of Warcraft's event identifier. From a Warcraft III file, the
    /// global sequence it named, as read: the one written is the global loop
    /// the event's times are keyed in.
    u32 id = 0;

    /// What the event does and which row of that table it names (`NODE` v19),
    /// so the node's name is free to say what the event is FOR. With `None`
    /// the name is the whole event, as an imported object's was before v19.
    EventCategory category = EventCategory::None;
    std::string code;

    /// What a StarCraft II or Heroes event object fires (`NODE` v27): the
    /// engine's event its keys name (`Evt_Sound`) and the option string each
    /// passes with it (a sound, a splat model, a fade). Every shipped object
    /// fires one of each, from a leaf bone named after the event; `toM3`
    /// writes the object's keys with these. Empty on another game's event.
    std::string sc2Event;
    std::string sc2Option;

    template <class V>
    void reflect(V& v) {
        v.field("id", id);
        v.since(19).field("category", category);
        v.since(19).field("code", code);
        v.since(27).field("sc2Event", sc2Event);
        v.since(27).field("sc2Option", sc2Option);
    }
};

/// The `.m3` bone a StarCraft II event object is written as: its own name where
/// that starts with the event's (`Evt_Sound 01`), else the event's and then
/// its name, the Art Tools' spelling that every shipped event bone has.
std::string Sc2EventBoneName(const std::string& nodeName, const EventPayload& event);

/// A Warcraft III event object's name, read: `SNDxAHEA` is `Sound`, `AHEA`.
/// `None` and no code for a name the game does nothing with.
struct EventName {
    EventCategory category = EventCategory::None;
    std::string code;

    bool operator==(const EventName&) const = default;
};
EventName ParseEventObjectName(std::string_view name);

enum class CollisionShapeKind : u8 { Box, Sphere, Capsule, Plane, Cylinder, Hull };

/// What a collision shape is to StarCraft II's selection (`SSGS`): the model's
/// one tight hit test, one of its fuzzy ones, or neither.
enum class Sc2HitTest : u8 { None, Tight, Fuzzy };

struct CollisionShapeDesc {
    CollisionShapeKind kind = CollisionShapeKind::Box;
    Extent box;
    Sphere sphere;
    f32 height = 0; ///< Capsule / cylinder length along the shape's local axis.
    /// StarCraft II's role for the shape, and the `SSGS` it was read from,
    /// whole, in StarCraft II's basis. `NODE` v22.
    Sc2HitTest hitTest = Sc2HitTest::None;
    std::optional<native::M3HitTest> sc2{};

    template <class V>
    void reflect(V& v) {
        v.field("kind", kind);
        v.field("box", box);
        v.field("sphere", sphere);
        v.field("height", height);
        v.since(22).field("hitTest", hitTest);
        v.since(22).optional("sc2", sc2);
    }
};

/// A projector's animatable properties, in `EmitterProperty` sub order: the
/// refs shipped files key. The rest is the record's `initValue`.
enum class ProjectorProperty : u32 { Active, ZBottom, ZTop, XLeft, XRight, YFront, YBack, Count };

/**
 * @brief An `.m3` projector (`PROJ`): a splat or a decal cast from the node.
 *
 * The record is kept whole, in StarCraft II's basis -- its projection, box,
 * fade and lifetime, and every AnimRef's own header; the export writes it on
 * the bone it rides and names the material slot below. `NODE` v22.
 */
struct ProjectorPayload {
    native::M3Projector record{};
    u32 materialSlot = kInvalidIndex; ///< -> `Model::materialSlots`.

    template <class V>
    void reflect(V& v) {
        v.field("record", record);
        v.field("materialSlot", materialSlot);
    }
};

struct CollisionPayload {
    CollisionShapeDesc shape;

    template <class V>
    void reflect(V& v) {
        v.field("shape", shape);
    }
};

using NodePayload =
    std::variant<HelperPayload, BonePayload, AttachmentPayload, LightPayload, CameraPayload,
                 ParticlePayload, RibbonPayload, EventPayload, CollisionPayload,
                 Wc3ParticleEmitter1Payload, Wc3ParticleEmitter2Payload, Wc3RibbonEmitterPayload,
                 Sc2ParticleEmitterPayload, Sc2RibbonEmitterPayload, Wc3CornEmitterPayload,
                 M2ParticleEmitterPayload, ForceFieldPayload, VertexWarpPayload, Wc3FaceFxPayload,
                 ProjectorPayload, M2RibbonEmitterPayload>;

/// Every node index @p payload holds, as `f(u32& node, EmitterLink what)` — the
/// §10.6 referencer row the emitter systems add. @p payload may be const.
template <class Payload, class F>
void ForEachNodeLink(Payload& payload, F&& f) {
    if (auto* particle = std::get_if<Sc2ParticleEmitterPayload>(&payload)) {
        Sc2ParticleEmitterPayload::forEachNodeLink(*particle, f);
    } else if (auto* ribbon = std::get_if<Sc2RibbonEmitterPayload>(&payload)) {
        Sc2RibbonEmitterPayload::forEachNodeLink(*ribbon, f);
    }
}

/// Every node index @p node holds, as `f(u32& link, EmitterLink)`: its
/// payload's emitter links, the skin setup's mirror override (§13.4) and the
/// rig record's `ridesWith`.
///
/// The node overload is the one the referencer table walks, so a row added to a
/// node is remapped, checked and cleared on a removal without a second list to
/// keep in step. The payload overload above stays for a caller that has only a
/// payload in hand.
template <class NodeT, class F>
    requires requires(NodeT& node) {
        node.payload;
        node.skin;
        node.rig;
    }
void ForEachNodeLink(NodeT& node, F&& f) {
    ForEachNodeLink(node.payload, f);
    f(node.skin.mirror, EmitterLink::SkinMirror);
    f(node.rig.ridesWith, EmitterLink::RigRidesWith);
}

/// Every `Model::materialSlots` index @p payload holds, as `f(u32& slot)` — the
/// §7.5 row.
template <class Payload, class F>
void ForEachMaterialLink(Payload& payload, F&& f) {
    if (auto* ribbon = std::get_if<Wc3RibbonEmitterPayload>(&payload)) {
        Wc3RibbonEmitterPayload::forEachMaterialLink(*ribbon, f);
    } else if (auto* particle = std::get_if<Sc2ParticleEmitterPayload>(&payload)) {
        Sc2ParticleEmitterPayload::forEachMaterialLink(*particle, f);
    } else if (auto* sc2Ribbon = std::get_if<Sc2RibbonEmitterPayload>(&payload)) {
        Sc2RibbonEmitterPayload::forEachMaterialLink(*sc2Ribbon, f);
    } else if (auto* projector = std::get_if<ProjectorPayload>(&payload)) {
        f(projector->materialSlot);
    }
}

/// Every `Document::textures` index @p payload holds, as `f(u32& texture)`.
template <class Payload, class F>
void ForEachTextureLink(Payload& payload, F&& f) {
    if (auto* particle = std::get_if<Wc3ParticleEmitter2Payload>(&payload)) {
        Wc3ParticleEmitter2Payload::forEachTextureLink(*particle, f);
    } else if (auto* m2 = std::get_if<M2ParticleEmitterPayload>(&payload)) {
        M2ParticleEmitterPayload::forEachTextureLink(*m2, f);
    } else if (auto* m2Ribbon = std::get_if<M2RibbonEmitterPayload>(&payload)) {
        M2RibbonEmitterPayload::forEachTextureLink(*m2Ribbon, f);
    }
}

/// The payload alternative @p kind requires. `kind` and `payload.index()` are
/// redundant on purpose — `kind` is the cheap discriminator the disk format and
/// the bindings key on, and "the payload alternative matches `kind`" is a
/// structural validation rule, the same shape as the native-block/profile check.
constexpr std::size_t PayloadIndexFor(NodeKind kind) {
    return static_cast<std::size_t>(kind);
}

static_assert(std::variant_size_v<NodePayload> == static_cast<std::size_t>(NodeKind::Count),
              "one payload alternative per NodeKind, in NodeKind order");

// ============================================================================
// Node
// ============================================================================

/**
 * @brief Format-scoped leftovers: MDX's `nodeFamilyId` and per-kind flag
 *        aliases, M2's attachment id, D3's per-bone collision shapes and
 *        constraints.
 *
 * The shared name/value bag (`native_bag.h`) rather than a struct of its own:
 * a node, a section and the model header all want the same thing, and none of
 * the three has a generated block yet.
 */
using NodeNative = NativeBag;

/**
 * @brief StarCraft II's billboard on a bone: its `BBSC` record
 *        (EDIT_MODE_SC2_PROFILE_PLAN.md P2).
 *
 * The node flags are the shared part, and every profile reads them; this is
 * what only StarCraft II and Heroes spell. Where both exist, `type` is the
 * authority and the flags follow it (`Sc2BillboardFlags`). The pre-rotations
 * are in StarCraft II's bone frame, as read: nothing but a `BBSC` reads them.
 */
struct Sc2Billboard {
    u8 type = 6;              ///< `m3::BillboardType`: which axes may turn.
    bool cameraLookAt = true; ///< Aim at the eye; false aims along the view.
    Quaternion up{0, 0, 0, 1};      ///< The pre-rotation types 0-2 apply.
    Quaternion forward{0, 0, 0, 1}; ///< The one type 6 applies under a parent bone.
    std::vector<u16> dependents;    ///< As read; empty in every shipped record.
    /// Where the file listed it among its `BBSC`s; -1 for one made here.
    u32 place = 0xFFFFFFFFu;

    template <class V>
    void reflect(V& v) {
        v.field("type", type);
        v.field("cameraLookAt", cameraLookAt);
        v.field("up", up);
        v.field("forward", forward);
        v.field("dependents", dependents);
        v.field("place", place);
    }
};

/// The shared billboard flags a `BBSC` type means, in WEM's basis: StarCraft
/// II's X is WEM's Y and its Y is WEM's X, for a world axis (0, 1) and a bone's
/// own (3, 5) alike; 2 locks Z, 6 is free, and 4 -- parsed, never applied --
/// is none.
NodeFlags Sc2BillboardFlags(u8 type);

struct Node {
    std::string name;
    u32 parent = kInvalidNode; ///< Index into `NodeTree::nodes`; invalid = a root.
    NodeKind kind = NodeKind::Helper;
    NodeFlags flags = NodeFlags::None;

    /// MDX `PIVT`; zero for the other three formats — a D3 `PRSTransform` is
    /// complete with no separate pivot.
    Vector3f pivot{0, 0, 0};

    Transform local; ///< Bind-time local TRS.

    /// D3 stores ONE scale float per bone; export asserts on this rather than
    /// silently writing the x component of a non-uniform scale.
    bool uniformScaleOnly = false;

    /// Values for `NodeTree::poseSchema` — sized to it for Bone nodes, empty for
    /// kinds that carry none (§10.5).
    std::vector<Transform> poses;

    /// Matrix values for the `PoseStorage::Matrix` entries of the same schema.
    ///
    /// Empty, or exactly as long as `poses`. Only the entries whose schema says
    /// `Matrix` are authoritative; the rest are identity and must not be read,
    /// because the TRS in `poses` is the value there. For a `Matrix` entry the
    /// reverse holds: `poses[i]` is the decomposition, kept so a TRS-only
    /// consumer still gets a usable bind pose, and never read back on export.
    ///
    /// M3's `IREF` is the reason this exists — see `PoseStorage`.
    ///
    /// @bind skip — the generator flattens `Vector2f`/`Vector3f`/`Vector4f`/
    /// `Quaternion` into typed arrays and knows no such shape for a `Matrix44f`,
    /// so a `std::vector<Matrix44f>` has no element binding to name. Saying so
    /// here is the difference between a deliberate omission and a silent one.
    std::vector<Matrix44f> poseMatrices;

    NodePayload payload;
    NodeNative native;

    /// How this node is skinned with (EDIT_MODE_SKIN_DESIGN.md §13.4): its lock,
    /// envelope, joint, mirror override and pose deltas. Empty on import, and on
    /// a `NODE` written before v6. No file carries any of it.
    NodeSkinSetup skin;

    /// What the node is to its rig (EDIT_MODE_AUTO_IK_DESIGN.md §3.3): its
    /// role, side, limb, what it rides and when it plants. Filled when a model
    /// enters the editor, empty on a `NODE` written before v10. No file carries
    /// any of it.
    NodeRig rig;

    /// Which profiles hold this node (§6), as `MeshSection::profiles` says
    /// which draw a section. A profile outside it writes the node as a helper
    /// when a node under it is inside, and not at all otherwise
    /// (`NodePresenceIn`). Every profile on a `NODE` written before v16.
    ProfileMask profiles = kAllProfiles;

    /// How an editor draws the node (EDIT_MODE_RIGGING_DESIGN.md §2): its
    /// shape, size, colour and link. Read off the skin when a model enters
    /// the editor, empty on a `NODE` written before v20. No file carries any
    /// of it.
    NodeDisplay display;

    /// StarCraft II's billboard, when a `BBSC` names the node's bone: one,
    /// or on a few shipped bones several, the first the node's. `NODE` v22;
    /// none on an older chunk.
    std::vector<Sc2Billboard> sc2Billboards;

    /// StarCraft II's shadow box (`SHBX`), when one rides the node's bone: the
    /// record as read, its length, width and height animatable. `NODE` v22.
    std::optional<native::M3ShadowBox> sc2ShadowBox;

    /// The `NodeTree::groups` entry the node is in, or `kInvalidIndex`
    /// (EDIT_MODE_NODE_GROUPS_DESIGN.md). `NODE` v28; none on an older chunk.
    /// No file carries it.
    u32 group = kInvalidIndex;

    /**
     * @brief Transient removal marker (§10.6).
     *
     * `RemoveNode` marks; `CompactNodes` collects. It lives on the node rather
     * than in a parallel status array for the same reason the poses do: removing
     * or copying a node has to move everything that is about it. Never
     * serialized — a written document is always compacted first.
     */
    bool removed = false;

    /// True when `payload` holds the alternative `kind` requires.
    bool payloadMatchesKind() const {
        return payload.index() == PayloadIndexFor(kind);
    }

    /// Replaces `payload` with the default alternative for `kind`.
    void resetPayloadForKind();

    /**
     * @brief The node's serialized form. `removed` is deliberately not in it.
     *
     * A removal marker is transient state between `RemoveNode` and
     * `CompactNodes`, and a document is compacted before it is written;
     * carrying the flag to disk would let a reader load a tree that is mid-edit
     * and has no consistent meaning.
     */
    template <class V>
    void reflect(V& v) {
        v.field("name", name);
        v.field("parent", parent);
        v.field("kind", kind);
        v.field("flags", flags);
        v.field("pivot", pivot);
        v.field("local", local);
        v.field("uniformScaleOnly", uniformScaleOnly);
        v.field("poses", poses);
        // v2: a `NODE` written before matrix poses existed has none, and
        // `poseMatrices` being empty is exactly what "every pose is a TRS"
        // means — so an old chunk reads correctly by reading nothing.
        v.since(2).field("poseMatrices", poseMatrices);

        // `kind` and the payload alternative are redundant by design, and the
        // payload rides its own discriminator rather than `kind` so a file whose
        // two disagree still reads -- and then says so through
        // `payloadMatchesKind`, which is a validation rule and not a parse error.
        const NodeKind payloadKind = VariantKind<NodeKind>(v, "payloadKind", payload);
        switch (payloadKind) {
        case NodeKind::Helper:
            v.field("helper", VariantAs<HelperPayload>(payload));
            break;
        case NodeKind::Bone:
            v.field("bone", VariantAs<BonePayload>(payload));
            break;
        case NodeKind::Attachment:
            v.field("attachment", VariantAs<AttachmentPayload>(payload));
            break;
        case NodeKind::Light:
            v.field("light", VariantAs<LightPayload>(payload));
            break;
        case NodeKind::Camera:
            v.field("camera", VariantAs<CameraPayload>(payload));
            break;
        case NodeKind::ParticleEmitter:
            v.field("particle", VariantAs<ParticlePayload>(payload));
            break;
        case NodeKind::RibbonEmitter:
            v.field("ribbon", VariantAs<RibbonPayload>(payload));
            break;
        case NodeKind::Event:
            v.field("event", VariantAs<EventPayload>(payload));
            break;
        case NodeKind::CollisionShape:
            v.field("collision", VariantAs<CollisionPayload>(payload));
            break;
        // v3: the emitter systems (§10.9). No v2 chunk holds one, so the gate
        // is the kind itself rather than `since`.
        case NodeKind::Wc3ParticleEmitter1:
            v.field("wc3Particle1", VariantAs<Wc3ParticleEmitter1Payload>(payload));
            break;
        case NodeKind::Wc3ParticleEmitter2:
            v.field("wc3Particle2", VariantAs<Wc3ParticleEmitter2Payload>(payload));
            break;
        case NodeKind::Wc3RibbonEmitter:
            v.field("wc3Ribbon", VariantAs<Wc3RibbonEmitterPayload>(payload));
            break;
        case NodeKind::Sc2ParticleEmitter:
            v.field("sc2Particle", VariantAs<Sc2ParticleEmitterPayload>(payload));
            break;
        case NodeKind::Sc2RibbonEmitter:
            v.field("sc2Ribbon", VariantAs<Sc2RibbonEmitterPayload>(payload));
            break;
        // v7, gated like v3's by the kind: no older chunk holds one.
        case NodeKind::Wc3CornEmitter:
            v.field("wc3Corn", VariantAs<Wc3CornEmitterPayload>(payload));
            break;
        // v8, the same way.
        case NodeKind::M2ParticleEmitter:
            v.field("m2Particle", VariantAs<M2ParticleEmitterPayload>(payload));
            break;
        // v14, the same way.
        case NodeKind::ForceField:
            v.field("forceField", VariantAs<ForceFieldPayload>(payload));
            break;
        case NodeKind::VertexWarp:
            v.field("vertexWarp", VariantAs<VertexWarpPayload>(payload));
            break;
        // v18, the same way.
        case NodeKind::Wc3FaceFx:
            v.field("wc3FaceFx", VariantAs<Wc3FaceFxPayload>(payload));
            break;
        // v22, the same way.
        case NodeKind::Projector:
            v.field("projector", VariantAs<ProjectorPayload>(payload));
            break;
        // v29, the same way.
        case NodeKind::M2RibbonEmitter:
            v.field("m2Ribbon", VariantAs<M2RibbonEmitterPayload>(payload));
            break;
        case NodeKind::Count:
            break;
        }

        v.field("native", native);
        // v6: the skin setup (EDIT_MODE_SKIN_DESIGN.md §13.4). A chunk written
        // before it has none, and an empty setup is exactly what "nobody has
        // skinned this model here yet" means.
        v.since(6).field("skin", skin);
        // v10: the rig record (EDIT_MODE_AUTO_IK_DESIGN.md §3.3), the same way:
        // an empty record is what "nobody has detected this rig" means, and the
        // editor detects one on entry.
        v.since(10).field("rig", rig);
        // v16: the profile mask, the same way: an older chunk reads every bit.
        v.since(16).field("profiles", profiles);
        // v20: the display record, the same way: an older chunk reads one
        // never set, which the editor fills on entry.
        v.since(20).field("display", display);
        // v22: StarCraft II's billboard, absent on an older chunk.
        v.since(22).inlineList("sc2Billboards", sc2Billboards);
        v.since(22).optional("sc2ShadowBox", sc2ShadowBox);
        // v28: the node's group, none on an older chunk.
        v.since(28).field("group", group);

        if constexpr (V::kReading) {
            if (auto* bone = std::get_if<BonePayload>(&payload)) {
                migrateBoneGate(*bone);
            } else if (auto* event = std::get_if<EventPayload>(&payload)) {
                migrateEventName(*event);
            }
        }
    }

private:
    /// A `NODE` written before v19 said what its event does in its name alone.
    /// Reading the name is the same event, so a newer chunk that left the
    /// category unsaid is read the same way.
    void migrateEventName(EventPayload& event) {
        // A StarCraft II event's name is its own.
        if (event.category != EventCategory::None || !event.sc2Event.empty()) {
            return;
        }
        EventName read = ParseEventObjectName(name);
        event.category = read.category;
        event.code = std::move(read.code);
    }

    /// A `NODE` written before v5 carried the MDX link as the file's two raw
    /// indices in `native`. The geoset-animation table they index is not in the
    /// document, so this trusts `geosetId` — right for every shipped bone but
    /// the 44 whose `geosetId` names another geoset than their record does.
    /// Best effort, then; a fresh import resolves the link exactly.
    void migrateBoneGate(BonePayload& bone) {
        const auto* geoset = native.find("geosetId");
        const auto* record = native.find("geosetAnimationId");
        if (bone.gateMesh != kInvalidIndex || geoset == nullptr || record == nullptr) {
            return;
        }
        constexpr i64 kNone = 0xFFFFFFFF; // mdx::Bone::MULTIPLE_GEOSETS
        const bool gated = geoset->value != kNone && record->value != kNone;
        if (gated) {
            bone.gateMesh = static_cast<u32>(geoset->value);
        }
        // What v5 keeps: `geosetId` only where the export would not write it
        // back by itself, which for a bone with no gate is a non-sentinel one.
        const bool keepGeoset = !gated && geoset->value != kNone;
        std::erase_if(native.entries, [&](const NativeBag::Entry& entry) {
            return entry.name == "geosetAnimationId" || (entry.name == "geosetId" && !keepGeoset);
        });
    }
};

/// The name Warcraft III reads @p node's event from. The node's own where it
/// already spells that event, so an imported object keeps its fourth letter;
/// else the category's three letters, an `x` and the code. The node's name
/// as it stands for an event of no category, or a node that is not one.
std::string EventObjectName(const Node& node);

} // namespace wem
} // namespace models
} // namespace whiteout
