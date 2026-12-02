// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file state_machine.h
 * @brief A Diablo II Resurrected animation state machine (`"type":
 *        "AnimationStateMachine"`): what a unit plays.
 *
 * `clips` name an animation and a path `<folder>/<clip>.animation`. No such file
 * ships: the path means the clip of that name in `<folder>/combined.animations`.
 * A state binds clip names per weapon class (`hth`, `1hs`, ...).
 */

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>

namespace whiteout::models::d2r {

struct StateMachineClip {
    std::string name;
    std::string path;      ///< As written: `<folder>/<clip>.animation`.
    std::string folder;    ///< `<folder>`, without the trailing slash.
    std::string animation; ///< The clip's name in the folder's `combined.animations`.
    std::string timeline;  ///< `timeline` as written (`<folder>/<name>.json`); usually absent.

    /// `<folder>/combined.animations`.
    std::string animationsPath() const;
    /// `<folder>/combined.timelines`.
    std::string timelinesPath() const;
    /// Its timeline's name there: @ref timeline's stem, else @ref animation.
    std::string timelineName() const;
};

struct AnimationState {
    std::string name; ///< `_name`: `Neutral`, `Walk`, `Attack1`, ...
    /// `name`: `State_Neutral`, `AnimationState003`. The Barbarian's player modes
    /// leave `_name` empty and are named only here (`PMODE_NEUTRAL`).
    std::string entryName;
    i32 stateId = 0;
    i32 modeId = 0;
    i32 loopCount = 0; ///< 0 loops; 1 plays once.
    std::map<std::string, std::vector<std::string>> bindings; ///< Weapon class -> clip names.

    /// The clips bound for a weapon class; empty when the class has none.
    const std::vector<std::string>* clipsFor(std::string_view weaponClass) const;
};

struct StateTransition {
    i32 from = 0; ///< A state id.
    i32 to = 0;
    f32 crossfadeSeconds = 0.0f;
};

struct StateMachine {
    std::string name;
    std::string unitType; ///< `UNIT_MONSTER`, `UNIT_PLAYER`, ...
    std::vector<StateMachineClip> clips;
    std::vector<AnimationState> states;
    std::vector<StateTransition> transitions;

    const StateMachineClip* clip(std::string_view name) const;
    const AnimationState* state(std::string_view name) const;
    const AnimationState* stateById(i32 stateId) const;
    /// The crossfade from one state to another, when the file gives one.
    std::optional<f32> crossfade(i32 fromStateId, i32 toStateId) const;
    /// The distinct `combined.animations` paths the clips live in, in first-seen order.
    std::vector<std::string> animationsPaths() const;
};

/// The weapon classes, in the classic order.
inline constexpr const char* kWeaponClasses[] = {"hth", "1hs", "1ht", "1js", "1jt", "1ss", "1st",
                                                 "2hs", "2ht", "bow", "xbw", "stf", "ht1", "ht2"};

} // namespace whiteout::models::d2r
