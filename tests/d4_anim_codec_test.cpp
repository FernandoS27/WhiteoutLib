// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// Animation sampling, held to Diablo IV.exe 3.3.0's own code: the Flakes
// repository's tools/d4_oracle/record_anim.py ran Anim_SampleBonePRS and
// Anim_BlendCurveWeight under Unicorn, on permutations of shipped files and on
// three synthetic ones (index width 4, value widths 1 and 2, which no shipped
// curve has), and stored every float as its bit pattern; record_pose.py ran
// PRS_Lerp_q (the switch blend) and PRS_Compose_q (the world pose) the same way.
//
// The port matches bit for bit except where the game calls the C library: a
// slerp whose keys meet below a dot of 0.95 (sinf) and the exponential blend
// curve (powf). The oracle runs the CRT's SSE2 path, since Unicorn has no AVX;
// this test's C library, and the game on an FMA3 CPU, may round those
// differently, so there the words are held to kLibmUlps.

#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/gltf/json.h>
#include <whiteout/sno/d4/animation.h>
#include <whiteout/sno/d4/game.h>

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "d4_install.h"

using namespace whiteout;
using namespace whiteout::sno;
using namespace whiteout::sno::d4;
namespace json = whiteout::models::gltf::json;

namespace {

constexpr u32 kLibmUlps = 8;

std::string readGolden(const char* name = "anim_golden.json") {
    std::ifstream in(std::filesystem::path(WHITEOUT_TEST_SOURCE_DIR) / "data" / "d4" / name, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::vector<u32> words(const std::string& hex) {
    std::vector<u32> out;
    for (size_t i = 0; i + 8 <= hex.size(); i += 8)
        out.push_back(static_cast<u32>(std::strtoul(hex.substr(i, 8).c_str(), nullptr, 16)));
    return out;
}

u32 word(const std::string& hex) {
    return words(hex).at(0);
}

std::vector<u8> bytes(const std::string& hex) {
    std::vector<u8> out;
    for (size_t i = 0; i + 2 <= hex.size(); i += 2)
        out.push_back(static_cast<u8>(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16)));
    return out;
}

/// Distance in representable floats.
u32 ulps(u32 a, u32 b) {
    auto ordered = [](u32 v) { return (v & 0x80000000u) ? static_cast<i64>(0x80000000u) - (v & 0x7FFFFFFFu) : static_cast<i64>(0x80000000u) + v; };
    i64 const d = ordered(a) - ordered(b);
    return static_cast<u32>(d < 0 ? -d : d);
}

struct Tally {
    u64 words = 0, exact = 0, bounded = 0;
    u32 worstUlps = 0;
    std::vector<std::string> differences;
};

/// Sample @p perm at every golden time of @p e and compare each chosen bone's
/// ten words. A slerp permutation's rotation may differ by kLibmUlps.
void compare(const json::Value& e, const Permutation& perm, const std::string& label, Tally& tally) {
    auto curves = decodeCurves(perm);
    REQUIRE(curves);
    bool const slerp = (perm.flags & 0x40u) != 0;
    const json::Value& times = e.arrayOf("times");
    const json::Value& frames = e.arrayOf("frames");
    const json::Value& targets = e.arrayOf("targets");
    const json::Value& samples = e.arrayOf("samples");
    const json::Value& bones = e.arrayOf("bones");
    std::vector<SampledBone> out;
    for (size_t k = 0; k < times.size(); ++k) {
        f32 const t = std::bit_cast<f32>(word(times.at(k).asString()));
        FrameTarget const ft = frameAt(perm, t);
        CHECK(std::bit_cast<u32>(ft.frame) == word(frames.at(k).asString()));
        CHECK(ft.target == static_cast<i32>(targets.at(k).asNumber()));
        samplePermutation(perm, *curves, t, out);
        for (size_t i = 0; i < bones.size(); ++i) {
            size_t const b = static_cast<size_t>(bones.at(i).asNumber());
            REQUIRE(b < out.size());
            const Prs& p = out[b].prs;
            f32 const got[10] = {p.q.x, p.q.y, p.q.z, p.q.w, p.translation.x, p.translation.y, p.translation.z,
                                 p.scale.x, p.scale.y, p.scale.z};
            std::vector<u32> const want = words(samples.at(k).at(i).asString());
            REQUIRE(want.size() == 10);
            for (size_t w = 0; w < 10; ++w) {
                u32 const g = std::bit_cast<u32>(got[w]);
                ++tally.words;
                if (g == want[w]) {
                    ++tally.exact;
                    continue;
                }
                u32 const d = ulps(g, want[w]);
                tally.worstUlps = std::max(tally.worstUlps, d);
                if (slerp && w < 4 && d <= kLibmUlps) {
                    ++tally.bounded;
                    continue;
                }
                if (tally.differences.size() < 12) {
                    std::ostringstream s;
                    s << label << " bone " << b << " time " << t << " word " << w << ": got " << std::hex << g
                      << " want " << want[w];
                    tally.differences.push_back(s.str());
                }
            }
        }
    }
}

void report(const Tally& tally) {
    for (const std::string& d : tally.differences)
        UNSCOPED_INFO(d);
    INFO(tally.words << " words, " << tally.exact << " exact, " << tally.bounded << " within " << kLibmUlps
                     << " ulps (worst " << tally.worstUlps << ")");
    CHECK(tally.differences.empty());
    CHECK(tally.exact + tally.bounded == tally.words);
}

json::ParseResult golden() {
    auto doc = json::Parse(readGolden());
    REQUIRE(doc.ok());
    return doc;
}

} // namespace

TEST_CASE("D4 animation: Anim_BlendCurveWeight over its 4 curves", "[d4]") {
    auto doc = golden();
    const json::Value& curves = doc.value->arrayOf("blendCurves");
    REQUIRE(curves.size() == 4);
    for (size_t c = 0; c < curves.size(); ++c) {
        const json::Value& e = curves.at(c);
        i32 const curve = static_cast<i32>(e.numberOf("curve"));
        const json::Value& in = e.arrayOf("inputs");
        const json::Value& out = e.arrayOf("outputs");
        REQUIRE(in.size() == 33);
        for (size_t i = 0; i < in.size(); ++i) {
            f32 const x = std::bit_cast<f32>(word(in.at(i).asString()));
            u32 const got = std::bit_cast<u32>(blendCurveWeight(x, curve));
            u32 const want = word(out.at(i).asString());
            INFO("curve " << curve << " x " << x);
            // The exponential curve's powf is the C library's.
            if (curve == 3)
                CHECK(ulps(got, want) <= kLibmUlps);
            else
                CHECK(got == want);
        }
    }
}

namespace {

Prs prsOf(const std::string& hex) {
    std::vector<u32> const w = words(hex);
    REQUIRE(w.size() == 10);
    auto f = [&](size_t i) { return std::bit_cast<f32>(w[i]); };
    return {{f(0), f(1), f(2), f(3)}, {f(4), f(5), f(6)}, {f(7), f(8), f(9)}};
}

std::vector<u32> wordsOf(const Prs& p) {
    return {std::bit_cast<u32>(p.q.x),           std::bit_cast<u32>(p.q.y),           std::bit_cast<u32>(p.q.z),
            std::bit_cast<u32>(p.q.w),           std::bit_cast<u32>(p.translation.x), std::bit_cast<u32>(p.translation.y),
            std::bit_cast<u32>(p.translation.z), std::bit_cast<u32>(p.scale.x),       std::bit_cast<u32>(p.scale.y),
            std::bit_cast<u32>(p.scale.z)};
}

} // namespace

// The switch blend and the world composition, from tools/d4_oracle/record_pose.py.
TEST_CASE("D4 animation: PRS_Lerp_q and PRS_Compose_q match Diablo IV.exe", "[d4]") {
    auto doc = json::Parse(readGolden("pose_golden.json"));
    REQUIRE(doc.ok());
    const json::Value& lerps = doc.value->arrayOf("lerp");
    const json::Value& worlds = doc.value->arrayOf("world");
    REQUIRE(lerps.size() == 64);
    REQUIRE(worlds.size() == 64);
    u32 worst = 0;
    for (size_t i = 0; i < lerps.size(); ++i) {
        const json::Value& e = lerps.at(i);
        Prs const from = prsOf(e.stringOf("from")), to = prsOf(e.stringOf("to"));
        f32 const t = std::bit_cast<f32>(word(e.stringOf("t")));
        std::vector<u32> const got = wordsOf(blendPrs(from, to, t));
        std::vector<u32> const want = words(e.stringOf("out"));
        for (size_t w = 0; w < 10; ++w) {
            INFO("blend " << i << " word " << w);
            // A rotation that reaches the slerp's sinf is held to kLibmUlps.
            if (w < 4) {
                worst = std::max(worst, ulps(got[w], want[w]));
                CHECK(ulps(got[w], want[w]) <= kLibmUlps);
            } else {
                CHECK(got[w] == want[w]);
            }
        }
    }
    for (size_t i = 0; i < worlds.size(); ++i) {
        const json::Value& e = worlds.at(i);
        std::vector<u32> const got = wordsOf(composeWorld(prsOf(e.stringOf("parent")), prsOf(e.stringOf("local"))));
        INFO("world " << i);
        CHECK(got == words(e.stringOf("out")));
    }
    INFO("worst blend rotation " << worst << " ulps");
    CHECK(worst <= kLibmUlps);
}

TEST_CASE("D4 animation: synthetic permutations match Diablo IV.exe", "[d4]") {
    auto doc = golden();
    const json::Value& synth = doc.value->arrayOf("synthetic");
    REQUIRE(synth.size() == 3);
    Tally tally;
    for (size_t i = 0; i < synth.size(); ++i) {
        const json::Value& e = synth.at(i);
        std::vector<std::vector<u8>> t, r, s;
        for (size_t b = 0; b < e.arrayOf("translation").size(); ++b) {
            t.push_back(bytes(e.arrayOf("translation").at(b).asString()));
            r.push_back(bytes(e.arrayOf("rotation").at(b).asString()));
            s.push_back(bytes(e.arrayOf("scale").at(b).asString()));
        }
        Permutation perm;
        perm.flags = e.u32Of("flags");
        perm.keyframeCount = static_cast<i32>(e.numberOf("keyframes"));
        perm.fps = std::bit_cast<f32>(word(e.stringOf("fps")));
        perm.scaleTable = e.boolOf("scaleTable");
        for (size_t b = 0; b < t.size(); ++b)
            perm.curves.push_back({t[b], r[b], s[b]});
        compare(e, perm, e.stringOf("name"), tally);
    }
    report(tally);
}

TEST_CASE("D4 animation: shipped permutations match Diablo IV.exe", "[d4][install]") {
    auto install = test::d4::openInstall();
    if (!install) {
        WARN("no Diablo IV install; set WHITEOUT_CASC_D4");
        return;
    }
    if (!install->pinned()) {
        WARN("Diablo IV " << install->build << " is not " << test::d4::kPinnedBuild << ": MADE NO CLAIMS");
        return;
    }
    auto game = test::d4::openGame(*install);
    REQUIRE(game);
    auto doc = golden();
    const json::Value& perms = doc.value->arrayOf("permutations");
    REQUIRE(perms.size() == 18);
    Tally tally;
    for (size_t i = 0; i < perms.size(); ++i) {
        const json::Value& e = perms.at(i);
        // base:meta\Animation\<name>.ani
        std::string name = e.stringOf("path");
        name = name.substr(name.find_last_of('\\') + 1);
        name = name.substr(0, name.rfind('.'));
        INFO(name);
        const TocEntry* entry = game->find(SnoGroup::Animation, name);
        REQUIRE(entry);
        auto anim = game->animation(entry->snoId);
        REQUIRE(anim);
        size_t const index = static_cast<size_t>(e.numberOf("permutation"));
        REQUIRE(index < anim->permutations.size());
        const Permutation& perm = anim->permutations[index];
        CHECK(perm.flags == e.u32Of("flags"));
        CHECK(perm.keyframeCount == static_cast<i32>(e.numberOf("keyframes")));
        CHECK(std::bit_cast<u32>(perm.fps) == word(e.stringOf("fps")));
        CHECK(perm.scaleTable == e.boolOf("scaleTable"));
        compare(e, perm, name + "|" + std::to_string(index), tally);
    }
    report(tally);
}
