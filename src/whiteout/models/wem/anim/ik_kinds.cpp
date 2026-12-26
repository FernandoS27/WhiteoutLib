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
    {StageKind::ChainIk, 2, 255, false, true, false, 0, 7, true, true, true},
    {StageKind::AimIk, 1, 6, false, false, false, 0, 0, false, true},
    {StageKind::SplineIk, 3, kSplineJointsMax, false, true, false, 1, 7, true, false, false},
    {StageKind::RopeIk, 3, kRopeJointsMax, false, true, false, 1, 1, true, false, true},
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

/// The cosine off the sharpest corner's normal from which another counts whole.
constexpr f32 kSidedCorner = 0.25f;

/// The normal of the plane a limb's joints bend in, signed as its sharpest
/// corner turns. The corners are added each on that one's side: a zigzag's
/// knee and hock turn against each other, and where they balance the sum of
/// them as they are says nothing. One all but square to the sharpest, a hock
/// folded nearly shut, has no side of it: its share fades out there, for
/// changing sides at once rolled the whole limb by 3 degrees.
Vector3f LimbNormal(std::span<const Vector3f> points) {
    std::vector<Vector3f> corners;
    Vector3f sharpest{0, 0, 0};
    for (std::size_t i = 0; i + 2 < points.size(); ++i) {
        corners.push_back(::whiteout::cross(points[i + 1] - points[i], points[i + 2] - points[i + 1]));
        if (corners.back().length() > sharpest.length())
            sharpest = corners.back();
    }
    Vector3f sum{0, 0, 0};
    for (const Vector3f& corner : corners) {
        const f32 whole = corner.length() * sharpest.length() * kSidedCorner;
        if (whole > 0.0f)
            sum = sum + corner * std::clamp(corner.dot(sharpest) / whole, -1.0f, 1.0f);
    }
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

/// @p point's place off the line through @p points' first and last.
Vector3f OffLine(std::span<const Vector3f> points, const Vector3f& point) {
    const Vector3f line = points.back() - points.front();
    if (line.length() < 1e-6f)
        return Vector3f{0, 0, 0};
    const Vector3f axis = line.normalized();
    const Vector3f d = point - points.front();
    return d - axis * d.dot(axis);
}

/// How a limb past two bones stands at rest, one entry per inner joint; both
/// empty for a shorter limb, one that rests straight, or a stage that does not
/// face as it rests.
struct RestShape {
    /// How far it stands off the top-to-End line, positive on the side the
    /// farthest does.
    std::vector<f32> facing;
    /// Its turn, signed about the plane the limb bends in.
    std::vector<f32> turns;
};

RestShape RestShapeOf(const NodeTree& tree, const PoseStage& stage) {
    if (stage.kind != StageKind::LimbIk || stage.driven.size() < 4 || !stage.steadyFacing)
        return {};
    std::vector<Vector3f> resting;
    for (const u32 joint : stage.driven)
        resting.push_back(tree.rig == RigConvention::PivotRelative ? tree.nodes[joint].pivot
                                                                   : Origin(ToMatrix(tree.worldBind(joint))));
    Vector3f farthest{0, 0, 0};
    std::vector<Vector3f> off;
    for (std::size_t i = 1; i + 1 < resting.size(); ++i) {
        off.push_back(OffLine(resting, resting[i]));
        if (off.back().length() > farthest.length())
            farthest = off.back();
    }
    if (farthest.length() < kPoleStraight * (resting.back() - resting.front()).length() || farthest.length() < 1e-6f)
        return {};
    RestShape out;
    for (const Vector3f& each : off)
        out.facing.push_back(each.dot(farthest.normalized()));
    out.turns = TurnsAbout(resting, LimbNormal(resting).normalized());
    return out;
}

/// @p turns of a pose, its plane's normal signed so they run as @p rest's do,
/// and a joint folded past half a circle the way it rests read on past it
/// instead of from the other side.
void ReadAsRest(std::vector<f32>& turns, Vector3f& normal, const std::vector<f32>& rest) {
    constexpr f32 kHalfTurn = 180.0f * kDegToRad;
    constexpr f32 kPast = 45.0f * kDegToRad;
    if (rest.size() != turns.size())
        return;
    f32 alike = 0.0f;
    for (std::size_t j = 0; j < turns.size(); ++j)
        alike += std::sin(turns[j]) * rest[j]; // A fold near half a circle has no side.
    if (alike < 0.0f) {
        normal = normal * -1.0f;
        for (f32& turn : turns)
            turn = -turn;
    }
    for (std::size_t j = 0; j < turns.size(); ++j) {
        const f32 middle = std::clamp(rest[j], -kPast, kPast);
        if (turns[j] < middle - kHalfTurn)
            turns[j] += 2.0f * kHalfTurn;
        else if (turns[j] > middle + kHalfTurn)
            turns[j] -= 2.0f * kHalfTurn;
    }
}

/// @p solve's turns for a chain of @p n joints, the End's last, and where a
/// bone grew, every joint's place (§19).
IkTurns TurnsOf(const ChainSolve& solve, std::size_t n) {
    IkTurns out;
    if (!solve.ok)
        return out;
    out.deltas = solve.deltas;
    out.deltas.resize(n - 1, Quaternion{0, 0, 0, 1});
    out.deltas.push_back(solve.endDelta);
    out.ok = true;
    if (solve.stretched && solve.points.size() == n)
        out.places = solve.points;
    out.reached = solve.reached;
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
    const auto normalOf = stage.steadyFacing ? LimbNormal : BendNormal;
    Vector3f normal = normalOf(points);
    normal = normal.length() > 1e-12f ? normal.normalized() : Vector3f{0, 0, 0};
    std::vector<f32> fallback;
    if (shaped < 1.0f) {
        Vector3f leaning{0, 0, 0};
        const std::vector<Matrix44f> rest = RestFrames(tree);
        std::vector<Vector3f> resting;
        for (const u32 joint : stage.driven)
            resting.push_back(Origin(rest[joint]));
        const Vector3f restNormal = normalOf(resting);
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
    const RestShape resting = RestShapeOf(tree, stage);
    std::vector<f32> fk = TurnsAbout(points, normal);
    if (shaped >= 1.0f)
        ReadAsRest(fk, normal, resting.turns);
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
    setup.facing = resting.facing;
    setup.stretch = IkStretchOf(stage);

    const ChainSolve solve =
        SolveBend(points, setup, FromMatrix(frames[stage.driven.back()]).rotation.normalized(), goal);
    return TurnsOf(solve, n);
}

/// A Chain stage (EDIT_MODE_IK_SOLVERS_DESIGN.md §4.3, §15.3): the chain as the
/// pose has it, its controls, and the way a span with no shape of its own
/// bends. With a goal alone the whole chain is one span.
IkTurns SolveChainStage(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage,
                         const IkAsk& ask) {
    IkTurns out;
    const std::size_t n = stage.driven.size();
    const u32 top = stage.driven.front();
    NChainSetup setup;
    setup.held = IkHeldJoints(tree, stage);
    if (setup.held.size() != ask.inner.size())
        return out;
    setup.controls = ask.inner;
    for (std::size_t j = 0; j < n && j < stage.jointStiffness.size(); ++j)
        setup.stiffness.push_back(std::clamp(stage.jointStiffness[j], 0.0f, 1.0f));
    std::vector<Vector3f> points;
    for (const u32 joint : stage.driven)
        points.push_back(Origin(frames[joint]));

    // The lean: the plane the chain bends in at rest, carried by the top
    // joint's turn since; else the joints' hinges; else an axis of the top
    // joint's own, the squarest to its bone at rest, which turns with it.
    const std::vector<Matrix44f> rest = RestFrames(tree);
    std::vector<Vector3f> resting;
    for (const u32 joint : stage.driven)
        resting.push_back(Origin(rest[joint]));
    const Vector3f restNormal = BendNormal(resting);
    if (WholeBend(resting) > 1e-3f && restNormal.length() > 1e-12f) {
        const Quaternion turned = Rotation(frames[top]) * Rotation(rest[top]).inverse();
        setup.lean = turned.normalized().rotate_vector(restNormal.normalized());
    } else {
        Vector3f hinges{0, 0, 0};
        for (std::size_t i = 1; i + 1 < n; ++i)
            hinges = hinges + JointHingeAxis(tree, frames, stage.driven[i]);
        if (hinges.length() > 1e-6f)
            setup.lean = hinges.normalized();
    }
    const Vector3f bone = resting[1] - resting[0];
    int rows[3] = {0, 1, 2};
    if (bone.length() > 1e-9f) {
        const auto along = [&](int r) {
            const Vector3f row = Row(rest[top], r);
            return row.length() > 1e-9f ? std::fabs(row.normalized().dot(bone.normalized())) : 2.0f;
        };
        std::stable_sort(std::begin(rows), std::end(rows), [&](int a, int b) { return along(a) < along(b) - 1e-4f; });
    }
    const auto axisOf = [&](int r) {
        const Vector3f row = Row(frames[top], r);
        return row.length() > 1e-9f ? row.normalized() : Vector3f{0, 0, 0};
    };
    if (setup.lean.length() < 0.5f) {
        setup.lean = axisOf(rows[0]);
        setup.leanElse = axisOf(rows[1]);
    } else {
        setup.leanElse = axisOf(rows[0]);
    }
    setup.stretch = IkStretchOf(stage);

    const ChainSolve solve =
        SolveNChain(points, setup, FromMatrix(frames[stage.driven.back()]).rotation.normalized(), ask.goal);
    return TurnsOf(solve, n);
}

/// A Spline stage (§14.2): the chain as the pose has it, laid along the curve
/// through its controls.
IkTurns SolveSplineStage(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage,
                         const IkAsk& ask) {
    IkTurns out;
    const std::size_t n = stage.driven.size();
    std::vector<Vector3f> points;
    for (const u32 joint : stage.driven)
        points.push_back(Origin(frames[joint]));
    const Quaternion endWorld = FromMatrix(frames[stage.driven.back()]).rotation.normalized();
    const ChainSolve solve = SolveSpline(points, ask.inner, endWorld, ask.goal, IkStretchOf(stage));
    if (!solve.ok)
        return out;
    out.deltas = solve.deltas;
    out.deltas.resize(n - 1, Quaternion{0, 0, 0, 1});
    Quaternion endDelta = solve.endDelta;
    if (stage.orient && stage.alongCurve) {
        // The goal's turn is the curve's (§15.2): the End as it rests under
        // the joint above it, carried by the chain's turns, then turned from
        // the last bone onto the way the curve heads there. The roll is the
        // chain's, so a body that turns about takes the tip with it.
        const std::vector<Matrix44f> rest = RestFrames(tree);
        const u32 above = stage.driven[n - 2];
        Quaternion carried{0, 0, 0, 1};
        for (const Quaternion& delta : out.deltas)
            carried = (delta * carried).normalized();
        const Quaternion resting =
            Rotation(frames[above]) * Rotation(rest[above]).inverse() * Rotation(rest[stage.driven.back()]);
        endDelta = (solve.tipTurn * carried * resting * (carried * endWorld).inverse()).normalized();
    }
    out.deltas.push_back(endDelta);
    out.ok = true;
    if (solve.stretched)
        out.places = solve.points;
    out.reached = solve.reached;
    return out;
}

/// A Rope stage (§16): the chain as the pose has it, hung from its top through
/// the joint its middle control holds to its goal, away from the stage's `up`.
/// One that springs solves as one that stretches where nothing steps it (§17).
IkTurns SolveRopeStage(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage,
                       const IkAsk& ask) {
    IkTurns out;
    const std::vector<u32> held = IkHeldJoints(tree, stage);
    if (held.size() != 1 || ask.inner.size() != 1)
        return out;
    const std::size_t n = stage.driven.size();
    std::vector<Vector3f> points;
    for (const u32 joint : stage.driven)
        points.push_back(Origin(frames[joint]));
    RopeSetup setup;
    setup.held = held.front();
    setup.control = ask.inner.front();
    setup.up = stage.up;
    setup.stretch = IkStretchOf(stage);
    const ChainSolve solve =
        SolveRope(points, setup, FromMatrix(frames[stage.driven.back()]).rotation.normalized(), ask.goal);
    return TurnsOf(solve, n);
}

/// @p stage's line of sight as @p frame has its End: `axis`, a unit world
/// direction.
Vector3f SightOf(const PoseStage& stage, const Matrix44f& frame) {
    const Vector3f sight = Row(frame, 0) * stage.axis.x + Row(frame, 1) * stage.axis.y + Row(frame, 2) * stage.axis.z;
    return sight.length() > 1e-9f ? sight.normalized() : Vector3f{0, 0, 0};
}

/// How far out an Aim's target stands from its End at rest, where a fit puts
/// it: else the End's bone's length, else 1.
f32 AimAway(const NodeTree& tree, const PoseStage& stage, std::span<const Matrix44f> rest) {
    const u32 end = stage.driven.back();
    f32 away = (Origin(rest[stage.targets.front()]) - Origin(rest[end])).length();
    if (away < 1e-6f && tree.nodes[end].parent < tree.size())
        away = (Origin(rest[end]) - Origin(rest[tree.nodes[end].parent])).length();
    return away > 1e-6f ? away : 1.0f;
}

/// An Aim stage (§6.2); one that stretches grows as its target moves farther
/// off than it rests (§19).
IkTurns SolveAimStage(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage,
                      const IkAsk& ask) {
    IkTurns out;
    const std::size_t n = stage.driven.size();
    AimSetup setup;
    setup.sight = SightOf(stage, frames[stage.driven.back()]);
    if (setup.sight.length() < 0.5f)
        return out;
    setup.limit = std::clamp(stage.aimLimit, 0.0f, 180.0f) * kDegToRad;
    for (std::size_t j = 0; j + 1 < n && j < stage.jointStiffness.size(); ++j)
        setup.stiffness.push_back(std::clamp(stage.jointStiffness[j], 0.0f, 1.0f));
    setup.stretch = IkStretchOf(stage);
    if (setup.stretch > 1.0f && n > 1)
        setup.reach = AimAway(tree, stage, RestFrames(tree));
    std::vector<Vector3f> points;
    for (const u32 joint : stage.driven)
        points.push_back(Origin(frames[joint]));
    const ChainSolve solve = SolveAim(points, setup, ask.goal.position);
    return TurnsOf(solve, n);
}

} // namespace

const IkTraits* IkTraitsOf(StageKind kind) {
    if (kind == StageKind::NChainIk)
        kind = StageKind::ChainIk;
    for (const IkTraits& row : kTraits)
        if (row.kind == kind)
            return &row;
    return nullptr;
}

u32 IkControlCountFor(StageKind kind, u32 joints) {
    const IkTraits* traits = IkTraitsOf(kind);
    if (traits == nullptr || traits->maxInner == 0 || joints < 3)
        return 1;
    const u32 wanted = traits->holdsJoints ? ChainControlsFor(joints) : SplineControlsFor(joints);
    // A control for each joint between the top and the End at most.
    const u32 most = std::min<u32>(traits->maxInner + 1u, joints - 1u);
    return std::clamp<u32>(wanted, std::min<u32>(traits->minInner + 1u, most), most);
}

bool IkGoalTurnsEnd(const PoseStage& stage) {
    const IkTraits* traits = IkTraitsOf(stage.kind);
    return traits != nullptr && traits->endTurn && stage.orient &&
           !(stage.alongCurve && stage.kind == StageKind::SplineIk);
}

bool IkReady(const NodeTree& tree, const PoseStage& stage) {
    const IkTraits* traits = IkTraitsOf(stage.kind);
    if (traits == nullptr || stage.driven.size() < traits->minJoints || stage.driven.size() > traits->maxJoints ||
        stage.targets.empty() || !Valid(tree, stage.targets.front()))
        return false;
    if (traits->maxInner > 0) {
        // Each inner control a node, and a joint between the top and the End for each.
        const std::size_t inner = stage.targets.size() - 1;
        if (inner < traits->minInner || inner > traits->maxInner || (inner > 0 && inner + 2 > stage.driven.size()) ||
            !std::all_of(stage.targets.begin(), stage.targets.end(), [&](u32 node) { return Valid(tree, node); }))
            return false;
    }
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

std::vector<u32> IkInnerOf(const NodeTree& tree, const PoseStage& stage) {
    const IkTraits* traits = IkTraitsOf(stage.kind);
    if (traits == nullptr || traits->maxInner == 0 || !IkReady(tree, stage))
        return {};
    return std::vector<u32>(stage.targets.begin() + 1, stage.targets.end());
}

std::vector<u32> SpreadHolds(const NodeTree& tree, std::span<const u32> driven, u32 inner) {
    std::vector<u32> out;
    if (driven.size() < 3)
        return out;
    const std::size_t bones = driven.size() - 1;
    inner = std::min<u32>(inner, static_cast<u32>(bones - 1));
    const std::vector<Matrix44f> rest = RestFrames(tree);
    std::vector<f32> along(driven.size(), 0.0f);
    for (std::size_t i = 0; i + 1 < driven.size(); ++i) {
        const bool known = driven[i] < rest.size() && driven[i + 1] < rest.size();
        along[i + 1] = along[i] + (known ? (Origin(rest[driven[i + 1]]) - Origin(rest[driven[i]])).length() : 0.0f);
    }
    const u32 controls = inner + 1;
    for (u32 k = 1; k <= inner; ++k) {
        const f32 at = along.back() * static_cast<f32>(k) / static_cast<f32>(controls);
        std::size_t joint = 1;
        for (std::size_t j = 2; j < bones; ++j)
            if (std::fabs(along[j] - at) < std::fabs(along[joint] - at))
                joint = j;
        joint = std::max<std::size_t>(joint, out.empty() ? 1 : out.back() + 1);
        joint = std::min<std::size_t>(joint, bones - (controls - k));
        out.push_back(static_cast<u32>(joint));
    }
    return out;
}

std::vector<u32> IkHeldJoints(const NodeTree& tree, const PoseStage& stage) {
    const std::size_t inner = IkInnerOf(tree, stage).size();
    if (inner == 0 || !IkTraitsOf(stage.kind)->holdsJoints)
        return {};
    bool rising = stage.holds.size() == inner;
    for (std::size_t k = 0; rising && k < inner; ++k)
        rising = stage.holds[k] >= 1 && stage.holds[k] + 1 < stage.driven.size() &&
                 (k == 0 || stage.holds[k] > stage.holds[k - 1]);
    return rising ? stage.holds : SpreadHolds(tree, stage.driven, static_cast<u32>(inner));
}

std::vector<u32> IkControlNodes(const NodeTree& tree, const PoseStage& stage) {
    std::vector<u32> out;
    const u32 goal = IkGoalOf(tree, stage);
    if (goal == kInvalidNode)
        return out;
    out.push_back(goal);
    if (const u32 pole = IkPoleOf(tree, stage); pole != kInvalidNode)
        out.push_back(pole);
    for (const u32 inner : IkInnerOf(tree, stage))
        if (std::find(out.begin(), out.end(), inner) == out.end())
            out.push_back(inner);
    return out;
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

std::vector<u32> IkChainPath(const NodeTree& tree, const PoseStage& stage) {
    std::vector<u32> out;
    if (stage.driven.empty() || !std::all_of(stage.driven.begin(), stage.driven.end(),
                                             [&](u32 node) { return Valid(tree, node); }))
        return out;
    out.push_back(stage.driven.front());
    for (std::size_t j = 1; j < stage.driven.size(); ++j) {
        // Up from this joint to the one above it, then laid top first.
        std::vector<u32> between;
        u32 at = stage.driven[j];
        while (Valid(tree, at) && at != stage.driven[j - 1] && between.size() <= tree.size()) {
            between.push_back(at);
            at = tree.nodes[at].parent;
        }
        if (at != stage.driven[j - 1])
            between = {stage.driven[j]};
        out.insert(out.end(), between.rbegin(), between.rend());
    }
    return out;
}

std::vector<u32> IkWrittenNodes(const NodeTree& tree, const PoseStage& stage) {
    if (!IkReady(tree, stage))
        return {};
    std::vector<u32> out = StretchesBones(stage) ? IkChainPath(tree, stage) : stage.driven;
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
    if (!traits.reaches) {
        // Looked at: on the End's line of sight, as far out as it rests, so
        // turning the stage on turns nothing.
        const Vector3f sight = SightOf(stage, frames[end]);
        if (sight.length() < 0.5f)
            out.goal.reset();
        else
            out.goal = Origin(frames[end]) + sight * AimAway(tree, stage, RestFrames(tree));
        return out;
    }
    if (IkGoalTurnsEnd(stage))
        out.goalTurn = GoalRotationFromEnd(tree, stage.targets.front(), end, Rotation(frames[end]));
    for (const u32 held : IkHeldJoints(tree, stage))
        out.inner.push_back(Origin(frames[stage.driven[held]]));
    if (traits.maxInner > 0 && !traits.holdsJoints) {
        // A curve's controls: by the chain, where their curve lays it nearest.
        std::vector<Vector3f> chain;
        for (const u32 joint : stage.driven)
            chain.push_back(Origin(frames[joint]));
        out.inner = FitSplineControls(chain, static_cast<u32>(IkInnerOf(tree, stage).size()));
    }
    if (!traits.pole)
        return out;

    std::vector<Vector3f> points;
    for (const u32 joint : stage.driven)
        points.push_back(Origin(frames[joint]));
    const Vector3f line = points.back() - points.front();
    if (line.length() < 1e-6f)
        return out;
    const Vector3f axis = line.normalized();
    const auto across = [&](const Vector3f& p) { return OffLine(points, p); };
    // The knee: the inner joint farthest off the line as the limb rests, and
    // the side it faces the one the joints lean to as they do there; the
    // farthest in this pose where the rest says nothing.
    const std::vector<f32> facing = RestShapeOf(tree, stage).facing;
    std::size_t knee = 1;
    Vector3f toward{0, 0, 0};
    if (facing.empty()) {
        for (std::size_t i = 2; i + 1 < points.size(); ++i)
            if (across(points[i]).length() > across(points[knee]).length())
                knee = i;
        toward = across(points[knee]);
    } else {
        f32 whole = 0.0f;
        for (std::size_t j = 0; j < facing.size(); ++j) {
            toward = toward + across(points[j + 1]) * facing[j];
            whole += std::fabs(facing[j]);
            if (std::fabs(facing[j]) > std::fabs(facing[knee - 1]))
                knee = j + 1;
        }
        toward = toward * (1.0f / whole);
    }
    if (toward.length() < kPoleStraight * line.length()) {
        // Straight: the side the chain bends to about its hinge, the knee's
        // side of the line in the plane the hinge's axis spans.
        Vector3f axisOfBend{0, 0, 0};
        const bool zigzag = std::any_of(facing.begin(), facing.end(), [](f32 off) { return off < 0.0f; });
        if (hinge.has_value() && !zigzag) {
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
            const Vector3f normal = stage.steadyFacing ? LimbNormal(resting) : BendNormal(resting);
            if (normal.length() > 1e-9f) {
                // Carried by the top joint's turn since rest.
                const Quaternion turned = Rotation(frames[top]) * Rotation(rest[top]).inverse();
                axisOfBend = turned.normalized().rotate_vector(normal.normalized());
                // A zigzag's knee and hock turn against each other: its side is
                // the one the farther of them rests on, whichever is sharper.
                const Vector3f side = ::whiteout::cross(resting.back() - resting.front(), normal);
                if (zigzag && side.dot(OffLine(resting, resting[knee])) < 0.0f)
                    axisOfBend = axisOfBend * -1.0f;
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
    if (IkTraitsOf(stage.kind)->endTurn) {
        goal.orientation = stage.orient ? EndRotationFromGoal(tree, target, end, Rotation(frames[target]))
                                        : FromMatrix(frames[end]).rotation.normalized();
        // A chain with controls along it: its End rides it where no goal turns
        // it, as a tail's tip bends with the tail.
        if (IkTraitsOf(stage.kind)->maxInner > 0 && !stage.orient)
            goal.holdOrientation = false;
    } else {
        goal.orientation = Rotation(frames[end]);
    }
    return goal;
}

IkAsk IkAskAt(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage) {
    IkAsk ask;
    ask.goal = IkGoalAt(tree, frames, stage);
    if (!IkReady(tree, stage) || frames.size() < tree.size())
        return ask;
    if (const u32 pole = IkPoleOf(tree, stage); pole != kInvalidNode)
        ask.pole = Origin(frames[pole]);
    for (const u32 inner : IkInnerOf(tree, stage))
        ask.inner.push_back(Origin(frames[inner]));
    return ask;
}

IkTurns SolveIk(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage,
                const IkGoal& goal, const std::optional<Vector3f>& pole) {
    IkAsk ask;
    ask.goal = goal;
    ask.pole = pole;
    return SolveIk(tree, frames, stage, ask);
}

IkTurns SolveIk(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage, const IkAsk& ask) {
    IkTurns out;
    if (!IkReady(tree, stage) || frames.size() < tree.size())
        return out;
    const IkGoal& goal = ask.goal;
    const std::optional<Vector3f>& pole = ask.pole;
    switch (stage.kind) {
    case StageKind::ChainIk:
    case StageKind::NChainIk:
        return SolveChainStage(tree, frames, stage, ask);
    case StageKind::SplineIk:
        return SolveSplineStage(tree, frames, stage, ask);
    case StageKind::RopeIk:
        return SolveRopeStage(tree, frames, stage, ask);
    case StageKind::AimIk:
        return SolveAimStage(tree, frames, stage, ask);
    case StageKind::LimbIk: {
        if (stage.driven.size() > 3)
            return SolveBendStage(tree, frames, stage, goal, pole);
        // The setup the drag solves with (EDIT_MODE_ANIMATION_NEXT_PLAN.md K1):
        // the joint's hinge and limits, and a three-joint leg's Hock when the
        // record names this limb whole.
        const Limb limb = IkLimbOf(tree, stage);
        const LimbPress press = LimbPressOf(frames, limb);
        LimbSetup setup =
            LimbSetupOf(tree, frames, limb, press, stage.steadyFacing ? pole : std::optional<Vector3f>{});
        if (setup.hinge.length() < 0.5f)
            return out;
        setup.stretch = IkStretchOf(stage);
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
        if (solve.grow > 1.0f)
            out.places = {press.upper, solve.lower, solve.end};
        out.reached = solve.reached;
        return out;
    }
    default:
        return out;
    }
}

f32 IkStretchOf(const PoseStage& stage) {
    return StretchesBones(stage) ? std::max(stage.give.stretchMost, 1.0f) : 1.0f;
}

Vector3f IkSight(const PoseStage& stage, const Matrix44f& frame) {
    return SightOf(stage, frame);
}

IkShape IkShapeAt(const NodeTree& tree, std::span<const Matrix44f> frames, const PoseStage& stage) {
    IkShape out;
    if (!IkReady(tree, stage) || frames.size() < tree.size())
        return out;
    const IkTurns turns = SolveIk(tree, frames, stage, IkAskAt(tree, frames, stage));
    const std::size_t n = stage.driven.size();
    if (!turns.ok || turns.deltas.size() != n)
        return out;
    std::vector<Vector3f> press;
    for (const u32 joint : stage.driven)
        press.push_back(Origin(frames[joint]));
    // Where it grew, its places; else each bone as the pose has it, turned by
    // every joint above its end.
    Quaternion carried{0, 0, 0, 1};
    out.points = turns.places;
    if (out.points.size() != n)
        out.points = {press.front()};
    for (std::size_t j = 0; j < n; ++j) {
        carried = (turns.deltas[j] * carried).normalized();
        if (turns.places.size() != n && j + 1 < n)
            out.points.push_back(out.points.back() + Rotate(carried, press[j + 1] - press[j]));
    }
    const f32 most = std::max(stage.give.stretchMost, 1.0f);
    for (std::size_t j = 0; j + 1 < n; ++j) {
        out.hold.lengths.push_back((press[j + 1] - press[j]).length());
        out.hold.longest.push_back(out.hold.lengths.back() * most);
    }
    out.hold.up = stage.up;
    if (stage.kind == StageKind::AimIk) {
        // Its line of sight a bone that keeps its length, so its turn springs too.
        const Vector3f sight = SightOf(stage, frames[stage.driven.back()]);
        if (sight.length() < 0.5f) {
            out.points.clear();
            return out;
        }
        const f32 away = AimAway(tree, stage, RestFrames(tree));
        out.points.push_back(out.points.back() + Rotate(carried, sight) * away);
        out.hold.lengths.push_back(away);
        out.hold.longest.push_back(away);
        out.hold.weightless.push_back(static_cast<u32>(n));
    } else if (IkTraitsOf(stage.kind)->reaches) {
        for (const u32 held : IkHeldJoints(tree, stage))
            out.hold.pins.push_back(held);
        out.hold.pins.push_back(static_cast<u32>(n - 1));
    }
    return out;
}

} // namespace wem
} // namespace models
} // namespace whiteout
