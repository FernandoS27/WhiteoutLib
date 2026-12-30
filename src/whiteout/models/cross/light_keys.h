// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file light_keys.h
 * @brief What the light crossings share: a channel's keys raised to a power,
 *        and Warcraft III's omni light for a spot.
 */

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/wem/document.h>

namespace whiteout {
namespace models {
namespace cross {

/// Raises every value of a run of keys to @p power and scales it by @p scale,
/// and their tangents by the chain rule.
inline void RaiseKeys(std::vector<u8>& bytes, u32 components, u32 valuesPerKey, f32 power, f32 scale) {
    const std::size_t perKey = static_cast<std::size_t>(components) * valuesPerKey;
    std::vector<f32> values(bytes.size() / sizeof(f32));
    std::memcpy(values.data(), bytes.data(), values.size() * sizeof(f32));
    for (std::size_t key = 0; key + perKey <= values.size(); key += perKey) {
        for (u32 c = 0; c < components; ++c) {
            const f32 value = std::max(values[key + c], 0.0f);
            const f32 slope = scale * power * std::pow(value, power - 1.0f);
            for (u32 t = 1; t < valuesPerKey; ++t) {
                values[key + t * components + c] *= slope;
            }
            values[key + c] = scale * std::pow(value, power);
        }
    }
    std::memcpy(bytes.data(), values.data(), values.size() * sizeof(f32));
}

/// Raises @p channel of model @p model of @p document to @p power and scales
/// it by @p scale, at rest and in every clip.
inline void RaiseChannel(wem::Document& document, u32 model, wem::AnimChannel& channel,
                         u32 components, f32 power, f32 scale = 1.0f) {
    RaiseKeys(channel.initValue, components, 1, power, scale);
    for (wem::Clip& clip : document.clips) {
        for (wem::SubTrackContainer& container : clip.containers) {
            for (wem::SubTrack& track : container.subTracks) {
                if (clip.model == model && track.channel == channel.id) {
                    RaiseKeys(track.values, components, wem::ValuesPerKey(track.interp), power, scale);
                }
            }
        }
    }
}

/// Warcraft III has no spot: the share of the sphere @p light's cone lights,
/// between its two angles, which the omni light it becomes carries.
inline f32 ConeShare(const wem::LightPayload& light) {
    return 0.5f * (1.0f - std::cos(0.25f * (light.hotSpot + light.falloff)));
}

} // namespace cross
} // namespace models
} // namespace whiteout
