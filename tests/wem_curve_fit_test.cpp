// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// SC2_CURVE_LIFT_DESIGN.md §11: smooth tracks under StarCraft II, the lift of
/// linear keys to curves, and the bake back to lines.

#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/wem/anim/curve_bake.h>
#include <whiteout/models/wem/anim/curve_fit.h>
#include <whiteout/models/wem/anim/curves.h>
#include <whiteout/models/wem/anim/key_reduce.h>
#include <whiteout/models/wem/anim/stages.h>
#include <whiteout/models/wem/anim/track_read.h>
#include <whiteout/models/wem/converters.h>
#include <whiteout/models/wem/parser.h>

#include "../src/whiteout/models/wem/anim/curve_solve.h"
#include "../src/whiteout/models/wem/anim/key_reduce_work.h"
#include "test_helpers.h"
#include "wem_corpus_files.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <sstream>
#include <set>
#include <iostream>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::models;
using namespace whiteout::models::wem;

namespace {

constexpr f32 kPi = 3.14159265f;

template <class T>
std::vector<u8> Bytes(const T& value) {
    std::vector<u8> out(sizeof(T));
    std::memcpy(out.data(), &value, sizeof(T));
    return out;
}

/// Bones in a line up Z, each @p length long with a pair of vertices at its
/// tip, the first at the origin: height `count * length`.
struct Chain {
    Document document;
    std::vector<u32> bones;

    explicit Chain(u32 count = 2, f32 length = 50.0f) {
        document.defaultProfile = ProfileId::Sc2;
        document.models.emplace_back();
        Model& model = document.models.back();
        model.nodes.rig = RigConvention::PivotRelative;
        for (u32 i = 0; i < count; ++i) {
            Node bone;
            bone.name = "bone" + std::to_string(i);
            bone.kind = NodeKind::Bone;
            bone.parent = i == 0 ? kInvalidNode : bones.back();
            bone.pivot = Vector3f{0, 0, length * static_cast<f32>(i)};
            bones.push_back(model.nodes.add(bone));
        }
        std::vector<Vector3f> points;
        std::vector<u32> owners;
        for (u32 i = 0; i < count; ++i) {
            const f32 z = length * static_cast<f32>(i + 1);
            points.push_back({-2, 0, z - length * 0.5f});
            points.push_back({2, 0, z - length * 0.5f});
            points.push_back({0, 0, z});
            owners.insert(owners.end(), {bones[i], bones[i], bones[i]});
        }
        geom::FaceSet faces;
        faces.vertexCount = static_cast<u32>(points.size());
        for (u32 i = 0; i < count; ++i) {
            faces.addTriangle(3 * i, 3 * i + 1, 3 * i + 2);
        }
        Mesh mesh;
        mesh.setFaceSet(faces);
        const std::span<Vector3f> written = mesh.attributes.getOrCreate<Vector3f>(
            geom::names::kPosition, geom::Domain::Vertex, geom::AttrType::F32x3);
        for (std::size_t i = 0; i < points.size(); ++i) {
            written[i] = points[i];
        }
        mesh.attributes.getOrCreate<u32>(geom::names::kSection, geom::Domain::Face, geom::AttrType::U32);
        mesh.sections.emplace_back();
        mesh.skin.offsets.push_back(0);
        for (const u32 bone : owners) {
            mesh.skin.influences.push_back(geom::Influence{bone, 1.0f});
            mesh.skin.offsets.push_back(static_cast<u32>(mesh.skin.influences.size()));
        }
        model.meshes.push_back(std::move(mesh));
    }

    u32 channel(u32 node, Channel what, geom::AttrType type) {
        AnimChannel entry;
        entry.id = document.models[0].animChannels.nextFreeId();
        entry.target.kind = TrackTarget::Kind::Node;
        entry.target.node = node;
        entry.target.channel = what;
        entry.valueType = type;
        return document.models[0].animChannels.add(entry);
    }

    u32 clip(f32 duration = 2.0f, ReadRule rule = ReadRule::Sc2) {
        Clip made;
        made.name = "clip" + std::to_string(document.clips.size());
        made.model = 0;
        made.duration = duration;
        made.readRule = rule;
        made.containers.emplace_back();
        document.clips.push_back(made);
        return static_cast<u32>(document.clips.size() - 1);
    }

    template <class T>
    void key(u32 clip, u32 channel, std::vector<f32> times, std::vector<T> values,
             Interpolation interp = Interpolation::Linear) {
        SubTrack track;
        track.channel = channel;
        track.interp = interp;
        track.times = std::move(times);
        for (const T& value : values) {
            const std::vector<u8> bytes = Bytes(value);
            track.values.insert(track.values.end(), bytes.begin(), bytes.end());
        }
        document.clips[clip].containers[0].subTracks.push_back(std::move(track));
    }

    const SubTrack& track(u32 clip, u32 channel) const {
        return *FindSubTrack(document.clips[clip], channel);
    }
};

Quaternion About(f32 degrees, const Vector3f& axis) {
    const f32 half = degrees * kPi / 360.0f;
    return Quaternion(axis.x * std::sin(half), axis.y * std::sin(half), axis.z * std::sin(half), std::cos(half));
}

keys::D4 D(const Quaternion& q) {
    return {q.x, q.y, q.z, q.w};
}

Quaternion Q(const keys::D4& d) {
    return Quaternion(static_cast<f32>(d[0]), static_cast<f32>(d[1]), static_cast<f32>(d[2]), static_cast<f32>(d[3]));
}

/// A smooth vector track: keys at @p times with the slopes of @p f, as a
/// Hermite sub-track's values.
template <class F, class S>
std::vector<Vector3f> HermiteVectors(const std::vector<f32>& times, F&& f, S&& slope) {
    std::vector<Vector3f> out;
    for (std::size_t k = 0; k < times.size(); ++k) {
        const f32 before = k > 0 ? times[k] - times[k - 1] : times[k + 1] - times[k];
        const f32 after = k + 1 < times.size() ? times[k + 1] - times[k] : before;
        out.push_back(f(times[k]));
        out.push_back(slope(times[k]) * before);
        out.push_back(slope(times[k]) * after);
    }
    return out;
}

/// A squad through @p turns at @p times, each key's slope the one of the
/// central difference of its neighbours: three quaternions a key.
std::vector<Quaternion> SquadKeys(const std::vector<f32>& times, const std::vector<Quaternion>& turns) {
    std::vector<Quaternion> out;
    const std::size_t n = times.size();
    std::vector<keys::D4> w(n);
    for (std::size_t k = 0; k < n; ++k) {
        const std::size_t a = k > 0 ? k - 1 : k;
        const std::size_t b = k + 1 < n ? k + 1 : k;
        w[k] = keys::Scale(keys::SpanLog(D(turns[a]), D(turns[b])), 1.0 / (times[b] - times[a]));
    }
    for (std::size_t k = 0; k < n; ++k) {
        const keys::D4 q = D(turns[k]);
        const keys::D4 in = k > 0 ? keys::InTangent(true, D(turns[k - 1]), q, w[k], times[k] - times[k - 1]) : q;
        const keys::D4 out_ = k + 1 < n ? keys::OutTangent(true, q, D(turns[k + 1]), w[k], times[k + 1] - times[k]) : q;
        out.push_back(turns[k]);
        out.push_back(Q(in));
        out.push_back(Q(out_));
    }
    return out;
}

/// The keys a line fit keeps of @p samples at @p tolerance (Douglas-Peucker),
/// by index; @p distance measures a sample from a line's read.
template <class T, class Lerp, class Distance>
std::vector<std::size_t> Thin(const std::vector<f32>& times, const std::vector<T>& samples, f64 tolerance,
                              Lerp&& lerp, Distance&& distance) {
    std::vector<u8> keep(samples.size(), 0);
    keep.front() = keep.back() = 1;
    std::vector<std::pair<std::size_t, std::size_t>> stack{{0, samples.size() - 1}};
    while (!stack.empty()) {
        const auto [a, b] = stack.back();
        stack.pop_back();
        f64 worst = 0.0;
        std::size_t at = a;
        for (std::size_t k = a + 1; k < b; ++k) {
            const f32 s = (times[k] - times[a]) / (times[b] - times[a]);
            const f64 d = distance(samples[k], lerp(samples[a], samples[b], s));
            if (d > worst) {
                worst = d;
                at = k;
            }
        }
        if (worst > tolerance) {
            keep[at] = 1;
            stack.push_back({a, at});
            stack.push_back({at, b});
        }
    }
    std::vector<std::size_t> out;
    for (std::size_t k = 0; k < keep.size(); ++k) {
        if (keep[k] != 0) {
            out.push_back(k);
        }
    }
    return out;
}

/// Two bones of a body over a leg on a goal whose knee and hock pass each
/// other, the body and the leg swung on lines a curve rounds: @p rate is the
/// body's first bone's.
struct HockedLeg {
    Chain chain{6, 10.0f};
    u32 clip = 0;
    u32 body[2] = {};
    u32 bent[2] = {};

    HockedLeg(f32 poleX, f32 rate) {
        Model& model = chain.document.models[0];
        const Vector3f leg[] = {{0, 0, 20}, {4, 0, 14}, {-3, 0, 6}, {0, 0, 0}};
        for (std::size_t i = 0; i < std::size(leg); ++i) {
            model.nodes.nodes[chain.bones[i + 2]].pivot = leg[i];
        }
        const auto helper = [&](const char* name, RigRole role, Vector3f pivot) {
            Node made;
            made.name = name;
            made.kind = NodeKind::Helper;
            made.parent = kInvalidNode;
            made.pivot = pivot;
            made.rig.role = role;
            return model.nodes.add(made);
        };
        PoseStage stage;
        stage.id = 1;
        stage.name = "leg";
        stage.kind = StageKind::LimbIk;
        stage.driven.assign(chain.bones.begin() + 2, chain.bones.end());
        stage.targets = {helper("goal", RigRole::Goal, {0, 0, 2}), helper("pole", RigRole::Pole, {poleX, 0, 12})};
        model.poseStages.push_back(stage);
        clip = chain.clip(2.0f);
        body[0] = turns(0, 8.0f, rate);
        body[1] = turns(1, 8.0f, 1.25f * rate);
        bent[0] = turns(3, -35.0f, 1.5f * rate);
        bent[1] = turns(4, -20.0f, 1.5f * rate);
    }

    u32 turns(u32 bone, f32 degrees, f32 rate) {
        const u32 turn = chain.channel(chain.bones[bone], Channel::Rotation, geom::AttrType::Quat);
        std::vector<f32> times;
        std::vector<Quaternion> values;
        for (int k = 0; k <= 20; ++k) {
            times.push_back(static_cast<f32>(k) / 10.0f);
            values.push_back(About(0.5f * degrees * (1.0f - std::cos(rate * times.back())), Vector3f{0, 1, 0}));
        }
        chain.key<Quaternion>(clip, turn, times, values);
        return turn;
    }
};

f32 Length(const Vector3f& v) {
    return std::sqrt(v.dot(v));
}

} // namespace

TEST_CASE("curve fit: the StarCraft II read plays a curve", "[wem][curves]") {
    Chain chain;
    const u32 move = chain.channel(chain.bones[1], Channel::Translation, geom::AttrType::F32x3);
    const u32 turn = chain.channel(chain.bones[1], Channel::Rotation, geom::AttrType::Quat);
    const u32 sc2 = chain.clip(1.0f, ReadRule::Sc2);
    const u32 wc3 = chain.clip(1.0f, ReadRule::Wc3);
    const std::vector<f32> times{0.0f, 0.4f, 1.0f};
    const auto f = [](f32 t) { return Vector3f{3.0f * t, -2.0f * t * t, std::sin(4.0f * t)}; };
    const auto slope = [](f32 t) { return Vector3f{3.0f, -4.0f * t, 4.0f * std::cos(4.0f * t)}; };
    const std::vector<Vector3f> hermite = HermiteVectors(times, f, slope);
    const std::vector<Quaternion> squad =
        SquadKeys(times, {About(0, {1, 0, 0}), About(40, {0.6f, 0.8f, 0}), About(-25, {0, 0, 1})});
    for (const Interpolation interp : {Interpolation::Hermite, Interpolation::Bezier}) {
        Chain each = chain;
        each.key<Vector3f>(sc2, move, times, hermite, interp);
        each.key<Vector3f>(wc3, move, times, hermite, interp);
        each.key<Quaternion>(sc2, turn, times, squad, interp);
        each.key<Quaternion>(wc3, turn, times, squad, interp);
        const Clip& a = each.document.clips[sc2];
        const Clip& b = each.document.clips[wc3];
        f32 worst = 0.0f;
        for (u32 ms = 0; ms <= 1000; ++ms) {
            const Vector3f x = SampleVec3(a, each.track(sc2, move), ClipWindow(a, ms, -1), {});
            const Vector3f y = SampleVec3(b, each.track(wc3, move), ClipWindow(b, ms, -1), {});
            const Quaternion p = SampleQuat(a, each.track(sc2, turn), ClipWindow(a, ms, -1), {});
            const Quaternion q = SampleQuat(b, each.track(wc3, turn), ClipWindow(b, ms, -1), {});
            worst = std::max({worst, Length(x - y), std::fabs(p.x - q.x), std::fabs(p.y - q.y),
                              std::fabs(p.z - q.z), std::fabs(p.w - q.w)});
        }
        CHECK(worst <= 1e-6f);
    }
}

namespace {

/// A vector track on the root that @p f describes as Hermite keys at
/// @p times, sampled at 30 Hz and thinned at @p tolerance: the linear keys.
template <class F, class S>
std::size_t ThinnedVectors(Chain& chain, u32 clip, u32 channel, const std::vector<f32>& times, F&& f, S&& slope,
                           f64 tolerance) {
    Chain smooth = chain;
    smooth.key<Vector3f>(clip, channel, times, HermiteVectors(times, f, slope), Interpolation::Hermite);
    const Clip& read = smooth.document.clips[clip];
    std::vector<f32> grid;
    std::vector<Vector3f> samples;
    for (i32 frame = 0; frame * 1000 / 30 <= static_cast<i32>(times.back() * 1000.0f + 0.5f); ++frame) {
        const i32 ms = frame * 1000 / 30;
        grid.push_back(static_cast<f32>(ms) / 1000.0f);
        samples.push_back(SampleVec3(read, smooth.track(clip, channel), ClipWindow(read, static_cast<u32>(ms), -1), {}));
    }
    const std::vector<std::size_t> kept = Thin(
        grid, samples, tolerance, [](const Vector3f& a, const Vector3f& b, f32 s) { return a + (b - a) * s; },
        [](const Vector3f& a, const Vector3f& b) { return static_cast<f64>(Length(a - b)); });
    std::vector<f32> keyTimes;
    std::vector<Vector3f> values;
    for (const std::size_t k : kept) {
        keyTimes.push_back(grid[k]);
        values.push_back(samples[k]);
    }
    chain.key<Vector3f>(clip, channel, keyTimes, values);
    return kept.size();
}

template <class F>
std::size_t ThinnedTurns(Chain& chain, u32 clip, u32 channel, const std::vector<f32>& times, F&& f,
                         f64 toleranceRadians) {
    std::vector<Quaternion> turns;
    for (const f32 t : times) {
        turns.push_back(f(t));
    }
    Chain smooth = chain;
    smooth.key<Quaternion>(clip, channel, times, SquadKeys(times, turns), Interpolation::Hermite);
    const Clip& read = smooth.document.clips[clip];
    std::vector<f32> grid;
    std::vector<Quaternion> samples;
    for (i32 frame = 0; frame * 1000 / 30 <= static_cast<i32>(times.back() * 1000.0f + 0.5f); ++frame) {
        const i32 ms = frame * 1000 / 30;
        grid.push_back(static_cast<f32>(ms) / 1000.0f);
        samples.push_back(SampleQuat(read, smooth.track(clip, channel), ClipWindow(read, static_cast<u32>(ms), -1), {}));
    }
    const std::vector<std::size_t> kept = Thin(
        grid, samples, toleranceRadians,
        [](const Quaternion& a, const Quaternion& b, f32 s) { return Wc3Slerp(a, b, s); },
        [](const Quaternion& a, const Quaternion& b) {
            return 2.0 * std::acos(std::min(1.0, std::fabs(static_cast<f64>(a.normalized().dot(b.normalized())))));
        });
    std::vector<f32> keyTimes;
    std::vector<Quaternion> values;
    for (const std::size_t k : kept) {
        keyTimes.push_back(grid[k]);
        values.push_back(samples[k]);
    }
    chain.key<Quaternion>(clip, channel, keyTimes, values);
    return kept.size();
}

} // namespace

TEST_CASE("curve fit: a lift undoes a thinning, with whole keys", "[wem][curves]") {
    // Height 100, so ε at its default is 0.5; the thinning at a fifth of it.
    SECTION("a position") {
        Chain chain;
        const u32 move = chain.channel(chain.bones[0], Channel::Translation, geom::AttrType::F32x3);
        const u32 clip = chain.clip(2.0f);
        const std::vector<f32> times{0.0f, 0.5f, 1.0f, 1.5f, 2.0f};
        const auto f = [](f32 t) { return Vector3f{10.0f * std::sin(2.0f * t), 0.0f, 6.0f * t * t - 3.0f * t}; };
        const auto slope = [](f32 t) { return Vector3f{20.0f * std::cos(2.0f * t), 0.0f, 12.0f * t - 3.0f}; };
        const std::size_t linear = ThinnedVectors(chain, clip, move, times, f, slope, 0.1);
        const Document before = chain.document;
        const CurveFitReport report = FitCurves(chain.document, 0);
        INFO("linear " << linear << " lifted " << chain.track(clip, move).times.size());
        CHECK(linear > times.size() + 4);
        CHECK(report.tracksLifted == 1u);
        CHECK(chain.track(clip, move).interp == Interpolation::Hermite);
        CHECK(chain.track(clip, move).times.size() <= times.size() + 3);
        CHECK(report.splitKeys == 0u);
        CHECK(report.repaired.empty());
        CHECK(MeasureKeyError(before, chain.document, 0, {}, true).maxError <= report.tolerance * 1.001f);
    }
    SECTION("a turn") {
        Chain chain;
        const u32 turn = chain.channel(chain.bones[0], Channel::Rotation, geom::AttrType::Quat);
        const u32 clip = chain.clip(2.0f);
        const std::vector<f32> times{0.0f, 0.5f, 1.0f, 1.5f, 2.0f};
        const auto f = [](f32 t) { return About(25.0f * std::sin(2.5f * t) + 10.0f * t, Vector3f{0.6f, 0.0f, 0.8f}); };
        // A fifth of ε at the tip, 100 out.
        const std::size_t linear = ThinnedTurns(chain, clip, turn, times, f, 0.1 / 100.0);
        const Document before = chain.document;
        const CurveFitReport report = FitCurves(chain.document, 0);
        INFO("linear " << linear << " lifted " << chain.track(clip, turn).times.size());
        CHECK(linear > times.size() + 4);
        CHECK(report.tracksLifted == 1u);
        CHECK(chain.track(clip, turn).times.size() <= times.size() + 3);
        CHECK(report.splitKeys == 0u);
        CHECK(MeasureKeyError(before, chain.document, 0, {}, true).maxError <= report.tolerance * 1.001f);
    }
}

TEST_CASE("curve fit: a jump stays a jump", "[wem][curves]") {
    Chain chain;
    const u32 move = chain.channel(chain.bones[0], Channel::Translation, geom::AttrType::F32x3);
    const u32 clip = chain.clip(2.0f);
    std::vector<f32> times;
    std::vector<Vector3f> values;
    for (int frame = 0; frame <= 60; ++frame) {
        const f32 t = static_cast<f32>(frame) / 30.0f;
        times.push_back(t);
        // A slow drift, and a step of 20 between frames 30 and 31.
        values.push_back(Vector3f{3.0f * std::sin(t), 0.0f, frame > 30 ? 20.0f : 0.0f});
    }
    chain.key<Vector3f>(clip, move, times, values);
    const Document before = chain.document;
    const CurveFitReport report = FitCurves(chain.document, 0);
    CHECK(report.kept.empty());
    CHECK(MeasureKeyError(before, chain.document, 0, {}, true).maxError <= report.tolerance * 1.001f);
}

TEST_CASE("curve fit: a track that does not pay is untouched", "[wem][curves]") {
    Chain chain;
    const u32 move = chain.channel(chain.bones[0], Channel::Translation, geom::AttrType::F32x3);
    const u32 clip = chain.clip(1.0f);
    // A zigzag every key of which is a corner.
    chain.key<Vector3f>(clip, move, {0.0f, 0.2f, 0.4f, 0.6f, 0.8f, 1.0f},
                        {{0, 0, 0}, {0, 0, 10}, {0, 0, -10}, {0, 0, 10}, {0, 0, -10}, {0, 0, 0}});
    const SubTrack was = chain.track(clip, move);
    const CurveFitReport report = FitCurves(chain.document, 0);
    const SubTrack& now = chain.track(clip, move);
    CHECK(report.tracksLifted == 0u);
    CHECK(report.tracksLeft == 1u);
    CHECK(now.interp == was.interp);
    CHECK(now.times == was.times);
    CHECK(now.values == was.values);
}

TEST_CASE("curve fit: a chain shares the tolerance", "[wem][curves]") {
    // Four bones in a line, each turning smoothly: each liftable alone at ε.
    // Lifted together the tip stays within ε at every check, so the final
    // check repairs nothing.
    Chain chain(4, 25.0f);
    const u32 clip = chain.clip(2.0f);
    for (u32 i = 0; i < 4; ++i) {
        const u32 turn = chain.channel(chain.bones[i], Channel::Rotation, geom::AttrType::Quat);
        const f32 phase = static_cast<f32>(i);
        ThinnedTurns(chain, clip, turn, {0.0f, 0.5f, 1.0f, 1.5f, 2.0f},
                     [&](f32 t) { return About(15.0f * std::sin(2.0f * t + phase), Vector3f{1, 0, 0}); },
                     0.1 / 100.0);
    }
    const Document before = chain.document;
    const CurveFitReport report = FitCurves(chain.document, 0);
    INFO("lifted " << report.tracksLifted << " keys " << report.keysBefore << " -> " << report.keysAfter);
    CHECK(report.tracksLifted >= 1u);
    CHECK(report.kept.empty());
    CHECK(report.repaired.empty());
    CHECK(MeasureKeyError(before, chain.document, 0, {}, true).maxError <= report.tolerance * 1.001f);
}

TEST_CASE("curve fit: an IK leg that jumps keeps its lines, and the rest of its animation lifts", "[wem][curves]") {
    // SC2_CURVE_LIFT_DESIGN.md §15.7. Solved the older way the leg turns over
    // where its knee and hock pass each other, and a curve a hair off its line
    // turns it over a moment early. No tolerance mends that; the leg's own
    // lines do.
    HockedLeg leg(60.0f, 2.0f);
    Chain& chain = leg.chain;

    const Document before = chain.document;
    const CurveFitReport report = FitCurves(chain.document, 0);
    INFO("lifted " << report.tracksLifted << ", left " << report.tracksLeft << ", worst " << report.maxError << " of "
                   << report.tolerance);
    CHECK(report.kept.empty());
    CHECK(report.repaired.empty());
    CHECK(report.maxError <= report.tolerance * 1.001f);
    for (const u32 turn : leg.body) {
        CHECK(chain.track(leg.clip, turn).interp != Interpolation::Linear);
    }
    for (const u32 turn : leg.bent) {
        CHECK(chain.track(leg.clip, turn).interp == Interpolation::Linear);
        const bool same = chain.track(leg.clip, turn).values == FindSubTrack(before.clips[leg.clip], turn)->values;
        CHECK(same);
    }

    // Faced as it rests the same leg does not jump, and lifts too.
    Document faced = before;
    faced.models[0].poseStages[0].steadyFacing = true;
    const CurveFitReport whole = FitCurves(faced, 0);
    CHECK(whole.tracksLifted > report.tracksLifted);
    CHECK(whole.maxError <= whole.tolerance * 1.001f);
}

TEST_CASE("curve fit: a leg that turns over between two samples is within the tolerance there", "[wem][curves]") {
    // SC2_CURVE_LIFT_DESIGN.md §15.9. Lines and curves turned this leg over a
    // millisecond or two apart, 21 units off in between, and the check's
    // samples stood on either side of it.
    for (const f32 rate : {1.3f, 2.0f, 2.7f}) {
        HockedLeg leg(-60.0f, rate);
        const Document before = leg.chain.document;
        const CurveFitReport report = FitCurves(leg.chain.document, 0);
        REQUIRE(report.tracksLifted > 0u);
        std::vector<i32> all;
        for (i32 ms = 0; ms <= 2000; ++ms) {
            all.push_back(ms);
        }
        const auto posed = [&](const Document& document) {
            Animator animator(document, 0);
            animator.normaliseRotations();
            const StageRunner runner(document, 0);
            return keys::Palettes(animator, leg.clip, all, &runner);
        };
        const Model& model = before.models[0];
        const keys::Measured measured =
            keys::Compare(keys::MeshesOf(model), model.nodes.size(), posed(before), posed(leg.chain.document));
        INFO("rate " << rate << ": " << measured.maxError << " off, " << report.maxError << " reported, of "
                     << report.tolerance);
        CHECK(measured.maxError <= report.tolerance * 1.001f);
    }
}

TEST_CASE("curve fit: a wide span lifts", "[wem][curves]") {
    // An even turn in 20 degree spans about a pose a quarter turn from none,
    // where a raw lerp sags the most (D8a): a unit turn only plays it.
    Chain chain;
    const u32 turn = chain.channel(chain.bones[0], Channel::Rotation, geom::AttrType::Quat);
    const u32 clip = chain.clip(2.0f);
    std::vector<f32> times;
    std::vector<Quaternion> values;
    for (int k = 0; k <= 10; ++k) {
        times.push_back(static_cast<f32>(k) / 5.0f);
        values.push_back(About(-10.0f + 20.0f * static_cast<f32>(k), Vector3f{1, 0, 0}));
    }
    chain.key<Quaternion>(clip, turn, times, values);
    const Document before = chain.document;
    const CurveFitReport report = FitCurves(chain.document, 0);
    CHECK(report.tracksLifted == 1u);
    CHECK(chain.track(clip, turn).times.size() <= 4u);
    CHECK(MeasureKeyError(before, chain.document, 0, {}, true).maxError <= report.tolerance * 1.001f);
}

TEST_CASE("curve fit: a loop has no corner at its wrap", "[wem][curves]") {
    // One period over the clip, which loops: the first and last keys alike, and
    // thinned coarsely enough that the ends' own slopes read apart.
    Chain chain;
    const u32 move = chain.channel(chain.bones[0], Channel::Translation, geom::AttrType::F32x3);
    const u32 clip = chain.clip(2.0f);
    chain.document.clips[clip].looping = true;
    constexpr f32 kPi = 3.14159265f;
    const auto f = [](f32 t) {
        return Vector3f{10.0f * std::sin(kPi * t) + 4.0f * std::sin(2.0f * kPi * t + 1.0f), 0.0f,
                        6.0f * std::cos(kPi * t)};
    };
    const auto slope = [](f32 t) {
        return Vector3f{10.0f * kPi * std::cos(kPi * t) + 8.0f * kPi * std::cos(2.0f * kPi * t + 1.0f), 0.0f,
                        -6.0f * kPi * std::sin(kPi * t)};
    };
    ThinnedVectors(chain, clip, move, {0.0f, 0.5f, 1.0f, 1.5f, 2.0f}, f, slope, 0.4);
    const Document before = chain.document;
    // Value, in, out a key; a stored tangent is the slope times its span. The
    // corner: the slope leaving the first key against the one reaching the last.
    const auto corner = [&](Chain& fitted) {
        const SubTrack& track = fitted.track(clip, move);
        const std::size_t n = track.times.size();
        const auto part = [&](std::size_t key, std::size_t which) {
            Vector3f v;
            std::memcpy(&v, track.values.data() + (key * 3 + which) * sizeof(Vector3f), sizeof(Vector3f));
            return v;
        };
        const Vector3f leaving = part(0, 2) * (1.0f / (track.times[1] - track.times[0]));
        const Vector3f arriving = part(n - 1, 1) * (1.0f / (track.times[n - 1] - track.times[n - 2]));
        return Length(leaving - arriving) / Length(leaving);
    };
    Chain open = chain;
    open.document.clips[clip].looping = false;
    REQUIRE(FitCurves(open.document, 0).tracksLifted == 1u);
    const CurveFitReport report = FitCurves(chain.document, 0);
    REQUIRE(report.tracksLifted == 1u);
    REQUIRE(chain.track(clip, move).interp == Interpolation::Hermite);
    REQUIRE(chain.track(clip, move).times.size() >= 3u);
    INFO("corner looping " << corner(chain) << " open " << corner(open));
    CHECK(corner(chain) <= 1e-5f);
    CHECK(corner(open) > 1e-4f);
    CHECK(MeasureKeyError(before, chain.document, 0, {}, true).maxError <= report.tolerance * 1.001f);
}

namespace {

/// Two clips of the smooth move thinned to lines under Warcraft III's rule.
struct Wc3Pair {
    Chain chain;
    u32 move = 0;
    u32 a = 0;
    u32 b = 0;
    Wc3Pair() {
        move = chain.channel(chain.bones[0], Channel::Translation, geom::AttrType::F32x3);
        a = chain.clip(2.0f, ReadRule::Wc3);
        b = chain.clip(2.0f, ReadRule::Wc3);
        const auto f = [](f32 t) { return Vector3f{10.0f * std::sin(2.0f * t), 0.0f, 6.0f * t * t - 3.0f * t}; };
        const auto slope = [](f32 t) { return Vector3f{20.0f * std::cos(2.0f * t), 0.0f, 12.0f * t - 3.0f}; };
        for (const u32 clip : {a, b}) {
            ThinnedVectors(chain, clip, move, {0.0f, 0.5f, 1.0f, 1.5f, 2.0f}, f, slope, 0.1);
        }
    }
};

} // namespace

TEST_CASE("curve fit: under Warcraft III a channel is lifted in every clip", "[wem][curves]") {
    // A third clip keys the channel three times: too few to lift, so it is
    // restated on its chords and plays as it did.
    Wc3Pair pair;
    Chain& chain = pair.chain;
    const u32 c = chain.clip(1.0f, ReadRule::Wc3);
    chain.key<Vector3f>(c, pair.move, {0.0f, 0.5f, 1.0f}, {{0, 0, 0}, {0, 0, 5}, {0, 0, 0}});
    const Document before = chain.document;
    const CurveFitReport report = FitCurves(chain.document, 0);
    CHECK(report.tracksLifted == 2u);
    CHECK(chain.track(pair.a, pair.move).interp == Interpolation::Hermite);
    CHECK(chain.track(pair.b, pair.move).interp == Interpolation::Hermite);
    CHECK(chain.track(c, pair.move).interp == Interpolation::Hermite);
    CHECK(chain.track(c, pair.move).times == before.clips[c].containers[0].subTracks[0].times);
    CHECK(MeasureKeyError(before, chain.document, 0, {c}).maxError <= 1e-4f);
    CHECK(MeasureKeyError(before, chain.document, 0).maxError <= report.tolerance * 1.001f);
}

TEST_CASE("curve fit: under Warcraft III a Step track holds its channel to lines", "[wem][curves]") {
    Wc3Pair pair;
    Chain& chain = pair.chain;
    const u32 c = chain.clip(1.0f, ReadRule::Wc3);
    chain.key<Vector3f>(c, pair.move, {0.0f, 0.5f, 1.0f}, {{0, 0, 0}, {0, 0, 5}, {0, 0, 0}}, Interpolation::Step);
    const Document before = chain.document;
    const CurveFitReport report = FitCurves(chain.document, 0);
    CHECK(report.tracksLifted == 0u);
    CHECK(chain.track(pair.a, pair.move).interp == Interpolation::Linear);
    CHECK(chain.track(pair.a, pair.move).times == before.clips[pair.a].containers[0].subTracks[0].times);
}

TEST_CASE("curve fit: under Warcraft III an animation on its window lifts and stays on it", "[wem][curves]") {
    Wc3Pair pair;
    Chain& chain = pair.chain;
    Clip& clip = chain.document.clips[pair.a];
    clip.native.set("intervalStart", 4000);
    clip.native.set("intervalEnd", 6000);
    // A key of the neighbour past the window's end, which the game never reads.
    SubTrack& track = clip.containers[0].subTracks[0];
    const Vector3f past{-20.0f, 0.0f, 3.0f};
    track.times.push_back(2.4f);
    const u8* bytes = reinterpret_cast<const u8*>(&past);
    track.values.insert(track.values.end(), bytes, bytes + sizeof(past));
    const Document before = chain.document;
    const CurveFitReport report = FitCurves(chain.document, 0);
    const SubTrack& now = chain.track(pair.a, pair.move);
    CHECK(report.tracksLifted == 2u);
    CHECK(KeepsWindow(chain.document.clips[pair.a]));
    CHECK(now.interp == Interpolation::Hermite);
    REQUIRE_FALSE(now.times.empty());
    CHECK(now.times.back() == 2.4f);
    CHECK(MeasureKeyError(before, chain.document, 0).maxError <= report.tolerance * 1.001f);
}

TEST_CASE("curve fit: Refine keeps the tolerance", "[wem][curves]") {
    Chain chain;
    const u32 move = chain.channel(chain.bones[0], Channel::Translation, geom::AttrType::F32x3);
    const u32 clip = chain.clip(2.0f);
    const auto f = [](f32 t) { return Vector3f{10.0f * std::sin(2.0f * t), 0.0f, 6.0f * t * t - 3.0f * t}; };
    const auto slope = [](f32 t) { return Vector3f{20.0f * std::cos(2.0f * t), 0.0f, 12.0f * t - 3.0f}; };
    ThinnedVectors(chain, clip, move, {0.0f, 0.5f, 1.0f, 1.5f, 2.0f}, f, slope, 0.1);
    const Document before = chain.document;
    Chain plain = chain;
    const CurveFitReport base = FitCurves(plain.document, 0);
    CurveFitOptions options;
    options.refine = true;
    const CurveFitReport refined = FitCurves(chain.document, 0, options);
    INFO("keys " << base.keysAfter << " refined " << refined.keysAfter);
    CHECK(refined.tracksLifted == 1u);
    CHECK(MeasureKeyError(before, chain.document, 0, {}, true).maxError <= refined.tolerance * 1.001f);
}

TEST_CASE("curve fit: a long track whose every span fits is done in a moment", "[wem][curves]") {
    // Fitting every pair of its keys over every check between them would be
    // minutes; each key asks for the one span that pays.
    for (const ReadRule rule : {ReadRule::Sc2, ReadRule::Wc3}) {
        Chain chain;
        const u32 move = chain.channel(chain.bones[0], Channel::Translation, geom::AttrType::F32x3);
        const std::size_t keys = 1200;
        const u32 clip = chain.clip(static_cast<f32>(keys - 1) / 30.0f, rule);
        std::vector<f32> times;
        for (std::size_t k = 0; k < keys; ++k) {
            times.push_back(static_cast<f32>(k) / 30.0f);
        }
        chain.key<Vector3f>(clip, move, times, std::vector<Vector3f>(keys, Vector3f{1.0f, 2.0f, 3.0f}));
        std::atomic<u64> told{0};
        CurveFitOptions options;
        options.progress = [&](u32 done, u32 total) {
            CHECK(done <= total);
            told = done;
        };
        const CurveFitReport report = FitCurves(chain.document, 0, options);
        CHECK(report.tracksLifted == 1u);
        CHECK(chain.track(clip, move).times.size() == 2u);
        CHECK(told == keys);
    }
}

TEST_CASE("curve fit: a stopped fit ends there and changes nothing", "[wem][curves]") {
    for (const ReadRule rule : {ReadRule::Sc2, ReadRule::Wc3}) {
        Wc3Pair pair;
        Document& document = pair.chain.document;
        for (Clip& clip : document.clips) {
            clip.readRule = rule;
        }
        const Document before = document;
        u32 asked = 0;
        CurveFitOptions options;
        options.threads = 1;
        options.cancelled = [&] { return ++asked > 10; };
        const CurveFitReport report = FitCurves(document, 0, options);
        // Asked again where the span, the track and the clips after it leave.
        CHECK(asked > 10u);
        CHECK(asked <= 16u);
        CHECK(report.kept.size() == 2u);
        CHECK(report.tracksLifted == 0u);
        for (const u32 clip : {pair.a, pair.b}) {
            CHECK(pair.chain.track(clip, pair.move).interp == Interpolation::Linear);
            CHECK(pair.chain.track(clip, pair.move).values == FindSubTrack(before.clips[clip], pair.move)->values);
        }
    }
}

TEST_CASE("curve fit: a half-lifted channel still reduces", "[wem][curves]") {
    Chain chain;
    const u32 move = chain.channel(chain.bones[0], Channel::Translation, geom::AttrType::F32x3);
    const u32 smooth = chain.clip(1.0f);
    const u32 lines = chain.clip(1.0f);
    const auto f = [](f32 t) { return Vector3f{0.0f, 0.0f, 4.0f * t}; };
    const auto slope = [](f32) { return Vector3f{0.0f, 0.0f, 4.0f}; };
    chain.key<Vector3f>(smooth, move, {0.0f, 0.5f, 1.0f}, HermiteVectors({0.0f, 0.5f, 1.0f}, f, slope),
                        Interpolation::Hermite);
    chain.key<Vector3f>(lines, move, {0.0f, 0.25f, 0.5f, 0.75f, 1.0f},
                        {{0, 0, 0}, {0, 0, 1}, {0, 0, 2}, {0, 0, 3}, {0, 0, 4}});
    ReduceKeys(chain.document, 0);
    CHECK(chain.track(lines, move).times.size() == 2u);
    CHECK(chain.track(smooth, move).times.size() == 2u);
}

TEST_CASE("curve fit: the bake returns the keys and touches nothing else", "[wem][curves]") {
    Chain chain;
    const u32 turn = chain.channel(chain.bones[0], Channel::Rotation, geom::AttrType::Quat);
    const u32 other = chain.channel(chain.bones[1], Channel::Translation, geom::AttrType::F32x3);
    const u32 clip = chain.clip(2.0f);
    // Every frame, thinned as an export thins: the library's own measure.
    ThinnedTurns(
        chain, clip, turn, {0.0f, 0.5f, 1.0f, 1.5f, 2.0f},
        [](f32 t) { return About(25.0f * std::sin(2.5f * t) + 10.0f * t, Vector3f{0.6f, 0.0f, 0.8f}); }, 0.0);
    KeyReduceOptions exported;
    exported.channels = {turn};
    ReduceKeys(chain.document, 0, exported);
    const std::size_t linear = chain.track(clip, turn).times.size();
    // A dense linear track the thinning could cut, outside the bake's scope.
    std::vector<f32> times;
    std::vector<Vector3f> values;
    for (int k = 0; k <= 20; ++k) {
        times.push_back(static_cast<f32>(k) / 10.0f);
        values.push_back(Vector3f{0.0f, 0.0f, 0.1f * static_cast<f32>(k)});
    }
    chain.key<Vector3f>(clip, other, times, values);
    const Document lines = chain.document;
    CurveFitOptions scope;
    scope.channels = {turn};
    const CurveFitReport lifted = FitCurves(chain.document, 0, scope);
    REQUIRE(lifted.tracksLifted == 1u);
    const SubTrack untouched = chain.track(clip, other);
    Diagnostics diagnostics;
    const std::vector<ClipChannels> baked = BakeCurves(chain.document, 0, {}, diagnostics);
    REQUIRE(baked.size() == 1u);
    KeyReduceOptions thin;
    thin.clipChannels = baked;
    thin.clips = {clip};
    thin.channels = {~0u};
    ReduceKeys(chain.document, 0, thin);
    INFO("linear " << linear << " baked " << chain.track(clip, turn).times.size());
    CHECK(chain.track(clip, turn).interp == Interpolation::Linear);
    CHECK(chain.track(clip, turn).times.size() <= linear + linear / 10 + 1);
    CHECK(chain.track(clip, other).values == untouched.values);
    // The lift's ε and the bake's thinning, added.
    const f32 both = lifted.tolerance + 0.001f * 100.0f;
    CHECK(MeasureKeyError(lines, chain.document, 0, {}, true).maxError <= both * 1.01f);
}

TEST_CASE("curve fit: a flipped key bakes", "[wem][curves]") {
    Chain chain;
    const u32 turn = chain.channel(chain.bones[0], Channel::Rotation, geom::AttrType::Quat);
    const u32 clip = chain.clip(1.0f);
    const std::vector<f32> times{0.0f, 0.5f, 1.0f};
    std::vector<Quaternion> turns{About(0, {1, 0, 0}), About(60, {1, 0, 0}), About(100, {1, 0, 0})};
    std::vector<Quaternion> squad = SquadKeys(times, turns);
    // The middle key and its control points stored the other way round.
    for (std::size_t i = 3; i < 6; ++i) {
        squad[i] = Quaternion(-squad[i].x, -squad[i].y, -squad[i].z, -squad[i].w);
    }
    chain.key<Quaternion>(clip, turn, times, squad, Interpolation::Hermite);
    Diagnostics diagnostics;
    BakeCurves(chain.document, 0, {}, diagnostics);
    const SubTrack& baked = chain.track(clip, turn);
    REQUIRE(baked.interp == Interpolation::Linear);
    f32 nearest = 1.0f;
    for (std::size_t k = 0; k + 1 < baked.times.size(); ++k) {
        Quaternion a;
        Quaternion b;
        std::memcpy(&a, baked.values.data() + k * sizeof(Quaternion), sizeof(Quaternion));
        std::memcpy(&b, baked.values.data() + (k + 1) * sizeof(Quaternion), sizeof(Quaternion));
        nearest = std::min(nearest, std::sqrt(std::max(0.0f, 2.0f + 2.0f * a.dot(b))) * 0.5f);
    }
    CHECK(nearest > 0.9f);
}

TEST_CASE("curve fit: a quick turn keyed between milliseconds is baked where the game reads it", "[wem][curves]") {
    // SC2_CURVE_LIFT_DESIGN.md §15.8: a game stamps a key on a whole
    // millisecond, so a line that began at 12.4 ms with the curve's value there
    // played it at 12, and at 3 degrees a millisecond that showed.
    Chain chain;
    const u32 turn = chain.channel(chain.bones[0], Channel::Rotation, geom::AttrType::Quat);
    const u32 clip = chain.clip(0.1f);
    const std::vector<f32> times{0.0f, 0.0252f, 0.0488f, 0.0744f, 0.1f};
    std::vector<Quaternion> turns;
    for (const f32 degrees : {0.0f, 40.0f, 5.0f, 45.0f, 0.0f}) {
        turns.push_back(About(degrees, {1, 0, 0}));
    }
    chain.key<Quaternion>(clip, turn, times, SquadKeys(times, turns), Interpolation::Hermite);
    const Document curves = chain.document;
    for (const f32 grid : {0.0f, 1.0f / 30.0f}) {
        chain.document = curves;
        CurveBakeOptions options;
        options.grid = grid;
        Diagnostics diagnostics;
        BakeCurves(chain.document, 0, options, diagnostics);
        const SubTrack& baked = chain.track(clip, turn);
        REQUIRE(baked.interp == Interpolation::Linear);
        for (std::size_t k = 1; k < baked.times.size(); ++k) {
            CHECK(std::lround(baked.times[k] * 1000.0f) > std::lround(baked.times[k - 1] * 1000.0f));
        }
        Animator was(curves, 0);
        Animator now(chain.document, 0);
        was.normaliseRotations();
        now.normaliseRotations();
        f32 worst = 0.0f;
        for (int ms = 0; ms <= 100; ++ms) {
            Mix mix;
            mix.plays.push_back(Play{clip, static_cast<f32>(ms) / 1000.0f, 1.0f, false});
            Pose a;
            Pose b;
            was.evaluate(mix, a);
            now.evaluate(mix, b);
            const f32 dot = std::fabs(a.local[chain.bones[0]].rotation.dot(b.local[chain.bones[0]].rotation));
            worst = std::max(worst, 2.0f * std::acos(std::min(dot, 1.0f)) * 180.0f / kPi);
        }
        INFO("grid " << grid << ": " << baked.times.size() << " keys, off by " << worst << " degrees");
        CHECK(worst < 0.4f);
    }
}

TEST_CASE("curve fit: a thinned track's tolerance reads from its keys", "[wem][curves]") {
    SubTrack track;
    track.interp = Interpolation::Linear;
    // Keys a frame apart with a bend of 0.3, and one pair two frames apart.
    const std::vector<f32> heights{0.0f, 0.3f, 0.0f, 1.0f, 0.5f};
    for (std::size_t k = 0; k < heights.size(); ++k) {
        track.times.push_back(static_cast<f32>(k == 4 ? 5 : k) / 30.0f);
        const std::vector<u8> bytes = Bytes(Vector3f{0.0f, 0.0f, heights[k]});
        track.values.insert(track.values.end(), bytes.begin(), bytes.end());
    }
    const std::optional<f32> bound = ThinningTolerance(track, geom::AttrType::F32x3);
    REQUIRE(bound.has_value());
    CHECK(std::fabs(*bound - 0.3f) < 1e-5f);
}

TEST_CASE("curve fit: the zergling sample", "[.zergling-fit]") {
    const char* env = std::getenv("WEM_ZERGLING");
    const std::string path = env != nullptr ? env : "C:/Projects/WhiteoutFlakes/resources/samples/zergling_rigged.wem";
    std::optional<Document> loaded = Parser().parse(path);
    REQUIRE(loaded.has_value());
    std::vector<f32> percents = {0.25f, 0.5f, 1.0f};
    if (const char* list = std::getenv("WEM_FIT_PERCENTS")) {
        percents.clear();
        std::istringstream in(list);
        for (std::string item; std::getline(in, item, ',');)
            percents.push_back(std::stof(item));
    }
    for (const f32 percent : percents) {
        Document document = *loaded;
        CurveFitOptions options;
        options.heightShare = percent / 100.0f;
        options.screen = std::getenv("WEM_FIT_NO_SCREEN") == nullptr;
        const auto start = std::chrono::steady_clock::now();
        const CurveFitReport report = FitCurves(document, 0, options);
        const f64 seconds = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
        const KeyReduceReport measured = MeasureKeyError(*loaded, document, 0, {}, true);
        std::cout << "[zergling fit] " << percent << (options.screen ? "%: keys " : "% unscreened: keys ") << report.keysBefore << " -> " << report.keysAfter
                  << "; lifted " << report.tracksLifted << ", left " << report.tracksLeft << "; split "
                  << report.splitKeys << "; values of the lifted " << report.valuesBefore << " -> "
                  << report.valuesAfter << "; repaired " << report.repaired.size() << ", kept "
                  << report.kept.size() << "; worst " << measured.maxError / report.tolerance << " of the tolerance; "
                  << seconds << " s" << std::endl;
        CHECK(measured.maxError <= report.tolerance * 1.001f);

        // §12 B3's bar: the editor redraws an `Sc2` document through the
        // `.m3` converter, whose halving bake is all a lift changes of it.
        if (percent != 0.5f)
            continue;
        const M3Converter m3;
        auto timed = [&m3](const Document& from) {
            const auto begin = std::chrono::steady_clock::now();
            for (int run = 0; run < 3; ++run)
                REQUIRE(m3.exportToBytes(from, ProfileId::Sc2).ok());
            return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count() / 3.0;
        };
        const f64 linearMs = timed(*loaded);
        const f64 liftedMs = timed(document);
        std::cout << "[zergling fit] the .m3 conversion a redraw makes: linear " << linearMs << " ms, lifted "
                  << liftedMs << " ms" << std::endl;
    }
}

/// §12 B7: custom `.mdx` lifted at the default, the mesh within ε, and the
/// written file read back the same: as close to the lifted document as an
/// unlifted round trip comes to the original, and its curves all kept. Prints
/// the corpus's totals, the figures its default is recorded from.
TEST_CASE("curve fit: the Warcraft III corpus sweep", "[.wc3-fit-corpus]") {
    const auto files = test::gather("WEM_MDX_CORPUS_DIR", ".mdx", {"MDL", "Wc3Mdx"});
    if (files.empty())
        SKIP("MDX corpus not found");
    // Every file at a stride, so a limit still spans the corpus; a Reforged
    // model of many megabytes takes minutes and says nothing a small one
    // does not.
    const std::size_t limit = test::sweepLimit(files.size(), 80);
    const std::size_t stride = std::max<std::size_t>(1, files.size() / std::max<std::size_t>(limit, 1));
    const char* cap = std::getenv("WEM_FIT_MAX_BYTES");
    const std::uintmax_t maxBytes = cap != nullptr ? std::strtoull(cap, nullptr, 10) : 2u << 20;
    const f32 percent = std::getenv("WEM_FIT_PERCENT") != nullptr ? std::stof(std::getenv("WEM_FIT_PERCENT")) : 0.5f;
    const bool trace = std::getenv("WEM_FIT_TRACE") != nullptr;
    const MdxConverter converter;
    u64 keysBefore = 0, keysAfter = 0, valuesBefore = 0, valuesAfter = 0;
    u32 lifted = 0, left = 0, fitted = 0, kept = 0, swept = 0;
    f64 seconds = 0.0, worst = 0.0;
    for (std::size_t i = 0; i < files.size() && swept < limit; i += stride) {
        std::error_code sizeError;
        if (test::isKnownBad(files[i]) || std::filesystem::file_size(files[i], sizeError) > maxBytes)
            continue;
        ++swept;
        const std::vector<u8> bytes = test::readCorpusFile(files[i]);
        Result<Document> imported = converter.importFromBytes(std::span<const u8>(bytes.data(), bytes.size()));
        if (!imported.ok() || imported->models.empty() || imported->clips.empty())
            continue;
        const Document& original = *imported;
        const ProfileId profile = original.defaultProfile;
        INFO(test::pathText(files[i].filename()));
        Document document = original;
        CurveFitOptions options;
        options.heightShare = percent / 100.0f;
        const auto start = std::chrono::steady_clock::now();
        const CurveFitReport report = FitCurves(document, 0, options);
        const f64 took = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
        seconds += took;
        if (trace) {
            // The median gap between linear keys: a file thinned from the
            // frame grid lifts, one keyed by hand at its poses does not.
            std::vector<f32> gaps;
            for (const Clip& clip : original.clips)
                for (const SubTrackContainer& container : clip.containers)
                    for (const SubTrack& track : container.subTracks)
                        for (std::size_t k = 1; track.interp == Interpolation::Linear && k < track.times.size(); ++k)
                            gaps.push_back(track.times[k] - track.times[k - 1]);
            std::nth_element(gaps.begin(), gaps.begin() + gaps.size() / 2, gaps.end());
            std::cout << "  " << test::pathText(files[i].filename()) << ": median gap "
                      << (gaps.empty() ? 0.0f : 1000.0f * gaps[gaps.size() / 2]) << " ms; keys " << report.keysBefore
                      << " -> " << report.keysAfter << ", lifted " << report.tracksLifted << ", left "
                      << report.tracksLeft << ", animations kept " << report.kept.size() << " of "
                      << original.clips.size() << ", " << took << " s" << std::endl;
        }
        if (report.tracksLifted == 0)
            continue;
        ++fitted;
        keysBefore += report.keysBefore;
        keysAfter += report.keysAfter;
        valuesBefore += report.valuesBefore;
        valuesAfter += report.valuesAfter;
        lifted += report.tracksLifted;
        left += report.tracksLeft;
        kept += static_cast<u32>(report.kept.size());
        const KeyReduceReport mesh = MeasureKeyError(original, document, 0);
        worst = std::max(worst, static_cast<f64>(mesh.maxError / report.tolerance));
        CHECK(mesh.maxError <= report.tolerance * 1.001f);

        // The writer's own loss, from the unlifted file, is the bar.
        Result<std::vector<u8>> plain = converter.exportToBytes(original, profile);
        Result<std::vector<u8>> written = converter.exportToBytes(document, profile);
        REQUIRE(plain.ok());
        REQUIRE(written.ok());
        Result<Document> plainBack = converter.importFromBytes(std::span<const u8>(plain->data(), plain->size()));
        Result<Document> back = converter.importFromBytes(std::span<const u8>(written->data(), written->size()));
        REQUIRE(plainBack.ok());
        REQUIRE(back.ok());
        if (back->clips.size() != document.clips.size() || plainBack->clips.size() != original.clips.size()) {
            WARN("clip count changed on the round trip");
            continue;
        }
        const f32 floor = MeasureKeyError(original, *plainBack, 0).maxError;
        const f32 trip = MeasureKeyError(document, *back, 0).maxError;
        CHECK(trip <= floor + 1e-4f * report.tolerance / options.heightShare);
        // Every curve comes back a curve; a constant one, which the reader
        // keeps as its one key, plays the same.
        std::ostringstream lost;
        for (std::size_t c = 0; c < document.clips.size(); ++c) {
            for (const SubTrackContainer& container : document.clips[c].containers) {
                for (const SubTrack& track : container.subTracks) {
                    if (track.interp != Interpolation::Hermite && track.interp != Interpolation::Bezier)
                        continue;
                    const SubTrack* read = FindSubTrack(back->clips[c], track.channel);
                    if (read == nullptr || (read->interp != track.interp && read->times.size() > 1))
                        lost << " '" << document.clips[c].name << "' channel " << track.channel << " ("
                             << track.times.size() << " keys)";
                }
            }
        }
        INFO("curves lost:" << lost.str());
        CHECK(lost.str().empty());
    }
    std::cout << "[wc3 fit corpus] " << percent << "%: " << fitted << " models lifted of " << swept << "; keys "
              << keysBefore << " -> " << keysAfter << "; values of the lifted " << valuesBefore << " -> "
              << valuesAfter << "; lifted " << lifted << ", left " << left << ", animations kept " << kept
              << "; worst " << worst << " of the tolerance; " << seconds << " s" << std::endl;
    CHECK(fitted > 0);
}
