// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// The D2R Granny views on known files: Fallen's torso, skeleton and clips.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <whiteout/models/d2r/d2r.h>

#include "d2r_install.h"

using namespace whiteout;
using namespace whiteout::models::d2r;

TEST_CASE("D2R parser: refuses what D2R does not ship", "[d2r]") {
    Parser parser;
    std::vector<u8> junk(600, 0);
    CHECK_FALSE(parser.parseModel(junk));
    CHECK(parser.hasIssues());
    CHECK(Parser::detect(junk) == FileKind::Unknown);
    CHECK_FALSE(parser.parseAnimations({}));
}

TEST_CASE("D2R model: Fallen's torso", "[d2r][install]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    Parser parser;
    auto torso =
        parser.parseModel(test::d2r::readInstallFile(*storage, "data:data/hd/character/enemy/fallen1/torso_lod0.model"));
    REQUIRE(torso);
    CHECK(torso->modelName == "spine_01_bind_jnt");
    CHECK(torso->lodLevel == 0);
    CHECK(torso->modelType == 256);
    CHECK(torso->skeleton.bones.size() == 91);
    REQUIRE(torso->meshes.size() == 9);
    CHECK(torso->meshes[0].name == "Fallen_UpTeeth_lowpolyShape");
    for (const Mesh& mesh : torso->meshes) {
        INFO(mesh.name);
        CHECK(mesh.layout == VertexLayout::Skinned);
        CHECK(mesh.renderLayer == 1);
        CHECK(!mesh.indices.empty());
        CHECK(mesh.singleJointSkinning == (mesh.boneNames.size() == 1));
        for (const Vector4f& t : mesh.tangents) {
            CHECK((t.w == 1.0f || t.w == -1.0f));
        }
    }
    const Mesh& teeth = torso->meshes[0];
    CHECK(teeth.positions.size() == 221);
    CHECK(teeth.indices.size() == 1002);
    REQUIRE(teeth.boneNames.size() == 1);
    CHECK(teeth.boneNames[0] == "head_bind_jnt");
    CHECK(teeth.vertexScale == Catch::Approx(5.0038f).margin(1e-3));
    // The first vertex, against the stored bounds' frame (Y up, feet).
    CHECK(teeth.uvs[0].x == Catch::Approx(0.8223f).margin(1e-3));

    REQUIRE(!torso->materials.empty());
    bool albedo = false;
    for (const Material& m : torso->materials) {
        albedo = albedo || (m.texture("AlbedoTexture") && m.texture("AlbedoTexture")->ends_with(".texture"));
    }
    CHECK(albedo);
}

TEST_CASE("D2R model: Fallen's skeleton and clips", "[d2r][install]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    Parser parser;
    auto skeleton = parser.parseSkeleton(
        test::d2r::readInstallFile(*storage, "data:data/hd/character/enemy/fallen1/skeleton/fallen1.skeleton"));
    REQUIRE(skeleton);
    CHECK(skeleton->bones.size() == 98);
    CHECK(skeleton->bones[0].name == "root");
    for (const char* bone : {"translate", "anim", "spine_01_bind_jnt", "head_attach", "shield_attach",
                             "R_weapon_attach", "L_weapon_attach"}) {
        CHECK(skeleton->find(bone));
    }
    CHECK(skeleton->findIgnoringCase("r_WEAPON_attach") == skeleton->find("R_weapon_attach"));

    auto set = parser.parseAnimations(
        test::d2r::readInstallFile(*storage, "data:data/hd/character/enemy/fallen1/animation/combined.animations"));
    REQUIRE(set);
    CHECK(set->clips().size() == 16);
    auto walk = set->find("walk");
    REQUIRE(walk);
    const Clip& clip = set->clips()[*walk];
    CHECK(clip.duration > 0.0f);
    std::vector<std::string> names;
    for (const Bone& b : skeleton->bones) {
        names.push_back(b.name);
    }
    const std::vector<i32> binding = set->bind(*walk, names);
    std::size_t bound = 0;
    for (i32 t : binding) {
        bound += t >= 0;
    }
    CHECK(bound == 98); // every unit bone has a track
    CHECK(set->boneTracks(*walk).size() > 98);
}
