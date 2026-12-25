// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// The Diablo IV shader map and shader views, and what they resolve for a
// material. The 20 rows were read off the parsed tree by hand, not through the
// views, and are pinned for test::d4::kPinnedBuild.

#include <catch2/catch_test_macros.hpp>

#include <whiteout/sno/d4/game.h>
#include <whiteout/sno/d4/material.h>
#include <whiteout/sno/d4/player.h>
#include <whiteout/sno/d4/shader.h>

#include "d4_install.h"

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

struct Row {
    const char* material;
    i32 materialId, shaderMap;
    const char* shader; ///< The map's snoMedDefault
    i32 layer, cull, depthWrite, alphaTest, alphaRef, blend, src, dst;
    struct {
        i32 slot, texture;
        f32 uScale;
    } lastTexture; ///< The material's last ptMatTexList entry
    struct {
        i32 slot, texture;
    } defaultTexture; ///< Pass 0's first default for a slot the material leaves unset
    struct {
        i32 value;
        f32 x;
    } scalar; ///< The material's first run-time scalar
};

const Row kRows[] = {
    {"Crusader_M_Helm_001", 50862, 50982, "hero_opaque", 14, 2, 1, 1, 0, 0, 5, 6, {86, 4678, 1.f}, {46, 578214}, {139163, 0.f}},
    {"druidM_base02_TRS_mat", 334833, 2046268, "hero_opaque_alphatest", 14, 2, 1, 1, 192, 0, 5, 6, {220, 607180, 9.f}, {46, 578214}, {139138, 0.7f}},
    {"sorF_base05_HLM_mat", 380008, 2046264, "hero_opaque_alphatest_cloth", 14, 2, 1, 1, 192, 0, 5, 6, {220, 409208, 10.f}, {46, 578214}, {394906, 1.f}},
    {"Goatman_melee_axe_mat", 125572, 287065, "item_opaque", 14, 2, 1, 1, 0, 0, 5, 6, {81, 881043, 1.f}, {159, 1687759}, {136217, 0.f}},
    {"Goatman_melee", 111888, 2046192, "monster_opaque_alphatest_skin", 14, 2, 1, 1, 192, 0, 5, 6, {145, 869356, 1.f}, {159, 1687759}, {136217, 0.f}},
    {"demon_megademon_death_mat", 453429, 454551, "monster_opaque_skin_layeredDissolve", 14, 2, 1, 1, 192, 0, 5, 6, {97, -1, 1.f}, {159, 1687759}, {138947, 2.f}},
    {"npcM_001_LEG_mat", 232983, 2046141, "npc_opaque_alphatest", 14, 2, 1, 1, 192, 0, 5, 6, {81, 233002, 1.f}, {109, 167242}, {-1, 0.f}},
    {"npcM_001_HED_mat", 232984, 287229, "npc_opaque_skin", 14, 2, 1, 1, 0, 0, 5, 6, {81, 232998, 1.f}, {159, 1687759}, {-1, 0.f}},
    {"mnt_stor013_horse_mat", 402823, 2046186, "mount_opaque_alphatest", 14, 2, 1, 1, 192, 0, 5, 6, {81, 398807, 1.f}, {46, 578214}, {304294, 1.f}},
    {"goldCoins", 46046, 201806, "prop_def_gbuff_basic", 14, 2, 1, 1, 192, 0, 5, 6, {86, 132595, 1.f}, {109, 573875}, {136217, 1.f}},
    {"Solid_Black", 32214, 37731, "scene_def_gbuff_basic", 14, 2, 1, 1, 0, 0, 5, 6, {1, 132594, 1.f}, {109, 573875}, {-1, 0.f}},
    {"Frac_Buildings_Wood_Struts_01", 163713, 343577, "scene_def_gbuff_layered_2_directional_blend", 14, 2, 1, 1, 0, 0, 5, 6, {113, 156846, 1.f}, {159, 206653}, {199396, 0.f}},
    {"Frac_Buildings_Wall_Gable_02_Snow", 164030, 159549, "scene_def_gbuff_blenddir", 14, 2, 1, 1, 0, 0, 5, 6, {116, 4678, 1.f}, {109, 573875}, {153823, 0.f}},
    {"Frac_Buildings_Roof_Modules_01_A", 197381, 343580, "scene_def_gbuff_layered_2_mask_blend", 14, 2, 1, 1, 0, 0, 5, 6, {113, 156846, 1.f}, {159, 206653}, {199396, 0.f}},
    {"FracturedPeaksHU_GraveWood_Snow_Dyn", 291041, 400365, "prop_def_gbuff_blenddir", 14, 2, 1, 1, 0, 0, 5, 6, {112, 156846, 1.f}, {109, 573875}, {183675, 0.f}},
    {"player_global_gainedHealth_glow", 43971, 217454, "vfx_particle_blend_uber_unlit", 1, 2, 0, 1, 0, 1, 5, 6, {91, 282703, 1.f}, {105, 4490}, {138973, 20.f}},
    {"fire_candle_flames", 57078, 196481, "vfx_particle_blend_uber_lit", 1, 1, 0, 1, 0, 1, 5, 6, {91, 282703, 1.f}, {98, 132595}, {136217, 2.f}},
    {"spider_webShot_AOE_sphereMesh", 177103, 215082, "vfx_actor_blend_uber_unlit", 1, 2, 0, 1, 0, 1, 5, 6, {91, 282703, 1.f}, {105, 4490}, {136217, 0.5f}},
    {"Sorc_incinerate_beam1", 298421, 278164, "vfx_ropeOrTrail_blend_uber_unlit", 1, 1, 0, 1, 0, 1, 5, 6, {105, 506368, 0.5f}, {-1, -1}, {136217, 2.f}},
    {"Sanctuary_Eastern_Continent_N15_E11_remesh_mat", 630839, 599723, "Remesh", 14, 2, 1, 1, 0, 0, 5, 6, {11, 630838, 1.f}, {-1, -1}, {-1, 0.f}},
};

} // namespace

TEST_CASE("D4 material: permutation flags and UV matrices by the game's rules", "[d4]") {
    ShaderPass pass;
    pass.staticBranches = {
        {7, "Is Druid", 5, {}, 0.f},         // a bit: value != 0
        {8, "Low Quality", 4, {}, 1.f},      // an engine branch: always 0
        {9, "Mode", 6, {0.f, 1.f, 2.f}, 2.f}, // positions: the exact match's index
        {10, "Odd", 8, {0.f, 1.f}, 0.5f},     // no match adds nothing
    };
    Material m;
    CHECK(permutationFlags(m, pass) == (2u << 6));
    m.values.push_back({7, "Is Druid", false, {1.f, 0.f, 0.f, 0.f}});
    m.values.push_back({9, "Mode", false, {1.f, 0.f, 0.f, 0.f}});
    CHECK(permutationFlags(m, pass, 1u) == (1u | (1u << 5) | (1u << 6)));
    CHECK(isEngineBranch("Use Wetness"));
    CHECK_FALSE(isEngineBranch("Is Druid"));

    MaterialTexture t;
    CHECK(uvMatrix(t)[0].x == 1.f);
    TexAnimLayer scale;
    scale.uScale = 20.f;
    scale.vScale = 4.f;
    TexAnimLayer move;
    move.kind = TexAnimKind::Translation;
    move.uScale = 2.f;
    move.vScale = 3.f;
    move.uInitial = 0.25f;
    move.vInitial = 0.5f;
    t.animation = {scale, move};
    auto a = uvMatrix(t);
    CHECK((a[0].x == 20.f && a[1].y == 4.f && a[0].z == 0.f && a[1].z == 0.f));
    t.animation = {move, scale};
    auto b = uvMatrix(t);
    CHECK((b[0].x == 2.f && b[1].y == 3.f && b[0].z == 0.25f && b[1].z == 0.5f));
}

TEST_CASE("D4 material: 20 materials resolve their shader as read by hand", "[d4][install]") {
    if (skip())
        return;
    for (const Row& r : kRows) {
        INFO(r.material);
        const TocEntry* e = game()->find(SnoGroup::Material, r.material);
        REQUIRE(e);
        CHECK(e->snoId == r.materialId);
        std::vector<std::string> issues;
        auto m = game()->material(e->snoId, &issues);
        REQUIRE(m);
        CHECK(m->shaderMap == r.shaderMap);
        auto map = game()->shaderMap(m->shaderMap, &issues);
        REQUIRE(map);
        const TocEntry* se = game()->find(map->medium);
        REQUIRE(se);
        CHECK(se->name == r.shader);
        auto sh = game()->shader(map->medium, &issues);
        REQUIRE(sh);
        CHECK(issues.empty());
        REQUIRE(!sh->passes.empty());
        const ShaderPass& p = sh->passes[0];
        CHECK(p.layer == r.layer);
        CHECK(p.state.cull == r.cull);
        CHECK(p.state.depthWrite == (r.depthWrite != 0));
        CHECK(p.state.alphaTest == (r.alphaTest != 0));
        CHECK(p.state.alphaRef == r.alphaRef);
        REQUIRE(!p.state.blend.empty());
        CHECK(p.state.blend[0].enable == (r.blend != 0));
        CHECK(p.state.blend[0].src == r.src);
        CHECK(p.state.blend[0].dst == r.dst);

        const MaterialTexture* t = m->texture(r.lastTexture.slot);
        REQUIRE(t);
        CHECK(t->texture == r.lastTexture.texture);
        CHECK(uvMatrix(*t)[0].x == r.lastTexture.uScale);
        CHECK(textureFor(*m, p, r.lastTexture.slot) ==
              (r.lastTexture.texture >= 0 ? r.lastTexture.texture : p.defaultTexture(r.lastTexture.slot)));
        if (r.defaultTexture.slot >= 0) {
            CHECK(m->texture(r.defaultTexture.slot) == nullptr);
            CHECK(textureFor(*m, p, r.defaultTexture.slot) == r.defaultTexture.texture);
        }
        if (r.scalar.value >= 0) {
            const MaterialValue* v = nullptr;
            for (const MaterialValue& x : m->values)
                if (x.snoId == r.scalar.value)
                    v = &x;
            REQUIRE(v);
            CHECK(v->value.x == r.scalar.x);
            auto got = valueFor(*m, p, v->name);
            REQUIRE(got);
            CHECK(got->x == r.scalar.x);
        }
        CHECK(p.perm(permutationFlags(*m, p)) != nullptr);
    }
}

TEST_CASE("D4 material: every sampled material's permutation exists in its shader", "[d4][install]") {
    if (skip())
        return;
    // 1 in 20; the full census (104,631 materials, 471,490 passes, 68,191 with
    // flags set) found every one.
    size_t materials = 0, passes = 0, flagged = 0, missing = 0, i = 0;
    for (const TocEntry& e : game()->toc().entriesForGroup(SnoGroup::Material)) {
        if (i++ % 20)
            continue;
        auto m = game()->material(e.snoId);
        if (!m)
            continue;
        auto map = game()->shaderMap(m->shaderMap);
        auto sh = map ? game()->shader(map->medium) : std::nullopt;
        if (!sh)
            continue;
        ++materials;
        for (const ShaderPass& p : sh->passes) {
            const u32 flags = permutationFlags(*m, p);
            ++passes;
            flagged += flags != 0;
            if (!p.perm(flags)) {
                ++missing;
                UNSCOPED_INFO(e.name << " pass layer " << p.layer << " flags " << flags);
            }
        }
    }
    CHECK(materials > 5000);
    CHECK(flagged > 1000);
    CHECK(missing == 0);
    WARN(materials << " materials, " << passes << " passes, " << flagged << " with flags set");
}

TEST_CASE("D4 shader: the passes a shader always draws come before its effects'", "[d4][install]") {
    if (skip())
        return;
    const TocEntry* e = game()->find(SnoGroup::Shader, "monster_ghost2");
    REQUIRE(e);
    auto ghost = game()->shader(e->snoId);
    REQUIRE((ghost && ghost->passes.size() > 4));
    // Its depth, its colour at that depth, its motion blur, its shadow; then an effect each.
    const std::array<i32, 4> layers = {1, 1, 23, 34};
    for (size_t i = 0; i < ghost->passes.size(); ++i) {
        CHECK((ghost->passes[i].shaderEffect == -1) == (i < layers.size()));
        if (i < layers.size())
            CHECK(ghost->passes[i].layer == layers[i]);
    }
}

TEST_CASE("D4 shader: a pass's BBE formulas, their defaults and the customization fallbacks", "[d4][install]") {
    if (skip())
        return;
    const auto passFormulas = [](const char* shader) {
        const TocEntry* e = game()->find(SnoGroup::Shader, shader);
        auto sh = e ? game()->shader(e->snoId) : std::nullopt;
        std::vector<u32> out;
        if (sh && !sh->passes.empty())
            for (const BbeFormula& f : sh->passes[0].bbeFormulas)
                out.push_back(f.hash);
        return out;
    };
    // Bloody() and the health fraction, by name hash.
    constexpr u32 kBloody = 0xec7aa7a9u, kHealth = 0x176584bbu;
    CHECK(passFormulas("scene_def_gbuff_basic").empty());
    CHECK(passFormulas("hero_opaque") == std::vector<u32>{kBloody});
    CHECK(passFormulas("monster_opaque") == std::vector<u32>{kBloody, kHealth});
    CHECK(passFormulas("npc_hair") == std::vector<u32>{kHealth});

    std::vector<std::string> issues;
    const std::vector<ScalarFormula> formulas = readScalarFormulas(*game(), &issues);
    CHECK(issues.empty());
    CHECK(formulas.size() == 59);
    const auto defaultOf = [&](u32 hash) -> std::optional<f32> {
        for (const ScalarFormula& f : formulas)
            if (f.nameHash == hash)
                return f.defaultValue;
        return std::nullopt;
    };
    CHECK(defaultOf(kBloody) == 0.f);
    CHECK(defaultOf(kHealth) == 1.f);

    // 002DarkBrown, Brown Dark and Inked Tattoo.
    const auto fallback = readCustomizationFallbacks(*game(), &issues);
    REQUIRE(fallback);
    CHECK(issues.empty());
    using Bytes = std::array<u8, 4>;
    CHECK(fallback->hairColors[0] == Bytes{0x20, 0x0f, 0x04, 0xff});
    CHECK(fallback->hairColors[2] == Bytes{0x2d, 0x16, 0x06, 0xff});
    CHECK(fallback->hairInfluence == 1.f);
    CHECK(fallback->eye.irisInner == Bytes{0x91, 0x52, 0x2e, 0xff});
    CHECK(fallback->eye.pupilSize == 2.81f);
    CHECK(fallback->marking.tattoo);
    CHECK(fallback->marking.roughness == 0.55f);
    CHECK(fallback->marking.paint[2].w == 1.f);
}
