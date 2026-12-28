// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file animation.h
 * @brief An Overwatch clip (`006`): tracks by bone id, sampled in frames.
 */

#include <optional>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/ow/guid.h>
#include <whiteout/models/ow/ragdoll.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::ow {

struct ClipInfo {
    /// Its tracks are offsets, not poses: a turn in the bone's own frame, a
    /// translation to add and a scale to multiply by.
    bool additive = false;
    bool fullBody = false;
    u32 boneCount = 0;
    u32 frameCount = 0; ///< Keys run from 0 to this, inclusive.
    f32 framesPerSecond = 30.0f;
    f32 duration = 0.0f; ///< Seconds.
    Guid effect = 0;     ///< Type `08F`: what goes on while it plays; 0 for nothing.
};

/// What a clip's effect has one of the entity's children do.
struct ChildCommand {
    /// The only action understood. The others are to do with hiding and moving.
    static constexpr u8 kPlay = 4;

    Guid clip = 0;
    Guid child = 0; ///< A ChildEntity::identifier.
    u8 action = 0;
    f32 start = 0.0f; ///< Seconds into the clip that has the effect.
};

/// What a clip's effect does that is understood; its sounds, lights and particles are
/// passed over.
struct ClipEffect {
    std::vector<ChildCommand> children;
    std::vector<RagdollCommand> ragdoll;
};

/// Keys in ascending frame order. No keys means the clip leaves that part of
/// the bone at rest.
template <typename T>
struct Keys {
    std::vector<u16> frames;
    std::vector<T> values;

    bool empty() const {
        return values.empty();
    }
};

/// Relative to the parent bone, as BoneTransform is.
struct Track {
    u32 boneId = 0;
    Keys<Vector3f> scale;
    Keys<Quaternion> rotation;
    Keys<Vector3f> translation;
};

struct Clip {
    ClipInfo info;
    std::vector<Track> tracks;
};

struct TrackSample {
    std::optional<Vector3f> scale;
    std::optional<Quaternion> rotation;
    std::optional<Vector3f> translation;
};

/// @p track at @p frame, held at its first and last key outside them.
TrackSample sample(const Track& track, f32 frame);

} // namespace whiteout::models::ow
