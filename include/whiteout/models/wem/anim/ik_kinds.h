// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file ik_kinds.h
 * @brief IK stages as one family (EDIT_MODE_LIMB_IK_DESIGN.md §7): what each
 *        kind reads and reaches, the nodes its solve writes, where its goal
 *        and pole stand on its chain, and its solve.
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
    u8 minJoints = 0; ///< The chain's length, End included.
    u8 maxJoints = 0;
    bool pole = false;    ///< Reads `targets[1]` as a pole.
    bool endTurn = false; ///< The End can take its goal's turn (`orient`).
    bool planar = false;  ///< Bends in one plane, so a pole names a side.
};

/// How far up from its End a chain may reach: Auto IK's own `kChainLengthMax`.
inline constexpr u8 kIkChainJointsMax = 9;

/// @p kind's row; null for a stage that is not IK.
const IkTraits* IkTraitsOf(StageKind kind);

/// Whether @p stage can solve on @p tree: an IK kind whose chain is as long as
/// the kind takes, every joint of it and its goal a node.
bool IkReady(const NodeTree& tree, const PoseStage& stage);

/// The goal @p stage reads, or `kInvalidNode`.
u32 IkGoalOf(const NodeTree& tree, const PoseStage& stage);

/// The pole, where the kind reads one and the stage has it; else `kInvalidNode`.
u32 IkPoleOf(const NodeTree& tree, const PoseStage& stage);

/// The two-bone limb a `LimbIk` stage of three joints solves: its Upper, Lower
/// and End, and a three-joint leg's Hock when the record names the limb whole.
Limb IkLimbOf(const NodeTree& tree, const PoseStage& stage);

/// The twist bones @p stage's solve turns: the forearm's under its last
/// segment whose record gives them a share of the End's turn. Most rigs have
/// none.
std::vector<u32> IkRiders(const NodeTree& tree, const PoseStage& stage);

/// Every node @p stage turns: its chain, top first, then its riders.
std::vector<u32> IkWrittenNodes(const NodeTree& tree, const PoseStage& stage);

/// Where an IK stage's controls stand on its chain.
struct IkControls {
    /// The End's place: where the goal stands.
    std::optional<Vector3f> goal;
    /// With `orient`, the goal's turn that asks for the End's.
    std::optional<Quaternion> goalTurn;
    /// Off the knee, toward the side it bends, by half the chain's length;
    /// none for a kind without a pole, or a straight chain with no hinge.
    std::optional<Vector3f> pole;
};

/**
 * @brief Where @p stage's goal and pole stand when its chain plays as
 *        @p frames have it (§4.1): the goal on the End, the pole off the knee.
 *
 * The knee is the inner joint farthest off the top-to-End line, the Lower of
 * a two-bone limb. A straight chain's bend side comes from @p hinge, an axis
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
    bool ok = false;
    /// The End landed on the goal; soft reach, a limit or a goal past the
    /// chain leave it short.
    bool reached = false;
};

/// @p stage's solve toward @p goal at @p frames, its knee swung toward
/// @p pole where the kind reads one.
IkTurns SolveIk(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage,
                const IkGoal& goal, const std::optional<Vector3f>& pole);

} // namespace wem
} // namespace models
} // namespace whiteout
