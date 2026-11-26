// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file switches.h
 * @brief Which bodies the simulation owns at a moment of a clip, by one rule
 *        (EDIT_MODE_PHYSICS_BAKE_DESIGN.md §4.5), and the clip facts a bake
 *        reads around it: whether a clip loops, and what plays before and
 *        after it (§7).
 *
 * A rig's *Starts* says whether it runs in a clip; a body's State applies
 * while it runs. On top of that sit StarCraft II's switches: a body's
 * `PhysicsDynamic` keys, its *Inherit*, and a rig's `PhysicsRagdoll` ("ragdoll
 * now"), each keyed per clip. A document with no keys plays as it always did.
 * In a StarCraft II or Heroes document a body no rig holds switches as the
 * game switches it, in every scope: by its key where a clip keys it, else by
 * whether it `simulates`, whatever its creation type but Static. Over those
 * sits the game's model-wide *simulate*: from a clip's `Evt_Simulate` key on,
 * and throughout a death model (`IsDeathModel`), every body but an exempt one
 * is on -- and from the start where a caller says the model simulates, as the
 * editor's Test does for *The whole model*, the one scope that sets it.
 *
 * The driver, the timeline, the `.m3` export and Problems all read the rule
 * here, so none of them can disagree about a body.
 */

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>

#include "../document.h"
#include "switch_rule.h"

namespace whiteout {
namespace models {
namespace wem {

/// Why a body is in the state it is: what the timeline and the Edit tab say.
enum class SwitchWhy : u8 {
    Still,     ///< Static, held by no running rig, or its clip is baked.
    Rest,      ///< Its State, while its ragdoll runs; no key.
    Keyed,     ///< This clip's own switch key.
    Dropped,   ///< Its ragdoll's *Ragdoll now* key.
    Death,     ///< An *On death* ragdoll in a clip named Death, or any body of a StarCraft II death model.
    Carried,   ///< A drop, a corpse's clip's own key or `Evt_Simulate`, carried from the clip this one comes from.
    Inherited, ///< Its nearest bodied ancestor's state.
    Exempt,    ///< Its ragdoll or its model is dropped, and it ignores the drop.
    Simulate,  ///< The clip's `Evt_Simulate` key: StarCraft II drops the whole model.
};

/// One body's state at one step.
struct BodySwitch {
    /// The simulation owns the body: it moves by physics, or is being handed
    /// back to its animation.
    bool active = false;
    /// 1 while it simulates freely; below 1 it is handed back (§4.4).
    f32 blend = 1.0f;
    SwitchWhy why = SwitchWhy::Still;

    bool dynamic() const {
        return active && blend >= 1.0f;
    }
    bool returning() const {
        return active && blend < 1.0f;
    }
};

/// Who asks (§4.5).
enum class SwitchScope : u8 {
    /// Animations, Game preview and the exports: a baked clip is its keys.
    Clip,
    /// Simulate and the baker: a baked clip runs from its source.
    Simulate,
    /// The Physics workspace's Test: every rig but a *Never* one runs, and so
    /// do the bodies no rig holds. A baked clip is its keys.
    Test,
};

/// @p record's @p channel on @p model, or `kInvalidIndex` when it has none.
u32 FindPhysicsChannel(const Model& model, u32 record, Channel channel);

/**
 * @brief One clip's switches, read at any moment of it (§4.5).
 *
 * What a clip keys and defaults to is found once; `read` then answers per
 * step. A cursor over the document: it must not outlive it or an edit.
 */
class SwitchReader {
public:
    /// @p clip is a document clip index, or `kInvalidIndex` for no clip: the
    /// model at rest, which keys nothing. @p chained: the clip runs in a
    /// set-up clip's lead-in, so it carries a drop even with no settings of its
    /// own (§4.3). @p modelSimulating: in a StarCraft II or Heroes document,
    /// the model-wide simulate is on from 0 s, `SwitchWhy::Simulate`, as after
    /// the game's own call; elsewhere it changes nothing.
    SwitchReader(const Document& document, u32 model, u32 clip, SwitchScope scope, bool chained = false,
                 bool modelSimulating = false);

    /// Every body's state at @p seconds of the clip, in body order. An
    /// *Inherit* body whose ancestor comes after it in that order reads the
    /// ancestor's state in @p previous, the last step's, as StarCraft II does;
    /// with none, the ancestor reads inactive.
    void read(f32 seconds, std::span<const BodySwitch> previous, std::vector<BodySwitch>& out) const;

    /// Whether @p rig (an index into the model's rigs) is dropped at
    /// @p seconds, and why: its key, the *On death* default or a carried drop.
    bool dropped(u32 rig, f32 seconds, SwitchWhy* why = nullptr) const;

    /// @p rig's `PhysicsBlend` at @p seconds; 1 where the clip does not key it.
    f32 rigBlend(u32 rig, f32 seconds) const;

    /// Whether the clip keys @p body's own switch (an index into the bodies).
    bool keysBody(u32 body) const;
    /// Whether the clip keys @p rig's *Ragdoll now*.
    bool keysRig(u32 rig) const;

    /// Whether @p body could move in some clip: a member of a rig that is not
    /// *Never*, or a body no rig holds that some clip keys (§6) or, in a
    /// StarCraft document, that is not Static.
    bool movable(u32 body) const;

    /// Whether @p cloth (an index into the cloths) draws at @p seconds: its
    /// `ClothActive` key, else its `active` (EDIT_MODE_PHYSICS_CLOTH_DESIGN.md
    /// §9.4). In a baked clip it never does: the keys carry it.
    bool clothActive(u32 cloth, f32 seconds) const;
    /// Whether the clip keys @p cloth's *Active*.
    bool keysCloth(u32 cloth) const;

private:
    struct Body {
        bool still = false;   ///< Static, or held only by *Never* rigs.
        bool rest = false;    ///< Its own state where nothing keys it.
        bool carried = false; ///< A corpse's clip: on, as the clip it continues ends by the body's key.
        bool exempt = false;
        bool inherit = false;
        u32 ancestor = kInvalidIndex; ///< The nearest bodied ancestor, by index.
        std::vector<u32> rigs;         ///< The rigs holding it, in rig order.
        const SubTrack* dynamic = nullptr;
        const SubTrack* blend = nullptr;
        bool movable = false;
    };
    struct ClothRow {
        bool rest = false;
        const SubTrack* active = nullptr;
    };
    struct Rig {
        bool never = false;
        bool fallback = false; ///< Dropped where the clip does not key it.
        SwitchWhy fallbackWhy = SwitchWhy::Rest;
        const SubTrack* ragdoll = nullptr;
        const SubTrack* blend = nullptr;
    };

    f32 sample(const SubTrack* track, f32 seconds, f32 fallback, bool held) const;

    const Document* document_ = nullptr;
    const Clip* clip_ = nullptr;
    bool baked_ = false;
    /// When the model-wide simulate turns on, seconds; negative for never.
    f32 simulateAt_ = -1.0f;
    SwitchWhy simulateWhy_ = SwitchWhy::Simulate;
    std::vector<Body> bodies_;
    std::vector<Rig> rigs_;
    std::vector<ClothRow> cloths_;
};

/// Every body's state at @p seconds of @p clip, as a `SwitchReader` answers:
/// for a caller that asks once.
void PhysicsSwitches(const Document& document, u32 model, u32 clip, f32 seconds, SwitchScope scope,
                     std::span<const BodySwitch> previous, std::vector<BodySwitch>& out,
                     bool modelSimulating = false);

// ----------------------------------------------------------------------------
// The clips around a bake (§7)
// ----------------------------------------------------------------------------

/// A sequence's name without its comment (after a '-') or its trailing variant
/// number: "Stand - 2" and "Stand 2" are "Stand".
std::string BaseSequenceName(std::string_view name);

/// "Decay", or "Decay" and then a space: a corpse's clip, which continues a
/// death (§4.3).
bool IsDecayClipName(std::string_view name);

/// A Decay, a hero's "Dissipate" or a "Dead": the clips that continue a death
/// (§4.3).
bool IsCorpseClipName(std::string_view name);

/// Whether every clip of @p model is a death or continues one, and it has one:
/// a StarCraft II death model (`*_deathragdoll.m3`, a lone Death), which the
/// game spawns as its unit dies with every body dropped. Global loops aside.
bool IsDeathModel(const Document& document, u32 model);

/// @p clip's earliest `Evt_Simulate` key, seconds, or negative for none: the
/// moment StarCraft II simulates every body of the model but the exempt.
f32 SimulateKeyTime(const Clip& clip);

/// Whether the games play a clip of @p name once, whatever its loop flag says
/// (§7.1): Attack, Spell but Spell Channel, Death, Decay, Birth, Dissipate,
/// Morph and Stand Hit, by the base name's first words. CamelCase splits into
/// words, so World of Warcraft's `AttackUnarmed` is an Attack.
bool PlaysOnce(std::string_view name);

/// Whether @p clip's bake runs it as a loop: as set, or from its flag and its
/// name (a Diablo III clip's by any of its words: `Zombie_attack_01`). A
/// corpse's clip never, by default: it runs on from its death.
bool BakeLoops(const Clip& clip);

/// What runs before a clip's frame 0, resolved: the clip itself (a loop),
/// its first frame held, or another clip.
struct BakeLeadIn {
    BakeFrom kind = BakeFrom::FirstFrame; ///< `Itself`, `FirstFrame` or `Clip`.
    u32 clip = kInvalidIndex;             ///< `Clip`: the document clip.
};

/// @p clip's *Comes from* (§7.2). A loop comes from itself; a once-played
/// clip from Stand (the model's first looping clip whose base name is Stand),
/// else its first frame. Decay Flesh, a lone Decay, a Dissipate or a Dead comes
/// from the first death clip, and Decay Bone from Decay Flesh. A name the model
/// lacks is its first frame.
BakeLeadIn BakeComesFrom(const Document& document, u32 clip);

/// @p clip's *Goes to* (§7.4): for a once-played clip, Stand after an Attack,
/// a Spell, a Birth, a Morph or a Stand Hit, and nothing after a Death, a
/// Decay or a Dissipate. `kInvalidIndex` for nothing.
u32 BakeGoesTo(const Document& document, u32 clip);

/// The clips @p clip's lead-in runs, the earliest first: Decay Bone's is
/// Stand, Death, Decay Flesh. Empty for a loop or a first frame held. A chain
/// that comes back on itself stops before the repeat, and @p cycle says so.
std::vector<u32> BakeChain(const Document& document, u32 clip, bool* cycle = nullptr);

/// The document clip of @p model named @p name, or `kInvalidIndex`.
u32 FindClipNamed(const Document& document, u32 model, std::string_view name);

} // namespace wem
} // namespace models
} // namespace whiteout
