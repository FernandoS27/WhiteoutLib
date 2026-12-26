// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// A Diablo IV particle system (`.prt`): its flags, facing and alignment,
/// emitter, links, and every path by field name. The texture animation is
/// its material's.

#include <whiteout/sno/d4/common.h>

#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace whiteout::sno {
struct SnoFile;
}

namespace whiteout::sno::d4 {

class Game;

struct PointEmitter {};

struct BoxEmitter {
    bool even = false;
    InterpPath extents; ///< A vector path: per axis min and max
};

struct CylinderEmitter {
    i32 facing = 0; ///< 0 +Z, 1 +X, 2 +Y, 3 −Z, 4 −X, 5 −Y
    InterpPath wedge, radius, edgeWidth, height;
    bool even = false;
    bool edgeWidthEnabled = false;
    bool outerEdge = false;
};

struct SphericalCapEmitter {
    i32 facing = 0;
    InterpPath cone, radius;
};

struct SubObjectEmitter {
    bool sequential = false;
    u32 subObjectName = 0;
    InterpPath sequentialRange;
};

/// A subtype this view does not know; its `dwType`.
struct UnknownEmitter {
    u32 type = 0;
};

using Emitter =
    std::variant<PointEmitter, BoxEmitter, CylinderEmitter, SphericalCapEmitter, SubObjectEmitter, UnknownEmitter>;

struct ParticleSystem {
    i32 snoId = -1;
    i32 type = 0; ///< `eType`: billboards 0, 2, 5, 6, 7; meshes 1, 3, 9; Houdini 8
    u32 flags = 0, flagsEx = 0, flagsEx2 = 0;
    f32 systemDuration = 0.f, outroDuration = 0.f, prepumpDuration = 0.f;
    InterpScalar systemDurationScalar;
    i32 renderDistance = 0;
    i32 uvFlipping = 0;
    i32 material = -1;
    i32 houdini = -1;
    i32 appearance = -1; ///< Mesh particles (eType 9)
    i32 actor = -1;      ///< Mesh particles (eType 1, 3)
    i32 physics = -1;
    i32 spawnOnCollision = -1;
    i32 vectorField = -1;
    f32 collisionRadius = 0.f; ///< unk_471cfa5: the sphere a physics particle (eType 2) meets the world as
    f32 normalBias = 0.f, windFactor = 0.f, explosionFactor = 0.f, explosionFriction = 0.f, mass = 0.f;
    u32 maxSystems = 0;
    f32 lowFxMultiplier = 1.f;
    f32 clutterZOffset = 0.f;
    u32 lookHash = 0;
    u32 shaderMapOverride = 0xFFFFFFFFu;
    Quaternion ssOrientationOffset{0.f, 0.f, 0.f, 1.f};
    std::vector<Emitter> emitters; ///< One in every sampled file
    i32 facing = 0;
    i32 secondaryFacing = 20; ///< 20: none
    f32 blendPercentage = 1.f;
    i32 alignment = 0;
    Vector3f alignmentOffset{0.f, 0.f, 0.f};
    f32 decalDepth = 0.f; ///< unk_a79a409: how far a decal's box (eType 6) reaches to either side
    f32 normalBend = 0.f; ///< unk_daaa964: a billboard corner's normal leans out by it
    f32 boundingRadius = 0.f;
    u32 minSize = 0, maxSize = 0; ///< Pixel clamps, 0 = none
    f32 distanceFromCamera = 0.f;
    f32 nearSpawnRadius = 0.f;
    f32 mergeDistance = 0.f;     ///< unk_63d7722: tiled systems merge within it
    f32 groundProbeOffset = 0.f; ///< unk_5a7f188: the ground probe's height at birth
    Vector3f vectorFieldDim{1.f, 1.f, 1.f};
    i32 vectorFieldAddressMode = 0;
    f32 vectorFieldScrollSpeed = 0.f;
    /// pathParticleScale, pathSystemSpawnRate, ... (unnamed ones as unk_<hash>).
    PathSet paths;
};

std::optional<ParticleSystem> readParticleSystem(const Game& game, std::shared_ptr<const SnoFile> file,
                                                 std::vector<std::string>* issues = nullptr);

/// A vector field (`.vfd`, `VectorFieldDefinition`): a grid of velocities a
/// particle system places around itself (`snoVectorField`).
struct VectorField {
    i32 snoId = -1;
    i32 dimX = 0, dimY = 0, dimZ = 0;
    f32 magMin = 0.f, magMax = 0.f; ///< The game never reads them
    Aabb bounds;                    ///< The authoring volume's
    std::vector<Vector3f> samples;  ///< dimX · dimY · dimZ of them, x fastest
};

std::optional<VectorField> readVectorField(const Game& game, std::shared_ptr<const SnoFile> file,
                                           std::vector<std::string>* issues = nullptr);

} // namespace whiteout::sno::d4
