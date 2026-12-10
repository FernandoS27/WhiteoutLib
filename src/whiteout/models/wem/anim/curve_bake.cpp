// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// The export's curve bake (SC2_CURVE_LIFT_DESIGN.md §3.5 step 1).

#include <whiteout/models/wem/anim/curve_bake.h>

#include <whiteout/models/wem/anim/curves.h>

#include <algorithm>
#include <map>
#include <string>

#include "key_reduce_common.h"

namespace whiteout {
namespace models {
namespace wem {

namespace {

bool Smooth(Interpolation interp) {
    return interp == Interpolation::Hermite || interp == Interpolation::Bezier;
}

bool InList(const std::vector<u32>& list, u32 value) {
    return list.empty() || std::find(list.begin(), list.end(), value) != list.end();
}

bool Baked(const Clip& clip, const SubTrack& track, u32 clipIndex, const CurveBakeOptions& options) {
    const bool wc3 = options.warcraft && clip.readRule == ReadRule::Wc3;
    return (clip.readRule == ReadRule::Sc2 || wc3) && Smooth(track.interp) && !track.times.empty() &&
           (wc3 || InList(options.clips, clipIndex)) && InList(options.channels, track.channel);
}

/// The channels whose keyed sub-tracks will agree once the bake is done, by
/// the rule `ReduceKeys` asks (`AgreeingChannels`): a channel every clip of
/// which reads `Sc2` tells only held from interpolated.
std::map<u32, bool> AgreeingAfter(const Document& document, u32 model, const CurveBakeOptions& options) {
    struct Seen {
        bool sc2 = true;
        std::vector<Interpolation> interps;
    };
    std::map<u32, Seen> seen;
    for (u32 c = 0; c < document.clips.size(); ++c) {
        const Clip& clip = document.clips[c];
        if (clip.model != model) {
            continue;
        }
        for (const SubTrackContainer& container : clip.containers) {
            for (const SubTrack& track : container.subTracks) {
                if (track.times.empty()) {
                    continue;
                }
                Seen& s = seen[track.channel];
                s.sc2 = s.sc2 && clip.readRule == ReadRule::Sc2;
                s.interps.push_back(Baked(clip, track, c, options) ? Interpolation::Linear : track.interp);
            }
        }
    }
    std::map<u32, bool> out;
    for (auto& [id, s] : seen) {
        bool agree = true;
        for (const Interpolation interp : s.interps) {
            const auto classOf = [&](Interpolation i) {
                return s.sc2 && i != Interpolation::Step ? Interpolation::Linear : i;
            };
            agree = agree && classOf(interp) == classOf(s.interps.front());
        }
        out[id] = agree;
    }
    return out;
}

} // namespace

bool HoldsSc2Curves(const Document& document) {
    for (const Clip& clip : document.clips) {
        if (clip.readRule != ReadRule::Sc2) {
            continue;
        }
        for (const SubTrackContainer& container : clip.containers) {
            for (const SubTrack& track : container.subTracks) {
                if (Smooth(track.interp) && !track.times.empty()) {
                    return true;
                }
            }
        }
    }
    return false;
}

std::vector<ClipChannels> BakeCurves(Document& document, u32 model, const CurveBakeOptions& options,
                                     Diagnostics& diagnostics) {
    std::vector<ClipChannels> out;
    if (model >= document.models.size()) {
        return out;
    }
    const Model& owner = document.models[model];
    const std::map<u32, bool> agreeing = AgreeingAfter(document, model, options);
    u32 baked = 0;
    u64 keys = 0;
    for (u32 c = 0; c < document.clips.size(); ++c) {
        Clip& clip = document.clips[c];
        if (clip.model != model) {
            continue;
        }
        const bool layered = clip.containers.size() != 1;
        ClipChannels made;
        made.clip = c;
        for (SubTrackContainer& container : clip.containers) {
            for (SubTrack& track : container.subTracks) {
                const AnimChannel* channel = owner.animChannels.find(track.channel);
                if (channel == nullptr || !Baked(clip, track, c, options) || !track.wellSized(channel->valueType)) {
                    continue;
                }
                const auto agree = agreeing.find(track.channel);
                const bool node = channel->target.kind == TrackTarget::Kind::Node &&
                                  (channel->target.channel == Channel::Translation ||
                                   channel->target.channel == Channel::Rotation ||
                                   channel->target.channel == Channel::Scale);
                // What the thinning cannot reach would keep every frame of
                // the grid: it gets the halving alone.
                const bool thinnable = !(layered && node) && agree != agreeing.end() && agree->second &&
                                       !keys::Untouchable(document, model, *channel);
                track = LinearisedTrack(track, channel->valueType, track.times.front(), track.times.back(),
                                        thinnable ? options.grid : 0.0f);
                ++baked;
                keys += track.times.size();
                if (thinnable && options.grid > 0.0f &&
                    std::find(made.channels.begin(), made.channels.end(), track.channel) == made.channels.end()) {
                    made.channels.push_back(track.channel);
                }
            }
        }
        if (!made.channels.empty()) {
            out.push_back(std::move(made));
        }
    }
    if (baked != 0) {
        diagnostics.info(DiagCode::AnimTrackApproximated,
                         std::to_string(baked) + " smooth track(s) written as the lines StarCraft II plays (" +
                             std::to_string(keys) + " keys before thinning)");
    }
    return out;
}

} // namespace wem
} // namespace models
} // namespace whiteout
