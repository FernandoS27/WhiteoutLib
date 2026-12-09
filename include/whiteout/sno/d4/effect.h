// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Diablo IV effects: effect groups (`.efg`) and what their events attach:
/// trails, ropes, lights, and Houdini particle simulations (read only).

#include <whiteout/sno/d4/common.h>
#include <whiteout/sno/d4/trigger.h>

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace whiteout::sno {
struct SnoFile;
}

namespace whiteout::sno::d4 {

class Game;

/// One item of an effect group, with the filters that pick it.
struct EffectItem {
    u32 weight = 0;
    std::vector<i32> surfaces;
    std::vector<i32> weaponItemTypes;
    std::vector<u32> monsterArchetypes;
    std::vector<i32> variantTypes;
    std::vector<i32> topology;
    std::vector<i32> gizmoStates;
    u32 hash = 0;
    MsgEvent events; ///< Key 5000 plays; -1 is the fallback's
};

struct EffectGroupHardpoint {
    HardpointLink link;
    Prs transform;
};

struct EffectGroup {
    i32 snoId = -1;
    f32 duration = 0.f; ///< -1: no end
    u32 flags = 0;      ///< 0x8 loop, 0x20 time scale = anim speed, ...
    i32 frameRateMode = 0;
    EffectItem fallback;
    std::vector<EffectItem> items;
    std::vector<i32> sortedIndices;
    i32 weightMethod = 0; ///< 2: all in order; 0: weighted random
    i32 power = -1;
    Range loopDelay;
    std::vector<EffectGroupHardpoint> hardpoints;
    u32 originLocator = 0;
    i32 attachedSubObjects = 0; ///< unk_e7c25e0: plays on attached sub-objects
};

std::optional<EffectGroup> readEffectGroup(const Game& game, std::shared_ptr<const SnoFile> file,
                                           std::vector<std::string>* issues = nullptr);

struct Trail {
    i32 snoId = -1;
    u32 flags = 0;
    f32 baseWidth = 0.f;
    f32 textureRepeat = 0.f;
    i32 circleSegments = 0;
    i32 segments = 0;
    Range length, duration, systemDuration;
    InterpScalar systemDurationScalar, durationScalar, lengthScalar;
    f32 outroDuration = 0.f;
    i32 type = 0;      ///< 0 ribbon, 1 cross, 2 camera-facing, 3 tube
    i32 spawnType = 0; ///< 1 by length, 2 by time
    i32 material = -1;
    i32 normalAxis = 2;
    Range sineAmplitude, sineFrequency, sineSpeed;
    u32 maxSystems = 0;
    f32 groundProbeOffset = 0.f; ///< unk_5a7f188
    PathSet paths;               ///< pathColorOverTime, pathScaleOverLength, ...
};

std::optional<Trail> readTrail(const Game& game, std::shared_ptr<const SnoFile> file,
                               std::vector<std::string>* issues = nullptr);

struct Rope {
    i32 snoId = -1;
    u32 flags = 0;
    i32 width = 0, traversalWidth = 0;
    f32 knotsPerMeter = 0.f, length = 0.f;
    f32 mass = 0.f, massTaper = 0.f, massEnd = 0.f;
    f32 collisionRadius = 0.f;
    f32 textureRepeat = 0.f;
    i32 type = 0;
    i32 circleSegments = 0;
    f32 normalBend = 0.f; ///< unk_daaa964: the camera-facing edges' normals lean out
    f32 stiffness = 0.f;
    i32 uvFlip = 0; ///< unk_ac6c29b: 1 both, 2 U, 3 V, 4 both or none, 5-7 drawn
    i32 material = -1;
    i32 physics = -1; ///< Simulated only with one
    f32 windFactor = 0.f;
    Range systemDuration;
    InterpScalar systemDurationScalar;
    f32 outroDuration = 0.f;
    i32 warmUpSteps = 0; ///< unk_b1810a4: sixtieths run at the start
    Range sineWidthAmplitude, sineWidthFrequency, sineWidthSpeed;
    Range sineOffsetAmplitude, sineOffsetFrequency, sineOffsetSpeed;
    i32 noiseFrequency = 0; ///< Render points per knot when 1..4
    Range noiseRate;
    std::vector<MsgEvent> events; ///< Per knot
    u32 maxSystems = 0;
    PathSet paths;
};

std::optional<Rope> readRope(const Game& game, std::shared_ptr<const SnoFile> file,
                             std::vector<std::string>* issues = nullptr);

/// A `.phy`: what a rope's Verlet chain reads.
struct Physics {
    i32 snoId = -1;
    u32 flags = 0; ///< 2 never sleeps, 4 gravity, 8 drag against the wind, 0x100/0x200 clamps, ...
    i32 maxIterations = 0;
    f32 friction = 0.f, rollingResistance = 0.f, restitution = 0.f;
    f32 linearDamping = 0.f, angularDamping = 0.f;
    u32 collisionMask = 0;
    f32 dragCoeff = 0.f, airBuoyancy = 0.f;
    f32 accelerationMax = 0.f, speedMax = 0.f;
    f32 gravityMultiplier = 0.f;
    Range randomAccel;
};

std::optional<Physics> readPhysics(const Game& game, std::shared_ptr<const SnoFile> file,
                                   std::vector<std::string>* issues = nullptr);

struct Light {
    i32 snoId = -1;
    i32 shapingPreset = -1, stylePreset = -1, timeOfDayPreset = -1, performancePreset = -1;
    u32 flags = 0;
    i32 priority = 0;
    u32 maxInstances = 0;
    // tInstanceData
    i32 type = 0;
    i32 mobility = 0;
    i32 lightGroup = 0;
    u32 instanceFlags = 0;
    u32 affectsFlags = 0;
    i32 affectsGeometry = 0;
    i32 projectedTexture = -1;
    Range flickerAmount, flickerDelay;
    f32 danceRadius = 0.f;
    Range danceDelay;
    f32 systemDuration = 0.f; ///< `nSystemDuration`
    f32 outroDuration = 0.f;
    InterpScalar systemDurationScalar;
    f32 softShadowRadius = 0.f;
    f32 intensityForFog = 0.f;
    /// tStateA's `unk_7f495e`: 1 in 3,875 of 3,889 lights, whose
    /// `pathLightFalloffExponent` is always 8. The inverse-square falloff,
    /// as UE's `bUseInverseSquaredFalloff` [inferred].
    bool inverseSquared = true;
    /// tStateA's paths (pathRadius, pathColor, pathIntensity, ...) and the
    /// instance's own.
    PathSet paths;
};

std::optional<Light> readLight(const Game& game, std::shared_ptr<const SnoFile> file,
                               std::vector<std::string>* issues = nullptr);

template <typename T>
struct TimedKey {
    f32 time = 0.f;
    T value{};
};

struct HoudiniParticle {
    std::vector<TimedKey<Vector3f>> positions;
    std::vector<TimedKey<std::array<u8, 4>>> colors;
    std::vector<TimedKey<f32>> scales;
    std::vector<TimedKey<Vector3f>> nonUniformScales;
    std::vector<TimedKey<Quaternion>> rotations;
    std::vector<TimedKey<f32>> spins;
    std::vector<TimedKey<f32>> distortions;
};

struct HoudiniLifeEvent {
    u16 particle = 0;
    u16 type = 0; ///< Birth or death
    f32 time = 0.f;
};

struct HoudiniSim {
    i32 snoId = -1;
    f32 duration = 0.f;
    f32 radius = 0.f;
    bool hasRotation = false;
    f32 fps = 30.f;
    f32 compression = 0.f;
    std::vector<HoudiniLifeEvent> lifeEvents;
    std::vector<HoudiniParticle> particles;
};

std::optional<HoudiniSim> readHoudiniSim(const Game& game, std::shared_ptr<const SnoFile> file,
                                         std::vector<std::string>* issues = nullptr);

} // namespace whiteout::sno::d4
