// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file channel.h
 * @brief The animatable-property table (WEM v3, design §10.8, §10.8.1).
 *
 * A channel is a *declaration*: this model can animate this property of this
 * thing, its values are of this type, and this is what it rests at. The motion
 * lives in a sub-track (`clip.h`) that names the channel **by id**.
 *
 * The indirection is M3's, and it is here for the three things only an id-keyed
 * table gives:
 *
 * - **External animation merges.** Nothing in a `.m3` names its `.m3a`; the join
 *   is the animId. A merge therefore *adds containers referencing channels that
 *   already exist* — no name matching and no target re-resolution.
 * - **Layering needs a per-channel rest value.** An opaque container with no
 *   sub-track for a channel contributes `initValue` at full weight, which is
 *   unstatable if the rest value lives on a track: it is precisely the value the
 *   absent track does not have.
 * - **Node removal stays one sweep.** `target.node` is a §10.6 referencer, so
 *   removing a node invalidates its channels and thereby every sub-track that
 *   joined on them — one indirection to fix instead of a walk over every
 *   container of every clip.
 *
 * ### The target is four shapes, not two
 *
 * Revision 9 of the design wrote `TrackTarget` with two kinds and folded the
 * channel into the material tuple. Two things the converters found:
 *
 * - **The material case is two kinds.** Splitting it is what makes `sub`
 *   unambiguous — an ordinal that §7.5's `RemoveLayer` rewrites, or an id that
 *   `RemoveFeature` invalidates and nothing ever renumbers — and the two
 *   removals need to tell those apart to do their jobs.
 * - **A section is a target.** WC3's `GeosetAnimation` keys alpha and colour on
 *   a *geoset*, not on a node and not on a material: two geosets can share a
 *   material and be hidden separately, which is how nearly every unit model
 *   sheathes a weapon. Folding it onto the material would tint the other geoset
 *   too, and dropping it would lose the most-used WC3 animation after bone TRS.
 *
 * The channel is one field on the target for all four kinds, because "which
 * property" is the same question whoever owns it.
 */

#include <string>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/compatibility.h>
#include <whiteout/models/wem/geometry/attributes.h>
#include <whiteout/models/wem/materials/features.h>
#include <whiteout/models/wem/nodes/node.h>
#include <whiteout/models/wem/profile.h>

namespace whiteout {
namespace models {
namespace wem {

// ============================================================================
// Channel
// ============================================================================

/**
 * @brief Which property, in the vocabulary all four formats share.
 *
 * Closed on purpose. A source property with no entry here is **dropped with an
 * `AnimTrackDropped` diagnostic**, not smuggled through under a free-text name:
 * a consumer that cannot enumerate what it might be handed cannot implement the
 * table, and M3 alone would contribute hundreds of AnimRefs on structures WEM
 * does not store at all (§18).
 *
 * `EmitterProperty` is the one entry whose meaning the target's node picks: an
 * emitter system's own properties (§10.9) are shared by no other format, so
 * rather than a hundred entries here they are one, with `TrackTarget::sub`
 * naming the property in that kind's closed enum — still enumerable, through
 * `FindEmitterProperty`.
 */
enum class Channel : u8 {
    Translation, ///< F32x3. MDX KGTR, M2 `Bone::translation`, M3 BONE, D3 `TranslationCurve`.
    Rotation,    ///< Quat. Slerp by default; the source's interpolation still decides.
    Scale,       ///< F32x3, or F32 where the source ships one float (D3 `ScaleCurve`).

    Visibility, ///< F32 or Bool. MDX KATV/KLAV/KRVS, M2 attachment/light visibility,
                ///< M3's SDFG-keyed dynamic state (§10.8.2).
    Color,      ///< F32x3. A light's colour, a geoset animation's tint, a fresnel colour.
    Alpha,      ///< F32. MDX KMTA/KGAO, M2 texture weights, M3 layer alpha.

    Intensity,        ///< F32. Light.
    AttenuationStart, ///< F32. MDX KLAS, M2 `attenuationStart`.
    AttenuationEnd,   ///< F32. MDX KLAE, M2 `attenuationEnd`.

    UvTranslate, ///< F32x3 (MDX/M2 key three components even for a 2D transform).
    UvRotate,    ///< Quat on MDX/M2, F32 where the source keys an angle.
    UvScale,     ///< F32x3.

    Weight,       ///< F32. A blend factor with no better name: MDX's fresnel team-colour
                  ///< amount, M3's layer blend weights.
    TextureIndex, ///< U32. MDX KMTF's flipbook frame and KRTX's ribbon slot.
    Emissive,     ///< F32. MDX KMTE.

    /// A node system's own property -- an emitter system's (§10.9), a force
    /// field's or a vertex warp's; `sub` says which. The type is the
    /// property's, not this entry's.
    EmitterProperty,

    // A Warcraft III 3.0 light's shadow range and distance falloff
    // (`LightPayload`). Only MDX keys them, but they are a light's properties
    // and not a system's, so they sit beside `AttenuationStart`/`End` rather
    // than behind a `sub`.
    ShadowCastingStart, ///< F32. MDX KLSS (v1300).
    ShadowCastingEnd,   ///< F32. MDX KLSE (v1300).
    QuadraticFalloff,   ///< F32. MDX KLQF (v1600).
    LinearFalloff,      ///< F32. MDX KLLF (v1600).
    Damping,            ///< F32. MDX KLDA (v1600).

    /// F32. A pose stage's weight, on its first driven node with `sub` the
    /// stage's id (WEM_ANIMATION_RUNTIME_DESIGN.md §5.1). The editor's own:
    /// every exporter skips it, and an export's bake consumes it.
    StageWeight,
    /// F32. A constraint source's weight, on the stage's driven node with
    /// `sub` `StageSub(stage, source)`. The editor's own, as `StageWeight` is.
    StageSourceWeight,
    /// F32. A Link source's share of the carry (`LinkShares`), held from key
    /// to key as a visibility is; placed as `StageSourceWeight` is.
    StageSourceEnabled,

    // A Warcraft III 3.0 camera's depth of field (`CameraPayload`). The game
    // blurs by (1/focus - 1/depth) * focalLength^2 / fStop / 2, and only while
    // all three are keyed in the playing window.
    FocusDistance, ///< F32. MDX IDUF, in scene units; 0 turns depth of field off.
    FocalLength,   ///< F32. MDX ELAF, in millimetres.
    FStop,         ///< F32. MDX PTSF.

    // A camera's aim, kept apart from `Translation` because every consumer of
    // that one moves the node: these move only what the camera looks at.
    Target, ///< F32x3. An offset from `CameraPayload::target`: MDX KTTR, M2 `targetPositions`.
    Roll,   ///< F32. Radians about the line of sight: MDX KCRL, M2 `roll`.

    // The physics switches (WEM_PHYSICS_DESIGN.md §3.6, §3.7), on a
    // `TrackTarget::Kind::Physics` target naming the record. Flags: 0 or 1,
    // held from key to key as a visibility is.
    PhysicsDynamic, ///< F32. Whether a body simulates now; M3 `PHRB.dynamicState`.
    ClothActive,    ///< F32. Whether a cloth writes back; M3 `PHCL.active`.
    /// F32, held. A rig's "ragdoll now": every member simulates while it is 1,
    /// but those exempt from it (EDIT_MODE_PHYSICS_BAKE_DESIGN.md §4.3). The
    /// editor's own; the `.m3` export folds it into the members' switches.
    PhysicsRagdoll,
    /// F32 0..1, linear, on a rig or a body. Below 1 a simulated body is
    /// handed back to its animation (§4.4). The editor's own.
    PhysicsBlend,

    /// F32x3 and Quat: a *Full detail* cloth's driver, one free particle's
    /// frame relative to the cloth's holder (EDIT_MODE_PHYSICS_CLOTH_DESIGN.md
    /// §10.3), with `sub` `ClothDriverSub(cloth, driver)`. The editor's own: an
    /// export makes bones of them (`ExpandClothToBones`), and no writer keys
    /// them.
    ClothDriverTranslation,
    ClothDriverRotation,

    // A Warcraft III HD layer's five texture slots past its colour map, each a
    // flipbook of its own as `TextureIndex` is the colour map's: MDX KMTF on a
    // sub-texture (v1100). U32, a document texture. Only MDX keys them, and
    // `LayerTextureChannel` / `LayerTextureSlot` say which slot each is.
    NormalTextureIndex,      ///< U32. Sub-texture 1, the normal map.
    OrmTextureIndex,         ///< U32. Sub-texture 2, occlusion-roughness-metalness.
    EmissiveTextureIndex,    ///< U32. Sub-texture 3.
    TeamColorTextureIndex,   ///< U32. Sub-texture 4, the team colour's.
    EnvironmentTextureIndex, ///< U32. Sub-texture 5, the reflection.

    // The Workshop's soft bodies (EDIT_MODE_SOFTBODY_DESIGN.md §13), on a
    // `Physics` target. The editor's own: a bake writes the lumps' tracks, an
    // export makes bones of them (`ExpandSoftToBones`), and no writer keys
    // any of the four.
    SoftAmount, ///< F32, linear. An effect's level or progress in a clip: its spans. `sub` is `SoftSub(body, effect)`.
    // A lump's departure from its family's bone, with `sub` `SoftSub(body, lump + 1)`.
    SoftLumpTranslation, ///< F32x3. Along the model's axes at the bind.
    SoftLumpRotation,    ///< Quat. About the lump's pivot.
    SoftLumpScale,       ///< F32x3. About the lump's pivot, along the model's axes at the bind.

    // A StarCraft II layer's other refs and its material's (EDIT_MODE_SC2_PROFILE_PLAN.md
    // S4.3), on a `MaterialLayer` target. Only the `.m3` import declares them,
    // where the file keys them, and only its export writes them.
    ColorAdd,           ///< F32. LAYR `rgbAdd`.
    UvWTranslate,       ///< F32. LAYR `wOffset`: a volume texture's third coordinate.
    UvWScale,           ///< F32. LAYR `wTiling`.
    TriplanarTranslate, ///< F32x3. LAYR `triplanarOffset`, as the file has it.
    TriplanarScale,     ///< F32x3. LAYR `triplanarScale`, as the file has it.
    ParallaxHeight,     ///< F32. `MAT_` `parallaxHeight`, `sub` `kWholeMaterial`.
    MotionBlur,         ///< F32. `MAT_` `motionBlurAmount`, `sub` `kWholeMaterial`.
    SectionWeight,      ///< F32. A composite's `CMS_` `mapMultiplier`, `sub` the section.

    // A StarCraft II camera's lens, on its node: the `CAM_` refs the game
    // samples every frame (SC2 4.8 `CModelCamera`), named as its cutscene
    // editor names them. Only the `.m3` import declares them, where the file
    // keys them, and only its export writes them. The rests are the payload's
    // fov and clips and its `sc2` record's fields.
    FieldOfView,      ///< F32. Radians, vertical or horizontal as `useVerticalFOV` says.
    NearClip,         ///< F32.
    FarClip,          ///< F32.
    ShadowClip,       ///< F32. `shadowClipDistance`: how far shadows are drawn.
    FocalDepth,       ///< F32. `focusDistance`: the distance in focus.
    FalloffStart,     ///< F32. `farFocusRange`: past the focus, where the blur starts.
    FalloffEnd,       ///< F32. `nearFocusRange`: past the focus, where it is whole.
    FalloffStartNear, ///< F32. `nearFalloffStart`: the same, short of the focus.
    FalloffEndNear,   ///< F32. `nearFalloffEnd`.
    DepthOfField,     ///< F32. `dofAmount`: how strong the blur is; 0 is none.
    BokehFStop,       ///< F32. `bokehFStop` (v5).
    BokehMaxCoC,      ///< F32. `bokehMaxCoCDiameter` (v5).

    // The refs of a StarCraft II material that is not a standard one, on a
    // `MaterialLayer` target with `sub` `kWholeMaterial`; its layers' refs are
    // the standard ones', by ordinal. Declared and written as S4.3's are.
    DisplacementStrength, ///< F32. `DIS_` `strength`, `REF_` `displacementStrength`.
    ReflectionStrength,   ///< F32. `REF_` `reflectionStrength`.
    ReflectionOffset,     ///< F32. `REF_` `reflectionOffset`.
    BlurAngle,            ///< F32. `REF_` `blurAngle`.
    BlurDistance,         ///< F32. `REF_` `blurDistanceMax`.
    VolumeDensity,        ///< F32. `VOL_` and `VON_` `density`.
    VolumeNearPlane,      ///< F32. `VON_` `nearPlane`.
    VolumeFalloff,        ///< F32. `VON_` `falloff`.
    NoiseScroll,          ///< F32x3. `VON_` `scrollRate`.
    NoiseTranslate,       ///< F32x3. `VON_` `position`.
    NoiseRotate,          ///< F32x3. `VON_` `rotation`, as the file has it.
    NoiseScale,           ///< F32x3. `VON_` `scale`.
    FlareHdrScale,        ///< F32. `LFLR` `hdrScale`.
    FlareColor,           ///< F32x4. `LFLR` `color`, as a layer's colour is.
    FlareIntensity,       ///< F32. `LFLR` `intensity` (v3).
    FlareSize,            ///< F32. `LFLR` `size`.

    // The rest of a StarCraft II material's refs, declared and written as
    // S4.3's are: a video layer's two switches, by ordinal, and a standard
    // material's normal-blend factors, `sub` the factor (0-3 the first mask's
    // red to alpha, 4-7 the second's).
    VideoPlay,         ///< U32. LAYR `aviPlay`, in SDU3 as the Art Tools key it.
    VideoRestart,      ///< F32, held. LAYR `aviRestart`, a flag in SDFG.
    NormalBlendFactor, ///< F32. `MAT_` `normalBlendFactors[sub]`.

    Count
};

/// How many texture slots a Warcraft III HD layer has (`native::MdxSlotType`).
inline constexpr u32 kLayerTextureSlots = 6;

/// The flipbook channel of a layer's texture slot @p slot, by position:
/// `TextureIndex` for 0, the colour map, and `Count` for a slot no layer has.
constexpr Channel LayerTextureChannel(u32 slot) {
    if (slot == 0) {
        return Channel::TextureIndex;
    }
    return slot < kLayerTextureSlots
               ? static_cast<Channel>(static_cast<u32>(Channel::NormalTextureIndex) + slot - 1)
               : Channel::Count;
}

/// The texture slot @p channel flipbooks on a `MaterialLayer` target, or
/// `kInvalidIndex` for any other channel. A node's `TextureIndex` is a
/// ribbon's cell, which is the target's to tell apart.
constexpr u32 LayerTextureSlot(Channel channel) {
    if (channel == Channel::TextureIndex) {
        return 0;
    }
    return channel >= Channel::NormalTextureIndex && channel <= Channel::EnvironmentTextureIndex
               ? static_cast<u32>(channel) - static_cast<u32>(Channel::NormalTextureIndex) + 1
               : kInvalidIndex;
}

/// A cloth driver channel's `sub`: the cloth's id, and the driver's index in
/// the high 16 bits, packed as `EmitterPropertySub` packs.
constexpr u32 ClothDriverSub(u32 cloth, u32 driver) {
    return (cloth & 0xFFFFu) | (driver << 16);
}
constexpr u32 ClothOfDriverSub(u32 sub) {
    return sub & 0xFFFFu;
}
constexpr u32 DriverOfSub(u32 sub) {
    return sub >> 16;
}

/// A soft body channel's `sub`: the body's id, and above it the effect's id
/// (`SoftAmount`) or the lump's index + 1 (the lump channels), packed as
/// `ClothDriverSub` packs.
constexpr u32 SoftSub(u32 body, u32 index) {
    return (body & 0xFFFFu) | (index << 16);
}
constexpr u32 SoftBodyOfSub(u32 sub) {
    return sub & 0xFFFFu;
}
constexpr u32 SoftIndexOfSub(u32 sub) {
    return sub >> 16;
}

/// One of the four soft body channels.
constexpr bool IsSoftChannel(Channel channel) {
    return channel == Channel::SoftAmount || channel == Channel::SoftLumpTranslation ||
           channel == Channel::SoftLumpRotation || channel == Channel::SoftLumpScale;
}

const char* ToString(Channel channel);

/**
 * @brief What one `EmitterProperty` channel keys (§10.9).
 *
 * The table behind it is the closed vocabulary `Channel` promises: per emitter
 * kind, one row per enumerator of that kind's property enum (`nodes/emitters.h`).
 */
struct EmitterPropertyDesc {
    const char* name = ""; ///< The payload field it rests in — stable.
    geom::AttrType type = geom::AttrType::F32; ///< The channel's `valueType`.
    bool perElement = false; ///< Keyed per element of a list: `EmitterElementOf(sub)`.
    bool length = false;     ///< A distance, speed or acceleration — `RescaleDocument` scales it.
};

/// The property `sub` names on a node of @p kind, or null when @p kind has none
/// by that number. A per-element property answers for any element; whether the
/// element exists is the payload's question.
const EmitterPropertyDesc* FindEmitterProperty(NodeKind kind, u32 sub);

/// How many properties @p kind declares; 0 for a kind that is not an emitter
/// system.
u32 EmitterPropertyCount(NodeKind kind);

/// The type a channel's values take when the source does not force another —
/// what an importer starts from and a consumer can assume nothing beyond.
/// `SubTrack` reads its element size from `AnimChannel::valueType`, never from
/// here, because a source that keys a single float into `Scale` is legal.
geom::AttrType DefaultValueType(Channel channel);

// ============================================================================
// TrackTarget
// ============================================================================

/**
 * @brief Which material a channel drives, along the profile and look axes.
 *
 * A material *index* alone is ambiguous the moment a model carries several sets
 * (§6.3) and several looks (§8), so the reference is spelled the way `Resolve`
 * is: profile, slot, look. It is deliberately not the resolved index — a look
 * removal renumbers those, and a slot name does not.
 */
struct MaterialChannelRef {
    ProfileId profile = ProfileId::Generic;
    u32 slot = kInvalidIndex; ///< -> `Model::materialSlots`.
    u32 look = 0;             ///< -> the set's `LookTable`.

    template <class V>
    void reflect(V& v) {
        v.field("profile", profile);
        v.field("slot", slot);
        v.field("look", look);
    }
};

struct TrackTarget {
    enum class Kind : u8 {
        Node,            ///< `node` + `sub`.
        MaterialLayer,   ///< `material` + `sub` as a layer/stage/slot **ordinal** (§7.5),
                         ///< or `kWholeMaterial` for a track that multiplies all of
                         ///< them — a WoW `M2Color` is the case that needs it. Which
                         ///< of an HD layer's textures a flipbook steps is the
                         ///< channel's to say (`LayerTextureSlot`), not `sub`'s.
        MaterialFeature, ///< `material` + `sub` as a `MaterialFeature::id` (§7.2.5).
        Section,         ///< `mesh` + `sub` as the section within it (§5.5).
        Physics,         ///< `sub` as a `PhysicsSet` record id (WEM_PHYSICS_DESIGN.md §3.6).
        /// A stream an `.m3` record WEM keeps whole names by its id (a material
        /// layer's AnimRef, a light's range, a section's bounds): `sub` is its
        /// `STC_` slot. Nothing in WEM plays it; the `.m3` export writes it
        /// back under the same id, into the record that names it
        /// (EDIT_MODE_SC2_PROFILE_PLAN.md S1.5). Every other writer skips it.
        Native,
        Count
    };

    Kind kind = Kind::Node;
    u32 node = kInvalidNode;  ///< `Kind::Node`: -> `Model::nodes`.
    u32 mesh = kInvalidIndex; ///< `Kind::Section`: -> `Model::meshes`.
    MaterialChannelRef material;

    /// What `kind` says it is. For a node it separates same-named properties of
    /// one node — an `.m2` light keys an ambient colour beside its diffuse one —
    /// and is 0 for everything with only one.
    u32 sub = 0;

    Channel channel = Channel::Translation;

    template <class V>
    void reflect(V& v) {
        v.field("kind", kind);
        v.field("node", node);
        v.field("mesh", mesh);
        v.field("material", material);
        v.field("sub", sub);
        v.field("channel", channel);
    }
};

const char* ToString(TrackTarget::Kind kind);

/// Whether @p kind addresses a material — the test §7.5's removals make, and one
/// worth spelling once because both of them and `Validate` ask it.
constexpr bool IsMaterialTarget(TrackTarget::Kind kind) {
    return kind == TrackTarget::Kind::MaterialLayer || kind == TrackTarget::Kind::MaterialFeature;
}

/// Whether @p target's `sub` is a layer ordinal, which a layer's removal or a
/// re-derive renumbers: a `MaterialLayer` target's, but for the whole material
/// (`kWholeMaterial`), a composite's section (`SectionWeight`) and a normal
/// blend's factor (`NormalBlendFactor`).
constexpr bool NamesOrdinal(const TrackTarget& target) {
    return target.kind == TrackTarget::Kind::MaterialLayer && target.sub != kWholeMaterial &&
           target.channel != Channel::SectionWeight && target.channel != Channel::NormalBlendFactor;
}

// ============================================================================
// AnimChannel
// ============================================================================

/// Whether @p target is one of the physics switches.
constexpr bool IsPhysicsChannel(const TrackTarget& target) {
    return target.kind == TrackTarget::Kind::Physics;
}

/// Whether @p target is a pose stage's weight (`Channel::StageWeight`).
constexpr bool IsStageWeight(const TrackTarget& target) {
    return target.kind == TrackTarget::Kind::Node && target.channel == Channel::StageWeight;
}

/// Whether @p target is one of a pose stage's own channels, which no format
/// carries: its weight, a source's weight, a Link source's Enabled.
constexpr bool IsStageChannel(const TrackTarget& target) {
    return target.kind == TrackTarget::Kind::Node &&
           (target.channel == Channel::StageWeight || target.channel == Channel::StageSourceWeight ||
            target.channel == Channel::StageSourceEnabled);
}

/**
 * @brief One animatable property, declared once. M3's AnimRef, hoisted out of
 *        the owner structs into a per-model table.
 */
struct AnimChannel {
    /// The join key, stable for the model's life and **never reused**. M3's
    /// animId arrives here unchanged, which is what makes an `.m3a` merge a
    /// concatenation rather than a re-resolution; the other three importers
    /// allocate ids and the value is theirs to choose.
    u32 id = 0;

    TrackTarget target;
    geom::AttrType valueType = geom::AttrType::F32x3;

    /// One element of `valueType`, or empty. What an **opaque** container
    /// contributes for this channel when it holds no sub-track for it — the
    /// asymmetry M3's split-body playback is built on (§10.8.1). Empty means the
    /// source declared no rest value, not "zero".
    std::vector<u8> initValue;

    bool hasInitValue() const {
        return initValue.size() == geom::AttrTypeSize(valueType);
    }

    template <class V>
    void reflect(V& v) {
        v.field("id", id);
        v.field("target", target);
        v.field("valueType", valueType);
        v.field("initValue", initValue);
    }
};

/**
 * @brief The animatable properties of one model (§10.8).
 *
 * Empty is a normal state — a model with no animation carries no channels.
 */
struct AnimChannelTable {
    std::vector<AnimChannel> channels;

    bool empty() const {
        return channels.empty();
    }

    /// The channel with id @p id, or null. Linear: tables run to hundreds of
    /// entries on the heaviest `.m3` and importers build them in one pass, so an
    /// index would be a map to maintain for a search nobody runs in a loop.
    const AnimChannel* find(u32 id) const;
    AnimChannel* find(u32 id);

    /// The position of id @p id in `channels`, or `kInvalidIndex`.
    u32 indexOf(u32 id) const;

    /// Appends @p channel and returns its id. An id already in the table is a
    /// caller error — `Validate` reports the duplicate — so this does not check.
    u32 add(const AnimChannel& channel);

    /// An id no channel uses. Importers that do not inherit ids call this.
    u32 nextFreeId() const;

    template <class V>
    void reflect(V& v) {
        v.field("channels", channels);
    }
};

/**
 * @brief A named group of channels a clip can play on its own layer — the
 *        StarCraft II Art Tools' "track set", the source of split-body
 *        animation.
 *
 * Only the grouping lives here. Which clips play a set, and at what priority,
 * is each clip's `Clip::trackSets`; the containers themselves are made at
 * export (`LayeredContainers`), so a clip's edited tracks stay in one place.
 */
struct TrackSet {
    std::string name;
    std::vector<u32> channels; ///< `AnimChannel::id`s. A stale id is ignored, not an error.

    bool contains(u32 channel) const;

    template <class V>
    void reflect(V& v) {
        v.field("name", name);
        v.field("channels", channels);
    }
};

} // namespace wem
} // namespace models
} // namespace whiteout
