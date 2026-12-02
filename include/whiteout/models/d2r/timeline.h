// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file timeline.h
 * @brief A unit's animation events: `<folder>/combined.timelines`, one timeline
 *        a clip, keyed by name.
 *
 * A state machine clip's timeline is the one its item names (`timeline`,
 * `<folder>/<name>.json`), else its own file's: the stem keys the folder's
 * `combined.timelines` (StateMachineClip::timelineName). Only the effects a
 * timeline spawns are read; its sounds are left out.
 */

#include <string>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::d2r {

/// A `SpawnVFX` event.
struct TimelineVfx {
    f32 time = 0.0f;             ///< `eventTimestamp`: seconds into the clip.
    std::string file;            ///< `filename`: the `.particles`.
    std::string bone;            ///< `boneName`; empty: the unit's root.
    std::string orientationBone; ///< `orientationBoneName`; empty: @ref bone's.
    bool attachToEntity = false; ///< Follows the bone; else stays where it spawned.
    bool attachToDeadBody = false;
    bool hardKillOnTimeout = false;
    Vector3f translation{0.0f, 0.0f, 0.0f}; ///< `translationOffset`.
    Vector3f rotation{0.0f, 0.0f, 0.0f};    ///< `rotationOffset`, as written.
};

struct AnimationTimeline {
    std::string name;
    f32 duration = 0.0f; ///< Seconds.
    std::vector<TimelineVfx> vfx; ///< In the file's order.
};

struct AnimationTimelines {
    std::vector<AnimationTimeline> timelines;

    /// The timeline named @p name, ignoring case; null when there is none.
    const AnimationTimeline* find(std::string_view name) const;
};

} // namespace whiteout::models::d2r
