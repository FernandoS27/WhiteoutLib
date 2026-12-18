// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <algorithm>
#include <string>

#include <whiteout/models/wem/anim/clip.h>

namespace whiteout {
namespace models {
namespace wem {

namespace {

/// Thousandths of a unit per second; see @ref ClipMoveSpeed.
const std::string kMoveSpeedMilli = "moveSpeedMilli";
/// Thousandths; see @ref ClipRarity.
const std::string kRarityMilli = "rarityMilli";

} // namespace

const char* ToString(Interpolation interp) {
    switch (interp) {
    case Interpolation::Step:
        return "step";
    case Interpolation::Linear:
        return "linear";
    case Interpolation::Hermite:
        return "hermite";
    case Interpolation::Bezier:
        return "bezier";
    case Interpolation::Slerp:
        return "slerp";
    case Interpolation::Count:
        break;
    }
    return "invalid";
}

const SubTrack* SubTrackContainer::find(u32 channel) const {
    for (const SubTrack& track : subTracks) {
        if (track.channel == channel) {
            return &track;
        }
    }
    return nullptr;
}

f32 ClipMoveSpeed(const Clip& clip) {
    // Whole units, which is how a document written before this key holds it.
    const i64 whole = clip.native.value("m3MoveSpeed", clip.native.value("moveSpeed", 0));
    return Milli(clip.native, kMoveSpeedMilli, static_cast<f32>(whole));
}

void SetClipMoveSpeed(Clip& clip, f32 speed) {
    SetMilli(clip.native, kMoveSpeedMilli, speed);
}

f32 ClipRarity(const Clip& clip) {
    return Milli(clip.native, kRarityMilli, static_cast<f32>(clip.native.value("rarity", 0)));
}

void SetClipRarity(Clip& clip, f32 rarity) {
    SetMilli(clip.native, kRarityMilli, rarity);
}

u32 ClipBlendIn(const Clip& clip, u32 fallback) {
    const i64 ms = clip.native.value("blendTime", clip.native.value("blendTimeIn", fallback));
    return static_cast<u32>(std::max<i64>(ms, 0));
}

void SetClipBlendIn(Clip& clip, u32 ms) {
    clip.native.set("blendTime", ms);
    // An `.m2` sequence's own key, kept in step so its export writes the edit.
    if (clip.native.find("blendTimeIn") != nullptr) {
        clip.native.set("blendTimeIn", ms);
    }
}

u32 ClipBlendOut(const Clip& clip, u32 fallback) {
    return static_cast<u32>(std::max<i64>(clip.native.value("blendTimeOut", fallback), 0));
}

void SetClipBlendOut(Clip& clip, u32 ms) {
    clip.native.set("blendTimeOut", ms);
}

std::vector<SubTrackContainer> LayeredContainers(const Clip& clip, const std::vector<TrackSet>& sets,
                                                 std::size_t* remainder) {
    if (remainder != nullptr) {
        *remainder = 0;
    }
    if (clip.trackSets.empty() || clip.containers.empty()) {
        return clip.containers;
    }
    std::vector<ClipTrackSet> order;
    for (const ClipTrackSet& use : clip.trackSets) {
        if (use.set < sets.size()) {
            order.push_back(use);
        }
    }
    std::stable_sort(order.begin(), order.end(),
                     [](const ClipTrackSet& a, const ClipTrackSet& b) { return a.priority > b.priority; });

    std::vector<SubTrackContainer> out;
    SubTrackContainer rest = clip.containers.front();
    for (const ClipTrackSet& use : order) {
        const TrackSet& set = sets[use.set];
        SubTrackContainer layer;
        layer.name = set.name;
        layer.priority = use.priority;
        layer.concurrent = use.concurrent;
        std::vector<SubTrack> kept;
        for (SubTrack& track : rest.subTracks) {
            if (set.contains(track.channel)) {
                layer.subTracks.push_back(std::move(track));
            } else {
                kept.push_back(std::move(track));
            }
        }
        rest.subTracks = std::move(kept);
        if (!layer.subTracks.empty()) {
            out.push_back(std::move(layer));
        }
    }
    if (remainder != nullptr) {
        *remainder = out.size();
    }
    out.push_back(std::move(rest));
    out.insert(out.end(), clip.containers.begin() + 1, clip.containers.end());
    return out;
}

u32 AnimSet::find(u32 tagId) const {
    for (const AnimTag& entry : byTag) {
        if (entry.tagId == tagId) {
            return entry.clip;
        }
    }
    return kInvalidIndex;
}

i32 TrackSetFloor(const Clip& clip, const TrackSet& set) {
    if (clip.containers.empty()) {
        return 0;
    }
    i32 floor = clip.containers.front().priority;
    for (std::size_t k = 1; k < clip.containers.size(); ++k) {
        for (const u32 channel : set.channels) {
            const SubTrack* track = clip.containers[k].find(channel);
            if (track != nullptr && !track->times.empty()) {
                floor = std::max(floor, clip.containers[k].priority);
                break;
            }
        }
    }
    return floor;
}

bool KeepsWindow(const Clip& clip) {
    return clip.native.value("intervalStart", -1) >= 0 ||
           clip.native.value("globalSequenceId", -1) >= 0;
}

ReadRule DerivedReadRule(const Clip& clip) {
    if (KeepsWindow(clip)) {
        return ReadRule::Wc3;
    }
    if (clip.native.find("sequenceId") != nullptr || clip.native.find("startFrame") != nullptr) {
        return ReadRule::Sc2;
    }
    if (clip.native.find("animationId") != nullptr || clip.native.find("globalLoop") != nullptr) {
        return ReadRule::Wow;
    }
    return ReadRule::Wc3;
}

} // namespace wem
} // namespace models
} // namespace whiteout
