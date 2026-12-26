// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file ik_kinds.h
 * @brief IK stages as one family (EDIT_MODE_LIMB_IK_DESIGN.md §7,
 *        EDIT_MODE_IK_SOLVERS_DESIGN.md §3): what each kind reads and
 *        reaches, the nodes its solve writes, where its controls stand on
 *        its chain, and its solve.
 *
 * A new kind is a `StageKind` value, its row in `IkTraitsOf` and its case in
 * `SolveIk`. The runner, the export's bake and the editor ask here instead of
 * naming `LimbIk`.
 */

#include <optional>
#include <span>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "../nodes/tree.h"
#include "../rigging/ik.h"
#include "../rigging/limbs.h"
#include "pose_stage.h"

namespace whiteout {
namespace models {
namespace wem {

/// What an IK stage of one kind reads and reaches.
struct IkTraits {
    StageKind kind = StageKind::LimbIk;
    u32 minJoints = 0; ///< The chain's length, End included.
    u32 maxJoints = 0;
    bool pole = false;    ///< Reads `targets[1]` as a pole.
    bool endTurn = false; ///< The End can take its goal's turn (`orient`).
    bool planar = false;  ///< Bends in one plane, so a pole names a side.
    /// Controls beside the goal, from the top of the chain down
    /// (`targets[1..]`).
    u8 minInner = 0;
    u8 maxInner = 0;
    /// The goal is where the End goes; false: it is looked at.
    bool reaches = true;
    /// With every control where `IkControlsFor` stands it, the solve gives
    /// back the pose it was handed: the chain's own animation shows under
    /// the controls, and a control moves the chain from there.
    bool keepsPose = false;
    /// Each inner control holds a joint of the chain (`PoseStage::holds`);
    /// false where a kind has them: they are the points of a curve the chain
    /// lies along, and none is tied to a joint.
    bool holdsJoints = false;
};

/// How many controls a new Chain gets, the goal counted: the goal alone on
/// two bones or fewer, then one for every two bones and one more
/// (EDIT_MODE_IK_SOLVERS_DESIGN.md §15.3).
constexpr u32 ChainControlsFor(u32 joints) {
    const u32 bones = joints > 0 ? joints - 1 : 0;
    const u32 wanted = bones <= 2 ? 1u : bones == 3 ? 2u : bones / 2 + 1;
    return wanted < 8u ? wanted : 8u;
}

/// The joints a Spline's chain may have, and how many controls a new one
/// gets, the goal counted: two on three bones or fewer, then one more for
/// every three bones (EDIT_MODE_IK_SOLVERS_DESIGN.md §14.4).
inline constexpr u8 kSplineJointsMax = 32;
constexpr u32 SplineControlsFor(u32 joints) {
    const u32 bones = joints > 0 ? joints - 1 : 0;
    const u32 wanted = bones <= 3 ? 2u : bones / 3 + 2;
    return wanted < 8u ? wanted : 8u;
}

/// A Rope's chain has as many joints as it is given (§17). Its one control
/// beside the goal holds a joint, the one nearest the middle of its length
/// where none is set (EDIT_MODE_IK_SOLVERS_DESIGN.md §16).
inline constexpr u32 kRopeJointsMax = 0xFFFFFFFFu;

/// How far up from its End a chain may reach: Auto IK's own `kChainLengthMax`.
inline constexpr u8 kIkChainJointsMax = 9;

/// @p kind's row; null for a stage that is not IK. An `NChainIk` has a
/// Chain's.
const IkTraits* IkTraitsOf(StageKind kind);

/// How many controls a new @p kind stage over @p joints gets, the goal
/// counted: 1 for a kind with a goal alone, else within what the kind and the
/// chain take.
u32 IkControlCountFor(StageKind kind, u32 joints);

/// Whether @p stage's End takes its goal's own turn: a kind that takes one,
/// with `orient`, and not a Spline whose goal turns with its curve
/// (`alongCurve`), which reads no turn of the goal's.
bool IkGoalTurnsEnd(const PoseStage& stage);

/// Whether @p stage can solve on @p tree: an IK kind whose chain is as long as
/// the kind takes, every joint of it and its goal a node.
bool IkReady(const NodeTree& tree, const PoseStage& stage);

/// The goal @p stage reads, or `kInvalidNode`.
u32 IkGoalOf(const NodeTree& tree, const PoseStage& stage);

/// The pole, where the kind reads one and the stage has it; else `kInvalidNode`.
u32 IkPoleOf(const NodeTree& tree, const PoseStage& stage);

/// The controls beside the goal, top of the chain first; empty for a kind
/// that reads none.
std::vector<u32> IkInnerOf(const NodeTree& tree, const PoseStage& stage);

/// The joint each of @p stage's inner controls holds, as an index into
/// `driven`: its `holds` where they rise between the top and the End, else
/// spread evenly along the chain's rest length (`SpreadHolds`). Empty for a
/// kind whose controls hold no joint.
std::vector<u32> IkHeldJoints(const NodeTree& tree, const PoseStage& stage);

/// @p inner joints of the chain @p driven spread evenly along its rest
/// length, as indices into it: control @em k of `inner + 1` holds the joint
/// nearest `k / (inner + 1)` of the length, no joint twice, never the top or
/// the End. Fewer where the chain has not the joints.
std::vector<u32> SpreadHolds(const NodeTree& tree, std::span<const u32> driven, u32 inner);

/// Every control node of @p stage: its goal, its pole, its inner controls.
std::vector<u32> IkControlNodes(const NodeTree& tree, const PoseStage& stage);

/// The two-bone limb a `LimbIk` stage of three joints solves: its Upper, Lower
/// and End, and a three-joint leg's Hock when the record names the limb whole.
Limb IkLimbOf(const NodeTree& tree, const PoseStage& stage);

/// The twist bones @p stage's solve turns: the forearm's under its last
/// segment whose record gives them a share of the End's turn. Most rigs have
/// none.
std::vector<u32> IkRiders(const NodeTree& tree, const PoseStage& stage);

/// Every node from @p stage's top down to its End, top first: its chain, and
/// any joint between two of its joints, as a Hock under a leg's Lower.
std::vector<u32> IkChainPath(const NodeTree& tree, const PoseStage& stage);

/// Every node @p stage turns: its chain, top first, then its riders. A chain
/// that stretches (`StretchesBones`) moves the joints between its own too
/// (`IkChainPath`).
std::vector<u32> IkWrittenNodes(const NodeTree& tree, const PoseStage& stage);

/// The longest @p stage's solve may grow a bone, a share of its length
/// (EDIT_MODE_IK_SOLVERS_DESIGN.md §19): its `give`'s, or 1 for a rigid chain.
f32 IkStretchOf(const PoseStage& stage);

/// An Aim's line of sight as @p frame has its End: its `axis`, a unit world
/// direction, or none.
Vector3f IkSight(const PoseStage& stage, const Matrix44f& frame);

/// Where an IK stage's controls stand on its chain.
struct IkControls {
    /// The End's place: where the goal stands.
    std::optional<Vector3f> goal;
    /// With `orient`, the goal's turn that asks for the End's.
    std::optional<Quaternion> goalTurn;
    /// Off the knee, toward the side it bends, by half the chain's length;
    /// none for a kind without a pole, or a straight chain with no hinge.
    std::optional<Vector3f> pole;
    /// One per inner control (`IkInnerOf`): the joint it holds, or its place
    /// on the curve that lays the chain where it is (`FitSplineControls`).
    std::vector<Vector3f> inner;
};

/**
 * @brief Where @p stage's controls stand when its chain plays as @p frames
 *        have it (§4.1): the goal on the End, the pole off the knee, each
 *        inner control on its joint, or a Spline's by the chain where their
 *        curve lays it nearest. A goal that is looked at stands on the End's
 *        line of sight, as far out as it rests.
 *
 * The knee is the inner joint farthest off the top-to-End line, the Lower of
 * a two-bone limb; past two bones with `steadyFacing`, the farthest at rest, and
 * the pole on the side the limb faces as it rests. A straight chain's bend side comes from @p hinge, an axis
 * in the top joint's frame (the side an animation bends it), else from the
 * limb's own hinge (`LimbSetupOf`) or, past two bones, the plane it bends in
 * at rest.
 */
IkControls IkControlsFor(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage,
                         const std::optional<Vector3f>& hinge = std::nullopt);

/// The goal @p stage reads at @p frames: its goal node's place, and the End's
/// turn to hold, the goal's with `orient` where the kind takes it, else the
/// End's own.
IkGoal IkGoalAt(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage);

/// One kind's solve: a world turn per chain joint, top first and the End
/// last, each about where the turns before it left its joint.
struct IkTurns {
    std::vector<Quaternion> deltas;
    /// Where a solve lengthened bones (a chain that stretches, §17, §19):
    /// each joint's place, top first, which the turns alone do not reach.
    /// Empty where every bone keeps its length.
    std::vector<Vector3f> places;
    bool ok = false;
    /// The End landed on the goal; soft reach, a limit or a goal past the
    /// chain leave it short.
    bool reached = false;
};

/// Everything a solve is asked for at one pose.
struct IkAsk {
    IkGoal goal;
    std::optional<Vector3f> pole;
    /// One per inner control, top of the chain first.
    std::vector<Vector3f> inner;
};

/// What @p stage's controls ask at @p frames: `IkGoalAt`, the pole's place and
/// each inner control's.
IkAsk IkAskAt(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage);

/// @p stage's solve toward @p ask at @p frames.
IkTurns SolveIk(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage, const IkAsk& ask);

/// The same for a kind that reads a goal and a pole alone: its knee swung
/// toward @p pole where the kind reads one.
IkTurns SolveIk(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage,
                const IkGoal& goal, const std::optional<Vector3f>& pole);

/// Where a chain that springs is pulled (§19): each joint's place as its
/// kind's solve with its stretch lays it at @p frames, top first, an Aim's
/// point of sight after them, as far out as its target rests; and what holds
/// it (`StepShape`). No points where it cannot be solved.
struct IkShape {
    std::vector<Vector3f> points;
    ShapeHold hold;
};

IkShape IkShapeAt(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage);

} // namespace wem
} // namespace models
} // namespace whiteout
