// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/anim/ik_kinds.h"

#include <algorithm>
#include <cmath>

#include "whiteout/models/wem/rigging/followers.h"
#include "whiteout/models/wem/rigging/limb_setup.h"
#include "whiteout/models/wem/rigging/record.h"
#include "whiteout/models/wem/skinning/setup.h"

namespace whiteout {
namespace models {
namespace wem {

namespace {

constexpr IkTraits kTraits[] = {
    {StageKind::LimbIk, 3, kIkChainJointsMax, true, true, true},
    {StageKind::ChainIk, 2, 255, false, false, false},
};

Vector3f Origin(const Matrix44f& m) {
    return Vector3f{m.data[3][0], m.data[3][1], m.data[3][2]};
}

Vector3f Row(const Matrix44f& m, int r) {
    return Vector3f{m.data[r][0], m.data[r][1], m.data[r][2]};
}

/// @p frame's rotation, its rows read at unit length.
Quaternion Rotation(const Matrix44f& frame) {
    Matrix44f out = Matrix44f::identity();
    for (int r = 0; r < 3; ++r) {
        const Vector3f row = Row(frame, r);
        const f32 length = row.length();
        const Vector3f unit = length > 1e-12f ? row * (1.0f / length) : row;
        out.data[r][0] = unit.x;
        out.data[r][1] = unit.y;
        out.data[r][2] = unit.z;
    }
    return FromMatrix(out).rotation;
}

/// How far a chain stands off its top-to-End line, as a share of the line,
/// below which its knee's side is too short to read: the swing toward a pole
/// fades to nothing there, and the pole's place comes from the hinge. Not
/// float noise alone: a goal a hair inside the limb's reach bends it by the
/// square root of the hair, so a goal key's straight path between two places
/// on the reach bends a straight leg by 0.3 % (Nova's Fidget). 1 % takes a
/// goal 2e-4 of the reach short; the swing is whole by a 7° bend.
constexpr f32 kPoleStraight = 1e-2f;
constexpr f32 kPoleBent = 3e-2f;

/// How much of a pole's swing @p solved takes: none where the limb is all but
/// straight, whose knee's side of the line is float noise, so it keeps the turn
/// it came with rather than spinning about its own line; all of it once bent.
f32 PoleSwingWeight(const LimbPress& solved) {
    const Vector3f line = solved.end - solved.upper;
    if (line.length() < 1e-6f)
        return 0.0f;
    const Vector3f axis = line.normalized();
    const Vector3f d = solved.lower - solved.upper;
    const f32 off = (d - axis * d.dot(axis)).length() / line.length();
    return std::clamp((off - kPoleStraight) / (kPoleBent - kPoleStraight), 0.0f, 1.0f);
}

bool Valid(const NodeTree& tree, u32 node) {
    return node < tree.size();
}

/// The bend normal of the chain through @p points: the sum of each corner's
/// turn, zero for a straight one.
Vector3f BendNormal(std::span<const Vector3f> points) {
    Vector3f sum{0, 0, 0};
    for (std::size_t i = 0; i + 2 < points.size(); ++i)
        sum = sum + ::whiteout::cross(points[i + 1] - points[i], points[i + 2] - points[i + 1]);
    return sum;
}

constexpr f32 kDegToRad = 3.14159265358979323846f / 180.0f;

/// Under a whole bend of @ref kShapeBend a chain has no shape to read (§6.2
/// step 3): its profile leans toward the rest's, else an equal bend, and under
/// @ref kNoShapeBend it is that alone, so FK noise there changes nothing.
constexpr f32 kShapeBend = 5.0f * kDegToRad;
constexpr f32 kNoShapeBend = 1.0f * kDegToRad;

/// Each corner's turn through @p points, unsigned, added up.
f32 WholeBend(std::span<const Vector3f> points) {
    f32 sum = 0.0f;
    for (std::size_t i = 1; i + 1 < points.size(); ++i) {
        const Vector3f u = points[i] - points[i - 1];
        const Vector3f v = points[i + 1] - points[i];
        sum += std::atan2(::whiteout::cross(u, v).length(), u.dot(v));
    }
    return sum;
}

/// Each inner joint's turn through @p points, signed about @p normal.
std::vector<f32> TurnsAbout(std::span<const Vector3f> points, const Vector3f& normal) {
    std::vector<f32> out;
    for (std::size_t i = 1; i + 1 < points.size(); ++i) {
        const Vector3f u = points[i] - points[i - 1];
        const Vector3f v = points[i + 1] - points[i];
        out.push_back(std::atan2(::whiteout::cross(u, v).dot(normal), u.dot(v)));
    }
    return out;
}

/// A Limb stage past two bones (§6.2): the proportional bend, its profile and
/// the turns it measures about read from the FK chain, or from the rest and
/// the hinges where the FK chain is all but straight.
IkTurns SolveBendStage(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage,
                       const IkGoal& goal, const std::optional<Vector3f>& pole) {
    IkTurns out;
    const std::size_t n = stage.driven.size();
    const u32 top = stage.driven.front();
    std::vector<Vector3f> points;
    for (const u32 joint : stage.driven)
        points.push_back(Origin(frames[joint]));

    const f32 shaped = std::clamp((WholeBend(points) - kNoShapeBend) / (kShapeBend - kNoShapeBend), 0.0f, 1.0f);
    Vector3f normal = BendNormal(points);
    normal = normal.length() > 1e-12f ? normal.normalized() : Vector3f{0, 0, 0};
    std::vector<f32> fallback;
    if (shaped < 1.0f) {
        Vector3f leaning{0, 0, 0};
        const std::vector<Matrix44f> rest = RestFrames(tree);
        std::vector<Vector3f> resting;
        for (const u32 joint : stage.driven)
            resting.push_back(Origin(rest[joint]));
        const Vector3f restNormal = BendNormal(resting);
        if (WholeBend(resting) > 1e-3f && restNormal.length() > 1e-12f) {
            fallback = TurnsAbout(resting, restNormal.normalized());
            // Carried by the top joint's turn since rest, as IkControlsFor does.
            const Quaternion turned = Rotation(frames[top]) * Rotation(rest[top]).inverse();
            leaning = turned.normalized().rotate_vector(restNormal.normalized());
        } else {
            // An equal bend the way the hinges say.
            for (std::size_t i = 1; i + 1 < n; ++i)
                leaning = leaning + JointHingeAxis(tree, frames, stage.driven[i]);
            if (leaning.length() < 1e-6f) {
                const Vector3f line = points.back() - points.front();
                const Vector3f seed = std::fabs(line.x) < 0.9f * line.length() ? Vector3f{1, 0, 0} : Vector3f{0, 1, 0};
                leaning = ::whiteout::cross(line, seed);
            }
            fallback.assign(n - 2, 1.0f);
            for (std::size_t i = 1; i + 1 < n; ++i)
                if (JointHingeAxis(tree, frames, stage.driven[i]).dot(leaning) < -0.5f * leaning.length())
                    fallback[i - 1] = -1.0f;
        }
        if (leaning.length() < 1e-12f)
            return out;
        leaning = leaning.normalized();
        const f32 sign = normal.dot(leaning) < 0.0f ? -1.0f : 1.0f;
        normal = normal * (shaped * sign) + leaning * (1.0f - shaped);
        if (normal.length() < 1e-6f)
            return out;
        normal = normal.normalized();
    }
    const std::vector<f32> fk = TurnsAbout(points, normal);
    f32 fallbackSum = 0.0f;
    for (const f32 turn : fallback)
        fallbackSum += std::fabs(turn);

    BendSetup setup;
    setup.normal = normal;
    for (std::size_t j = 0; j + 2 < n; ++j) {
        const u32 joint = stage.driven[j + 1];
        const f32 lean = fallbackSum > 0.0f ? fallback[j] * kShapeBend / fallbackSum : 0.0f;
        const f32 shape = fk[j] * shaped + lean * (1.0f - shaped);
        const f32 k = j + 1 < stage.jointStiffness.size() ? std::clamp(stage.jointStiffness[j + 1], 0.0f, 1.0f)
                      : tree.nodes[joint].rig.role == RigRole::Hock ? 1.0f
                                                                    : 0.0f;
        // A stiff joint keeps the FK pose's own turn, not the leaned shape.
        setup.profile.push_back(fk[j] * k + shape * (1.0f - k));
        setup.stiffness.push_back(k);
        // A Bend joint's limits, widened to take the turn it has, read about
        // the plane's normal (§5's "never pull a bend back inside them").
        std::optional<std::pair<f32, f32>> limit;
        const Vector3f hinge = JointHingeAxis(tree, frames, joint);
        if (const f32 along = hinge.dot(normal); std::fabs(along) > 0.5f) {
            const Joint& record = *tree.nodes[joint].skin.joint;
            const f32 bend = JointBendDeg(tree, frames, joint);
            const f32 sense = along > 0.0f ? 1.0f : -1.0f;
            const f32 a = fk[j] + sense * (std::min(record.low, bend) - bend) * kDegToRad;
            const f32 b = fk[j] + sense * (std::max(record.high, bend) - bend) * kDegToRad;
            limit = std::pair{std::min(a, b), std::max(a, b)};
        }
        setup.limits.push_back(limit);
    }
    // The side the bend faces: the pole, else where IkControlsFor would stand it.
    std::optional<Vector3f> toward = pole;
    if (!toward.has_value())
        toward = IkControlsFor(tree, frames, stage).pole;
    if (toward.has_value())
        setup.side = *toward - points.front();

    const ChainSolve solve =
        SolveBend(points, setup, FromMatrix(frames[stage.driven.back()]).rotation.normalized(), goal);
    if (!solve.ok)
        return out;
    out.deltas = solve.deltas;
    out.deltas.resize(n - 1, Quaternion{0, 0, 0, 1});
    out.deltas.push_back(solve.endDelta);
    out.ok = true;
    out.reached = solve.reached;
    return out;
}

} // namespace

const IkTraits* IkTraitsOf(StageKind kind) {
    for (const IkTraits& row : kTraits)
        if (row.kind == kind)
            return &row;
    return nullptr;
}

bool IkReady(const NodeTree& tree, const PoseStage& stage) {
    const IkTraits* traits = IkTraitsOf(stage.kind);
    if (traits == nullptr || stage.driven.size() < traits->minJoints || stage.driven.size() > traits->maxJoints ||
        stage.targets.empty() || !Valid(tree, stage.targets.front()))
        return false;
    return std::all_of(stage.driven.begin(), stage.driven.end(), [&](u32 node) { return Valid(tree, node); });
}

u32 IkGoalOf(const NodeTree& tree, const PoseStage& stage) {
    return IkTraitsOf(stage.kind) != nullptr && !stage.targets.empty() && Valid(tree, stage.targets.front())
               ? stage.targets.front()
               : kInvalidNode;
}

u32 IkPoleOf(const NodeTree& tree, const PoseStage& stage) {
    const IkTraits* traits = IkTraitsOf(stage.kind);
    return traits != nullptr && traits->pole && stage.targets.size() > 1 && Valid(tree, stage.targets[1])
               ? stage.targets[1]
               : kInvalidNode;
}

Limb IkLimbOf(const NodeTree& tree, const PoseStage& stage) {
    Limb limb;
    if (stage.driven.size() < 3)
        return limb;
    const std::size_t n = stage.driven.size();
    limb.upper = stage.driven[n - 3];
    limb.lower = stage.driven[n - 2];
    limb.end = stage.driven[n - 1];
    if (n == 3 && Valid(tree, limb.end))
        if (const std::optional<Limb> named = LimbOf(tree, limb.end);
            named.has_value() && named->upper == limb.upper && named->lower == limb.lower)
            limb.hock = named->hock;
    return limb;
}

std::vector<u32> IkRiders(const NodeTree& tree, const PoseStage& stage) {
    if (stage.kind != StageKind::LimbIk || !IkReady(tree, stage))
        return {};
    const bool any = std::any_of(tree.nodes.begin(), tree.nodes.end(), [](const Node& node) {
        return !node.removed && node.rig.role == RigRole::Twist && node.rig.twistShare > 0.0f;
    });
    if (!any)
        return {};
    std::vector<u32> out = ForearmTwists(tree, IkLimbOf(tree, stage), RestFrames(tree));
    std::erase_if(out, [&](u32 n) { return tree.nodes[n].rig.twistShare <= 0.0f; });
    return out;
}

std::vector<u32> IkWrittenNodes(const NodeTree& tree, const PoseStage& stage) {
    if (!IkReady(tree, stage))
        return {};
    std::vector<u32> out = stage.driven;
    for (const u32 rider : IkRiders(tree, stage))
        if (std::find(out.begin(), out.end(), rider) == out.end())
            out.push_back(rider);
    return out;
}

IkControls IkControlsFor(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage,
                         const std::optional<Vector3f>& hinge) {
    IkControls out;
    if (!IkReady(tree, stage) || frames.size() < tree.size())
        return out;
    const IkTraits& traits = *IkTraitsOf(stage.kind);
    const u32 top = stage.driven.front();
    const u32 end = stage.driven.back();
    out.goal = Origin(frames[end]);
    if (traits.endTurn && stage.orient)
        out.goalTurn = GoalRotationFromEnd(tree, stage.targets.front(), end, Rotation(frames[end]));
    if (!traits.pole)
        return out;

    std::vector<Vector3f> points;
    for (const u32 joint : stage.driven)
        points.push_back(Origin(frames[joint]));
    const Vector3f line = points.back() - points.front();
    if (line.length() < 1e-6f)
        return out;
    const Vector3f axis = line.normalized();
    const auto across = [&](const Vector3f& p) {
        const Vector3f d = p - points.front();
        return d - axis * d.dot(axis);
    };
    // The knee: the inner joint farthest off the line.
    std::size_t knee = 1;
    for (std::size_t i = 2; i + 1 < points.size(); ++i)
        if (across(points[i]).length() > across(points[knee]).length())
            knee = i;
    Vector3f toward = across(points[knee]);
    if (toward.length() < kPoleStraight * line.length()) {
        // Straight: the side the chain bends to about its hinge, the knee's
        // side of the line in the plane the hinge's axis spans.
        Vector3f axisOfBend{0, 0, 0};
        if (hinge.has_value()) {
            axisOfBend = Rotation(frames[top]).rotate_vector(*hinge);
        } else if (stage.driven.size() == 3) {
            const Limb limb = IkLimbOf(tree, stage);
            const LimbPress press = LimbPressOf(frames, limb);
            axisOfBend = LimbSetupOf(tree, frames, limb, press).hinge;
        } else {
            const std::vector<Matrix44f> rest = RestFrames(tree);
            std::vector<Vector3f> resting;
            for (const u32 joint : stage.driven)
                resting.push_back(Origin(rest[joint]));
            const Vector3f normal = BendNormal(resting);
            if (normal.length() > 1e-9f) {
                // Carried by the top joint's turn since rest.
                const Quaternion turned = Rotation(frames[top]) * Rotation(rest[top]).inverse();
                axisOfBend = turned.normalized().rotate_vector(normal.normalized());
            }
        }
        toward = ::whiteout::cross(axis, axisOfBend);
    }
    if (toward.length() < 1e-6f)
        return out;
    f32 reach = 0.0f;
    for (std::size_t i = 0; i + 1 < points.size(); ++i)
        reach += (points[i + 1] - points[i]).length();
    out.pole = points[knee] + toward.normalized() * (0.5f * reach);
    return out;
}

IkGoal IkGoalAt(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage) {
    IkGoal goal;
    goal.holdOrientation = true;
    if (!IkReady(tree, stage) || frames.size() < tree.size())
        return goal;
    const u32 target = stage.targets.front();
    const u32 end = stage.driven.back();
    goal.position = Origin(frames[target]);
    if (stage.kind == StageKind::LimbIk) {
        goal.orientation = stage.orient ? EndRotationFromGoal(tree, target, end, Rotation(frames[target]))
                                        : FromMatrix(frames[end]).rotation.normalized();
    } else {
        goal.orientation = Rotation(frames[end]);
    }
    return goal;
}

IkTurns SolveIk(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage,
                const IkGoal& goal, const std::optional<Vector3f>& pole) {
    IkTurns out;
    if (!IkReady(tree, stage) || frames.size() < tree.size())
        return out;
    switch (stage.kind) {
    case StageKind::LimbIk: {
        if (stage.driven.size() > 3)
            return SolveBendStage(tree, frames, stage, goal, pole);
        // The setup the drag solves with (EDIT_MODE_ANIMATION_NEXT_PLAN.md K1):
        // the joint's hinge and limits, and a three-joint leg's Hock when the
        // record names this limb whole.
        const Limb limb = IkLimbOf(tree, stage);
        const LimbPress press = LimbPressOf(frames, limb);
        const LimbSetup setup = LimbSetupOf(tree, frames, limb, press);
        if (setup.hinge.length() < 0.5f)
            return out;
        LimbSolve solve = SolveLimb(press, setup, goal);
        if (!solve.ok)
            return out;
        if (pole.has_value()) {
            // The pole names the side the knee points to. All but straight,
            // that side is noise, and the swing fades out as the solve's own
            // swivel does.
            LimbPress solved = press;
            solved.lower = solve.lower;
            solved.end = solve.end;
            solve = SwungSolve(press, solve, PoleSwivel(solved, *pole).value_or(0.0f) * PoleSwingWeight(solved));
        }
        out.deltas = {solve.upperDelta, solve.lowerDelta, solve.endDelta};
        out.ok = true;
        out.reached = solve.reached;
        return out;
    }
    case StageKind::ChainIk: {
        std::vector<Vector3f> points;
        for (const u32 joint : stage.driven)
            points.push_back(Origin(frames[joint]));
        const ChainSolve solve = SolveChain(points, goal.orientation, goal);
        if (!solve.ok)
            return out;
        out.deltas = solve.deltas;
        out.deltas.resize(stage.driven.size() - 1, Quaternion{0, 0, 0, 1});
        out.deltas.push_back(solve.endDelta);
        out.ok = true;
        out.reached = solve.reached;
        return out;
    }
    default:
        return out;
    }
}

} // namespace wem
} // namespace models
} // namespace whiteout
