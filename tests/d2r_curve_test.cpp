// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// Animation curves, held to D2R.exe's own code: tools/d2r_oracle/record_curves.py
// ran the curve table's callbacks, the evaluator (sub_140E1B3C0) and the track
// sampler (sub_140E1BDA0) under Unicorn on curves of shipped files, and stored
// every float as its bit pattern. The port matches all of them bit for bit.
//
// One read is not D2R's to decide: for a short looping curve the knot window
// tests a stack slot it has not written yet (sub_140E1DAC0's repeated-last-knot
// nudge). The recorder fills the emulated stack with NaN, so the goldens take
// the "unequal" branch, as the port does; in the game, stale stack could add
// 1e-5 to a knot there, a few ulps in the sample.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <whiteout/models/d2r/d2r.h>
#include <whiteout/models/gltf/json.h>

#include "../src/whiteout/models/d2r/curves.h"
#include "../src/whiteout/models/d2r/granny_file.h"
#include "../src/whiteout/models/d2r/granny_layout.h"
#include "d2r_install.h"

using namespace whiteout;
using namespace whiteout::models::d2r;
using detail::GrannyFile;
namespace L = detail::layout;
namespace json = whiteout::models::gltf::json;

namespace {

constexpr u32 kUntouched = 0x7FBADBAD; // what the recorder prefilled outputs with

std::vector<u32> words(const std::string& hex) {
    std::vector<u32> out;
    for (std::size_t i = 0; i + 8 <= hex.size(); i += 8) {
        out.push_back(static_cast<u32>(std::strtoul(hex.substr(i, 8).c_str(), nullptr, 16)));
    }
    return out;
}

f32 real(const std::string& hex) {
    const u32 b = words(hex).at(0);
    f32 v;
    std::memcpy(&v, &b, 4);
    return v;
}

std::vector<u32> bitsOf(const f32* v, std::size_t n) {
    std::vector<u32> out(n);
    std::memcpy(out.data(), v, n * 4);
    return out;
}

std::string hexOf(const std::vector<u32>& v) {
    std::ostringstream s;
    s << std::hex;
    for (u32 w : v) {
        s << w << ' ';
    }
    return s.str();
}

u64 refAt(const GrannyFile& f, u64 arraySlot, u32 i) {
    const GrannyFile::Array a = f.array(arraySlot);
    return i < a.count ? f.ref(a.data + u64{i} * 8) : GrannyFile::kNull;
}

/// The variant slot a golden names: animation, its track group, then a track's channel.
u64 curveSlot(const GrannyFile& f, const json::Value& c) {
    const u64 animation = refAt(f, f.rootObject() + L::file::Animations, c.u32Of("clip"));
    const u64 group = refAt(f, animation + L::animation::TrackGroups, c.u32Of("group"));
    const u32 track = c.u32Of("track");
    if (c.stringOf("kind") == "vector") {
        const GrannyFile::Array a = f.array(group + L::track_group::VectorTracks);
        return track < a.count
                   ? a.data + u64{track} * L::vector_track::Stride + L::vector_track::Curve
                   : GrannyFile::kNull;
    }
    const GrannyFile::Array a = f.array(group + L::track_group::TransformTracks);
    if (track >= a.count) {
        return GrannyFile::kNull;
    }
    const u64 t = a.data + u64{track} * L::transform_track::Stride;
    const std::string& channel = c.stringOf("channel");
    return t + (channel == "position"      ? L::transform_track::Position
                : channel == "orientation" ? L::transform_track::Orientation
                                           : L::transform_track::ScaleShear);
}

std::vector<f32> identityFor(const std::string& channel, u32 dim) {
    if (channel == "orientation") {
        return {0.0f, 0.0f, 0.0f, 1.0f};
    }
    if (channel == "scaleShear") {
        return {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    }
    return std::vector<f32>(std::max<u32>(dim, 3), 0.0f);
}

struct Files {
    const storages::casc::Storage& storage;
    std::map<std::string, std::vector<u8>> bytes;

    const std::vector<u8>& get(const std::string& path) {
        auto it = bytes.find(path);
        if (it == bytes.end()) {
            it = bytes.emplace(path, test::d2r::readInstallFile(storage, path)).first;
        }
        return it->second;
    }
};

} // namespace

TEST_CASE("D2R curves: every golden matches D2R.exe bit for bit", "[d2r][install]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    auto doc = json::Parse(test::d2r::readTestData("curve_golden.json"));
    REQUIRE(doc.ok());
    const json::Value& curves = doc.value->arrayOf("curves");
    REQUIRE(curves.size() == 341);

    Files files{*storage, {}};
    std::map<std::string, GrannyFile> grannies;
    std::map<std::string, u32> perFormat, mismatches;
    std::vector<std::string> firstDifferences;
    u64 floats = 0;
    for (std::size_t i = 0; i < curves.size(); ++i) {
        const json::Value& c = curves.at(i);
        const std::string& path = c.stringOf("path");
        INFO(path << " clip " << c.stringOf("clipName") << " track " << c.stringOf("trackName")
                  << " " << c.stringOf("channel") << " " << c.stringOf("formatName"));
        auto g = grannies.find(path);
        if (g == grannies.end()) {
            g = grannies.emplace(path, GrannyFile{}).first;
            std::string why;
            REQUIRE(g->second.read(files.get(path), &why));
        }
        const GrannyFile& file = g->second;
        detail::Curve curve;
        std::string why;
        REQUIRE(detail::decodeCurve(file, curveSlot(file, c), curve, &why));
        REQUIRE(static_cast<u32>(curve.format) == c.u32Of("format"));
        REQUIRE(curve.degree == c.u32Of("degree"));
        ++perFormat[c.stringOf("formatName")];
        bool same = true;
        auto expect = [&](bool ok, const std::string& what) {
            if (!ok) {
                if (firstDifferences.size() < 12) {
                    firstDifferences.push_back(path + " " + c.stringOf("clipName") + " " +
                                               c.stringOf("trackName") + " " +
                                               c.stringOf("formatName") + ": " + what);
                }
                same = false;
            }
        };

        const i32 n = curve.knotCount;
        expect(curve.dimension == static_cast<i32>(c.u32Of("dimension")), "dimension");
        expect(n == static_cast<i32>(c.numberOf("knotCount")), "knot count");

        const u32 evalDim = c.u32Of("evalDimension");
        const std::vector<f32> identity = identityFor(c.stringOf("channel"), evalDim);
        const std::size_t rows = static_cast<std::size_t>(std::max(n, 1));
        std::vector<f32> knots(rows),
            controls(rows * std::max<u32>(static_cast<u32>(curve.dimension), evalDim));
        std::fill(knots.begin(), knots.end(), std::bit_cast<f32>(kUntouched));
        std::fill(controls.begin(), controls.end(), std::bit_cast<f32>(kUntouched));
        detail::extractKnotValues(curve, 0, n, knots.data(), controls.data(), identity.data());
        const auto knotBits = bitsOf(knots.data(), knots.size()),
                   controlBits = bitsOf(controls.data(), controls.size());
        expect(knotBits == words(c.stringOf("knots")), "knots: " + hexOf(knotBits));
        expect(controlBits == words(c.stringOf("controls")), "controls: " + hexOf(controlBits));
        floats += knots.size() + controls.size();

        const json::Value& times = c.arrayOf("times");
        const json::Value& findKnot = c.arrayOf("findKnot");
        const json::Value& frames = c.arrayOf("frames");
        const f32 duration = real(c.stringOf("duration"));
        const f32 step = real(c.stringOf("timeStep"));
        const std::vector<u32> noLoop = words(c.stringOf("noLoop")),
                               loop = words(c.stringOf("loop"));
        for (std::size_t k = 0; k < times.size(); ++k) {
            const f32 t = real(times.at(k).asString());
            expect(detail::findKnot(curve, t) == static_cast<i32>(findKnot.at(k).asNumber()),
                   "findKnot at " + times.at(k).asString());
            for (bool looping : {false, true}) {
                const detail::SampleParams p = detail::sampleParams(duration, step, t, looping);
                expect(p.time == t && p.frameIndex == static_cast<i32>(frames.at(k).asNumber()),
                       "params");
                std::vector<f32> out(evalDim, std::bit_cast<f32>(kUntouched));
                detail::evaluateCurve(p, static_cast<i32>(evalDim), curve, out.data(),
                                      identity.data(), c.boolOf("normalize"));
                const std::vector<u32>& want = looping ? loop : noLoop;
                const std::vector<u32> got = bitsOf(out.data(), evalDim);
                const std::vector<u32> expected(
                    want.begin() + static_cast<std::ptrdiff_t>(k * evalDim),
                    want.begin() + static_cast<std::ptrdiff_t>((k + 1) * evalDim));
                expect(got == expected, std::string(looping ? "loop" : "no loop") + " at " +
                                            times.at(k).asString() + ": " + hexOf(got) + "vs " +
                                            hexOf(expected));
                floats += evalDim;
            }
        }
        if (!same) {
            ++mismatches[c.stringOf("formatName")];
        }
    }
    std::ostringstream census;
    for (const auto& [format, count] : perFormat) {
        census << "  " << format << ": " << count << (mismatches.count(format) ? " MISMATCHED" : "")
               << "\n";
    }
    WARN(curves.size() << " curves, " << floats << " floats compared:\n" << census.str());
    for (const std::string& d : firstDifferences) {
        UNSCOPED_INFO(d);
    }
    CHECK(mismatches.empty());
}

TEST_CASE("D2R curves: Fallen's walk tracks match D2R.exe's track sampler", "[d2r][install]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    auto doc = json::Parse(test::d2r::readTestData("curve_golden.json"));
    REQUIRE(doc.ok());
    const json::Value* found = doc.value->find("tracks");
    REQUIRE(found != nullptr);
    const json::Value& golden = *found;
    Parser parser;
    auto set =
        parser.parseAnimations(test::d2r::readInstallFile(*storage, golden.stringOf("path")));
    REQUIRE(set.has_value());
    const u32 clip = golden.u32Of("clip");
    REQUIRE(set->clips()[clip].name == golden.stringOf("clipName"));
    std::string why;
    REQUIRE(set->prepare(clip, &why));

    // The golden holds every track with a sampled channel and one constant track
    // per mix of channel modes; the pose binds just those.
    const json::Value& tracks = golden.arrayOf("tracks");
    const std::vector<std::string> names = set->boneTracks(clip);
    REQUIRE(names.size() == golden.u32Of("trackCount"));
    std::vector<i32> binding(tracks.size());
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        const u32 index = tracks.at(i).u32Of("index");
        REQUIRE(index < names.size());
        REQUIRE(names[index] == tracks.at(i).stringOf("name"));
        binding[i] = static_cast<i32>(index);
    }
    const json::Value& times = golden.arrayOf("times");
    std::vector<BoneTransform> pose(tracks.size());
    u32 mismatched = 0;
    for (bool looping : {false, true}) {
        for (std::size_t k = 0; k < times.size(); ++k) {
            set->sample(clip, real(times.at(k).asString()), looping, binding, pose);
            for (std::size_t i = 0; i < tracks.size(); ++i) {
                const std::vector<u32> want =
                    words(tracks.at(i).stringOf(looping ? "loop" : "noLoop"));
                const BoneTransform& b = pose[i];
                std::vector<u32> got = {b.flags};
                for (u32 bits : bitsOf(b.position.data.data(), 3)) {
                    got.push_back(bits);
                }
                for (u32 bits : bitsOf(b.orientation.data.data(), 4)) {
                    got.push_back(bits);
                }
                for (u32 bits : bitsOf(b.scaleShear.data(), 9)) {
                    got.push_back(bits);
                }
                const std::vector<u32> expected(want.begin() + static_cast<std::ptrdiff_t>(k * 17),
                                                want.begin() +
                                                    static_cast<std::ptrdiff_t>((k + 1) * 17));
                if (got != expected) {
                    ++mismatched;
                    UNSCOPED_INFO(tracks.at(i).stringOf("name")
                                  << (looping ? " loop" : " no loop") << " at "
                                  << times.at(k).asString() << ": " << hexOf(got) << "vs "
                                  << hexOf(expected));
                }
            }
        }
    }
    CHECK(mismatched == 0);
}

TEST_CASE("D2R curves: Fallen walks", "[d2r][install]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    Parser parser;
    auto set = parser.parseAnimations(test::d2r::readInstallFile(
        *storage, "data:data/hd/character/enemy/fallen1/animation/combined.animations"));
    REQUIRE(set.has_value());
    const auto clip = set->find("walk");
    REQUIRE(clip.has_value());
    CHECK(set->clips()[*clip].rootAccumulation == 6); // sorted, variable delta: D2R's mode 2
    const std::vector<std::string> names = set->boneTracks(*clip);
    std::vector<i32> binding(names.size());
    for (std::size_t i = 0; i < names.size(); ++i) {
        binding[i] = static_cast<i32>(i);
    }
    std::vector<BoneTransform> start(names.size()), middle(names.size());
    const f32 duration = set->clips()[*clip].duration;
    set->sample(*clip, 0.0f, true, binding, start);
    set->sample(*clip, duration * 0.5f, true, binding, middle);
    u32 moved = 0;
    for (std::size_t i = 0; i < names.size(); ++i) {
        f32 d = 0.0f;
        for (u32 k = 0; k < 4; ++k) {
            d = std::max(d,
                         std::fabs(start[i].orientation.data[k] - middle[i].orientation.data[k]));
        }
        for (u32 k = 0; k < 3; ++k) {
            d = std::max(d, std::fabs(start[i].position.data[k] - middle[i].position.data[k]));
        }
        moved += d > 1e-3f;
    }
    INFO(moved << " of " << names.size() << " tracks move between the start and the middle");
    CHECK(moved >= 20);
}

TEST_CASE("D2R curves: a set without the clip, or with no data, samples nothing", "[d2r]") {
    AnimationSet empty;
    std::vector<BoneTransform> pose(2);
    pose[0].position.x = 7.0f;
    const std::vector<i32> binding = {0, -1};
    empty.sample(0, 0.0f, false, binding, pose);
    CHECK(pose[0].position.x == 7.0f);
    std::string why;
    CHECK_FALSE(empty.prepare(0, &why));
    CHECK_FALSE(why.empty());
}
