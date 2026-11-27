// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file limbs.h
 * @brief A limb read off the rig record (EDIT_MODE_AUTO_IK_DESIGN.md §3.3), and
 *        the chain above a tip.
 *
 * The record says what a node is; this says which nodes make one limb, so a
 * solve can take the whole of it. It reads `NodeTree` and `Node::rig` and
 * nothing else — no session, no pose — which is why it sits beside the record
 * rather than in the editor (EDIT_MODE_TPOSE_PLAN.md T0).
 */

#include <optional>
#include <span>
#include <vector>

#include <whiteout/common_types.h>

#include "../nodes/tree.h"
#include "record.h"

namespace whiteout {
namespace models {
namespace wem {

// ---- The tree, as the rig reads it ------------------------------------------------

/// @p node's parent, or `kInvalidNode` when it has none or parents itself.
u32 ParentOf(const NodeTree& tree, u32 node);

/// What the record calls @p node.
RigRole RoleOf(const NodeTree& tree, u32 node);

/// A node a rig turns: a bone or a helper.
bool IsJoint(const NodeTree& tree, u32 node);

/// A joint with no parent.
bool IsRoot(const NodeTree& tree, u32 node);

// ---- A limb -----------------------------------------------------------------------

/// A limb as the record names it (§3.3): Upper, Lower, the Hocks of a
/// three-joint leg, and the End, with the Twist bones between them riding.
struct Limb {
    u32 upper = kInvalidNode;
    u32 lower = kInvalidNode;
    /// The Hock nearest the Lower; every joint from it to the End rides it.
    u32 hock = kInvalidNode;
    u32 end = kInvalidNode;
    /// What lies between and rides: the Twist bones, and any Hock after the
    /// first. A Twist bone is keyed by its share of the End's twist
    /// (`rigging/followers.h`); the rest never are.
    std::vector<u32> riders;
};

/// @p node's limb when it is one of a limb's joints (Upper, Lower, Hock or
/// End) and the record names the whole of it, the Twist bones skipped.
std::optional<Limb> LimbOf(const NodeTree& tree, u32 node);

/// The joints a chain of @p length above @p tip turns, top first: bones and
/// helpers, Twist bones skipped, and never a Body or a root — those move the
/// figure, they do not reach.
std::vector<u32> ChainAbove(const NodeTree& tree, u32 tip, u32 length);

// ---- A hand's digits (EDIT_MODE_TPOSE_NEXT_PLAN.md N0) -------------------------------

/// One finger or thumb: a chain of joints under a hand.
struct Digit {
    /// Knuckle first, tip last; two or more.
    std::vector<u32> joints;
    /// The joint it hangs from: the hand, or the palm joint it grows out of.
    u32 base = kInvalidNode;
};

/// A hand's digits, and which of them is the thumb.
struct HandDigits {
    std::vector<Digit> digits;
    /// Into `digits`, or -1: the digit a name calls the thumb.
    i32 thumb = -1;
    /// The two readings apart. The shape's — the knuckle nearest the wrist,
    /// under 60% of the others' median — agrees with the names on 86% of named
    /// hands (N0), short of the 95% it needed: measured, never used.
    i32 thumbByName = -1;
    i32 thumbByShape = -1;
};

/// A first joint standing nearer the joint above it than this share of its own
/// bone is the palm's: mGear's `meta_L0_3_jnt` sits 1.0 from `meta_L0_2_jnt`
/// and 6.4 from the finger it carries.
inline constexpr f32 kDigitStubShare = 0.25f;

/**
 * @brief The digits under arm End @p end, as the record names them: every run
 *        of `Digit` joints below it, knuckle to tip. A hand the record names no
 *        digit under is read by its shape (@ref DigitsByShape) — a record saved
 *        before digits had a role.
 *
 * The thumb is the digit named `thumb` or `tmb`.
 */
HandDigits DigitsOf(const NodeTree& tree, u32 end);

/**
 * @brief The digits under arm End @p end by shape alone, every role read from
 *        @p rig (one per node) — the record a detection is writing.
 *
 * Every chain below the End that ends in a leaf, from the joint under the last
 * branch down, two joints or more; props and pads are not part of a hand. A
 * first joint that is a stub (`kDigitStubShare`) or named `meta`, `palm` or
 * `carpal` is the palm's, and the digit starts below it. Walks `children`,
 * never index order: an imported tree is not parent-first.
 */
HandDigits DigitsByShape(const NodeTree& tree, u32 end, std::span<const NodeRig> rig);

/// The head the trunk rule turns (N1): a Head no other Head carries, a centre
/// one before a sided one, one with a Neck or a Spine above it before one
/// without, then the first. `kInvalidNode` for a rig with no Head.
u32 HeadOf(const NodeTree& tree);

} // namespace wem
} // namespace models
} // namespace whiteout
