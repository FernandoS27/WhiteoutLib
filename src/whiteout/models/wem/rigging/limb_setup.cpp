// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/rigging/limb_setup.h"

#include <cmath>

#include "whiteout/models/wem/nodes/node.h"
#include "whiteout/models/wem/skinning/setup.h"

namespace whiteout {
namespace models {
namespace wem {

namespace {

constexpr f32 kPi = 3.14159265358979323846f;

/// Every figure faces +X in the Blizzard space: the side a knee bends to.
const Vector3f kForward{1, 0, 0};

Vector3f OriginOf(const Matrix44f& m) {
    return Vector3f{m.data[3][0], m.data[3][1], m.data[3][2]};
}

/// Where @p node stands at rest: its pivot in a pivot rig, its composed bind
/// in an explicit one.
Vector3f RestPoint(const NodeTree& tree, u32 node) {
    return tree.rig == RigConvention::PivotRelative ? tree.nodes[node].pivot : tree.worldBind(node).translation;
}

const Joint* BendJointOf(const NodeTree& tree, u32 node) {
    if (node >= tree.size())
        return nullptr;
    const std::optional<Joint>& joint = tree.nodes[node].skin.joint;
    return joint.has_value() && joint->motion == JointMotion::Bend ? &*joint : nullptr;
}

/// The joint's axis as its record states it, at bind. A node's frame has turned
/// by nothing at rest, so the model's space and the parent's agree there and
/// one vector serves both — which is why Flex's two spaces coincide at rest.
Vector3f BindAxisOf(const NodeTree& tree, u32 node, const Joint& joint) {
    switch (joint.axis) {
    case JointAxis::X:
        return {1, 0, 0};
    case JointAxis::Y:
        return {0, 1, 0};
    case JointAxis::Z:
        return {0, 0, 1};
    case JointAxis::Along:
        return BoneSegment(tree, node);
    }
    return {0, 0, 0};
}

/// Under this sine of its bend (10 degrees) a press's plane is partly noise: a
/// walk's knee passing through straight leans a degree backward for a frame.
constexpr f32 kPlainBend = 0.17365f;

/// The plane @p press bends in; nearer straight than `kPlainBend`, blended
/// toward @p settled, so the hinge turns smoothly as the knee straightens and
/// does not flip as it passes through straight.
Vector3f LeanedHinge(const LimbPress& press, const Vector3f& settled) {
    const Vector3f u = press.lower - press.upper;
    const Vector3f v = press.end - press.lower;
    const f32 lengths = u.length() * v.length();
    if (lengths <= 1e-12f)
        return settled;
    const Vector3f bend = ::whiteout::cross(u, v) * (1.0f / lengths);
    // Folded past a right angle is bent, however small the sine.
    const f32 share = u.dot(v) <= 0.0f ? 1.0f : bend.length() / kPlainBend;
    if (share >= 1.0f)
        return bend.length() > 1e-6f ? bend.normalized() : settled;
    const Vector3f mixed = bend * (1.0f / kPlainBend) + settled * (1.0f - share);
    return mixed.length() > 1e-6f ? mixed.normalized() : settled;
}

/// The hinge a limb all but straight bends about to put its knee on @p pole's
/// side of @p press's line; none for a pole on the line.
std::optional<Vector3f> HingeToward(const LimbPress& press, const Vector3f& pole) {
    const Vector3f line = press.end - press.upper;
    if (line.length() < 1e-6f)
        return std::nullopt;
    const Vector3f axis = line.normalized();
    const Vector3f d = pole - press.upper;
    const Vector3f side = d - axis * d.dot(axis);
    if (side.length() < 1e-3f * line.length())
        return std::nullopt;
    return ::whiteout::cross(side, axis).normalized();
}

/// @p node's turn from bind at @p frames: its frame's rotation, the identity
/// at rest. The identity for no node, so a root's parent turns by nothing.
Quaternion MotionOf(const NodeTree& tree, std::span<const Matrix44f> frames, u32 node) {
    if (node >= tree.size() || node >= frames.size())
        return Quaternion::identity();
    return FromMatrix(frames[node]).rotation.normalized();
}

} // namespace

Vector3f BoneSegment(const NodeTree& tree, u32 bone) {
    if (bone >= tree.size())
        return {0, 0, 0};
    for (u32 child = 0; child < tree.size(); ++child) {
        if (tree.nodes[child].parent != bone || tree.nodes[child].kind != NodeKind::Bone)
            continue;
        const Vector3f gap = RestPoint(tree, child) - RestPoint(tree, bone);
        if (gap.length_squared() > 1e-12f)
            return gap.normalized();
    }
    return {0, 0, 0};
}

Vector3f JointHingeAxis(const NodeTree& tree, std::span<const Matrix44f> frames, u32 node) {
    const Joint* joint = BendJointOf(tree, node);
    if (joint == nullptr)
        return {0, 0, 0};
    const Vector3f axis = BindAxisOf(tree, node, *joint);
    if (axis.length_squared() <= 1e-12f)
        return {0, 0, 0};
    const Vector3f carried = MotionOf(tree, frames, tree.nodes[node].parent).rotate_vector(axis.normalized());
    return carried.normalized();
}

f32 JointBendDeg(const NodeTree& tree, std::span<const Matrix44f> frames, u32 node) {
    const Joint* joint = BendJointOf(tree, node);
    if (joint == nullptr)
        return 0.0f;
    const Vector3f axis = BindAxisOf(tree, node, *joint);
    if (axis.length_squared() <= 1e-12f)
        return 0.0f;
    // The node's turn against its parent's, both from bind: the bend, and
    // whatever else it has, in the bind's terms. Its twist about the axis is
    // the bend alone, and a world turn about the carried hinge adds to it one
    // for one.
    const Vector3f unit = axis.normalized();
    const Quaternion relative =
        MotionOf(tree, frames, tree.nodes[node].parent).inverse() * MotionOf(tree, frames, node);
    f32 along = relative.x * unit.x + relative.y * unit.y + relative.z * unit.z;
    f32 w = relative.w;
    if (w < 0.0f) {
        along = -along;
        w = -w;
    }
    return 2.0f * std::atan2(along, w) * 180.0f / kPi;
}

LimbPress LimbPressOf(std::span<const Matrix44f> frames, const Limb& limb) {
    LimbPress press;
    press.upper = OriginOf(frames[limb.upper]);
    press.lower = OriginOf(frames[limb.lower]);
    press.end = OriginOf(frames[limb.end]);
    if (limb.hock != kInvalidNode && limb.hock < frames.size())
        press.hock = OriginOf(frames[limb.hock]);
    press.endWorld = FromMatrix(frames[limb.end]).rotation.normalized();
    return press;
}

LimbSetup LimbSetupOf(const NodeTree& tree, std::span<const Matrix44f> frames, const Limb& limb,
                      const LimbPress& press, const std::optional<Vector3f>& pole) {
    LimbPress rest;
    rest.upper = RestPoint(tree, limb.upper);
    rest.lower = RestPoint(tree, limb.lower);
    rest.end = RestPoint(tree, limb.end);
    const bool leg = tree.nodes[limb.end].rig.limb == RigLimb::Leg;
    // Forward, square to the limb as the press has it; the rest's plane leaned
    // toward it, and the press's toward that.
    LimbPress unbent = press;
    unbent.lower = press.upper;
    LimbPress unbentRest = rest;
    unbentRest.lower = rest.upper;
    const Vector3f forward = FallbackHinge(unbent, unbentRest, kForward, leg);
    Vector3f settled = LeanedHinge(rest, forward);
    if (pole.has_value())
        settled = HingeToward(press, *pole).value_or(settled);
    const Vector3f fallback = LeanedHinge(press, settled);
    LimbSetup setup;
    setup.sideFromSetup = true;
    setup.hinge = fallback;
    const Vector3f joint = JointHingeAxis(tree, frames, limb.lower);
    if (joint.length_squared() < 1e-12f)
        return setup;
    setup.hinge = joint;
    setup.bendDeg = JointBendDeg(tree, frames, limb.lower);
    const Joint& record = *tree.nodes[limb.lower].skin.joint;
    setup.bendLimitsDeg = std::pair{record.low, record.high};
    const Vector3f u = press.lower - press.upper;
    const Vector3f v = press.end - press.lower;
    const bool straight = ::whiteout::cross(u, v).length() <= 1e-3f * u.length() * v.length();
    if (straight && setup.hinge.dot(fallback) < 0.0f) {
        setup.hinge = setup.hinge * -1.0f;
        setup.bendDeg = -setup.bendDeg;
        setup.bendLimitsDeg = std::pair{-record.high, -record.low};
    }
    return setup;
}

std::optional<f32> PoleSwivel(const LimbPress& solved, const Vector3f& pole) {
    const Vector3f line = solved.end - solved.upper;
    if (line.length() < 1e-6f)
        return std::nullopt;
    const Vector3f axis = line.normalized();
    const auto across = [&](const Vector3f& p) {
        const Vector3f d = p - solved.upper;
        return d - axis * d.dot(axis);
    };
    const Vector3f from = across(solved.lower);
    const Vector3f to = across(pole);
    // A knee on the line has no side to swing from.
    if (from.length() < 1e-5f * line.length() || to.length() < 1e-5f * line.length())
        return std::nullopt;
    return std::atan2(axis.dot(::whiteout::cross(from, to)), from.dot(to));
}

LimbSolve SwungSolve(const LimbPress& press, const LimbSolve& solve, f32 angleRad) {
    if (!solve.ok || angleRad == 0.0f)
        return solve;
    const Vector3f line = solve.end - press.upper;
    if (line.length() < 1e-6f)
        return solve;
    // The swing S after the solve's turns: the Upper turns by S·Ru, the Lower
    // by S·Rl·S⁻¹ about where that leaves it, and the End by Re·S⁻¹, which
    // puts back the rotation the swing gave it.
    const Quaternion swing = Quaternion::from_axis_angle(line.normalized(), angleRad).normalized();
    const Quaternion back = swing.conjugate();
    LimbSolve out = solve;
    out.upperDelta = (swing * solve.upperDelta).normalized();
    out.lowerDelta = (swing * solve.lowerDelta * back).normalized();
    out.endDelta = (solve.endDelta * back).normalized();
    out.lower = press.upper + swing.rotate_vector(solve.lower - press.upper);
    out.end = press.upper + swing.rotate_vector(solve.end - press.upper);
    if (solve.hock.has_value())
        out.hock = press.upper + swing.rotate_vector(*solve.hock - press.upper);
    return out;
}

Quaternion RestRotation(const NodeTree& tree, u32 node) {
    if (node >= tree.size() || tree.rig == RigConvention::PivotRelative)
        return Quaternion::identity();
    return tree.worldBind(node).rotation.normalized();
}

Quaternion EndRotationFromGoal(const NodeTree& tree, u32 goal, u32 end, const Quaternion& goalWorld) {
    return (goalWorld * RestRotation(tree, goal).conjugate() * RestRotation(tree, end)).normalized();
}

Quaternion GoalRotationFromEnd(const NodeTree& tree, u32 goal, u32 end, const Quaternion& endWorld) {
    return (endWorld * RestRotation(tree, end).conjugate() * RestRotation(tree, goal)).normalized();
}

} // namespace wem
} // namespace models
} // namespace whiteout
