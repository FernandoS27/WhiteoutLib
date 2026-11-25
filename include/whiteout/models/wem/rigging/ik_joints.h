// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file ik_joints.h
 * @brief The limbs a 3ds Max IK chain held, found from how a model's clips
 *        move (EDIT_MODE_SC2_RIG_REBUILD_PLAN.md R1).
 *
 * Max exports what its chains did, not the chains: a foot may hang from the
 * root, or from the dummy that was the chain's goal, and only meet its shin's
 * tip. Such a node's place is not what its parent's frame explains but what
 * another bone's frame does. Per clip, one point fixed in both frames keeps
 * them together, the ankle the hierarchy lost; the artist lets go of the goal
 * in some clips, so the joint is the clips' consensus, and a clip holds it or
 * does not.
 *
 * The clips are read at their own key times, where the export sampled the
 * solve: between them a chain's turns and a goal's place interpolate apart.
 */

#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "../document.h"

namespace whiteout {
namespace models {
namespace wem {

struct IkJointOptions {
    /// A node is looked at when its place in its parent's frame wanders by
    /// this share of the model's height (`ModelHeight`) in nine moments of ten.
    f32 moveShare = 0.005f;
    /// A clip holds a joint when its median miss is under this share.
    f32 holdShare = 0.002f;
    /// A clip in which the two frames turn apart by less than this fits any
    /// point, and gives no fit of its own.
    f32 fitTurnDegrees = 5.0f;
    /// The moments read, over every clip, at most.
    u32 maxMoments = 1200;
};

/// One joint the hierarchy does not hold.
struct IkJoint {
    u32 node = kInvalidNode; ///< What travels: a foot, a hand, or Max's goal dummy.
    u32 host = kInvalidNode; ///< The chain's tip bone it meets.
    /// The skinned End the joint carries: `node` when it skins, else its one
    /// child with skin under it; none for a bare goal.
    u32 part = kInvalidNode;
    Vector3f atHost{0, 0, 0}; ///< The joint, in the host's frame.
    Vector3f atNode{0, 0, 0}; ///< The joint, in the node's frame.
    f32 held = 0.0f;          ///< Share of the moments in clips that hold it.
    std::vector<u32> clips;   ///< The clips that hold it, by document index.
    u32 turnedClips = 0;      ///< Of those, the ones in which the two turn apart.
    f32 travel = 0.0f;        ///< How far the node wanders off its parent, a share of the height.
    f32 miss = 0.0f;          ///< Median miss over the held clips' moments, a share of the height.
    /// The joints from the host up to the nearest branch, Max's connectors
    /// (a joint on its parent's pivot with one child) not counted; 0 with no
    /// branch above.
    u32 chainJoints = 0;
    /// It reads as a limb (the plan's §1.3): the node travels, its pivot is
    /// the joint and the joint the host's far end, it holds in half the
    /// moments and in two clips that turn, the model has three clips, and the
    /// host hangs two or three joints below a branch.
    bool chain = false;
};

/// The joints of @p model's nodes, one per node that travels off its parent:
/// its best host by the share of moments held, then by miss. Global loops are
/// not read. Ordered by node.
std::vector<IkJoint> FindIkJoints(const Document& document, u32 model, const IkJointOptions& options = {});

} // namespace wem
} // namespace models
} // namespace whiteout
