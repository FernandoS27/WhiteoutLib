// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file limb_setup.h
 * @brief How a limb bends at a pose: the one setup the editor's drag and the
 *        `LimbIk` stage both solve from (EDIT_MODE_ANIMATION_NEXT_PLAN.md K1).
 *
 * A pose here is model-space frames, one per node, which both the editor's
 * sampled pose and the animator's `Pose::frame` are. The hinge is the Lower's
 * Bend joint carried by its parent when the joint has a record, and
 * `FallbackHinge` when it has none, so a limb bends the same way whether it is
 * dragged or played.
 */

#include <optional>
#include <span>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "../nodes/tree.h"
#include "ik.h"
#include "limbs.h"

namespace whiteout {
namespace models {
namespace wem {

/// The bone's own length: its pivot to its first child BONE's pivot at rest,
/// in the model's space, as a unit vector. Zero for a leaf. A helper hanging off
/// an elbow is not what the forearm points along.
Vector3f BoneSegment(const NodeTree& tree, u32 bone);

/// The axis @p node's Bend joint turns about at @p frames, in the model's
/// space: the record's axis at bind, carried by the PARENT's turn, since a
/// knee's hinge turns with the thigh. Zero when the node has no Bend joint.
Vector3f JointHingeAxis(const NodeTree& tree, std::span<const Matrix44f> frames, u32 node);

/// How far @p node is bent about its joint's axis at @p frames: degrees from
/// its bind, the angle Flex's Bend swings and a joint's limits bound. Zero with
/// no Bend joint.
f32 JointBendDeg(const NodeTree& tree, std::span<const Matrix44f> frames, u32 node);

/// @p limb's pivots and its End's world rotation at @p frames.
LimbPress LimbPressOf(std::span<const Matrix44f> frames, const Limb& limb);

/// The hinge, limits and bend @p limb solves with at @p press: its Lower's
/// joint when it has a record, else the plane the press bends in, blended within
/// 10 degrees of straight toward the rest's plane, itself blended so toward
/// forward (a leg bends forward). A straight press bends the way the fallback says, so a joint whose
/// axis points the other way is turned round with its limits. The side is the
/// setup's (`sideFromSetup`): a clip passing its knee through straight does
/// not flip the solve. With @p pole, a point the knee is to face, the press
/// near straight is blended toward the plane that puts it on that side instead:
/// one that bends on past straight to a pole there is not solved to the other
/// side and swung half round.
LimbSetup LimbSetupOf(const NodeTree& tree, std::span<const Matrix44f> frames, const Limb& limb,
                      const LimbPress& press, const std::optional<Vector3f>& pole = std::nullopt);

/// The turn about the Upper-to-End line that swings the Lower toward @p pole,
/// radians, for `SwivelLimb`. None when the Lower or the pole is on the line:
/// no side to swing from, or none to swing to. A pole where the Lower already
/// points asks for 0.
std::optional<f32> PoleSwivel(const LimbPress& solved, const Vector3f& pole);

/// @p solve, then the whole limb swung by @p angleRad about the Upper-to-End
/// line where @p solve left it, as one solve: three world turns in the same
/// order, the End's place and rotation unchanged by the swing.
LimbSolve SwungSolve(const LimbPress& press, const LimbSolve& solve, f32 angleRad);

/// @p node's world rotation at rest: none on a pivot rig, its bind's on an
/// explicit one. What a frame's rotation reads with nothing keyed.
Quaternion RestRotation(const NodeTree& tree, u32 node);

/// The End's world rotation a goal turned to @p goalWorld asks for: the End
/// keeps the turn it had against the goal at rest, as a child would.
Quaternion EndRotationFromGoal(const NodeTree& tree, u32 goal, u32 end, const Quaternion& goalWorld);

/// The goal's world rotation that asks for @p endWorld: the inverse of
/// @ref EndRotationFromGoal, which a goal fitted to an animation is keyed with.
Quaternion GoalRotationFromEnd(const NodeTree& tree, u32 goal, u32 end, const Quaternion& endWorld);

} // namespace wem
} // namespace models
} // namespace whiteout
