// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// The Diablo IV appearance view over three files of the install: a monster
// (FallenShaman), a player body (barM_base00) and a SpeedTree (format 29). The
// counts were read by hand from the parsed tree, not through the view, and are
// pinned for test::d4::kPinnedBuild.

#include <catch2/catch_test_macros.hpp>

#include <whiteout/sno/d4/appearance.h>
#include <whiteout/sno/d4/game.h>

#include "d4_install.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::sno;
using namespace whiteout::sno::d4;

namespace {

std::optional<test::d4::Install>& install() {
    static std::optional<test::d4::Install> i = test::d4::openInstall();
    return i;
}

const Game* game() {
    static std::optional<Game> g = [] {
        std::optional<Game> out;
        if (install() && install()->pinned()) {
            out = test::d4::openGame(*install());
        }
        return out;
    }();
    return g ? &*g : nullptr;
}

bool skip() {
    if (!install()) {
        WARN("no Diablo IV install (set WHITEOUT_CASC_D4): MADE NO CLAIMS");
        return true;
    }
    if (!install()->pinned()) {
        WARN("Diablo IV build " << install()->build << " is not " << test::d4::kPinnedBuild << ": MADE NO CLAIMS");
        return true;
    }
    return false;
}

/// The appearance by name, read with no issues.
std::optional<Appearance> load(const char* name, i32 expectId) {
    REQUIRE(game());
    const TocEntry* e = game()->find(SnoGroup::Appearance, name);
    REQUIRE(e);
    CHECK(e->snoId == expectId);
    std::vector<std::string> issues;
    auto app = game()->appearance(e->snoId, &issues);
    INFO(name << ": " << (issues.empty() ? "" : issues[0]));
    CHECK(issues.empty());
    return app;
}

bool near(f32 a, f32 b, f32 tol) {
    return std::fabs(a - b) <= tol;
}

/// Every LOD-0 sub-object's decoded positions reproduce its box; skinned
/// vertices index inside their palette and their weights sum to 255; every
/// index stays inside its segment.
void checkGeometry(const Appearance& app) {
    for (const Chunk& ch : app.chunks) {
        for (const SubObject& so : ch.lods[0].subObjects) {
            REQUIRE(so.vertexBuffer >= 0);
            REQUIRE(static_cast<size_t>(so.vertexBuffer) < ch.vertexBuffers.size());
            const VertexBuffer& vb = ch.vertexBuffers[so.vertexBuffer];
            std::span<const u16> const ib = ch.indexBuffers.at(so.indexBuffer).indices;
            Vector3f lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
            for (const Segment& s : so.segments) {
                auto v = decodeVertices(vb, s.firstVertex, s.vertexCount);
                REQUIRE(v.has_value());
                for (const Vector3f& p : v->positions) {
                    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
                }
                size_t badWeights = 0, outsidePalette = 0;
                for (size_t k = 0; k < v->blendWeights.size(); ++k) {
                    int sum = 0;
                    for (int c = 0; c < 4; ++c) {
                        sum += v->blendWeights[k][c];
                        outsidePalette += v->blendWeights[k][c] && v->blendIndices[k][c] >= s.boneIds.size();
                    }
                    badWeights += sum != 255;
                }
                CHECK(badWeights == 0);
                CHECK(outsidePalette == 0);
                REQUIRE(s.indexOffset + s.indexCount <= ib.size());
                CHECK(std::all_of(ib.begin() + s.indexOffset, ib.begin() + s.indexOffset + s.indexCount,
                                  [&](u16 i) { return i < s.vertexCount; }));
            }
            const Aabb& b = so.bounds;
            f32 const tol = 2e-3f * std::max({1.f, std::fabs(b.center.x) + b.extent.x, std::fabs(b.center.y) + b.extent.y,
                                              std::fabs(b.center.z) + b.extent.z});
            INFO("sub-object " << std::hex << so.hash);
            CHECK(near(lo.x, b.center.x - b.extent.x, tol));
            CHECK(near(lo.y, b.center.y - b.extent.y, tol));
            CHECK(near(lo.z, b.center.z - b.extent.z, tol));
            CHECK(near(hi.x, b.center.x + b.extent.x, tol));
            CHECK(near(hi.y, b.center.y + b.extent.y, tol));
            CHECK(near(hi.z, b.center.z + b.extent.z, tol));
        }
    }
}

/// W[i] = W[parent]·P[i] at bind, T·R·S with Hamilton quaternions.
void checkBindChain(const Skeleton& sk) {
    size_t bad = 0;
    for (size_t i = 0; i < sk.bones.size(); ++i) {
        const Bone& b = sk.bones[i];
        if (b.parent < 0) {
            continue;
        }
        REQUIRE(static_cast<size_t>(b.parent) < sk.bones.size());
        const Prs& p = sk.bones[b.parent].transform;
        const Prs& l = b.transformParentRel;
        Quaternion const q = p.q * l.q;
        Vector3f const t = p.translation + p.q.rotate_vector({p.scale.x * l.translation.x, p.scale.y * l.translation.y,
                                                              p.scale.z * l.translation.z});
        f32 const dot = q.x * b.transform.q.x + q.y * b.transform.q.y + q.z * b.transform.q.z + q.w * b.transform.q.w;
        bad += std::fabs(std::fabs(dot) - 1.f) > 1e-4f || !near(t.x, b.transform.translation.x, 1e-3f) ||
               !near(t.y, b.transform.translation.y, 1e-3f) || !near(t.z, b.transform.translation.z, 1e-3f);
    }
    CHECK(bad == 0);
}

} // namespace

TEST_CASE("d4 hashes", "[sno][d4]") {
    STATIC_REQUIRE(hashTypeName("TexAnim") == 0x3655F9D6u);
    CHECK(hashLowerColon("trs") == 0x1FC99u);
    CHECK(hashLowerColon("TRS") == hashLowerColon("trs"));
    CHECK(hashLowerColon("look 1:wrath") == 33u * hashLowerColon("look 1") + 58u + hashLowerColon("wrath"));
}

TEST_CASE("d4 SpeedTree directions are the 256-point Fibonacci set", "[sno][d4]") {
    CHECK(near(speedTreeDirection(0).z, 0.996094f, 1e-6f));
    CHECK(near(speedTreeDirection(255).z, 0.996094f - 255 * 0.0078125f, 1e-6f));
    for (int i = 0; i < 256; ++i) {
        Vector3f const n = speedTreeDirection(static_cast<u8>(i));
        CHECK(near(n.x * n.x + n.y * n.y + n.z * n.z, 1.f, 1e-5f));
    }
}

TEST_CASE("d4 appearance: FallenShaman", "[sno][d4][install]") {
    if (skip()) {
        return;
    }
    auto app = load("FallenShaman", 171462);
    REQUIRE(app);
    const Skeleton& sk = app->skeleton;
    CHECK(sk.bones.size() == 96);
    CHECK(sk.baseBoneCount == 80);
    CHECK(sk.clothBoneCount == 16);
    CHECK(sk.maxAnimLod == 3);
    CHECK(sk.hardpoints.size() == 40);
    CHECK(std::count_if(sk.bones.begin(), sk.bones.end(), [](const Bone& b) { return b.cloth; }) == 16);
    checkBindChain(sk);

    CHECK(app->looks.size() == 15);
    REQUIRE(app->materials.size() == 12);
    for (const AppearanceMaterial& m : app->materials) {
        CHECK(m.looks.size() == 15);
    }

    REQUIRE(app->chunks.size() == 1);
    const Chunk& ch = app->chunks[0];
    REQUIRE(ch.lods.size() == 5);
    CHECK(near(ch.lods[0].distance, 9.82794f, 1e-4f));
    REQUIRE(ch.lods[0].subObjects.size() == 20);
    REQUIRE(ch.vertexBuffers.size() == 2);
    CHECK(ch.vertexBuffers[0].format == 6);
    CHECK(ch.vertexBuffers[0].stride == 44);
    CHECK(ch.vertexBuffers[0].bytes.size() == 2062632);
    CHECK_FALSE(ch.vertexBuffers[0].optional);
    REQUIRE_FALSE(ch.indexBuffers.empty());
    CHECK(ch.indexBuffers[0].indices.size() == 159306);
    CHECK_FALSE(ch.indexBuffers[0].optional);

    const SubObject& so = ch.lods[0].subObjects[0];
    CHECK(so.hash == 0x46d70b60u);
    CHECK(so.boneParent == 22);
    CHECK(so.hasCloth);
    REQUIRE(so.segments.size() == 1);
    const Segment& s = so.segments[0];
    CHECK(s.boneIds.size() == 7);
    CHECK(std::vector<i32>(s.boneIds.begin(), s.boneIds.begin() + 4) == std::vector<i32>{78, 77, 23, 51});
    CHECK(s.vertexCount == 18);
    CHECK(s.firstVertex == 0);
    CHECK(s.indexCount == 36);
    CHECK(s.indexOffset == 0);

    // Skinned vertices: snorm8 normals near unit, tangent w a sign.
    auto v = decodeVertices(ch.vertexBuffers[0], 0, 18);
    REQUIRE(v);
    CHECK(v->blendIndices.size() == 18);
    for (size_t k = 0; k < 18; ++k) {
        const Vector3f& n = v->normals[k];
        CHECK(near(std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z), 1.f, 0.02f));
        CHECK(std::fabs(v->tangents[k].w) == 1.f);
    }
    checkGeometry(*app);
}

TEST_CASE("d4 appearance: barM_base00, a player body", "[sno][d4][install]") {
    if (skip()) {
        return;
    }
    auto app = load("barM_base00", 218797);
    REQUIRE(app);
    const Skeleton& sk = app->skeleton;
    CHECK(sk.bones.size() == 318);
    CHECK(sk.baseBoneCount == 190);
    CHECK(sk.clothBoneCount == 128);
    CHECK(sk.maxAnimLod == 3);
    CHECK(sk.hardpoints.size() == 74);
    checkBindChain(sk);

    // Looks by hash, falling back to the first.
    REQUIRE(app->looks.size() == 3);
    CHECK(app->looks[0] == 0x4046d66u);
    CHECK(app->looks[1] == 0x8a99326u);
    CHECK(app->findLook(0x8a99326u) == 1);
    CHECK(app->findLook(0x12345u) == 0);
    REQUIRE(app->materials.size() == 16);
    CHECK(app->materials[0].hash == 0x5e10f409u);
    CHECK(app->materials[0].looks.size() == 3);

    REQUIRE(app->chunks.size() == 1);
    const Chunk& ch = app->chunks[0];
    REQUIRE(ch.lods.size() == 5);
    CHECK(near(ch.lods[0].distance, 9.29836f, 1e-4f));
    CHECK(near(ch.lods[1].distance, 10.1092f, 1e-4f));
    CHECK(ch.lods[0].subObjects.size() == 32);
    CHECK(ch.lods[0].baseSubObjectIndexMap.empty());
    CHECK(ch.lods[1].subObjects.size() == 24);
    REQUIRE(ch.lods[1].baseSubObjectIndexMap.size() == 32);
    CHECK(std::vector<i32>(ch.lods[1].baseSubObjectIndexMap.begin(), ch.lods[1].baseSubObjectIndexMap.begin() + 4) ==
          std::vector<i32>{-1, 7, 0, 9});

    // The high-detail buffers LOD 0 draws with are marked optional.
    REQUIRE(ch.vertexBuffers.size() == 2);
    CHECK(ch.vertexBuffers[0].format == 6);
    CHECK(ch.vertexBuffers[0].bytes.size() == 4397932);
    CHECK_FALSE(ch.vertexBuffers[0].optional);
    CHECK(ch.vertexBuffers[1].format == 6);
    CHECK(ch.vertexBuffers[1].bytes.size() == 1622676);
    CHECK(ch.vertexBuffers[1].optional);
    REQUIRE(ch.indexBuffers.size() == 2);
    CHECK(ch.indexBuffers[0].indices.size() == 384225);
    CHECK_FALSE(ch.indexBuffers[0].optional);
    CHECK(ch.indexBuffers[1].indices.size() == 163701);
    CHECK(ch.indexBuffers[1].optional);

    const SubObject& so = ch.lods[0].subObjects[0];
    CHECK(so.hash == 0xc0d456afu);
    CHECK(so.boneParent == 164);
    CHECK(so.hasCloth);
    REQUIRE(so.segments.size() == 1);
    CHECK(so.segments[0].boneIds == std::vector<i32>{164});
    CHECK(so.segments[0].vertexCount == 35);
    CHECK(so.segments[0].indexCount == 144);
    checkGeometry(*app);

    // Player pieces share their first 190 bones by hash and order.
    auto head = load("barM_P00", 228589);
    REQUIRE(head);
    REQUIRE(head->skeleton.bones.size() == 190);
    size_t same = 0;
    for (size_t i = 0; i < 190; ++i) {
        same += head->skeleton.bones[i].hash == sk.bones[i].hash;
    }
    CHECK(same == 190);
}

TEST_CASE("d4 appearance: a SpeedTree beech (format 29)", "[sno][d4][install]") {
    if (skip()) {
        return;
    }
    auto app = load("Frac_Foliage_Tree_Beech_Large_01", 199204);
    REQUIRE(app);
    // Its wind is SpeedTree 8's: the curves start at 0 and climb.
    const auto* wind = std::get_if<SpeedTreeWind8>(&app->speedTreeWind);
    REQUIRE(wind);
    CHECK(wind->gust.strengthResponse == 14.f);
    CHECK(near(wind->globalHeight, 8.858f, 1e-3f));
    CHECK(wind->shared.frequency[0] == 0.f);
    CHECK(wind->shared.frequency[19] == 0.2f);
    CHECK(wind->isGrass == 0.f);
    CHECK(app->skeleton.bones.empty());
    CHECK(app->skeleton.baseBoneCount == 0);
    CHECK(app->skeleton.hardpoints.size() == 1);
    CHECK(app->looks.size() == 1);
    CHECK(app->materials.size() == 2);

    REQUIRE(app->chunks.size() == 1);
    const Chunk& ch = app->chunks[0];
    REQUIRE(ch.lods.size() == 3);
    CHECK(near(ch.lods[0].distance, 30.103f, 1e-3f));
    REQUIRE(ch.lods[0].subObjects.size() == 2);
    REQUIRE(ch.vertexBuffers.size() == 2);
    const VertexBuffer& vb = ch.vertexBuffers[0];
    CHECK(vb.format == 29);
    CHECK(vb.stride == 24);
    CHECK(vb.vertexCount() == 4205);
    CHECK(ch.vertexBuffers[1].vertexCount() == 3386);
    // Its per-semantic table is 4 bytes long: the rest read as absent.
    CHECK(vb.elements.size() == 4);
    CHECK(vb.element(VertexSemantic::Position));
    CHECK_FALSE(vb.element(VertexSemantic::Normal));
    CHECK_FALSE(vb.element(VertexSemantic::BlendIndices));
    REQUIRE(ch.indexBuffers.size() == 2);
    CHECK(ch.indexBuffers[0].indices.size() == 13059);
    CHECK(ch.indexBuffers[1].indices.size() == 10176);

    // Two sub-objects over the whole buffer, one after the other in the indices.
    const SubObject& a = ch.lods[0].subObjects[0];
    const SubObject& b = ch.lods[0].subObjects[1];
    CHECK(a.boneParent == -1);
    REQUIRE(a.segments.size() == 1);
    REQUIRE(b.segments.size() == 1);
    CHECK(a.segments[0].boneIds.empty());
    CHECK(a.segments[0].vertexCount == 4205);
    CHECK(a.segments[0].indexCount == 3816);
    CHECK(b.segments[0].vertexCount == 4205);
    CHECK(b.segments[0].indexOffset == 3816);
    CHECK(b.segments[0].indexCount == 9243);

    // The Fibonacci decode: unit normals, tangents across them, sign +1.
    auto v = decodeVertices(vb, 0, 4205);
    REQUIRE(v);
    CHECK(v->blendIndices.empty());
    std::vector<f32> across;
    for (size_t k = 0; k < v->normals.size(); ++k) {
        const Vector3f& n = v->normals[k];
        const Vector4f& t = v->tangents[k];
        CHECK(near(n.x * n.x + n.y * n.y + n.z * n.z, 1.f, 1e-4f));
        CHECK(t.w == 1.f);
        across.push_back(std::fabs(n.x * t.x + n.y * t.y + n.z * t.z));
    }
    std::nth_element(across.begin(), across.begin() + across.size() / 2, across.end());
    CHECK(across[across.size() / 2] < 0.1f);
    checkGeometry(*app);
}
