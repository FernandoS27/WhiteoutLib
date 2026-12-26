// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file ik.h
 * @brief The IK solves (EDIT_MODE_AUTO_IK_DESIGN.md §5): a limb of two joints,
 *        a leg of three, a chain of any length, and the kinds past them.
 *
 * Positions in, world-space turns out. No WEM, no pose, no session — a limb is
 * its pivots and a goal, and the caller writes the turns as ordinary rotation
 * keys through the path every other drag uses. It sits here rather than in the
 * editor because the T-pose solve is a library operation
 * (EDIT_MODE_TPOSE_PLAN.md T0).
 */

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace whiteout {
namespace models {
namespace wem {

// ---- Auto IK (EDIT_MODE_AUTO_IK_DESIGN.md §5) -----------------------------------
//
// The goal is data (§9): a position and an orientation, handed in by the drag
// today and by a control rig's keyed targets later. Every solve starts again
// from the press, so a drag taken back to where it began gives back the press.
// World turns out, applied in order, each about where the turns before it left
// its joint — which is how `KeyTurn` writes them.

/// Past `L − kSoftReach·L` a limb eases toward full reach instead of snapping
/// straight (§5). A constant, not a setting.
constexpr f32 kSoftReach = 0.05f;

/// Where the End is asked to go.
struct IkGoal {
    Vector3f position{0, 0, 0};
    /// The End's world rotation to keep, so a foot stays flat.
    Quaternion orientation{0, 0, 0, 1};
    bool holdOrientation = true;
};

/// A limb at the press, in world space: the pivots of the Upper (thigh, upper
/// arm), the Lower (shin, forearm) and the End (foot, hand). A three-joint leg
/// has its Hock between the Lower and the End, and it rides unkeyed: the Lower
/// to the End is then one rigid segment.
struct LimbPress {
    Vector3f upper{0, 0, 0};
    Vector3f lower{0, 0, 0};
    Vector3f end{0, 0, 0};
    std::optional<Vector3f> hock;
    Quaternion endWorld{0, 0, 0, 1};
};

/// How the Lower bends. @ref hinge is a world unit axis, taken once at the press
/// (`JointHingeAxis`, or `FallbackHinge`) and never again during the drag: a
/// pole recomputed each frame is what flipped the old solve (§1.3). A straight
/// limb bends positively about it.
struct LimbSetup {
    Vector3f hinge{0, 0, 0};
    /// A Bend joint's `low` and `high`, degrees from the bind, as Flex measures.
    std::optional<std::pair<f32, f32>> bendLimitsDeg;
    /// The Lower's bend about @ref hinge at the press, measured the same way
    /// (`JointBendDeg`). The limits clamp this plus the solve's turn — and never
    /// pull a bend the clip already has back inside them.
    f32 bendDeg = 0.0f;
    /// Bend to the side the setup names, not the side the press leans to: the
    /// side nearer the middle of the limits, else positively about @ref hinge.
    /// A stage solves a new press every frame, and a clip whose knee passes
    /// through straight leans it the wrong way for a frame or two.
    bool sideFromSetup = false;
    /// The longest a bone may grow, a share of its length
    /// (EDIT_MODE_IK_SOLVERS_DESIGN.md §19); 1, a limb that never stretches.
    f32 stretch = 1.0f;
};

/// Three world turns: the Upper about its pivot, then the Lower about where that
/// left it, then the End about where both left it.
struct LimbSolve {
    Quaternion upperDelta{0, 0, 0, 1};
    Quaternion lowerDelta{0, 0, 0, 1};
    Quaternion endDelta{0, 0, 0, 1};
    /// Where the joints land once the turns are applied; a hock only for a
    /// three-joint leg.
    Vector3f lower{0, 0, 0};
    std::optional<Vector3f> hock;
    Vector3f end{0, 0, 0};
    bool ok = false;
    /// The End landed on the goal (to 1e-4 of the limb's length). Soft reach,
    /// a limit or a target past the limb leaves it short, pointing there.
    bool reached = false;
    /// The share every bone grew by (§19); 1 where none did.
    f32 grow = 1.0f;
};

/// Hinge first (§5; Holden's two-joint IK): the Lower turns about the hinge
/// until the End is as far from the Upper as the (soft) target, the Upper then
/// aims it with the shortest arc, and a last turn about the Upper-to-target
/// line puts the hinge back as near its press direction as it can go, which is
/// what keeps the swivel. Lengths never change, unless the setup lets them
/// stretch: then where that shape leaves the End short of the goal, every bone
/// grows by the share that takes it there, up to `stretch`, the turns as they
/// were (§19). Not ok when a bone has no length or there is no hinge.
LimbSolve SolveLimb(const LimbPress& press, const LimbSetup& setup, const IkGoal& goal);

/// The distance to ask @ref SolveLimb for so that soft reach lands the End
/// @p wanted from the Upper: `SoftReach` run backwards, for a caller that
/// wants a bend and not a feel. A @p wanted at or past the limb's @p length is
/// capped where the ease is within 1e-4 of straight, which is as straight as
/// soft reach goes. @p pressed is the press's own reach, where the zone may
/// start instead.
f32 AskedReach(f32 wanted, f32 pressed, f32 length);

/// The whole limb turned by @p angleRad about the Upper-to-End line: the knee
/// swings and the End stays exactly where it is, its rotation held.
LimbSolve SwivelLimb(const LimbPress& press, f32 angleRad);

/// The hinge when no joint names one: the plane the press bends in; when the
/// limb is straight there, the plane @p rest bends in; when that is straight
/// too, square to the limb and @p forward, turned so a positive bend takes the
/// Lower toward @p forward when @p bendsForward (a knee) and away from it
/// otherwise (an elbow). Zero when the limb has no length.
Vector3f FallbackHinge(const LimbPress& press, const LimbPress& rest, const Vector3f& forward,
                       bool bendsForward);

/// A chain of any length (§5: spine, tail, neck): FABRIK from the press, then
/// one shortest-arc turn per joint, root down, each measured from where the
/// turns above left its segment, so no joint gains twist.
struct ChainSolve {
    /// One per joint, `press.size() - 1` of them.
    std::vector<Quaternion> deltas;
    Quaternion endDelta{0, 0, 0, 1};
    /// Where each point lands, the tip last.
    std::vector<Vector3f> points;
    /// @ref SolveSpline: the turn, after @ref deltas, from the last bone's
    /// heading to the curve's where the tip stands. None from the others.
    Quaternion tipTurn{0, 0, 0, 1};
    /// A bone grew (a setup's `stretch`, §17, §19), so only `points` say
    /// where the joints land.
    bool stretched = false;
    bool ok = false;
    bool reached = false;
};

/// FABRIK's iterations and tolerance (the plan's §3 step 8).
constexpr u32 kChainIterations = 32;
constexpr f32 kChainTolerance = 1e-4f;

/// @p press is the chain's pivots root first, the tip last; @p endWorld is the
/// tip's rotation at the press. A target past the chain's length straightens
/// it toward the target. Not ok with fewer than two points or no length.
ChainSolve SolveChain(std::span<const Vector3f> press, const Quaternion& endWorld,
                      const IkGoal& goal);

/// How a limb past two bones bends (EDIT_MODE_LIMB_IK_DESIGN.md §6.2), one
/// entry per inner joint, top first.
struct BendSetup {
    /// Each inner joint's signed turn in the plane the limb bends in, radians:
    /// the shape a bend factor of 1 gives.
    std::vector<f32> profile;
    /// 0 bends freely, 1 keeps its turn. Missing entries are 0.
    std::vector<f32> stiffness;
    /// The turn each joint may take, radians, in the same measure; none: free.
    std::vector<std::optional<std::pair<f32, f32>>> limits;
    /// The world axis @ref profile's turns are measured about at the press.
    Vector3f normal{0, 0, 0};
    /// A world direction off the top-to-goal line: the side the bend faces.
    Vector3f side{0, 0, 0};
    /// How far off the top-to-tip line each inner joint stands as the limb
    /// rests, against where the farthest does. The shape faces `side` as it
    /// leans with these, one answer for every pose of a zigzag whose farthest
    /// joint is now its knee and now its hock. Empty: the profile's farthest
    /// joint faces it.
    std::vector<f32> facing;
    /// The longest a bone may grow, a share of its length (§19).
    f32 stretch = 1.0f;
};

/// Proportional bend: one factor @em s scales every inner joint's turn toward
/// its stiffness, `turn · (1 + (s − 1) · (1 − stiffness))`, and is found so the
/// tip lands the (soft) goal distance from the top. @em s runs from where the
/// tip stands farthest from the top (0, as straight as the free joints go,
/// unless a stiff joint is bent) to where it stops nearing the top, a joint
/// meets its limit, or the chain's heading turns half a circle; the tip falls
/// steadily toward the top over that range, so one goal has one shape. The
/// planar chain is then turned so its tip points at the goal and its farthest
/// joint off that line (or `facing`) faces `side`. The top takes the turn that carries the
/// press's bend plane (@ref BendSetup::normal) onto that one, a swivel, so
/// every joint below bends the way it bent; each of them reaches its segment
/// by one shortest-arc turn, as @ref SolveChain does. Lengths never change,
/// unless `stretch` lets them: then a tip left short of the goal takes every
/// bone grown by the share that reaches it, up to `stretch` (§19).
ChainSolve SolveBend(std::span<const Vector3f> press, const BendSetup& setup, const Quaternion& endWorld,
                     const IkGoal& goal);

/// How a chain held by several controls bends (EDIT_MODE_IK_SOLVERS_DESIGN.md
/// §4.3). The tip's control is the solve's goal; these are the others.
struct NChainSetup {
    /// The point of the press each inner control holds, rising, none of them
    /// the top or the tip; and where each control stands.
    std::vector<u32> held;
    std::vector<Vector3f> controls;
    /// Per point of the press, 0 bends freely, 1 keeps the turn the press has
    /// there. Missing entries are 0.
    std::vector<f32> stiffness;
    /// The world axis a span with no shape of its own bends about, and one to
    /// take where a span lies along it.
    Vector3f lean{0, 0, 0};
    Vector3f leanElse{0, 0, 0};
    /// The longest a bone may grow, a share of its length (§19).
    f32 stretch = 1.0f;
};

/// Under a whole bend of @ref kNChainShapeBend a span has little shape to
/// scale: pushed shorter, it takes an even bend about the setup's lean as
/// well, all of it under @ref kNChainNoShapeBend. Radians.
constexpr f32 kNChainShapeBend = 5.0f * 3.14159265358979323846f / 180.0f;
constexpr f32 kNChainNoShapeBend = 1.0f * 3.14159265358979323846f / 180.0f;

/// A turn the bend factor never takes a joint past. Radians.
constexpr f32 kNChainTurnMost = 175.0f * 3.14159265358979323846f / 180.0f;

/// A span all but straight answers a control a hair inside its length with a
/// bend the size of the hair's square root: a control keyed on its joint and
/// moving on a chord between two keys would buckle it. So a straight span
/// eases a shortening in from nothing over this share of its length, and
/// meets its control exactly past it; the share falls as the span's own bend
/// grows, to none from @ref kNChainSlackBend (radians) on.
constexpr f32 kNChainSlack = 0.01f;
constexpr f32 kNChainSlackBend = 30.0f * 3.14159265358979323846f / 180.0f;

/**
 * @brief A chain held at several of its points (§4.3): each held point stands
 *        on its control, and the points between bend in proportion.
 *
 * The press is moved by the controls' offsets from the points they hold,
 * joined along the chain's length by a Catmull-Rom spline: the reference
 * shape, whose bones are not yet the right length. Then span by span from the
 * top, a span being the points from one held point to the next: one factor
 * @em s scales every inner turn of the reference span, a stiff joint keeping
 * the press's turn, `press · stiffness + reference · s · (1 − stiffness)`,
 * and is the one nearest 1 at which
 * the span's end is as far from its start as its control; the span is turned
 * about its start by the shortest arc that puts its end on the control, and
 * the next starts where this one ends. A control past its span's length
 * leaves it straight toward the control; one a hair inside a straight span's
 * moves nothing (@ref kNChainSlack). With every control on its point the
 * press comes back as it is. Each joint then takes one shortest-arc turn, as
 * @ref SolveChain's does. Lengths never change, unless `stretch` lets them: a
 * span whose end falls short of its control then takes its bones grown, all
 * by one share, as far as it needs and `stretch` allows (§19). Not ok with
 * fewer than two points, no length, or held points that do not rise.
 */
ChainSolve SolveNChain(std::span<const Vector3f> press, const NChainSetup& setup, const Quaternion& endWorld,
                       const IkGoal& goal);

/// The pieces each span between two points of a Spline's curve is drawn and
/// stepped in.
constexpr u32 kSplineSamples = 24;

/// How hard a fitted control is held to its place on the chain, against a
/// joint's miss of the same size (@ref FitSplineControls).
constexpr f32 kSplineFitHold = 0.1f;

/**
 * @brief The curve through @p knots (EDIT_MODE_IK_SOLVERS_DESIGN.md §14.2):
 *        a Catmull-Rom spline in its centripetal form, which passes through
 *        every knot and neither loops nor overshoots between two of them.
 *
 * A polyline, @ref kSplineSamples pieces to a span, the knots among its
 * points. For a Spline stage the knots are its chain's top, its controls
 * from the top down, and its goal. Empty with fewer than two knots or no
 * length.
 */
std::vector<Vector3f> SplineCurve(std::span<const Vector3f> knots);

/**
 * @brief A chain laid along a curve (§14.2): the top stays where the press
 *        has it, and each joint below stands on the curve, a bone's length
 *        from the joint above.
 *
 * The curve runs from the press's top through @p controls to the goal's
 * place (@ref SplineCurve). A curve shorter than the chain is carried on
 * straight past its end, so the tip passes the goal; on a longer one the tip
 * stops short of it, unless @p stretch lets every bone grow, all by one
 * share, until the tip is on the goal or the share is @p stretch (§19).
 * Each joint then takes one shortest-arc turn, as @ref SolveChain's does, so
 * a bone keeps the roll the press gives it. `reached` says the tip stands on
 * the goal, and `tipTurn` how the curve heads there against the last bone,
 * for a tip that turns with its curve. Not ok with fewer than two points or
 * no length.
 */
ChainSolve SolveSpline(std::span<const Vector3f> press, std::span<const Vector3f> controls,
                       const Quaternion& endWorld, const IkGoal& goal, f32 stretch = 1.0f);

/**
 * @brief Where @p inner controls stand for @ref SolveSpline to lay the chain
 *        as @p press has it, with the goal on the press's tip (§14.3).
 *
 * Each starts on the chain, at an even share of its length, and is then
 * moved to bring every joint nearest its place: a least-squares fit that
 * holds a control to where it started by @ref kSplineFitHold, so it stays by
 * the chain and one pose has one answer. A curve of few points cannot take
 * every pose: the fit is the nearest it comes, exact for a straight chain.
 */
std::vector<Vector3f> FitSplineControls(std::span<const Vector3f> press, u32 inner);

/// How a rope hangs (EDIT_MODE_IK_SOLVERS_DESIGN.md §16): the point of the
/// press its middle control holds, neither the top nor the tip, where that
/// control stands, the way up, which a slack rope hangs away from, and the
/// longest a bone may grow, a share of its length (§17): 1 for a rope that
/// never stretches.
struct RopeSetup {
    u32 held = 0;
    Vector3f control{0, 0, 0};
    Vector3f up{0, 0, 1};
    f32 stretch = 1.0f;
};

/**
 * @brief A chain that hangs as a rope from its top, through the point its
 *        middle control holds, to the goal (§16).
 *
 * The top stays where the press has it. The tip goes to the goal and the held
 * point to its control, or, where the rope is too short for either, as near
 * as it reaches. Each half between them lies straight where it is taut;
 * slack, it takes the shape a chain of its bones hangs in under its own
 * weight, each bone weighing as much as it is long, which a rope of many
 * bones makes a catenary. A half whose ends stand farther apart than it is
 * long lengthens its bones, all by one share and no more than `stretch`
 * lets them (§17): then `points` say where its joints land. Each joint then
 * takes one shortest-arc turn, as @ref SolveChain's does. `reached` says the
 * tip and the held point stand on what they were asked for. Not ok with fewer
 * than three points, no length, or a held point at either end.
 */
ChainSolve SolveRope(std::span<const Vector3f> press, const RopeSetup& setup, const Quaternion& endWorld,
                     const IkGoal& goal);

/// A chain that springs (§17.4, §19): each point's place and speed, top
/// first, and, about a kind's shape, the shape it was last pulled toward.
struct ChainBody {
    std::vector<Vector3f> position;
    std::vector<Vector3f> velocity;
    std::vector<Vector3f> shape;
};

/// How a chain that springs moves: `IkPhysics`' values, its pull downward in
/// document units per second squared, away from its up.
struct ChainSpring {
    f32 stiffness = 0.5f;
    f32 damping = 0.2f;
    f32 gravity = 0.0f;
};

/// How fast a chain of stiffness @p stiffness bounces: a rope along its
/// length held at both ends, a joint about its place in its kind's shape.
/// Once a second at 0, 64 times at 1.
f64 SpringBounceHz(f32 stiffness);

/**
 * @brief Steps a rope that springs by @p seconds (§17.3).
 *
 * Its top stands where @p press has it, the held joint on the control and the
 * tip on @p goal, each as near as @ref SolveRope with `setup.stretch` puts
 * them. The joints between are masses, each weighing as much as half the
 * bones beside it, pulled by their weight and by each bone as an elastic
 * band: a bone pulls when it is longer than @p press has it, never pushes,
 * and is never shorter than that nor longer than `setup.stretch` lets it be.
 * A swing or a bounce loses speed against what the pins at its ends carry
 * it by. Each 1/480 s is a backward Euler step, so no stiffness makes it fly
 * apart. A body that does not fit @p press starts where @ref SolveRope lays it.
 */
void StepRope(ChainBody& body, std::span<const Vector3f> press, const RopeSetup& setup, const ChainSpring& spring,
              const Vector3f& goal, f32 seconds);

/// What holds a chain that springs about its kind's shape (§19).
struct ShapeHold {
    /// Each bone's length and the longest it may grow to, top first.
    std::vector<f32> lengths;
    std::vector<f32> longest;
    /// The points that stand on their places in the shape: the top, and a
    /// reaching kind's End and the joints its controls hold.
    std::vector<u32> pins;
    /// Points their weight does not pull: an Aim's point of sight.
    std::vector<u32> weightless;
    Vector3f up{0, 0, 1};
};

/**
 * @brief Steps a chain that springs about @p shape, where its kind's solve
 *        lays it, by @p seconds (§19).
 *
 * The pins move with the shape. Every other point is a mass held to its
 * place in the shape by a spring that bounces it at @ref SpringBounceHz,
 * losing speed against the place's own as `damping` says, and pulled by its
 * weight away from `hold.up`: each 1/480 s the spring is solved exactly,
 * then each bone is held between its length and its longest. The shape moves
 * from the last one evenly through the step. A body that does not fit
 * @p shape starts on it, at rest.
 */
void StepShape(ChainBody& body, std::span<const Vector3f> shape, const ShapeHold& hold, const ChainSpring& spring,
               f32 seconds);

/// How a chain turns its End's line of sight to a target (§6.2).
struct AimSetup {
    /// The End's line of sight at the press, a world direction.
    Vector3f sight{1, 0, 0};
    /// How far the sight may turn from the press's, radians.
    f32 limit = 80.0f * 3.14159265358979323846f / 180.0f;
    /// Per joint above the End, top first: 0 takes an even share of the turn
    /// left, 1 none. Missing entries are 0.
    std::vector<f32> stiffness;
    /// How far from the target the End stood when the aim was set up, and
    /// the longest a bone may grow, a share of its length (§19): a target
    /// farther off than @ref reach grows the bones above the End, all by the
    /// share it is farther, up to @ref stretch, as Blender's Stretch To does.
    f32 reach = 0.0f;
    f32 stretch = 1.0f;
};

/// The share of an aim's limit over which the sight slows into the stop, and
/// how far before dead behind the turn starts falling back to nothing, radians.
constexpr f32 kAimEase = 0.1f;
constexpr f32 kAimBehind = 45.0f * 3.14159265358979323846f / 180.0f;

/**
 * @brief The End's line of sight turned to @p target, the turn spread up the
 *        chain (§6.2).
 *
 * The angle from the press's sight to the target is held to the setup's
 * limit, eased over its last tenth; over the last 45° before dead behind it
 * falls back to nothing, so a target passing behind takes the sight across
 * the front and never flips it. Top down, each joint above the End turns by
 * its share of the arc from the sight to where it is wanted, read again from
 * where each turn leaves the End; the End takes what is left, so the sight
 * ends on the target, or at the limit to the degree. Every turn is a shortest
 * arc, so no joint gains roll.
 * @p press is the chain's pivots, the End last; one point is the End alone.
 * Where the setup stretches, the press is first grown about its top (§19).
 * `reached` says the limit did not hold the sight short of the target.
 */
ChainSolve SolveAim(std::span<const Vector3f> press, const AimSetup& setup, const Vector3f& target);

/// @p v turned by @p q, as the rest of the solve turns things.
Vector3f Rotate(const Quaternion& q, const Vector3f& v);

} // namespace wem
} // namespace models
} // namespace whiteout
