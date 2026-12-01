// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file animation.h
 * @brief A Diablo II Resurrected `combined.animations`: a folder's clips.
 *
 * The set keeps the decoded file; a clip's curves stay packed until the clip is
 * first sampled. Each clip has a track group `root` whose transform tracks drive
 * a unit skeleton by bone name.
 */

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/d2r/skeleton.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::d2r {

struct Clip {
    std::string name;
    f32 duration = 0.0f; ///< Seconds.
    f32 timeStep = 0.0f;
    f32 oversampling = 1.0f;
    i32 defaultLoopCount = 0;
    u32 flags = 0;
    bool hasBounds = false; ///< `bbAnimMin` / `bbAnimMax` in the clip's ExtendedData.
    Vector3f boundsMin{0.0f, 0.0f, 0.0f};
    Vector3f boundsMax{0.0f, 0.0f, 0.0f};
    std::vector<std::string> trackGroups;
    /// The `root` group's AccumulationFlags: bit 1 extracted, bit 4 variable delta.
    /// D2R.exe's control builder takes mode 1 from bit 1, else mode 2 from bit 4, and
    /// in mode 2 holds the skeleton's first bone in place (every shipped clip has 6).
    u32 rootAccumulation = 0;
};

class AnimationData;

class AnimationSet {
public:
    AnimationSet();
    explicit AnimationSet(std::shared_ptr<AnimationData> data);
    ~AnimationSet();
    AnimationSet(const AnimationSet&);
    AnimationSet& operator=(const AnimationSet&);
    AnimationSet(AnimationSet&&) noexcept;
    AnimationSet& operator=(AnimationSet&&) noexcept;

    const std::vector<Clip>& clips() const;
    /// A clip by name: exact first, then ignoring ASCII case.
    std::optional<u32> find(std::string_view name) const;

    /// The bone names the clip's `root` group has transform tracks for.
    std::vector<std::string> boneTracks(u32 clip) const;

    /// Which track drives each bone: an index into boneTracks(clip), or -1.
    std::vector<i32> bind(u32 clip, std::span<const std::string> boneNames) const;

    /// Samples the clip at `seconds` (clamped to the clip) into `pose`, one entry per
    /// `binding` entry, as D2R.exe samples a track. `looping` is what an endlessly
    /// looping state passes: curves wrap around the clip's ends instead of holding.
    /// A bone with no track keeps what `pose` holds.
    void sample(u32 clip, f32 seconds, bool looping, std::span<const i32> binding,
                std::span<BoneTransform> pose) const;

    /// Decodes every curve of a clip now (normally done on first sample).
    /// Returns false, with `error` set, if a curve uses a format D2R does not define.
    bool prepare(u32 clip, std::string* error = nullptr) const;

private:
    std::shared_ptr<AnimationData> data_;
};

} // namespace whiteout::models::d2r
