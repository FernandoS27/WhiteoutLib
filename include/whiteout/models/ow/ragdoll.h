// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file ragdoll.h
 * @brief The rigid bodies of an Overwatch model and what joins them.
 *
 * The engine is Domino. A model has up to two rigs in one list: the whole ragdoll, a
 * body that has been let go of, and the partial one, hair and straps and coat tails
 * that swing on a body its clips move. Each shape says what its bone's body is in
 * each.
 */

#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/ow/guid.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::ow {

/// What a bone's body is in one of the two rigs.
enum class BodyMotion : u8 {
    None = 0,      ///< The rig has no body there.
    Dynamic = 1,   ///< The simulation moves it.
    Kinematic = 2, ///< It follows the clip, and moves what hangs from it.
    Static = 3,
};

/// Of a body. A bone may have several, which are one body.
struct RagdollShape {
    enum class Form : u8 { Hull = 1, Capsule = 2, Sphere = 4 };

    Form form = Form::Capsule;
    u32 bone = 0; ///< Of the skeleton.
    BodyMotion whole = BodyMotion::Static;
    BodyMotion partial = BodyMotion::None;
    /// It is there while one of these is shown: Submesh::parts of the same model.
    u64 parts = ~u64{0};

    // In the bone's frame.
    Vector3f a{0.0f, 0.0f, 0.0f}; ///< A capsule's end, or a sphere's centre.
    Vector3f b{0.0f, 0.0f, 0.0f}; ///< The capsule's other end.
    f32 radius = 0.0f;
    std::vector<Vector3f> points; ///< A hull's.

    f32 density = 1.0f; ///< Times water's.
    f32 friction = 0.6f;
    f32 restitution = 0.0f;
    f32 rollingResistance = 0.2f;
    f32 gravityScale = 1.0f;
    f32 windSpeed = 0.0f;
    f32 windFactor = 0.0f;
    f32 dragFactor = 0.0f;
    f32 liftFactor = 1.0f;
    f32 contactHertz = 10.0f; ///< How soft it is against what is not simulated.
    f32 contactDamping = 0.7f;
    bool collides = true; ///< With the rest of its rig, where that says so too.
};

/// Between the body of @ref child's bone and that of @ref parent's, or of the first bone
/// above the child that has one. The angles are from the bind pose, where they are 0.
struct RagdollJoint {
    enum class Kind : u8 {
        Spherical = 0,
        Shoulder = 1, ///< A twist about z between two angles, and a swing inside a cone.
        Revolute = 2, ///< About z.
        Weld = 3,
        Prismatic = 4,
        Empty = 5, ///< The two do not collide, and nothing more.
        Distance = 6,
    };
    enum class Motor : u8 {
        Off = 0,
        Spring = 1,   ///< Back to the bind pose.
        Friction = 2, ///< Against any turn.
    };

    Kind kind = Kind::Weld;
    u32 parent = 0; ///< Bones of the skeleton.
    u32 child = 0;
    Quaternion frame{0.0f, 0.0f, 0.0f, 1.0f}; ///< In the child's frame.
    Vector3f pivot{0.0f, 0.0f, 0.0f};
    bool collide = false; ///< Whether the two do.

    /// Of the twist in radians, or of the slide in metres.
    f32 lower = 0.0f;
    f32 upper = 0.0f;
    bool limited = true;
    f32 coneAngle = 0.0f;
    f32 coneAzimuth = 0.0f; ///< Which way the cone leans from z, and how far.
    f32 coneTilt = 0.0f;

    Motor motor = Motor::Friction;
    f32 motorHertz = 2.0f;
    f32 motorDamping = 1.0f;
    f32 friction = 0.5f; ///< Of the torque the child's weight has on the joint.

    // Of a weld; 0 is rigid.
    f32 angularHertz = 5.0f;
    f32 angularDamping = 0.7f;
    f32 linearHertz = 0.0f;
    f32 linearDamping = 0.7f;

    // Of a distance.
    Vector3f childPivot{0.0f, 0.0f, 0.0f};
    f32 minLength = 0.0f;
    f32 maxLength = 0.0f;
    f32 hertz = 0.0f;
    f32 damping = 0.7f;
};

struct Ragdoll {
    std::vector<RagdollShape> shapes;
    std::vector<RagdollJoint> joints;

    /// Whether the simulation moves something of the partial rig, or of the whole one.
    bool hasPartial() const;
    bool hasWhole() const;
};

enum class RagdollMode : u8 {
    None = 0,
    Partial = 1, ///< The partial rig swings on the clip.
    Whole = 2,   ///< The body has been let go of.
};

/// How an entity uses its model's.
struct RagdollSettings {
    RagdollMode mode = RagdollMode::None; ///< To begin with: scripts and clips change it.
    /// The share of what the clip moves that the partial rig is carried along by, and not
    /// shaken by.
    f32 inheritedMotion = 0.6f;
    f32 settleSeconds = 0.0f; ///< Simulated before it is first seen.
};

/// What a clip's effect does to it for a while.
struct RagdollCommand {
    RagdollMode mode = RagdollMode::None;
    bool allBut = false;    ///< @ref bones are those left out, not those meant.
    std::vector<u32> bones; ///< Bone::id. With none it is about all of them.
    f32 start = 0.0f;       ///< Seconds into the clip that has the effect.
    f32 duration = 0.0f;    ///< 0 for what lasts.

    /// Whether the simulation has the body of bone @p id while this lasts.
    bool simulates(u32 id) const;
};

} // namespace whiteout::models::ow
