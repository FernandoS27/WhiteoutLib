// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file followers.h
 * @brief A forearm's twist bones taking their share of a hand's turn
 *        (EDIT_MODE_ANIMATION_NEXT_PLAN.md K5; EDIT_MODE_AUTO_IK_DESIGN.md §9).
 *
 * A twist bone shares the End's twist about the Lower-to-End line, measured
 * against the Lower from rest. Poses are model-space frames, one per node, as
 * `limb_setup.h` takes them; a rest is the same for the tree at rest.
 */

#include <span>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "../nodes/tree.h"
#include "limbs.h"

namespace whiteout {
namespace models {
namespace wem {

/// Every node's frame at rest: its pivot on a pivot rig, its composed bind on
/// an explicit one.
std::vector<Matrix44f> RestFrames(const NodeTree& tree);

/// @p outer's twist about unit @p axis against @p inner: the angle between
/// their first axes seen down @p axis, or their second where the first lies
/// along it. Radians.
f32 TwistAbout(const Matrix44f& outer, const Matrix44f& inner, const Vector3f& axis);

/// The Twist bones a hand's turn spreads over, elbow first: the limb's riders
/// between the Lower and the End, and the Twist bones hanging from the Lower
/// beside the End.
std::vector<u32> ForearmTwists(const NodeTree& tree, const Limb& limb, std::span<const Matrix44f> rest);

/// @p node's twist past the Lower about the Lower-to-End line at @p frames,
/// from @p rest: what a share is a share of. Radians in (-π, π].
f32 ForearmTwist(std::span<const Matrix44f> frames, std::span<const Matrix44f> rest, const Limb& limb, u32 node);

/// The world turn, through @p node's origin, that takes twist bone @p node to
/// @p share of @p endTwist: the End's `ForearmTwist`, read before any twist
/// bone turns, since turning one the hand rides turns the hand too.
Quaternion TwistFollowTurn(std::span<const Matrix44f> frames, std::span<const Matrix44f> rest, const Limb& limb,
                           u32 node, f32 share, f32 endTwist);

/// One twist bone's share as a limb's poses show it.
struct TwistMeasure {
    u32 node = kInvalidNode;
    /// The least-squares slope of its twist on the End's, through none.
    f32 share = 0.0f;
    /// How well that line fits, 0 to 1 (r²).
    f32 steadiness = 0.0f;
    /// False where the End turned less than the spread asked over the poses:
    /// nothing to measure a share against.
    bool measured = false;
};

/// Each of @p limb's forearm twist bones measured over @p poses.
std::vector<TwistMeasure> MeasureTwistShares(const NodeTree& tree, const Limb& limb,
                                             std::span<const std::vector<Matrix44f>> poses,
                                             std::span<const Matrix44f> rest, f32 minSpreadRad);

} // namespace wem
} // namespace models
} // namespace whiteout
