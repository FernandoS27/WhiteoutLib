// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// Records older than the client's own, read as its version upgrade leaves them
// (M3_ProcessChunks in the 4.8 build).

#include <catch2/catch_all.hpp>

#include <cstring>
#include <span>
#include <vector>
#include <whiteout/models/m3/parser.h>
#include <whiteout/models/m3/projector_upgrade.h>
#include <whiteout/models/m3/writer.h>

using namespace whiteout;
using namespace whiteout::m3;

namespace {

Model reread(const std::vector<u8>& bytes) {
    return Parser().parse(std::span<const u8>(bytes));
}

/// Where the only word holding @p value is.
std::size_t wordAt(const std::vector<u8>& bytes, f32 value) {
    std::size_t found = 0;
    int count = 0;
    for (std::size_t at = 0; at + 4 <= bytes.size(); at += 4) {
        f32 word = 0.0f;
        std::memcpy(&word, bytes.data() + at, 4);
        if (word == value) {
            found = at;
            ++count;
        }
    }
    REQUIRE(count == 1);
    return found;
}

template <class T>
T valueAt(const std::vector<u8>& bytes, std::size_t at) {
    T value{};
    std::memcpy(&value, bytes.data() + at, sizeof(T));
    return value;
}

} // namespace

TEST_CASE("m3 a v10 or v11 particle has a mass-size word and no noise smoothness", "[m3][upgrade]") {
    const i32 version = GENERATE(10, 11);
    Model model;
    ParticleEmitter par;
    par.forceVersion(version);
    par.massRandom = 7.25f;
    par.massSizeMultiplier = 3.5f;
    par.additionalFlags = ParticleAdditionalFlag::WorldSpace;
    par.localForces = 0x12;
    par.worldForces = 0x34;
    par.noiseAmplitude = 11.5f;
    par.noiseFrequency = 12.5f;
    par.noiseCoherence = 13.5f;
    par.noiseEdge = 14.5f;
    par.maxParticles = 77;
    model.particleEmitters.push_back(par);
    const std::vector<u8> bytes = Writer().write(model);

    const std::size_t mass = wordAt(bytes, 7.25f);
    CHECK(valueAt<f32>(bytes, mass + 4) == 3.5f);
    CHECK(valueAt<u32>(bytes, mass + 8) == 1u);
    CHECK(valueAt<u16>(bytes, mass + 12) == 0x12);
    const std::size_t edge = wordAt(bytes, 14.5f);
    CHECK(edge == mass + 32);
    CHECK(valueAt<u32>(bytes, edge + (version == 11 ? 8 : 4)) == 77u);

    const Model read = reread(bytes);
    REQUIRE(read.particleEmitters.size() == 1);
    const ParticleEmitter& back = read.particleEmitters[0];
    CHECK(back.massSizeMultiplier == 3.5f);
    CHECK(hasFlag(back.additionalFlags, ParticleAdditionalFlag::WorldSpace));
    CHECK(back.localForces == 0x12);
    CHECK(back.worldForces == 0x34);
    CHECK(back.noiseEdge == 14.5f);
    CHECK(back.maxParticles == 77u);
}

TEST_CASE("m3 a ribbon states yaw before pitch at every version", "[m3][upgrade]") {
    const i32 version = GENERATE(4, 5, 6, 7, 8, 9);
    Model model;
    RibbonEmitter rib;
    rib.forceVersion(version);
    rib.initialYaw.initValue = 21.5f;
    rib.initialPitch.initValue = 22.5f;
    rib.yawAmplitude.initValue = 23.5f;
    rib.pitchAmplitude.initValue = 24.5f;
    model.ribbonEmitters.push_back(rib);
    const std::vector<u8> bytes = Writer().write(model);
    CHECK(wordAt(bytes, 21.5f) < wordAt(bytes, 22.5f));
    CHECK(wordAt(bytes, 23.5f) < wordAt(bytes, 24.5f));

    const Model read = reread(bytes);
    REQUIRE(read.ribbonEmitters.size() == 1);
    CHECK(read.ribbonEmitters[0].initialYaw.initValue == 21.5f);
    CHECK(read.ribbonEmitters[0].pitchAmplitude.initValue == 24.5f);
}

TEST_CASE("m3 what an old record lacks reads as the client fills it, and is not written back", "[m3][upgrade]") {
    Model model;
    StandardMaterial material;
    material.forceVersion(15);
    material.diffuseLayer.emplace();
    material.diffuseLayer->forceVersion(22);
    model.standardMaterials.push_back(material);
    LensFlare flare;
    flare.forceVersion(2);
    model.lensFlareMaterials.push_back(flare);
    Camera camera;
    camera.forceVersion(3);
    model.cameras.push_back(camera);
    const std::vector<u8> bytes = Writer().write(model);

    const Model read = reread(bytes);
    REQUIRE(read.standardMaterials.size() == 1);
    REQUIRE(read.standardMaterials[0].diffuseLayer.has_value());
    CHECK(read.standardMaterials[0].diffuseLayer->fresnelMask.x == 1.0f);
    CHECK(read.standardMaterials[0].diffuseLayer->fresnelMask.z == 1.0f);
    REQUIRE(read.lensFlareMaterials.size() == 1);
    CHECK(read.lensFlareMaterials[0].color.initValue.r == 255);
    CHECK(read.lensFlareMaterials[0].color.initValue.a == 255);
    CHECK(read.lensFlareMaterials[0].intensity.initValue == 1.0f);
    CHECK(read.lensFlareMaterials[0].size.initValue == 1.0f);
    REQUIRE(read.cameras.size() == 1);
    CHECK(read.cameras[0].bokehFStop.initValue == 1.0f);
    CHECK(read.cameras[0].bokehMaxCoCDiameter.initValue == 27.0f);
    CHECK(Writer().write(read) == bytes);
}

TEST_CASE("m3 a projector below v5 fades by 1, whatever it states", "[m3][upgrade]") {
    Projector projector;
    projector.attenuationDistance = 4.0f;
    CHECK(FadeDistance(projector) == 4.0f); // built, not read
    projector.forceVersion(4);
    CHECK(FadeDistance(projector) == 1.0f);
    projector.forceVersion(5);
    CHECK(FadeDistance(projector) == 4.0f);
    projector.flags = ProjectorFlag::UnknownFlag0x2;
    CHECK(FadeDistance(projector) == 1.0f);
}
