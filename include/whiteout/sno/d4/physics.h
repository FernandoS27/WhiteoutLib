// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Diablo IV's physics data: the collision shapes and joints on an
/// appearance's bones (ragdolls, dangling props, breakables), the cloth Domino
/// cooked into a sub-object, and the Cloth SNO that tunes it. Values as the
/// files hold them; what the game builds from them is the consumer's business.

#include <whiteout/sno/d4/common.h>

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

/// `PolytopeData`: a convex hull as Domino cooked it (`dmPolytopeData`).
struct Polytope {
    /// `dmSubEdge`: a half-edge. Its twin is at its own index + twinOffset.
    struct SubEdge {
        i8 twinOffset = 0;
        u8 tail = 0; ///< The vertex it leaves
        u8 left = 0; ///< Its face
        u8 next = 0; ///< The next half-edge around that face
    };
    std::vector<Vector3f> vertices;
    std::vector<Vector4f> planes; ///< Normal in xyz, offset in w
    std::vector<SubEdge> subEdges;
    std::vector<u8> faceSubEdges; ///< Per face, its first half-edge
    Vector3f centroid{0.f, 0.f, 0.f};
    f32 volume = 0.f;
    f32 area = 0.f;
};

/// `CollisionShape`: one fixture, on a bone or a sub-object.
struct CollisionShape {
    u32 flags = 0;
    i32 type = 0; ///< `eType`
    i32 material = 0;
    i32 degrade = 0;
    f32 densityFactor = 0.f;
    f32 explosionFactor = 0.f;
    f32 velocityFactor = 0.f;
    std::vector<Polytope> polytopes;
    Vector3f p1{0.f, 0.f, 0.f};
    Vector3f p2{0.f, 0.f, 0.f};
    f32 radius = 0.f;
};

/// `ConstraintParameters`: a joint between two bones.
struct Constraint {
    u32 hash = 0;
    u32 flags = 0;
    i32 type = 0; ///< `eType`
    i32 bone1 = -1;
    i32 bone2 = -1;
    Prs frame1; ///< `localFrame1`, scale 1
    Prs frame2;
    f32 revoluteLow = 0.f, revoluteHigh = 0.f;
    f32 coneAngle = 0.f;
    f32 twistLow = 0.f, twistHigh = 0.f;
    i32 unk100 = 0; ///< unk_9d701d6
    f32 friction = 0.f;
    f32 compliance = 0.f;
    f32 angularHertz = 0.f, angularDampingRatio = 0.f;
    f32 linearHertz = 0.f, linearDampingRatio = 0.f;
    i32 motor = 0; ///< unk_66d7e12
    f32 duration = 0.f;
    f32 motorDampingRatio = 0.f;
    Range strength;
    bool ignoreGravity = false;
    Quaternion twistAxis{0.f, 0.f, 0.f, 1.f};
    i32 particleSystem = -1;
    f32 unk172 = 0.f; ///< unk_5cad7b9
};

/// `ClothData`: a sub-object's cooked dmCloth, the 288-byte header's counts and
/// its 27 arrays. Per-particle arrays hold `vertexCapacity` entries (the count
/// padded), but for `followerIndices`; the first `kinematicCount` particles are
/// skinned, never simulated.
struct ClothData {
    /// The capsule, plane and bind-pose records store the position first and the
    /// rotation second; the game's reflection names the two the other way round.
    struct Capsule {
        Vector4f position{0.f, 0.f, 0.f, 0.f};
        Vector4f rotation{0.f, 0.f, 0.f, 1.f};
        Vector4f scale{1.f, 1.f, 1.f, 1.f};
        f32 radius1 = 0.f, radius2 = 0.f;
        f32 height = 0.f;
        f32 friction = 0.f;
        u16 bone = 0xFFFF; ///< Skeleton bone, through `driverMap`
        u8 solver = 0;
        u8 hide = 0;
    };
    struct Plane {
        Vector4f position{0.f, 0.f, 0.f, 0.f};
        Vector4f rotation{0.f, 0.f, 0.f, 1.f};
        f32 stiffness = 0.f;
        f32 friction = 0.f;
        u16 bone = 0xFFFF;
    };
    struct Frame {
        Vector4f position{0.f, 0.f, 0.f, 0.f};
        Vector4f rotation{0.f, 0.f, 0.f, 1.f};
        Vector4f scale{1.f, 1.f, 1.f, 1.f};
    };
    struct Cluster {
        u16 start = 0;
        u16 end = 0;
    };

    std::string name;
    f32 density = 0.f;
    u16 vertexCount = 0, vertexCapacity = 0, kinematicCount = 0, triangleCount = 0;
    u16 constraintCount = 0;
    u16 bendCount = 0; ///< unk_9460e91: bend triangles
    u16 maxLevel = 0;
    u16 boneCount = 0;   ///< `driverMap`'s length: skeleton bones it covers
    u16 driverCount = 0; ///< Local bones: `driverBindPose`'s length

    std::vector<Vector4f> bindVertices;
    std::vector<Vector4f> bindNormals;
    std::vector<f32> invMasses;
    std::vector<f32> blendWeights;
    std::vector<f32> animBlendFractions;
    std::vector<std::array<Vector4f, 4>> deltaFrames;
    std::vector<u16> levels;
    std::vector<f32> attachmentLengths;
    std::vector<u16> parentIndices;
    std::vector<u16> kinematicRoots;
    std::vector<u16> tangentIndices;
    std::vector<Vector4f> weights;
    std::vector<u16> driverInfluences; ///< Four local bones per particle
    std::vector<u16> followerIndices;  ///< `vertexCount` of them: the skeleton bone each particle drives, 0xFFFF none
    std::vector<u16> triangles;        ///< Three per triangle
    std::vector<u16> constraintIndices; ///< Two per constraint
    std::vector<f32> constraintLengths;
    std::vector<u16> bendTriangles; ///< unk_8ecbb2b, three per bend
    std::vector<f32> bendWeights;   ///< unk_9f71907, three per bend
    std::array<std::vector<Cluster>, 4> clusters; ///< Warp, weft, shear, bend
    std::vector<Capsule> capsules;
    std::vector<Plane> planes;
    std::vector<Frame> driverBindPose;
    std::vector<u16> driverMap; ///< Skeleton bone -> local bone, 0xFFFF unused
};

/// A Cloth SNO (`ClothDefinition`): the tuning a look's sub-object simulates
/// its cooked cloth with (`dmClothTuningMirror`), and the host's wind.
struct Cloth {
    i32 snoId = -1;
    u32 flags = 0;
    i32 relaxSteps = 0; ///< unk_2a6986f: the settle loop's steps, run before the first step
    Vector3f gravity{0.f, 0.f, 0.f};
    Vector3f selfWind{0.f, 0.f, 0.f};
    Vector4f windRotation{0.f, 0.f, 0.f, 1.f}; ///< `ptInvTransform`
    i32 bone = -1;
    i32 iterations = 0;
    f32 actorTrackingFactor = 0.f, boneTrackingFactor = 0.f;
    f32 stretchingStiffness = 0.f, horizontalStiffness = 0.f, shearStiffness = 0.f, bendingStiffness = 0.f;
    f32 explosionFactor = 0.f, impulseCap = 0.f, impulseFactor = 0.f;
    f32 windFactor = 0.f, dragFactor = 0.f, liftFactor = 0.f, dampingFactor = 0.f;
    f32 skinOffset = 0.f, skinExponent = 0.f, skinStiffness = 0.f;
    f32 attachmentStiffness = 0.f;
    f32 blendHertzAdd = 0.f, blendHertz = 0.f, blendDampingRatio = 0.f;
    f32 animBlendFraction = 0.f;
    f32 density = 0.f;
    f32 frictionScale = 0.f;
    i32 flatten = 0, useShapeCollision = 0, isStatic = 0;
    i32 heightField = 0;             ///< unk_cb063a7: collide with a ground patch
    i32 heightFieldCellsPerUnit = 0; ///< unk_73a63cf
    i32 solverOverride = 0;
    i32 bendModel = 0;
    f32 heightFieldFriction = 0.f; ///< unk_570fcff
    f32 capsuleFriction = 0.f;     ///< unk_b8886b
    f32 unk212 = 0.f;              ///< unk_a3b3e2: nothing reads it
    f32 planeFriction = 0.f;       ///< unk_c5496ae
    f32 planePush = 0.f;           ///< unk_fc18a85: the fraction of a plane's penetration undone per step
    f32 worldWindStrength = 0.f;
    Range selfWindAmplitude;
    Range selfWindFrequency;
    i32 ambientSound = -1;
};

std::optional<Cloth> readCloth(const Game& game, std::shared_ptr<const SnoFile> file,
                               std::vector<std::string>* issues = nullptr);

} // namespace whiteout::sno::d4
