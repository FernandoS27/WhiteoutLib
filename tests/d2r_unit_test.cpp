// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// D2R's JSON files: unit files, state machines, aliases and the LOD table.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include <whiteout/models/d2r/d2r.h>

#include "d2r_install.h"

using namespace whiteout;
using namespace whiteout::models::d2r;

namespace {

std::vector<u8> bytes(std::string_view text) {
    return std::vector<u8>(text.begin(), text.end());
}

} // namespace

TEST_CASE("D2R unit: entities, slots, attachments and layers", "[d2r]") {
    const auto unitJson = bytes(R"({"dependencies":{},"type":"UnitDefinition","name":"thing","entities":[
        {"type":"Entity","name":"root","id":1,"components":[
          {"type":"UnitRootComponent","state_machine_filename":"data/hd/x/thing_state_machine.json",
           "rotationOverride":{"x":0,"y":0.3826834,"z":0,"w":0.9238795}},
          {"type":"SkeletonDefinitionComponent","filename":"data/hd/x/skeleton/thing.skeleton"},
          {"type":"TransformDefinitionComponent","position":{"x":0,"y":0,"z":0},
           "orientation":{"x":0,"y":0,"z":0,"w":1},"scale":{"x":1.2,"y":1.1,"z":1.1},"inheritOnlyPosition":false},
          {"type":"IKComponent"},
          {"type":"AimLayersComponent","aimLayers":[{"layerName":"Aim_Head","yawAnimationState":"HeadAimLayer_Yaw",
           "pitchAnimationState":"HeadAimLayer_Pitch"},{"layerName":"Aim_Melee","yawAnimationState":"",
           "pitchAnimationState":"MeleeAimLayer"}]},
          {"type":"EquipmentAnimationLayersComponent","equipmentLayers":[{"layerName":"ShieldEquipLayer",
           "animationStateName":"ShieldAdditiveLayer"}]}]},
        {"type":"Entity","name":"head","id":2,"components":[
          {"type":"ModelDefinitionComponent","filename":"data/hd/x/head.model","visibleLayers":33}]},
        {"type":"Entity","name":"torso_lit","id":3,"components":[
          {"type":"UnitPartComponent","part":"torso","variant":"lit"},
          {"type":"ModelDefinitionComponent","filename":"data/hd/x/torso_lit.model","visibleLayers":1}]},
        {"type":"Entity","name":"torso_hvy","id":4,"components":[
          {"type":"UnitPartComponent","part":"torso","variant":"hvy"},
          {"type":"ModelDefinitionComponent","filename":"data/hd/x/torso_hvy.model","visibleLayers":1}]},
        {"type":"Entity","name":"rhand","id":5,"components":[
          {"type":"UnitPartComponent","part":"rhand","variant":"ssd"},
          {"type":"UnitAttachmentComponent","filename":"data/hd/items/sword.json","overrideBoneName":"R_weapon_attach",
           "orientTowardBoneName":"","attachmentTransform":{},"attachmentStateMachineFilename":"","part":"rhand",
           "variant":"ssd"}]},
        {"type":"Entity","name":"wings","id":6,"components":[
          {"type":"UnitPartComponent","part":"torso","variant":"lit"},
          {"type":"ModelDefinitionComponent","filename":"data/hd/x/wings.model","visibleLayers":1073741824},
          {"type":"ObjectEffectDefinitionComponent","filename":"data/hd/vfx/x/wings.particles","isWarlockWeaponVfx":false}]},
        {"type":"Entity","name":"lights","id":7,"components":[
          {"type":"VfxDefinitionComponent","filename":"data/hd/vfx/x/lights.particles","hardKillOnDestroy":true},
          {"type":"EntityAttachmentDefinitionComponent","targetbone":"root"}]},
        {"type":"Entity","name":"nothing","id":8,"components":[
          {"type":"VfxDefinitionComponent","filename":"","hardKillOnDestroy":false}]}]})");
    Parser parser;
    REQUIRE(Parser::detect(unitJson) == FileKind::Unit);
    auto unit = parser.parseUnit(unitJson);
    REQUIRE(unit);
    CHECK(unit->name == "thing");
    CHECK(unit->skeletonPath == "data/hd/x/skeleton/thing.skeleton");
    CHECK(unit->stateMachinePath == "data/hd/x/thing_state_machine.json");
    REQUIRE(unit->rootTransform());
    CHECK(unit->rootTransform()->scale.x == Catch::Approx(1.2f));
    CHECK(unit->entities[0].otherComponents ==
          std::vector<std::string>{"IKComponent", "AimLayersComponent", "EquipmentAnimationLayersComponent"});
    CHECK(unit->layerStates ==
          std::vector<std::string>{"HeadAimLayer_Yaw", "HeadAimLayer_Pitch", "MeleeAimLayer", "ShieldAdditiveLayer"});
    REQUIRE(unit->baseModels().size() == 1);
    CHECK(unit->baseModels()[0]->model->visibleLayers == 33);
    CHECK(unit->slots() == std::vector<std::string>{"torso", "rhand"});
    CHECK(unit->slotEntities("torso").size() == 3);
    const Entity* rhand = unit->slotEntities("rhand").front();
    REQUIRE(rhand->attachment);
    CHECK(rhand->attachment->bone == "R_weapon_attach");
    CHECK_FALSE(rhand->attachment->transform); // `{}`
    REQUIRE(unit->entities.size() == 8);
    REQUIRE(unit->entities[5].objectEffect);
    CHECK(unit->entities[5].objectEffect->path == "data/hd/vfx/x/wings.particles");
    CHECK(unit->entities[5].model->visibleLayers == 1u << 30);
    REQUIRE(unit->entities[6].vfx);
    CHECK(unit->entities[6].vfx->hardKillOnDestroy);
    CHECK(unit->entities[6].targetBone == "root");
    CHECK_FALSE(unit->entities[7].vfx);

    const auto itemJson = bytes(R"({"type":"UnitDefinition","name":"circlet","entities":[{"name":"root","components":[
        {"type":"ChangeMeshLayersOnAttachComponent","defaultLayerChange":{"layersToHide":32,"layersToShow":64},
         "playerClassOverrides":{"4":{"layersToHide":32,"layersToShow":32}}},
        {"type":"OverrideAttachmentTransformComponent","playerClassTransforms":{"2":{"translation":{"x":0,"y":0.1,"z":-0.1},
         "rotation":{"x":4,"y":0,"z":0},"scale":{"x":1.08,"y":1,"z":1.15}}}}]}]})");
    auto item = parser.parseUnit(itemJson);
    REQUIRE(item);
    CHECK(item->layerChangeFor(static_cast<i32>(PlayerClass::Barbarian))->show == 32);
    CHECK(item->layerChangeFor(static_cast<i32>(PlayerClass::Amazon))->show == 64);
    REQUIRE(item->classAttachTransforms.count(2));
    CHECK(item->classAttachTransforms.at(2).rotation.x == Catch::Approx(4.0f));
}

TEST_CASE("D2R state machine: clips, states and crossfades", "[d2r]") {
    const auto machineJson = bytes(R"({"type":"AnimationStateMachine","name":"g","unitType":"UNIT_MONSTER",
        "animations":[{"name":"neutral","filename":"data/hd/a/animation/neutral.animation"},
                      {"name":"attack3","filename":"data/hd/a/animation/attack1.animation"}],
        "states":[{"name":"State_Neutral","_name":"Neutral","loopCount":0,"stateId":1,"modeId":1,"animationBindings":{"hth":["neutral"]}},
                  {"_name":"Attack1","loopCount":1,"stateId":4,"modeId":4,"animationBindings":{"hth":["attack3"],"1hs":[]}}],
        "transitions":[{"from":1,"settings":[{"crossfadeSeconds":0.2,"to":4}]}]})");
    Parser parser;
    REQUIRE(Parser::detect(machineJson) == FileKind::StateMachine);
    auto machine = parser.parseStateMachine(machineJson);
    REQUIRE(machine);
    const StateMachineClip* clip = machine->clip("attack3");
    REQUIRE(clip);
    CHECK(clip->animation == "attack1"); // the file's name, not the item's
    CHECK(clip->animationsPath() == "data/hd/a/animation/combined.animations");
    CHECK(machine->animationsPaths().size() == 1);
    CHECK(machine->state("Neutral")->entryName == "State_Neutral");
    const AnimationState* attack = machine->state("Attack1");
    REQUIRE(attack);
    CHECK(attack->loopCount == 1);
    CHECK(attack->clipsFor("hth"));
    CHECK_FALSE(attack->clipsFor("1hs")); // bound to nothing
    CHECK(machine->crossfade(1, 4) == Catch::Approx(0.2f));
    CHECK_FALSE(machine->crossfade(4, 1));
}

TEST_CASE("D2R timelines: the effects a clip spawns, and which clip's they are", "[d2r]") {
    const auto timelinesJson = bytes(R"({"type":"AnimationTimelines","name":"AnimationTimelines","timelines":{
        "death":{"type":"AnimationTimeline","name":"death","duration":0.93,"animationEvents":[
            {"type":"PlaySoundById","eventTimestamp":0.2,"eventParams":[]},
            {"type":"SpawnVFX","eventTimestamp":0.105,"eventParams":[
                {"type":"VFXSourceAnimationEventParameter","value":"data/hd/vfx/a.particles","parameterName":"filename"},
                {"type":"AttachToEntityAnimationEventParameter","value":true,"parameterName":"attachToEntity"},
                {"type":"BoneNameAnimationEventParameter","value":"neck_bind_jnt","parameterName":"boneName"},
                {"type":"TranslationOffsetAnimationEventParameter","value":{"x":1.0,"y":2.0,"z":3.0},"parameterName":"translationOffset"}]}]},
        "Walk":{"type":"AnimationTimeline","name":"walk","duration":1.0,"animationEvents":[]}}})");
    Parser parser;
    auto timelines = parser.parseTimelines(timelinesJson);
    REQUIRE(timelines);
    const AnimationTimeline* death = timelines->find("DEATH");
    REQUIRE(death);
    CHECK(death->duration == Catch::Approx(0.93f));
    REQUIRE(death->vfx.size() == 1); // the sound is not an effect
    CHECK(death->vfx[0].time == Catch::Approx(0.105f));
    CHECK(death->vfx[0].file == "data/hd/vfx/a.particles");
    CHECK(death->vfx[0].bone == "neck_bind_jnt");
    CHECK(death->vfx[0].attachToEntity);
    CHECK(death->vfx[0].translation.z == Catch::Approx(3.0f));
    CHECK(timelines->find("walk"));

    // A clip's timeline is its own file's, unless its item names one.
    const auto machineJson = bytes(R"({"type":"AnimationStateMachine","name":"g","unitType":"UNIT_MONSTER",
        "animations":[{"name":"death","filename":"data/hd/a/animation/death.animation"},
                      {"name":"walk2","filename":"data/hd/a/animation/walk2.animation","timeline":"data/hd/a/animation/walk.json"}],
        "states":[],"transitions":[]})");
    auto machine = parser.parseStateMachine(machineJson);
    REQUIRE(machine);
    CHECK(machine->clip("death")->timelineName() == "death");
    CHECK(machine->clip("walk2")->timelineName() == "walk");
    CHECK(machine->clip("walk2")->timelinesPath() == "data/hd/a/animation/combined.timelines");
}

TEST_CASE("D2R tables: monster aliases and LODs", "[d2r]") {
    Parser parser;
    auto aliases = parser.parseMonsterAliases(bytes(R"({"fallen1":"fallen1","fallen2":"fallen1"})"));
    REQUIRE(aliases);
    CHECK(aliases->unitFor("Fallen2") == "fallen1");
    CHECK_FALSE(aliases->unitFor("nobody"));

    auto lods = parser.parseLodTable(bytes(R"({"data/hd/x/torso.model":{"lods":6}})"));
    REQUIRE(lods);
    CHECK(lods->hasLod("data/hd/X/Torso.model", 0));
    CHECK(lods->hasLod("data/hd/x/torso.model", 1));
    CHECK_FALSE(lods->hasLod("data/hd/x/torso.model", 2));
    CHECK(lodPath("data/hd/x/torso.model", 0) == "data/hd/x/torso_lod0.model");
}

TEST_CASE("D2R item colours: the table, its codes and the formula", "[d2r]") {
    // Class 1's second colour, among empty rows.
    std::string text = R"({"classes":[{"transforms":[]},{"transforms":[{},{
        "colorAdjustment":{"x":0.1,"y":-0.25,"z":0.2,"w":1.5},
        "hueAdjustment0":{"x":0.05,"y":-0.1,"z":0.15,"w":0},"hueAdjustment1":{"x":-0.2,"y":0.3,"z":0.02,"w":0},
        "satAdjustment0":{"x":0.5,"y":-0.3,"z":0.2,"w":0},"satAdjustment1":{"x":-0.6,"y":0.4,"z":0.1,"w":0},
        "colorTint":{"x":0.9,"y":0.7,"z":0.4,"w":0.35}}]})";
    for (int i = 2; i < 9; ++i) {
        text += R"(,{"transforms":[]})";
    }
    Parser parser;
    const auto table = parser.parseItemTransforms(bytes(text + "]}"));
    REQUIRE(table);
    CHECK_FALSE(parser.parseItemTransforms(bytes(R"({"classes":[]})")));

    CHECK(itemColourOf("whit") == 0);
    CHECK(itemColourOf("bwht") == 20);
    CHECK_FALSE(itemColourOf("pink"));
    // Classes 0, 3 and 4 are never coloured.
    CHECK_FALSE(table->find(0, 1));
    CHECK_FALSE(table->find(3, 1));
    CHECK_FALSE(table->find(4, 1));
    CHECK_FALSE(table->find(1, 21));
    CHECK_FALSE(table->find(1, -1));
    const ColorTransform* setting = table->find(1, 1);
    REQUIRE(setting);

    // From the game's compiled function, computed apart from this one: a colour
    // of each band, a grey and black.
    struct Case {
        Vector3f in, out;
    };
    const Case cases[] = {{{0.6f, 0.2f, 0.1f}, {0.508625f, 0.546792f, 0.007541f}},
                          {{0.1f, 0.5f, 0.2f}, {0.066449f, 0.129774f, 0.367159f}},
                          {{0.15f, 0.2f, 0.7f}, {0.742927f, 0.194287f, 0.044525f}},
                          {{0.5f, 0.45f, 0.1f}, {0.448491f, 0.383635f, 0.16218f}},
                          {{0.3f, 0.3f, 0.3f}, {0.20844f, 0.19332f, 0.17064f}},
                          {{0.4f, 0.05f, 0.45f}, {0.382929f, 0.048907f, 0.132663f}},
                          {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}},
                          {{0.1f, 0.6f, 0.6f}, {0.382929f, 0.546792f, 0.378228f}}};
    for (const Case& c : cases) {
        const Vector3f got = applyItemColour(*setting, c.in);
        INFO(c.in.x << " " << c.in.y << " " << c.in.z);
        CHECK(got.x == Catch::Approx(c.out.x).margin(1e-4));
        CHECK(got.y == Catch::Approx(c.out.y).margin(1e-4));
        CHECK(got.z == Catch::Approx(c.out.z).margin(1e-4));
    }
}

TEST_CASE("D2R assembly rules: slots, default bones, layers, rotations", "[d2r]") {
    CHECK(slotLocation("head") == 0);
    CHECK(slotLocation("rhand") == 5);
    CHECK(slotLocation("lhand") == 6);
    CHECK(slotLocation("shield") == 7);
    CHECK(slotLocation("special1") == 8);
    CHECK(slotLocation("special7") == 14);
    CHECK_FALSE(slotLocation("special9"));
    CHECK_FALSE(slotLocation("tail"));
    CHECK(defaultAttachBone(7) == "shield_attach");
    CHECK(defaultAttachBone(0) == "helmet");
    CHECK(defaultAttachBone(1).empty());

    // The Barbarian's head (layers 1 and 32): hair is on 32; a helmet hides 32.
    CHECK(layerVisible(32, 33));
    CHECK(layerVisible(0, 1)); // an unset layer reads as 1
    const u32 helmeted = applyLayerChange(33, {32, 64});
    CHECK(helmeted == 65);
    CHECK_FALSE(layerVisible(32, helmeted));
    CHECK(layerVisible(64, helmeted));

    // Z first, then X, then Y: +X turns to +Y under Z 90, then to +Z under X 90.
    AttachTransform t;
    t.rotation = Vector3f(90.0f, 0.0f, 90.0f);
    const Vector3f v = attachRotation(t).rotate_vector(Vector3f(1.0f, 0.0f, 0.0f));
    CHECK(v.x == Catch::Approx(0.0f).margin(1e-5));
    CHECK(v.y == Catch::Approx(0.0f).margin(1e-5));
    CHECK(v.z == Catch::Approx(1.0f).margin(1e-5));
    // Yaw alone: +X turns to -Z about Y.
    t.rotation = Vector3f(0.0f, 90.0f, 0.0f);
    const Vector3f w = attachRotation(t).rotate_vector(Vector3f(1.0f, 0.0f, 0.0f));
    CHECK(w.z == Catch::Approx(-1.0f).margin(1e-5));
}

TEST_CASE("D2R unit: Fallen and the Barbarian from the install", "[d2r][install]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    Parser parser;
    auto fallen = parser.parseUnit(test::d2r::readInstallFile(*storage, "data:data/hd/character/enemy/fallen1.json"));
    REQUIRE(fallen);
    CHECK(fallen->slots() == std::vector<std::string>{"torso", "rhand", "shield", "special1"});
    CHECK(fallen->slotEntities("rhand").size() == 3);
    CHECK(fallen->slotEntities("shield").size() == 3);

    auto barbarian =
        parser.parseUnit(test::d2r::readInstallFile(*storage, "data:data/hd/character/player/barbarian.json"));
    REQUIRE(barbarian);
    CHECK(barbarian->baseModels().size() == 1);
    CHECK(barbarian->slots().size() == 6);
    for (const std::string& slot : barbarian->slots()) {
        CHECK(barbarian->slotEntities(slot).size() == 3);
    }
    CHECK(barbarian->defaultAttachTransforms.count(static_cast<i32>(AttachLocation::Head)));

    auto machine = parser.parseStateMachine(
        test::d2r::readInstallFile(*storage, "data:data/hd/character/enemy/fallen1/fallen1_state_machine.json"));
    REQUIRE(machine);
    CHECK(machine->clips.size() == 18);
    CHECK(machine->state("Neutral"));
    CHECK(machine->state("Walk"));

    auto aliases = parser.parseMonsterAliases(test::d2r::readInstallFile(*storage, "data:data/hd/character/monsters.json"));
    REQUIRE(aliases);
    CHECK(aliases->unitFor("fallen5") == "fallen1");
    auto lods = parser.parseLodTable(test::d2r::readInstallFile(*storage, "data:data/hd/model_lod_desc.json"));
    REQUIRE(lods);
    CHECK(lods->masks.size() == 14310);
    CHECK(lods->hasLod("data/hd/character/enemy/fallen1/torso.model", 0));

    const auto colours =
        parser.parseItemTransforms(test::d2r::readInstallFile(*storage, "data:data/hd/global/palette/itemtransforms.json"));
    REQUIRE(colours);
    REQUIRE(colours->find(8, 20));
    CHECK(colours->find(1, 0)->color.w > 0.0f);
}
