// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// The last step of `ReduceKeysExactly` reads each original curve once and its
/// tracks side by side. `Reference` below is the step as it was, one track after
/// another and every millisecond read again for every key: the keys left must be
/// the same, byte for byte.

#include <catch2/catch_test_macros.hpp>

#include "whiteout/models/wem/anim/key_reduce_common.h"

#include <whiteout/models/wem/anim/m3_math.h>
#include <whiteout/models/wem/document.h>

#include <cmath>
#include <random>

using namespace whiteout;
using namespace whiteout::models;
using namespace whiteout::models::wem;

namespace {

template <class T>
bool Reproduced(const keys::PreparedTrack<T>& p, std::size_t a, std::size_t c, bool curved,
                f64 noise) {
    const Interpolation interp = keys::PairInterpolation(p);
    const auto original = [&](i32 t, std::size_t j) {
        return keys::Pair(p.rule, interp, p.keys[j], p.keys[j + 1],
                          keys::SpanFraction(t, p.times[j], p.times[j + 1]), false);
    };
    const auto candidate = [&](i32 t) {
        return keys::Pair(p.rule, interp, p.keys[a], p.keys[c],
                          keys::SpanFraction(t, p.times[a], p.times[c]), false);
    };
    for (std::size_t j = a + 1; j < c; ++j) {
        if (!keys::Near(original(p.times[j], j), candidate(p.times[j]), noise)) {
            return false;
        }
    }
    if constexpr (std::is_same_v<T, Quaternion>) {
        for (std::size_t j = a; j < c && p.rule == ReadRule::Sc2 && !curved; ++j) {
            curved = M3CutsSpan(p.keys[j].value, p.keys[j + 1].value, p.times[j + 1] - p.times[j]);
        }
        curved = curved || (p.rule == ReadRule::Sc2 &&
                            M3CutsSpan(p.keys[a].value, p.keys[c].value, p.times[c] - p.times[a]));
    }
    std::size_t j = a;
    for (i32 t = p.times[a]; curved && t < p.times[c]; ++t) {
        while (j + 1 < c && p.times[j + 1] <= t) {
            ++j;
        }
        if (!keys::Near(original(t, j), candidate(t), noise)) {
            return false;
        }
    }
    return true;
}

/// The stored times left of @p track, whose keys all lie inside its clip and
/// whose first and last are the clip's edges.
template <class T>
std::vector<f32> Reference(const Clip& clip, const SubTrack& track, bool quat) {
    const keys::PreparedTrack<T> p = keys::Prepare<T>(clip, track, quat);
    const std::size_t n = p.keys.size();
    REQUIRE((p.valid && n == track.times.size()));
    const Interpolation interp = keys::PairInterpolation(p);
    const bool curved = (quat && p.rule != ReadRule::Sc2) || interp == Interpolation::Hermite ||
                        interp == Interpolation::Bezier;
    const f64 noise = keys::Noise(keys::Magnitude(p.keys));
    std::vector<f32> kept{track.times.front()};
    std::size_t a = 0;
    for (std::size_t k = 1; k + 1 < n; ++k) {
        if (!Reproduced(p, a, k + 1, curved, noise)) {
            a = k;
            kept.push_back(track.times[k]);
        }
    }
    kept.push_back(track.times.back());
    return kept;
}

Quaternion Turn(f32 degrees) {
    const f32 half = degrees * 0.00872664626f;
    return Quaternion{0, 0, std::sin(half), std::cos(half)};
}

} // namespace

TEST_CASE("Reading each curve once and tracks side by side leaves the same keys", "[wem][keys]") {
    std::mt19937 random(7);
    const auto below = [&](u32 n) { return static_cast<i32>(random() % n); };
    Document document;
    document.models.emplace_back();
    Model& model = document.models[0];
    std::vector<std::vector<f32>> expected;
    std::size_t stored = 0;
    std::size_t left = 0;
    for (const ReadRule rule : {ReadRule::Wc3, ReadRule::Sc2, ReadRule::Wow}) {
        Clip clip;
        clip.name = "clip" + std::to_string(document.clips.size());
        clip.model = 0;
        clip.duration = 4.0f;
        clip.readRule = rule;
        SubTrackContainer container;
        for (int i = 0; i < 60; ++i) {
            const bool quat = i % 3 != 0;
            Node node;
            node.name = "node" + std::to_string(model.nodes.size());
            node.kind = NodeKind::Bone;
            const u32 at = model.nodes.add(node);
            AnimChannel channel;
            channel.id = model.animChannels.nextFreeId();
            channel.target.kind = TrackTarget::Kind::Node;
            channel.target.node = at;
            channel.target.channel = quat ? Channel::Rotation : Channel::Translation;
            channel.valueType = quat ? geom::AttrType::Quat : geom::AttrType::F32x3;
            SubTrack track;
            track.channel = model.animChannels.add(channel);
            track.interp = i % 5 == 4 ? Interpolation::Step : Interpolation::Linear;
            // Steady stretches, which lose their inner keys, between turns that keep one.
            f32 value = static_cast<f32>(below(50));
            f32 speed = 0.02f;
            for (i32 ms = 0; ms <= 4000;) {
                track.times.push_back(static_cast<f32>(ms) * 0.001f);
                const Quaternion turn = Turn(value);
                const Vector3f move{value, 2 * value, 1};
                const u8* bytes = quat ? reinterpret_cast<const u8*>(&turn)
                                       : reinterpret_cast<const u8*>(&move);
                track.values.insert(track.values.end(), bytes,
                                    bytes + (quat ? sizeof(turn) : sizeof(move)));
                if (below(9) == 0) {
                    speed = static_cast<f32>(below(9) - 4) * 0.01f;
                }
                const i32 step = ms == 4000 ? 1 : std::min(4000 - ms, 20 + below(80));
                value += speed * static_cast<f32>(step);
                ms += step;
            }
            stored += track.times.size();
            container.subTracks.push_back(track);
        }
        clip.containers.push_back(container);
        for (const SubTrack& track : container.subTracks) {
            const bool quat = model.animChannels.find(track.channel)->valueType == geom::AttrType::Quat;
            expected.push_back(quat ? Reference<Quaternion>(clip, track, true)
                                    : Reference<Vector3f>(clip, track, false));
            left += expected.back().size();
        }
        document.clips.push_back(clip);
    }
    CHECK(left * 2 < stored); // Else it says nothing.

    Document stopped = document;
    CHECK(ReduceKeysExactly(stopped, 0, [] { return true; }).keysRemoved == 0);
    CHECK(stopped.clips[0].containers[0].subTracks[1].times ==
          document.clips[0].containers[0].subTracks[1].times);

    CHECK(ReduceKeysExactly(document, 0).keysRemoved == stored - left);
    std::size_t at = 0;
    for (const Clip& clip : document.clips) {
        for (const SubTrack& track : clip.containers[0].subTracks) {
            CHECK(track.times == expected[at++]);
        }
    }
    CHECK(at == expected.size());
}
