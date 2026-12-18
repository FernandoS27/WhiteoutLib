// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/anim/transition.h>

#include <whiteout/models/wem/anim/track_read.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace whiteout {
namespace models {
namespace wem {

ClipTransition ClipTransitionOf(Game game) {
    ClipTransition out;
    switch (game) {
    case Game::Warcraft:
        out.curve = ClipTransition::Curve::Snapshot;
        break;
    case Game::Wow:
        out.curve = ClipTransition::Curve::Smoothstep;
        break;
    default:
        out.curve = ClipTransition::Curve::Linear;
        break;
    }
    return out;
}

ClipTransition ClipTransitionInto(const Document& document, u32 clip) {
    const Game game = GameOf(document.defaultProfile);
    ClipTransition out = ClipTransitionOf(game);
    // The three games whose switch is known to be timed by what the model says.
    const bool timed = game == Game::Warcraft || game == Game::StarCraft || game == Game::Wow;
    if (timed && clip < document.clips.size()) {
        const u32 fallback = static_cast<u32>(out.seconds * 1000.0f + 0.5f);
        out.seconds = static_cast<f32>(ClipBlendIn(document.clips[clip], fallback)) / 1000.0f;
    }
    return out;
}

u32 ModelBlendIn(const Document& document, u32 model) {
    std::vector<std::pair<u32, u32>> counts; // (ms, animations), first seen first
    for (const Clip& clip : document.clips) {
        if (clip.model != model || IsGlobalLoop(clip)) {
            continue;
        }
        const u32 ms = ClipBlendIn(clip);
        const auto at = std::find_if(counts.begin(), counts.end(), [ms](const auto& c) { return c.first == ms; });
        if (at == counts.end()) {
            counts.emplace_back(ms, 1u);
        } else {
            ++at->second;
        }
    }
    // max_element keeps the first of equals.
    const auto most =
        std::max_element(counts.begin(), counts.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    return most == counts.end() ? kDefaultClipBlendMs : most->first;
}

f32 TransitionWeight(const ClipTransition& transition, f32 seconds) {
    if (transition.seconds <= 0.0f) {
        return 1.0f;
    }
    const f32 t = std::clamp(seconds / transition.seconds, 0.0f, 1.0f);
    return transition.curve == ClipTransition::Curve::Smoothstep ? t * t * (3.0f - 2.0f * t) : t;
}

} // namespace wem
} // namespace models
} // namespace whiteout
