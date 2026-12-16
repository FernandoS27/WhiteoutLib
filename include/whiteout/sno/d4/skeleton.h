// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// A Diablo IV appearance's bones and hardpoints (`tStructure.ptBoneData[0]`).

#include <whiteout/sno/d4/common.h>
#include <whiteout/sno/d4/physics.h>

#include <utility>
#include <vector>

namespace whiteout::sno::d4 {

struct Bone {
    u32 hash = 0; ///< Animations bind by it; no readable names ship
    u32 flags = 0;
    i32 parent = -1;
    u16 lod = 0;         ///< Bones whose `nLOD` is below the animation LOD are not sampled
    u16 trueBoneLod = 0; ///< `nTrueBoneLOD`
    /// Past `baseBoneCount`: a cloth-simulation bone (`dwFlags` 1, `nLOD` 65535).
    bool cloth = false;
    i32 particleSystem = -1;
    Sphere bounds;
    Prs transform;            ///< Model space at bind
    Prs transformInv;         ///< Its inverse
    Prs transformParentRel;   ///< Local: W[i] = W[parent]·P[i]
    Prs transformSkinningInv; ///< Skinning: PoseWorld[b]·transformSkinningInv[b]
    std::vector<CollisionShape> shapes;  ///< `ptShapes`: the bone's body, when it has one
    std::vector<Constraint> constraints; ///< `ptConstraint`
};

struct Hardpoint {
    u32 hash = 0; ///< hashLowerColon("HP_rightWeapon"), ...
    u32 hashFlag = 0;
    i32 bone = -1; ///< -1: the model root
    bool ignoreParentOrientation = false;
    /// Model space at bind; it follows its bone as BoneWorld·transformInv[bone]·transform.
    Prs transform;
};

/// `CollisionCapsule`: a capsule on a hardpoint.
struct CollisionCapsule {
    f32 radiusA = 0.f;
    f32 radiusB = 0.f;
    f32 length = 0.f;
    Hardpoint hardpoint;
    u32 shapeFlags = 0;
    i32 navBehavior = 0;
};

struct Skeleton {
    std::vector<Bone> bones;
    i32 baseBoneCount = 0; ///< Player pieces share their first 190 bones by hash and order
    i32 clothBoneCount = 0;
    i32 maxAnimLod = 0;
    std::vector<Hardpoint> hardpoints;
    std::vector<Constraint> loopConstraints; ///< `ptLoopConstraints`
    /// `ptGlobalComponentClothCapsules`: capsules another piece's cloth collides with, by slot hash.
    std::vector<std::pair<CollisionCapsule, u32>> clothCapsules;
    u32 ragdollDegrade = 0; ///< `uRagdollDegrade`

    /// The index of a bone by hash, -1 when absent.
    i32 findBone(u32 hash) const {
        for (size_t i = 0; i < bones.size(); ++i)
            if (bones[i].hash == hash)
                return static_cast<i32>(i);
        return -1;
    }
    const Hardpoint* findHardpoint(u32 hash) const {
        for (const Hardpoint& h : hardpoints)
            if (h.hash == hash)
                return &h;
        return nullptr;
    }
};

} // namespace whiteout::sno::d4
