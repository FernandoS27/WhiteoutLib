// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/anim/stages.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>

#include "whiteout/models/wem/anim/crossing.h"
#include "whiteout/models/wem/anim/ik_kinds.h"
#include "whiteout/models/wem/anim/key_exact.h"
#include "whiteout/models/wem/anim/track_read.h"
#include "whiteout/models/wem/physics/switch_rule.h"
#include "whiteout/models/wem/profile.h"
#include "whiteout/models/wem/rigging/followers.h"
#include "whiteout/models/wem/rigging/ik.h"
#include "whiteout/models/wem/rigging/limb_setup.h"

#include "parallel.h"

namespace whiteout {
namespace models {
namespace wem {

namespace {

/// Physics steps at 60 a second whatever the frame rate, and keeps a snapshot
/// every half second of them.
constexpr f32 kStep = 1.0f / 60.0f;
constexpr i64 kSnapshotEvery = 30;
/// The bake keys a stage 60 times a second, and blends a physics loop's seam
/// over its last tenth of a second.
constexpr f32 kBakeRate = 60.0f;
/// A limb baked at its key times under StarCraft II keeps a sample halfway
/// across a span when what its keys would play there stands off what the
/// stage plays by more than this share of the model's height: a baked joint's
/// origin or the ends of its axes at a tenth of the height, or any node's
/// origin.
constexpr f32 kSplitShare = 0.001f;
/// The least a split leaves on either side, in seconds: a millisecond, less
/// what a float loses of one.
constexpr f32 kFinestSplit = 0.0009f;
constexpr f32 kSeamSeconds = 0.1f;

Vector3f Origin(const Matrix44f& m) {
    return Vector3f{m.data[3][0], m.data[3][1], m.data[3][2]};
}

Vector3f Row(const Matrix44f& m, int r) {
    return Vector3f{m.data[r][0], m.data[r][1], m.data[r][2]};
}

/// @p v, a direction in a frame's own space, in model space.
Vector3f Direction(const Vector3f& v, const Matrix44f& m) {
    return Row(m, 0) * v.x + Row(m, 1) * v.y + Row(m, 2) * v.z;
}

Vector3f Normalized(const Vector3f& v) {
    const f32 length = v.length();
    return length > 1e-8f ? v * (1.0f / length) : Vector3f{0, 0, 0};
}

/// A world turn @p q about the point @p about, as a row-vector matrix.
Matrix44f TurnAbout(const Quaternion& q, const Vector3f& about) {
    return Matrix44f::translation(-about) * Matrix44f::rotation(q).transpose() *
           Matrix44f::translation(about);
}

/// The shortest turn taking unit @p from onto unit @p to.
Quaternion Arc(const Vector3f& from, const Vector3f& to) {
    const f32 dot = std::clamp(from.dot(to), -1.0f, 1.0f);
    Vector3f axis = cross(from, to);
    if (axis.length() < 1e-6f) {
        if (dot > 0.0f) {
            return Quaternion{0, 0, 0, 1};
        }
        // Opposite: any axis square to them.
        axis = std::fabs(from.x) < 0.9f ? cross(from, Vector3f{1, 0, 0}) : cross(from, Vector3f{0, 1, 0});
    }
    return Quaternion::from_axis_angle(Normalized(axis), std::acos(dot));
}

Transform Blend(const Transform& a, const Transform& b, f32 w) {
    if (w >= 1.0f) {
        return b;
    }
    Transform out;
    out.translation = a.translation + (b.translation - a.translation) * w;
    out.scale = a.scale + (b.scale - a.scale) * w;
    Quaternion to = b.rotation;
    if (a.rotation.dot(to) < 0.0f) {
        to = Quaternion{-to.x, -to.y, -to.z, -to.w};
    }
    out.rotation = Quaternion{a.rotation.x + (to.x - a.rotation.x) * w, a.rotation.y + (to.y - a.rotation.y) * w,
                              a.rotation.z + (to.z - a.rotation.z) * w, a.rotation.w + (to.w - a.rotation.w) * w}
                       .normalized();
    return out;
}

/// The node @p node composes under, as `Animator::composition` has it, or
/// `kInvalidNode` where it composes as a root: a model-space bone of an
/// explicit-bind rig, and a pivot rig's camera or a node under one.
u32 ComposedParent(const NodeTree& tree, u32 node) {
    const Node& self = tree.nodes[node];
    const u32 parent = self.parent;
    if (parent >= tree.size() || parent == node) {
        return kInvalidNode;
    }
    if (tree.rig == RigConvention::PivotRelative) {
        const bool camera = self.kind == NodeKind::Camera || tree.nodes[parent].kind == NodeKind::Camera;
        return camera ? kInvalidNode : parent;
    }
    return hasFlag(self.flags, NodeFlags::ModelSpace) ? kInvalidNode : parent;
}

/// @p node's local transform that stands it at model-space @p frame over its
/// parent's current frame, by the rig's composition: `T(-pivot)·S·R·T(pivot+t)`
/// on a pivot rig (as composed without don't-inherit flags), `S·R·T` on an
/// explicit-bind one.
Transform LocalOf(const NodeTree& tree, const Pose& pose, u32 node, const Matrix44f& frame) {
    const Node& self = tree.nodes[node];
    const u32 parent = ComposedParent(tree, node);
    const bool rooted = parent != kInvalidNode;
    const Matrix44f parentFrame = rooted ? pose.frame[parent] : Matrix44f::identity();
    Transform out = FromMatrix(frame * Matrix44f::inverse(parentFrame));
    if (tree.rig == RigConvention::PivotRelative) {
        const Vector3f parentPivot = rooted ? tree.nodes[parent].pivot : Vector3f{0, 0, 0};
        out.translation = out.translation - self.pivot + parentPivot;
    }
    return out;
}

/// Stands @p node at @p frame, weighted by @p weight against where it is, and
/// recomposes everything under it.
void Place(const Animator& animator, const NodeTree& tree, Pose& pose, u32 node, const Matrix44f& frame,
           f32 weight) {
    pose.local[node] = Blend(pose.local[node], LocalOf(tree, pose, node, frame), weight);
    animator.compose(pose);
}

Matrix44f Linear3(const Matrix44f& m) {
    Matrix44f out = Matrix44f::identity();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out.data[r][c] = m.data[r][c];
        }
    }
    return out;
}

/// The rotation nearest @p m's linear part: polar decomposition by Newton's
/// iteration, `M <- (M + M^-T) / 2`, which is the identity on a rotation.
Matrix44f NearestRotation(Matrix44f m) {
    for (int k = 0; k < 12; ++k) {
        const Matrix44f inverse = Matrix44f::inverse(m);
        Matrix44f next = m;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                next.data[r][c] = 0.5f * (m.data[r][c] + inverse.data[c][r]);
            }
        }
        m = next;
    }
    return m;
}

/// Turns @p node by @p turn (row convention, about its own origin), weighted
/// as `Place` is. On an explicit-bind rig only its local rotation changes:
/// its linear part is `S·R·P`, so the turned one is `R' = R·(P·D·P⁻¹)`, the
/// nearest rotation where an unevenly scaled parent makes that none. Its
/// translation and scale stay as the clip keys them: a frame no translation,
/// rotation and scale states -- a child of an unevenly scaled parent -- is
/// not restated through them, and a turn of nothing moves nothing
/// (EDIT_MODE_SC2_RIG_REBUILD_PLAN.md R4). A pivot rig is `Place`d.
void Turn(const Animator& animator, const NodeTree& tree, Pose& pose, u32 node, const Matrix44f& turn, f32 weight) {
    if (tree.rig == RigConvention::PivotRelative) {
        Place(animator, tree, pose, node, pose.frame[node] * turn, weight);
        return;
    }
    const Matrix44f d = Linear3(turn);
    bool none = true;
    for (int r = 0; r < 3 && none; ++r) {
        for (int c = 0; c < 3 && none; ++c) {
            none = std::fabs(d.data[r][c] - (r == c ? 1.0f : 0.0f)) < 1e-7f;
        }
    }
    if (none) {
        return;
    }
    const u32 up = ComposedParent(tree, node);
    const Matrix44f parent = up != kInvalidNode ? Linear3(pose.frame[up]) : Matrix44f::identity();
    const Matrix44f inBasis = NearestRotation(parent * d * Matrix44f::inverse(parent));
    Transform local = pose.local[node];
    const Matrix44f rowR = Linear3(Matrix44f::rotation(local.rotation).transpose());
    local.rotation = FromMatrix(NearestRotation(rowR * inBasis)).rotation.normalized();
    pose.local[node] = Blend(pose.local[node], local, weight);
    animator.compose(pose);
}

/// Stands @p node's origin at @p to, weighted as `Place` is. On an
/// explicit-bind rig only its local translation changes, `t' = (to - o)·A⁻¹`
/// under its parent's frame `A` at `o`: its turn and scale stay as the clip
/// keys them, which a frame restated whole would not keep where the parent is
/// unevenly scaled or a key's rotation is short of unit length. A pivot rig is
/// `Place`d.
void Move(const Animator& animator, const NodeTree& tree, Pose& pose, u32 node, const Vector3f& to, f32 weight) {
    if (tree.rig == RigConvention::PivotRelative) {
        Matrix44f moved = pose.frame[node];
        moved.data[3][0] = to.x;
        moved.data[3][1] = to.y;
        moved.data[3][2] = to.z;
        Place(animator, tree, pose, node, moved, weight);
        return;
    }
    const u32 up = ComposedParent(tree, node);
    Vector3f at = to;
    if (up != kInvalidNode) {
        const Matrix44f& parent = pose.frame[up];
        at = transform_point(to - Origin(parent), Matrix44f::inverse(Linear3(parent)));
    }
    Vector3f& translation = pose.local[node].translation;
    translation = weight >= 1.0f ? at : translation + (at - translation) * weight;
    animator.compose(pose);
}

/// A turn's angle, radians, by its half-angle's sine and cosine so a small one
/// keeps its precision.
f32 TurnAngle(const Matrix44f& turn) {
    const Quaternion q = FromMatrix(Linear3(turn)).rotation;
    return 2.0f * std::atan2(std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z), std::fabs(q.w));
}

/// How often an explicit-bind rig's turns are worked out again, and the turn
/// under which a pass has nothing left to do. `Turn` lands near the turn
/// asked under an unevenly scaled frame, not on it, and StarCraft II's rotation
/// keys lerped short of unit length make one of nearly every frame: a limb
/// missed its goal by up to 1.2 % of its reach, an aim by 0.2°. Each pass
/// turns from where the last left the nodes. Most rigs settle in two; a limb
/// wholly under a root scaled 1 : 1.25 : 0.8 closes only 30 % of its miss a
/// pass, and 16 leave it 0.02 % of its reach short.
constexpr int kTurnPasses = 16;
constexpr f32 kTurnSettled = 2e-6f;

/// Runs @p pass, which turns @p nodes toward what a stage asks at the weight
/// it is handed and returns the widest turn it asked. A pivot rig turns
/// exactly, once, at @p weight. An explicit-bind rig is turned all the way,
/// pass after pass until one asks nothing more, and then weighted: each node's
/// rotation from where it stood toward where the passes left it.
template <class Pass>
void Converge(const Animator& animator, const NodeTree& tree, Pose& pose, std::span<const u32> nodes, f32 weight,
              Pass&& pass) {
    if (tree.rig == RigConvention::PivotRelative) {
        pass(weight);
        return;
    }
    const bool partial = weight < 1.0f;
    std::vector<Transform> before;
    if (partial) {
        for (const u32 node : nodes) {
            before.push_back(pose.local[node]);
        }
    }
    for (int k = 0; k < kTurnPasses && pass(1.0f) > kTurnSettled; ++k) {
    }
    if (!partial) {
        return;
    }
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        pose.local[nodes[i]].rotation = Blend(before[i], pose.local[nodes[i]], weight).rotation;
    }
    animator.compose(pose);
}

/// The widest turn @p stage asks of its chain as @p pose has it, radians.
f32 Asked(const NodeTree& tree, const Pose& pose, const PoseStage& stage) {
    f32 widest = 0.0f;
    for (const Quaternion& turn : SolveIk(tree, pose.frame, stage, IkAskAt(tree, pose.frame, stage)).deltas) {
        const f32 sine = std::sqrt(turn.x * turn.x + turn.y * turn.y + turn.z * turn.z);
        widest = std::max(widest, 2.0f * std::atan2(sine, std::fabs(turn.w)));
    }
    return widest;
}

/// How far short of unit length a turn is taken as whole: a lerp's between two
/// keys a degree apart.
constexpr f32 kWholeTurn = 1e-5f;

/// A stage's nodes where StarCraft II's lerp between two far keys leaves their
/// turns short of unit length, which shrinks the bones under them.
struct Sag {
    std::vector<std::pair<u32, Quaternion>> own; ///< Each node's turn as the clip has it; empty where all are whole.
    /// How much of the solve they take. The turns a stage writes are whole, so
    /// it solves from whole ones: from a skewed frame an aim landed 16 degrees
    /// elsewhere. But a goal set on the limb as it sags asks nothing of it, and
    /// a turn of nothing moves nothing: only from halfway to the whole limb on
    /// does a goal take all of the solve, and one beyond both always does.
    f32 share = 1.0f;
};

/// The turns of @p written made whole in @p pose, and what they were.
Sag Straighten(const Animator& animator, const NodeTree& tree, Pose& pose, const PoseStage& stage,
               std::span<const u32> written) {
    Sag out;
    const auto shortTurn = [&](u32 node) {
        const f32 length = pose.local[node].rotation.length();
        return length > 1e-6f && std::fabs(length - 1.0f) > kWholeTurn;
    };
    if (tree.rig == RigConvention::PivotRelative || std::none_of(written.begin(), written.end(), shortTurn)) {
        return out;
    }
    const f32 sagging = Asked(tree, pose, stage);
    for (const u32 node : written) {
        Quaternion& turn = pose.local[node].rotation;
        out.own.emplace_back(node, turn);
        if (turn.length() > 1e-6f) {
            turn = turn.normalized();
        }
    }
    animator.compose(pose);
    const f32 whole = Asked(tree, pose, stage);
    out.share = 2.0f * sagging < whole ? 2.0f * sagging / whole : 1.0f;
    return out;
}

/// @p sag's turns given back the length they fall short of by what they did not
/// take of the solve, at @p weight.
void Resag(const Animator& animator, Pose& pose, const Sag& sag, f32 weight) {
    if (sag.own.empty() || weight >= 1.0f) {
        return;
    }
    for (const auto& [node, own] : sag.own) {
        Quaternion& turn = pose.local[node].rotation;
        const f32 length = own.length() + (1.0f - own.length()) * weight;
        turn = Quaternion{turn.x * length, turn.y * length, turn.z * length, turn.w * length};
    }
    animator.compose(pose);
}

bool SameFrame(const Matrix44f& a, const Matrix44f& b) {
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 3; ++c) {
            if (std::fabs(a.data[r][c] - b.data[r][c]) > 1e-5f * std::max(1.0f, std::fabs(b.data[r][c]))) {
                return false;
            }
        }
    }
    return true;
}

/// Stands a held node where it is held, its scale the pose's own, unless it
/// stands there already.
void Stand(const Animator& animator, const NodeTree& tree, Pose& pose, const StageHold& hold) {
    if (SameFrame(pose.frame[hold.node], hold.frame)) {
        return;
    }
    Transform local = LocalOf(tree, pose, hold.node, hold.frame);
    local.scale = pose.local[hold.node].scale;
    pose.local[hold.node] = local;
    animator.compose(pose);
}

/// How many nodes stand above @p node.
u32 DepthOf(const NodeTree& tree, u32 node) {
    u32 depth = 0;
    for (u32 up = tree.nodes[node].parent; up < tree.size() && depth <= tree.size(); up = tree.nodes[up].parent) {
        ++depth;
    }
    return depth;
}

/// @p held's nodes of @p pose, each once, parents first: standing one never
/// moves one stood before it.
std::vector<StageHold> InOrder(const NodeTree& tree, const Pose& pose, std::span<const StageHold> held) {
    std::vector<StageHold> out;
    for (const StageHold& hold : held) {
        if (hold.node < tree.size() && hold.node < pose.frame.size() &&
            std::none_of(out.begin(), out.end(), [&](const StageHold& other) { return other.node == hold.node; })) {
            out.push_back(hold);
        }
    }
    std::stable_sort(out.begin(), out.end(), [&](const StageHold& a, const StageHold& b) {
        return DepthOf(tree, a.node) < DepthOf(tree, b.node);
    });
    return out;
}

/// @p frame's rotation alone, its rows unit length.
Matrix44f Orientation(const Matrix44f& frame) {
    Matrix44f out = Matrix44f::identity();
    for (int r = 0; r < 3; ++r) {
        const Vector3f row = Normalized(Row(frame, r));
        out.data[r][0] = row.x;
        out.data[r][1] = row.y;
        out.data[r][2] = row.z;
    }
    return out;
}

/// @p frame's rows given @p rotation's directions at their own lengths, and
/// its origin kept.
Matrix44f WithOrientation(const Matrix44f& frame, const Matrix44f& rotation) {
    Matrix44f out = frame;
    for (int r = 0; r < 3; ++r) {
        const f32 length = Row(frame, r).length();
        for (int c = 0; c < 3; ++c) {
            out.data[r][c] = rotation.data[r][c] * length;
        }
    }
    return out;
}

/// Turns @p stage's chain so each bone points at the next of @p places, and
/// stands each joint under its top on its place, weighted as `Turn` and `Move`
/// are; with @p endTurn the End then takes that turn. The widest turn asked,
/// or move, as a share of its bone.
f32 AimChain(const Animator& animator, const NodeTree& tree, Pose& pose, const PoseStage& stage,
             std::span<const Vector3f> places, const std::optional<Quaternion>& endTurn, f32 weight) {
    f32 widest = 0.0f;
    for (std::size_t j = 0; j + 1 < stage.driven.size() && j + 1 < places.size(); ++j) {
        const u32 joint = stage.driven[j];
        const u32 next = stage.driven[j + 1];
        const Vector3f from = Origin(pose.frame[joint]);
        const Vector3f now = Normalized(Origin(pose.frame[next]) - from);
        const Vector3f want = Normalized(places[j + 1] - from);
        if (now.length() > 0.5f && want.length() > 0.5f) {
            const Matrix44f turn = TurnAbout(Arc(now, want), from);
            Turn(animator, tree, pose, joint, turn, weight);
            widest = std::max(widest, TurnAngle(turn));
        }
        const f32 reach = (places[j + 1] - from).length();
        const f32 off = (Origin(pose.frame[next]) - places[j + 1]).length();
        Move(animator, tree, pose, next, places[j + 1], weight);
        widest = std::max(widest, reach > 0.0f ? off / reach : 0.0f);
    }
    if (endTurn.has_value() && !stage.driven.empty()) {
        const u32 end = stage.driven.back();
        const Quaternion now = FromMatrix(Orientation(pose.frame[end])).rotation;
        const Matrix44f about = TurnAbout((*endTurn * now.inverse()).normalized(), Origin(pose.frame[end]));
        Turn(animator, tree, pose, end, about, weight);
        widest = std::max(widest, TurnAngle(about));
    }
    return widest;
}

/// @p frame's turn, a unit quaternion.
Quaternion WorldTurn(const Matrix44f& frame) {
    return FromMatrix(Orientation(frame)).rotation.normalized();
}

/// Grows @p stage's bones toward @p places, which its solve laid from @p pose
/// (EDIT_MODE_IK_SOLVERS_DESIGN.md §17, §19): each node under its top, the
/// joints between two of its own too, moved out along its bone by the share
/// that bone grew, taken @p weight of the way, and a forearm's twist bones
/// spread along it by the same share. Its turns stay as they are.
void Grow(const Animator& animator, const NodeTree& tree, Pose& pose, const PoseStage& stage,
          std::span<const Vector3f> places, f32 weight) {
    const std::vector<u32> path = IkChainPath(tree, stage);
    const std::size_t n = stage.driven.size();
    if (places.size() != n || n < 2 || path.size() < n) {
        return;
    }
    std::vector<Vector3f> was;
    for (const u32 node : path) {
        was.push_back(Origin(pose.frame[node]));
    }
    const std::vector<u32> riders = IkRiders(tree, stage);
    std::vector<Vector3f> riderWas;
    for (const u32 rider : riders) {
        riderWas.push_back(Origin(pose.frame[rider]));
    }
    const auto share = [&](std::size_t j) {
        const f32 had = (Origin(pose.frame[stage.driven[j]]) - Origin(pose.frame[stage.driven[j - 1]])).length();
        const f32 grown = had > 1e-12f ? (places[j] - places[j - 1]).length() / had : 1.0f;
        return 1.0f + (grown - 1.0f) * std::clamp(weight, 0.0f, 1.0f);
    };
    std::vector<Vector3f> to(path.size(), was.front());
    std::size_t j = 1;
    f32 now = share(1);
    for (std::size_t k = 1; k < path.size(); ++k) {
        to[k] = to[k - 1] + (was[k] - was[k - 1]) * now;
        if (path[k] == stage.driven[j] && ++j < n) {
            now = share(j);
        }
    }
    for (std::size_t k = 1; k < path.size(); ++k) {
        Move(animator, tree, pose, path[k], to[k], 1.0f);
    }
    for (std::size_t r = 0; r < riders.size(); ++r) {
        const auto at = std::find(path.begin(), path.end(), tree.nodes[riders[r]].parent);
        const std::size_t k = static_cast<std::size_t>(at - path.begin());
        if (at == path.end() || k + 1 >= path.size()) {
            continue;
        }
        const f32 had = (was[k + 1] - was[k]).length();
        const f32 grew = had > 1e-12f ? (to[k + 1] - to[k]).length() / had : 1.0f;
        Move(animator, tree, pose, riders[r], to[k] + (riderWas[r] - was[k]) * grew, 1.0f);
    }
}

/// The forearm's twist bones @p twists turned by the shares their record gives
/// them (EDIT_MODE_ANIMATION_NEXT_PLAN.md K5), weighted as `Turn` is; a bone
/// the hand rides turns it too, so the End goes back to @p endTurn after them.
/// The widest turn asked.
f32 FollowTwists(const Animator& animator, const NodeTree& tree, Pose& pose, const PoseStage& stage,
                 std::span<const u32> twists, std::span<const Matrix44f> rest, const Quaternion& endTurn,
                 f32 weight) {
    const Limb limb = IkLimbOf(tree, stage);
    const u32 end = limb.end;
    const f32 endTwist = ForearmTwist(pose.frame, rest, limb, end);
    f32 widest = 0.0f;
    for (const u32 twist : twists) {
        const Quaternion turn =
            TwistFollowTurn(pose.frame, rest, limb, twist, tree.nodes[twist].rig.twistShare, endTwist);
        const Matrix44f about = TurnAbout(turn, Origin(pose.frame[twist]));
        Turn(animator, tree, pose, twist, about, weight);
        widest = std::max(widest, TurnAngle(about));
    }
    const Quaternion now = FromMatrix(Orientation(pose.frame[end])).rotation;
    const Matrix44f about = TurnAbout((endTurn * now.inverse()).normalized(), Origin(pose.frame[end]));
    Turn(animator, tree, pose, end, about, weight);
    return std::max(widest, TurnAngle(about));
}

/// Lays @p body, where a chain that springs stands (EDIT_MODE_IK_SOLVERS_DESIGN.md
/// §17.4, §19), on @p stage's nodes in @p pose: each first as @p from has it,
/// then grown and aimed all the way, each bone at the next point, the End
/// turned to its goal's as a stretching chain's is, an Aim's to look at its
/// point of sight, the twist bones after; then each taken @p weight of the way
/// from @p from, as `Converge` weighs. One solve's pass before it is undone,
/// so the weight counts once.
void LayBody(const Animator& animator, const NodeTree& tree, Pose& pose, const PoseStage& stage,
             std::span<const Vector3f> body, f32 weight, std::span<const Transform> from) {
    const bool aim = stage.kind == StageKind::AimIk;
    const std::size_t n = stage.driven.size();
    const std::vector<u32> written = IkWrittenNodes(tree, stage);
    if (body.size() != n + (aim ? 1 : 0) ||
        std::any_of(written.begin(), written.end(), [&](u32 node) { return node >= from.size(); })) {
        return;
    }
    std::vector<Transform> before;
    for (const u32 node : written) {
        before.push_back(from[node]);
    }
    for (std::size_t i = 0; i < written.size(); ++i) {
        pose.local[written[i]] = before[i];
    }
    animator.compose(pose);
    const IkGoal goal = IkGoalAt(tree, pose.frame, stage);
    const std::optional<Quaternion> endTurn =
        !aim && goal.holdOrientation ? std::optional<Quaternion>(goal.orientation) : std::nullopt;
    const std::vector<u32> twists = IkRiders(tree, stage);
    const std::vector<Matrix44f> rest = twists.empty() ? std::vector<Matrix44f>{} : RestFrames(tree);
    // Grown first, so the joints between its own and its twist bones come along.
    Grow(animator, tree, pose, stage, body.first(n), 1.0f);
    Converge(animator, tree, pose, written, 1.0f, [&](f32 w) {
        f32 widest = AimChain(animator, tree, pose, stage, body, endTurn, w);
        if (aim) {
            const u32 end = stage.driven.back();
            const Vector3f now = IkSight(stage, pose.frame[end]);
            const Vector3f want = Normalized(body.back() - Origin(pose.frame[end]));
            if (now.length() > 0.5f && want.length() > 0.5f) {
                const Matrix44f turn = TurnAbout(Arc(now, want), Origin(pose.frame[end]));
                Turn(animator, tree, pose, end, turn, w);
                widest = std::max(widest, TurnAngle(turn));
            }
        }
        if (!twists.empty() && endTurn.has_value()) {
            widest = std::max(widest, FollowTwists(animator, tree, pose, stage, twists, rest, *endTurn, w));
        }
        return widest;
    });
    if (weight >= 1.0f) {
        return;
    }
    for (std::size_t i = 0; i < written.size(); ++i) {
        const Transform blended = Blend(before[i], pose.local[written[i]], std::max(weight, 0.0f));
        pose.local[written[i]].rotation = blended.rotation;
        pose.local[written[i]].translation = blended.translation;
    }
    animator.compose(pose);
}

bool ValidNode(const NodeTree& tree, u32 node) {
    return node < tree.size();
}

/// @p model's stepped stages in the order they are stepped and laid: the IK
/// chains that spring first, as IK runs before physics (§5.1), a chain ahead of
/// any whose top hangs deeper; then the physics stages as listed.
std::vector<const PoseStage*> SteppedOrder(const Model& model) {
    const NodeTree& tree = model.nodes;
    std::vector<const PoseStage*> out;
    for (const PoseStage& stage : model.poseStages) {
        if (stage.enabled && IsIkStage(stage.kind) && IsSteppedStage(stage)) {
            out.push_back(&stage);
        }
    }
    const auto depth = [&](const PoseStage* stage) {
        return stage->driven.empty() || !ValidNode(tree, stage->driven.front()) ? 0u
                                                                              : DepthOf(tree, stage->driven.front());
    };
    std::stable_sort(out.begin(), out.end(),
                     [&](const PoseStage* a, const PoseStage* b) { return depth(a) < depth(b); });
    for (const PoseStage& stage : model.poseStages) {
        if (stage.enabled && IsPhysicsStage(stage.kind)) {
            out.push_back(&stage);
        }
    }
    return out;
}

/// Whether a node @p other drives hangs under one of @p written.
bool HangsUnder(const NodeTree& tree, std::span<const u32> written, const PoseStage& other) {
    for (const u32 node : other.driven) {
        u32 climbed = 0;
        for (u32 up = ValidNode(tree, node) ? tree.nodes[node].parent : kInvalidNode;
             ValidNode(tree, up) && climbed <= tree.size(); up = tree.nodes[up].parent, ++climbed) {
            if (std::find(written.begin(), written.end(), up) != written.end()) {
                return true;
            }
        }
    }
    return false;
}

/// @p rotation as a matrix.
Matrix44f Turn(const Quaternion& rotation) {
    return ToMatrix(Transform{Vector3f{0, 0, 0}, rotation, Vector3f{1, 1, 1}});
}

/// @p node's parent's frame in @p pose, the identity for a root.
Matrix44f ParentFrame(const NodeTree& tree, const Pose& pose, u32 node) {
    const u32 parent = ComposedParent(tree, node);
    return parent != kInvalidNode ? pose.frame[parent] : Matrix44f::identity();
}

/// The value @p pose holds for @p model's channel on @p node's @p channel with
/// sub @p sub, or null where the model has no such channel.
const std::vector<u8>* ChannelValue(const Model& model, const Pose& pose, u32 node, Channel channel, u32 sub) {
    const std::vector<AnimChannel>& channels = model.animChannels.channels;
    for (std::size_t i = 0; i < channels.size(); ++i) {
        const TrackTarget& target = channels[i].target;
        if (target.kind == TrackTarget::Kind::Node && target.node == node && target.channel == channel &&
            target.sub == sub) {
            return i < pose.channelValues.size() ? &pose.channelValues[i] : nullptr;
        }
    }
    return nullptr;
}

/// A constraint's sources blended by weight: where they stand, and how they
/// turn, each the short way round from the first.
struct SourceBlend {
    Vector3f position{0, 0, 0};
    Quaternion rotation{0, 0, 0, 1};
    bool valid = false;
};

SourceBlend BlendSources(const Model& model, const PoseStage& stage, const Pose& pose) {
    SourceBlend out;
    f32 total = 0.0f;
    Vector3f position{0, 0, 0};
    Quaternion sum{0, 0, 0, 0};
    Quaternion first{0, 0, 0, 1};
    bool seen = false;
    for (const StageSource& source : stage.sources) {
        if (!ValidNode(model.nodes, source.node) || source.node >= pose.frame.size()) {
            continue;
        }
        const f32 w = std::max(SourceWeight(model, stage, source, pose), 0.0f);
        if (w <= 0.0f) {
            continue;
        }
        const Matrix44f& frame = pose.frame[source.node];
        position = position + Origin(frame) * w;
        Quaternion r = FromMatrix(Orientation(frame)).rotation;
        if (!seen) {
            first = r;
            seen = true;
        }
        if (first.dot(r) < 0.0f) {
            r = Quaternion{-r.x, -r.y, -r.z, -r.w};
        }
        sum = Quaternion{sum.x + r.x * w, sum.y + r.y * w, sum.z + r.z * w, sum.w + r.w * w};
        total += w;
    }
    if (total <= 0.0f) {
        return out;
    }
    out.position = position * (1.0f / total);
    out.rotation = sum.normalized();
    out.valid = true;
    return out;
}

/// A share this small carries nothing.
constexpr f32 kShareEpsilon = 1e-6f;

/// The frames that can carry a Link's @p node in @p pose: its own parent's,
/// then each source's in order — the identity for the world, the parent's for
/// a node gone.
std::vector<Matrix44f> Carriers(const NodeTree& tree, const PoseStage& stage, u32 node, const Pose& pose) {
    std::vector<Matrix44f> out;
    out.push_back(ParentFrame(tree, pose, node));
    for (const StageSource& source : stage.sources) {
        if (source.node == kInvalidNode) {
            out.push_back(Matrix44f::identity());
        } else {
            out.push_back(ValidNode(tree, source.node) ? pose.frame[source.node] : out.front());
        }
    }
    return out;
}

/// Each carrier's share in @p pose, as `Carriers` lists them: the sources'
/// (`LinkShares`), and the parent's what they leave.
std::vector<f32> CarrierShares(const Model& model, const PoseStage& stage, const Pose& pose) {
    std::vector<f32> out(1, 0.0f);
    f32 left = 1.0f;
    for (const f32 share : LinkShares(model, stage, pose)) {
        out.push_back(share);
        left -= share;
    }
    out.front() = std::max(left, 0.0f);
    return out;
}

bool SameShares(const std::vector<f32>& a, const std::vector<f32>& b) {
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::fabs(a[i] - b[i]) > kShareEpsilon) {
            return false;
        }
    }
    return true;
}

/// Each carrier under the offset a Link's switches left it.
std::vector<Matrix44f> Carried(const std::vector<Matrix44f>& offsets, const std::vector<Matrix44f>& carriers) {
    std::vector<Matrix44f> out;
    for (std::size_t i = 0; i < carriers.size(); ++i) {
        out.push_back(offsets[i] * carriers[i]);
    }
    return out;
}

/// Where a Link's switches are in a mix: the first of its plays that keys any
/// of the Link's sources' Enabled up to where it plays, where that is, and
/// those keys' times in order. Not keyed where nothing keys one. On a host's
/// timeline, the keys it has of them up to the mix's world clock.
struct LinkSwitches {
    bool keyed = false;
    f32 now = 0.0f;
    std::vector<f32> times;
};

LinkSwitches SwitchesOf(const Document& document, u32 modelIndex, const PoseStage& stage, const Mix& mix,
                        const StageTimeline* timeline) {
    LinkSwitches out;
    const Model& model = document.models[modelIndex];
    std::vector<u32> channels;
    for (const AnimChannel& entry : model.animChannels.channels) {
        if (entry.target.kind == TrackTarget::Kind::Node && entry.target.channel == Channel::StageSourceEnabled &&
            entry.target.node == stage.driven.front() && StageOfSub(entry.target.sub) == stage.id) {
            channels.push_back(entry.id);
        }
    }
    if (channels.empty()) {
        return out;
    }
    if (timeline != nullptr) {
        out.now = mix.worldSeconds;
        if (timeline->keys) {
            out.times = timeline->keys(channels, out.now);
        }
        out.keyed = !out.times.empty();
        return out;
    }
    for (const Play& play : mix.plays) {
        if (play.clip >= document.clips.size() || document.clips[play.clip].model != modelIndex) {
            continue;
        }
        const Clip& clip = document.clips[play.clip];
        // The end itself is the end, as the tracks read it; only past it wraps.
        f32 now = play.seconds;
        if (play.loop && clip.duration > 0.0f && now > clip.duration) {
            now = std::fmod(now, clip.duration);
        }
        // By the millisecond, as the tracks are read: a key switches at the
        // sample that first reads its value, and none sees one without the other.
        const u32 nowMs = Milliseconds(now);
        std::set<f32> times;
        for (const u32 id : channels) {
            if (const SubTrack* track = FindSubTrack(clip, id)) {
                for (const f32 t : track->times) {
                    if (Milliseconds(t) <= nowMs) {
                        times.insert(t);
                    }
                }
            }
        }
        if (!times.empty()) {
            out.keyed = true;
            out.now = now;
            out.times.assign(times.begin(), times.end());
            break;
        }
    }
    return out;
}

/// A mix's moment, to tell it from the others one pass reads: each play's
/// time and the world's, to the microsecond.
std::vector<i64> MomentOf(const Mix& mix) {
    std::vector<i64> out;
    out.reserve(mix.plays.size() + 1);
    for (const Play& play : mix.plays) {
        out.push_back(std::llround(static_cast<f64>(play.seconds) * 1e6));
    }
    out.push_back(std::llround(static_cast<f64>(mix.worldSeconds) * 1e6));
    return out;
}

/// @p frames blended by @p shares: where they stand, how they turn (each the
/// short way round from the heaviest) and their scale. A lone one is itself.
Matrix44f BlendFrames(const std::vector<Matrix44f>& frames, const std::vector<f32>& shares) {
    std::size_t heaviest = 0;
    std::size_t count = 0;
    f32 total = 0.0f;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (shares[i] > kShareEpsilon) {
            total += shares[i];
            ++count;
        }
        if (shares[i] > shares[heaviest]) {
            heaviest = i;
        }
    }
    if (count <= 1) {
        return frames[heaviest];
    }
    const Quaternion first = FromMatrix(frames[heaviest]).rotation;
    Transform out;
    out.translation = Vector3f{0, 0, 0};
    out.scale = Vector3f{0, 0, 0};
    Quaternion sum{0, 0, 0, 0};
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (shares[i] <= kShareEpsilon) {
            continue;
        }
        const f32 w = shares[i] / total;
        const Transform part = FromMatrix(frames[i]);
        out.translation = out.translation + part.translation * w;
        out.scale = out.scale + part.scale * w;
        Quaternion r = part.rotation;
        if (first.dot(r) < 0.0f) {
            r = Quaternion{-r.x, -r.y, -r.z, -r.w};
        }
        sum = Quaternion{sum.x + r.x * w, sum.y + r.y * w, sum.z + r.z * w, sum.w + r.w * w};
    }
    out.rotation = sum.normalized();
    return ToMatrix(out);
}

/// A host's physics stage stepped on @p pose, and the pose composed again. A
/// force field rides its bone's animation, never the bodies the physics moved
/// under it: a later stage reads it, and the view draws it, where the
/// animation has it.
void StepHost(const StageHooks& hooks, const Document& document, u32 model, const Animator& animator,
              const PoseStage& stage, Pose& pose, f32 dt) {
    const NodeTree& tree = document.models[model].nodes;
    std::vector<std::pair<u32, Matrix44f>> fields;
    for (u32 n = 0; n < tree.size() && n < pose.frame.size(); ++n) {
        if (tree.nodes[n].kind == NodeKind::ForceField) {
            fields.emplace_back(n, pose.frame[n]);
        }
    }
    hooks.step(document, model, stage, pose, dt);
    animator.compose(pose);
    for (const auto& [node, frame] : fields) {
        pose.frame[node] = frame;
    }
}

/// A constraint or IK stage that is on: one the runner turns nodes by. A
/// game's own stage is the game's to run.
bool Runs(const PoseStage& stage) {
    return stage.enabled && !IsPhysicsStage(stage.kind) && !IsGameStage(stage.kind);
}

/// The nodes @p stage moves: a constraint's driven node; an IK's chain, and the
/// controls it stands on the chain while it is off (`followIk`).
std::vector<u32> MovedBy(const NodeTree& tree, const PoseStage& stage) {
    if (!IsIkStage(stage.kind)) {
        return stage.driven.empty() ? std::vector<u32>{} : std::vector<u32>{stage.driven.front()};
    }
    std::vector<u32> out = stage.driven;
    for (const u32 control : stage.targets) {
        if (ValidNode(tree, control) &&
            (RoleOf(tree, control) == RigRole::Goal || RoleOf(tree, control) == RigRole::Pole)) {
            out.push_back(control);
        }
    }
    return out;
}

/// Whether a constraint or IK stage other than @p except drives @p node with
/// any weight in @p pose: a control held there, which an IK that is off leaves
/// where it is held.
bool DrivenElsewhere(const Model& model, const Pose& pose, u32 node, const PoseStage& except) {
    return std::any_of(model.poseStages.begin(), model.poseStages.end(), [&](const PoseStage& stage) {
        return &stage != &except && Runs(stage) && !stage.driven.empty() &&
               (IsIkStage(stage.kind) ? std::find(stage.driven.begin(), stage.driven.end(), node) != stage.driven.end()
                                      : stage.driven.front() == node) &&
               StageWeight(model, stage, pose) > 0.0f;
    });
}

/// The nodes @p stage reads where they stand: its sources, an IK's controls,
/// a Look At's up node.
std::vector<u32> ReadBy(const PoseStage& stage) {
    std::vector<u32> out;
    for (const StageSource& source : stage.sources) {
        out.push_back(source.node);
    }
    if (IsIkStage(stage.kind)) {
        out.insert(out.end(), stage.targets.begin(), stage.targets.end());
    }
    out.push_back(stage.upNode);
    return out;
}

} // namespace

std::vector<u32> StageReadNodes(const Model& model, const PoseStage& stage) {
    std::vector<u32> out;
    if (!IsPhysicsStage(stage.kind) && !IsGameStage(stage.kind)) {
        out = ReadBy(stage);
        std::erase_if(out, [&](u32 node) { return !ValidNode(model.nodes, node); });
    }
    return out;
}

std::vector<u32> StageReadNodes(const Model& model) {
    std::vector<u32> out;
    for (const PoseStage& stage : model.poseStages) {
        const std::vector<u32> read = StageReadNodes(model, stage);
        out.insert(out.end(), read.begin(), read.end());
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::vector<std::size_t> StageRunOrder(const Model& model) {
    // A Position on an IK's goal moves the goal before the IK reaches for it,
    // whichever was made first.
    const std::vector<PoseStage>& stages = model.poseStages;
    const NodeTree& tree = model.nodes;
    const std::size_t count = stages.size();
    std::vector<std::size_t> order(count);
    for (std::size_t k = 0; k < count; ++k) {
        order[k] = k;
    }
    if (std::count_if(stages.begin(), stages.end(), Runs) < 2) {
        return order;
    }
    std::vector<std::vector<u32>> moved(count);
    for (std::size_t s = 0; s < count; ++s) {
        if (Runs(stages[s])) {
            moved[s] = MovedBy(tree, stages[s]);
        }
    }
    // after[b]: the stages b waits on. `seen` marks, for b, the nodes whose
    // move reaches what b reads: every node above, and each read node itself.
    std::vector<std::vector<std::size_t>> after(count);
    std::vector<std::size_t> seen(tree.size(), count);
    for (std::size_t b = 0; b < count; ++b) {
        if (!Runs(stages[b])) {
            continue;
        }
        const auto mark = [&](u32 node, bool itself) {
            u32 up = !ValidNode(tree, node) ? kInvalidNode : itself ? node : tree.nodes[node].parent;
            for (u32 climbed = 0; ValidNode(tree, up) && seen[up] != b && climbed <= tree.size(); ++climbed) {
                seen[up] = b;
                up = tree.nodes[up].parent;
            }
        };
        const PoseStage& stage = stages[b];
        for (const u32 node : moved[b]) {
            mark(node, false);
        }
        for (const u32 node : ReadBy(stage)) {
            mark(node, true);
        }
        for (std::size_t a = 0; a < count; ++a) {
            if (a != b && std::any_of(moved[a].begin(), moved[a].end(),
                                      [&](u32 node) { return ValidNode(tree, node) && seen[node] == b; })) {
                after[b].push_back(a);
            }
        }
    }
    // Each time the first listed stage whose waits are over. In a loop, the
    // first listed stage whose waits all wait on it in turn.
    std::vector<u8> done(count, 0);
    std::vector<std::vector<u8>> waits;
    for (std::size_t k = 0; k < count; ++k) {
        std::size_t pick = count;
        for (std::size_t s = 0; s < count && pick == count; ++s) {
            if (done[s] == 0 &&
                std::all_of(after[s].begin(), after[s].end(), [&](std::size_t a) { return done[a] != 0; })) {
                pick = s;
            }
        }
        if (pick == count) {
            if (waits.empty()) {
                waits.assign(count, std::vector<u8>(count, 0));
                for (std::size_t s = 0; s < count; ++s) {
                    for (const std::size_t a : after[s]) {
                        waits[s][a] = 1;
                    }
                }
                for (std::size_t m = 0; m < count; ++m) {
                    for (std::size_t i = 0; i < count; ++i) {
                        for (std::size_t j = 0; i != m && waits[i][m] != 0 && j < count; ++j) {
                            waits[i][j] = waits[i][j] | waits[m][j];
                        }
                    }
                }
            }
            for (std::size_t s = 0; s < count && pick == count; ++s) {
                if (done[s] == 0 && std::all_of(after[s].begin(), after[s].end(),
                                                [&](std::size_t a) { return done[a] != 0 || waits[a][s] != 0; })) {
                    pick = s;
                }
            }
            for (std::size_t s = 0; s < count && pick == count; ++s) {
                if (done[s] == 0) {
                    pick = s;
                }
            }
        }
        done[pick] = 1;
        order[k] = pick;
    }
    return order;
}

const char* ToString(StageKind kind) {
    switch (kind) {
    case StageKind::Position:
        return "position";
    case StageKind::Orientation:
        return "orientation";
    case StageKind::LookAt:
        return "lookAt";
    case StageKind::Link:
        return "link";
    case StageKind::LimbIk:
        return "limbIk";
    case StageKind::ChainIk:
        return "chainIk";
    case StageKind::Spring:
        return "spring";
    case StageKind::Ragdoll:
        return "ragdoll";
    case StageKind::Cloth:
        return "cloth";
    case StageKind::Sc2LegIk:
        return "sc2LegIk";
    case StageKind::Sc2Turret:
        return "sc2Turret";
    case StageKind::NChainIk:
        return "nChainIk";
    case StageKind::AimIk:
        return "aimIk";
    case StageKind::SplineIk:
        return "splineIk";
    case StageKind::RopeIk:
        return "ropeIk";
    case StageKind::Count:
        break;
    }
    return "invalid";
}

const char* ToString(IkGive give) {
    switch (give) {
    case IkGive::Rigid:
        return "rigid";
    case IkGive::Stretch:
        return "stretch";
    case IkGive::Spring:
        return "spring";
    case IkGive::Count:
        break;
    }
    return "invalid";
}

f32 DefaultGravity(Game game) {
    switch (game) {
    case Game::Warcraft:
        return 540.0f;
    case Game::Diablo:
        return 34.0f;
    case Game::StarCraft:
        return PhysicsHostFor(game).gravity.length();
    default:
        return 9.8f;
    }
}

f32 UnitsPerMetre(Game game) {
    switch (game) {
    case Game::Warcraft:
        return 540.0f / 9.8f;
    case Game::Diablo:
        return 34.0f / 9.8f;
    default:
        return 1.0f;
    }
}

Transform StageLocalFor(const NodeTree& tree, const Pose& pose, u32 node, const Matrix44f& frame) {
    return node < tree.size() ? LocalOf(tree, pose, node, frame) : Transform{};
}

const AnimChannel* StageWeightChannel(const Model& model, const PoseStage& stage) {
    if (stage.driven.empty()) {
        return nullptr;
    }
    for (const AnimChannel& channel : model.animChannels.channels) {
        if (IsStageWeight(channel.target) && channel.target.node == stage.driven.front() &&
            channel.target.sub == stage.id) {
            return &channel;
        }
    }
    return nullptr;
}

f32 StageWeight(const Model& model, const PoseStage& stage, const Pose& pose) {
    // Here a weight enters the solve, so nothing after has to ask whether it
    // is a number: a file's or a script's `nan` carries nothing.
    const auto taken = [](f32 weight) { return std::isfinite(weight) ? std::clamp(weight, 0.0f, 1.0f) : 0.0f; };
    const f32 rest = taken(stage.restWeight);
    const AnimChannel* channel = StageWeightChannel(model, stage);
    if (channel == nullptr) {
        return rest;
    }
    const u32 index = model.animChannels.indexOf(channel->id);
    if (index >= pose.channelValues.size() || pose.channelValues[index].size() != sizeof(f32)) {
        return rest;
    }
    f32 weight = rest;
    std::memcpy(&weight, pose.channelValues[index].data(), sizeof(f32));
    return taken(weight);
}

f32 SourceWeight(const Model& model, const PoseStage& stage, const StageSource& source, const Pose& pose) {
    const f32 rest = std::isfinite(source.weight) ? source.weight : 0.0f;
    if (stage.driven.empty()) {
        return rest;
    }
    const Channel channel = stage.kind == StageKind::Link ? Channel::StageSourceEnabled : Channel::StageSourceWeight;
    const std::vector<u8>* value = ChannelValue(model, pose, stage.driven.front(), channel, StageSub(stage.id, source.id));
    if (value == nullptr || value->size() != sizeof(f32)) {
        return rest;
    }
    f32 weight = rest;
    std::memcpy(&weight, value->data(), sizeof(f32));
    return std::isfinite(weight) ? weight : 0.0f;
}

std::vector<f32> LinkShares(const Model& model, const PoseStage& stage, const Pose& pose) {
    std::vector<f32> out;
    out.reserve(stage.sources.size());
    f32 left = 1.0f;
    for (const StageSource& source : stage.sources) {
        const f32 value = SourceWeight(model, stage, source, pose);
        const f32 share = value > 0.0f ? std::min(value, left) : 0.0f;
        out.push_back(share);
        left -= share;
    }
    return out;
}

void CaptureStageOffset(const Document& document, u32 model, PoseStage& stage) {
    stage.offset = Transform{};
    if (model >= document.models.size() || stage.driven.empty() ||
        (stage.kind != StageKind::Position && stage.kind != StageKind::Orientation)) {
        return;
    }
    const Model& owner = document.models[model];
    if (!ValidNode(owner.nodes, stage.driven.front())) {
        return;
    }
    // At rest: no play, and no global loop either. Each node at its bind, where
    // a host shows the rest and the offset is asked for.
    const Animator animator(document, model);
    Mix rest;
    rest.globals = false;
    Pose pose;
    animator.evaluate(rest, pose);
    animator.standAtBind(pose);
    const SourceBlend blend = BlendSources(owner, stage, pose);
    if (!blend.valid) {
        return;
    }
    const Matrix44f& driven = pose.frame[stage.driven.front()];
    if (stage.kind == StageKind::Position) {
        stage.offset.translation = Origin(driven) - blend.position;
    } else {
        stage.offset.rotation = FromMatrix(Orientation(driven) * Matrix44f::inverse(Turn(blend.rotation))).rotation;
    }
}

StageRunner::StageRunner(const Document& document, u32 model) {
    if (model >= document.models.size()) {
        return;
    }
    document_ = &document;
    model_ = &document.models[model];
    modelIndex_ = model;
}

bool StageRunner::empty() const {
    if (model_ == nullptr) {
        return true;
    }
    return std::none_of(model_->poseStages.begin(), model_->poseStages.end(),
                        [](const PoseStage& stage) { return stage.enabled; });
}

/// A Link's carry is read off the pose the stages before it leave, at rest and
/// at each of its switches. Worked out afresh, that runs every stage before it
/// again, each of which asks the same of the ones before it: twice the work
/// for every Link more. So a pass keeps what it reads: each moment's pose is
/// stepped through the stages once, and each Link's carry there worked out once.
struct StageRunner::LinkPass {
    explicit LinkPass(const Model& model) : order(StageRunOrder(model)), place(order.size()) {
        for (std::size_t k = 0; k < order.size(); ++k) {
            place[order[k]] = k;
        }
    }
    /// A mix the pass reads, and its pose with the first `done` stages of
    /// `order` on it.
    struct Moment {
        Mix mix;
        Pose pose;
        std::size_t done = 0;
        std::vector<StageHold> held; ///< What was held then, parents first.
    };
    /// The stages as they run (`StageRunOrder`), and each one's place there.
    std::vector<std::size_t> order;
    std::vector<std::size_t> place;
    const StageHolds* held = nullptr;
    /// A host's timeline, where the moments are its and not a mix's plays,
    /// and what its switches have left: the host's, or this pass's own.
    const StageTimeline* timeline = nullptr;
    StageCarries* kept = nullptr;
    StageCarries own;
    Moment rest;
    bool rested = false;
    std::map<std::vector<i64>, Moment> moments;   ///< By `MomentOf`.
    std::map<std::size_t, LinkReading> stills;    ///< A Link at rest, by its index in the stages.
    std::map<std::pair<std::size_t, std::vector<i64>>, LinkCarry> carries;
};

void StageRunner::constrainOne(const Animator& animator, const Mix& mix, Pose& pose, const PoseStage& stage,
                               LinkPass& pass) const {
    const NodeTree& tree = model_->nodes;
    const f32 weight = StageWeight(*model_, stage, pose);
    if (weight <= 0.0f && IsIkStage(stage.kind)) {
        followIk(animator, pose, stage);
        return;
    }
    if (weight <= 0.0f || stage.driven.empty() || !ValidNode(tree, stage.driven.front())) {
        return;
    }
    const u32 node = stage.driven.front();
    const bool targeted = !stage.targets.empty() && ValidNode(tree, stage.targets.front());
    switch (stage.kind) {
    case StageKind::Position: {
        const SourceBlend blend = BlendSources(*model_, stage, pose);
        if (!blend.valid) {
            return;
        }
        const Vector3f to = blend.position + (stage.keepOffset ? stage.offset.translation : Vector3f{0, 0, 0});
        Move(animator, tree, pose, node, to, weight);
        return;
    }
    case StageKind::Orientation: {
        const SourceBlend blend = BlendSources(*model_, stage, pose);
        if (!blend.valid) {
            return;
        }
        const Matrix44f turned =
            stage.keepOffset ? Turn(stage.offset.rotation) * Turn(blend.rotation) : Turn(blend.rotation);
        if (tree.rig == RigConvention::PivotRelative) {
            Place(animator, tree, pose, node, WithOrientation(pose.frame[node], turned), weight);
            return;
        }
        // The turn onto @c turned off the rotation its frame's rows read.
        Converge(animator, tree, pose, std::span<const u32>(&node, 1), weight, [&](f32 w) {
            const Matrix44f now = Turn(FromMatrix(Orientation(pose.frame[node])).rotation.normalized());
            const Matrix44f turn = Matrix44f::inverse(now) * turned;
            Turn(animator, tree, pose, node, turn, w);
            return TurnAngle(turn);
        });
        return;
    }
    case StageKind::LookAt: {
        const SourceBlend blend = BlendSources(*model_, stage, pose);
        if (!blend.valid) {
            return;
        }
        Converge(animator, tree, pose, std::span<const u32>(&node, 1), weight, [&](f32 w) {
            const Matrix44f& frame = pose.frame[node];
            const Vector3f at = Origin(frame);
            const Vector3f forward = Normalized(blend.position - at);
            const Vector3f pointing = Normalized(Direction(stage.axis, frame));
            if (forward.length() < 0.5f || pointing.length() < 0.5f) {
                return 0.0f;
            }
            Matrix44f turn = TurnAbout(Arc(pointing, forward), at);
            // Then about the aim itself, so the up axis leans toward the up
            // node, or world up.
            const Vector3f hint = ValidNode(tree, stage.upNode) ? Normalized(Origin(pose.frame[stage.upNode]) - at)
                                                                : Vector3f{0, 0, 1};
            const Vector3f upNow = Normalized(Direction(stage.up, frame * turn));
            const Vector3f a = Normalized(upNow - forward * upNow.dot(forward));
            const Vector3f b = Normalized(hint - forward * hint.dot(forward));
            if (a.length() > 0.5f && b.length() > 0.5f) {
                const f32 angle = std::atan2(cross(a, b).dot(forward), a.dot(b));
                turn = turn * TurnAbout(Quaternion::from_axis_angle(forward, angle), at);
            }
            Turn(animator, tree, pose, node, turn, w);
            return TurnAngle(turn);
        });
        return;
    }
    case StageKind::Link: {
        // Its own parent's whole, and no switch behind it: it stands where
        // the animation has it.
        const std::vector<f32> shares = CarrierShares(*model_, stage, pose);
        if (shares.front() >= 1.0f - kShareEpsilon &&
            !SwitchesOf(*document_, modelIndex_, stage, mix, pass.timeline).keyed) {
            return;
        }
        // The node's own animation under whatever carries it: its place under
        // its parent, then its carriers, each under the offset the last switch
        // left it, blended by their shares.
        const Matrix44f local = pose.frame[node] * Matrix44f::inverse(ParentFrame(tree, pose, node));
        const LinkCarry carry = linkCarry(animator, mix, stage, pass);
        const Matrix44f carrier = BlendFrames(Carried(carry.offsets, Carriers(tree, stage, node, pose)), shares);
        Place(animator, tree, pose, node, local * carrier, weight);
        return;
    }
    case StageKind::LimbIk:
    case StageKind::ChainIk:
    case StageKind::NChainIk:
    case StageKind::AimIk:
    case StageKind::SplineIk:
    case StageKind::RopeIk: {
        if (!targeted || !IkReady(tree, stage)) {
            return;
        }
        const std::vector<u32> twists = IkRiders(tree, stage);
        const std::vector<u32> written = IkWrittenNodes(tree, stage);
        const std::vector<Matrix44f> rest = twists.empty() ? std::vector<Matrix44f>{} : RestFrames(tree);
        const Sag sag = Straighten(animator, tree, pose, stage, written);
        const f32 taken = weight * sag.share;
        // A chain that stretched (EDIT_MODE_IK_SOLVERS_DESIGN.md §17, §19) is
        // solved once, from the pose it was handed: solved again from its own
        // stretched pose, it would stretch once more. Its bones grow; the first
        // pass turns each joint by that solve's turn, weighted as a rigid
        // chain's is, and a pass after it toward the world turn it gave.
        std::vector<Quaternion> once;
        std::vector<Quaternion> kept;
        IkGoal keptGoal;
        if (StretchesBones(stage)) {
            const IkAsk ask = IkAskAt(tree, pose.frame, stage);
            const IkTurns solved = SolveIk(tree, pose.frame, stage, ask);
            if (solved.ok && solved.places.size() == stage.driven.size() &&
                solved.deltas.size() == stage.driven.size()) {
                Quaternion carried{0, 0, 0, 1};
                for (std::size_t j = 0; j < stage.driven.size(); ++j) {
                    carried = (solved.deltas[j] * carried).normalized();
                    kept.push_back((carried * WorldTurn(pose.frame[stage.driven[j]])).normalized());
                }
                once = solved.deltas;
                keptGoal = ask.goal;
                Grow(animator, tree, pose, stage, solved.places, taken);
            }
        }
        bool first = true;
        Converge(animator, tree, pose, written, taken, [&](f32 w) {
            IkAsk ask;
            IkTurns solve;
            if (kept.empty()) {
                ask = IkAskAt(tree, pose.frame, stage);
                solve = SolveIk(tree, pose.frame, stage, ask);
                if (!solve.ok) {
                    return 0.0f;
                }
            } else {
                ask.goal = keptGoal;
            }
            const IkGoal& goal = ask.goal;
            // Each turn about where the turns before it left the joint, through
            // its local rotation alone.
            f32 widest = 0.0f;
            const std::size_t count =
                kept.empty() ? std::min(solve.deltas.size(), stage.driven.size()) : kept.size();
            for (std::size_t j = 0; j < count; ++j) {
                const u32 joint = stage.driven[j];
                const Quaternion delta = kept.empty() ? solve.deltas[j]
                                         : first      ? once[j]
                                                      : (kept[j] * WorldTurn(pose.frame[joint]).inverse()).normalized();
                const Matrix44f turn = TurnAbout(delta, Origin(pose.frame[joint]));
                Turn(animator, tree, pose, joint, turn, w);
                widest = std::max(widest, TurnAngle(turn));
            }
            first = false;
            // The forearm's twist bones take the shares their record gives them;
            // a share the clips show is the editor's to key.
            if (!twists.empty()) {
                widest = std::max(widest, FollowTwists(animator, tree, pose, stage, twists, rest, goal.orientation, w));
            }
            return widest;
        });
        Resag(animator, pose, sag, taken);
        if (sag.share < 1.0f && !twists.empty()) {
            // The twist bones follow the limb where it came to stand, whole.
            for (const auto& [twist, own] : sag.own) {
                if (std::find(twists.begin(), twists.end(), twist) != twists.end()) {
                    pose.local[twist].rotation = own;
                }
            }
            animator.compose(pose);
            FollowTwists(animator, tree, pose, stage, twists, rest, IkAskAt(tree, pose.frame, stage).goal.orientation,
                         weight);
        }
        // A goal that turns with its curve shows the turn it gives the End
        // (EDIT_MODE_IK_SOLVERS_DESIGN.md §15.2), as `followIk` stands it on
        // the chain: no key of its own says it.
        if (stage.kind == StageKind::SplineIk && stage.orient && stage.alongCurve) {
            const u32 goal = stage.targets.front();
            const u32 end = stage.driven.back();
            if (RoleOf(tree, goal) == RigRole::Goal && !DrivenElsewhere(*model_, pose, goal, stage)) {
                const Quaternion turned = FromMatrix(Orientation(pose.frame[end])).rotation.normalized();
                const Matrix44f frame =
                    WithOrientation(pose.frame[goal], Turn(GoalRotationFromEnd(tree, goal, end, turned)));
                if (!SameFrame(pose.frame[goal], frame)) {
                    Place(animator, tree, pose, goal, frame, 1.0f);
                }
            }
        }
        return;
    }
    default:
        return;
    }
}

void StageRunner::followIk(const Animator& animator, Pose& pose, const PoseStage& stage) const {
    // Where IK is off, the authoring controls stand on the chain
    // (EDIT_MODE_LIMB_IK_DESIGN.md §4.1), so every view shows them where
    // turning IK on would leave them. A goal that is a prop or a bone of
    // the figure is never moved, nor a control a constraint holds: IK on
    // reaches for it there.
    const NodeTree& tree = model_->nodes;
    if (!IkReady(tree, stage)) {
        return;
    }
    const IkControls at = IkControlsFor(tree, pose.frame, stage);
    const u32 goal = stage.targets.front();
    const auto free = [&](u32 control) { return !DrivenElsewhere(*model_, pose, control, stage); };
    if (at.goal.has_value() && RoleOf(tree, goal) == RigRole::Goal && free(goal)) {
        Matrix44f frame = pose.frame[goal];
        if (at.goalTurn.has_value()) {
            frame = WithOrientation(frame, Turn(*at.goalTurn));
        }
        frame.data[3][0] = at.goal->x;
        frame.data[3][1] = at.goal->y;
        frame.data[3][2] = at.goal->z;
        if (!SameFrame(pose.frame[goal], frame)) {
            Place(animator, tree, pose, goal, frame, 1.0f);
        }
    }
    const auto moved = [&](u32 node, const Vector3f& to) {
        Matrix44f frame = pose.frame[node];
        frame.data[3][0] = to.x;
        frame.data[3][1] = to.y;
        frame.data[3][2] = to.z;
        if (!SameFrame(pose.frame[node], frame)) {
            Move(animator, tree, pose, node, to, 1.0f);
        }
    };
    const u32 pole = IkPoleOf(tree, stage);
    if (at.pole.has_value() && pole != kInvalidNode && RoleOf(tree, pole) == RigRole::Pole && free(pole)) {
        moved(pole, *at.pole);
    }
    const std::vector<u32> inner = IkInnerOf(tree, stage);
    for (std::size_t k = 0; k < inner.size() && k < at.inner.size(); ++k) {
        if (RoleOf(tree, inner[k]) == RigRole::Goal && free(inner[k])) {
            moved(inner[k], at.inner[k]);
        }
    }
}

StageRunner::LinkReading StageRunner::linkReading(const Animator& animator, const Mix* mix, const PoseStage& stage,
                                                  LinkPass& pass, f32 ago) const {
    const NodeTree& tree = model_->nodes;
    const std::vector<PoseStage>& stages = model_->poseStages;
    const std::size_t index = static_cast<std::size_t>(&stage - stages.data());
    const std::size_t place = pass.place[index];
    const auto read = [&](const Pose& pose) {
        return LinkReading{Carriers(tree, stage, stage.driven.front(), pose), CarrierShares(*model_, stage, pose)};
    };
    // What the pass holds stands where it stood at the moment read.
    const auto begin = [&](LinkPass::Moment& moment, const Mix& at, bool resting) {
        moment = LinkPass::Moment{};
        moment.mix = at;
        if (!resting && pass.timeline != nullptr) {
            pass.timeline->sample(at.worldSeconds, moment.pose);
            animator.compose(moment.pose);
        } else {
            animator.evaluate(at, moment.pose);
        }
        // At rest each node at its bind, where a host shows the rest: a source
        // that carries the node there carries it from where it is drawn.
        if (resting) {
            animator.standAtBind(moment.pose);
        }
        if (resting || pass.held == nullptr) {
            return;
        }
        constexpr f32 kNow = 1e-6f;
        std::span<const StageHold> then = pass.held->now;
        if (ago > kNow) {
            then = pass.held->earlier ? pass.held->earlier(ago) : std::span<const StageHold>{};
        }
        moment.held = InOrder(tree, moment.pose, then);
        for (const StageHold& hold : moment.held) {
            Stand(animator, tree, moment.pose, hold);
        }
    };
    // The stages that run before this one onto @p moment's pose. A stage is on
    // it by the time `done` passes it, so a Link reading itself at the moment
    // it is stepped through finds the pose as the stages before it left it.
    const auto step = [&](LinkPass::Moment& moment, bool resting) {
        for (; moment.done < place; ++moment.done) {
            const PoseStage& earlier = stages[pass.order[moment.done]];
            // At rest a Link stands its node where its parent puts it: nothing to run.
            if (earlier.enabled && !IsPhysicsStage(earlier.kind) && !(resting && earlier.kind == StageKind::Link)) {
                constrainHeld(animator, moment.mix, moment.pose, earlier, pass, moment.held);
            }
        }
    };
    if (mix == nullptr) {
        if (const auto found = pass.stills.find(index); found != pass.stills.end()) {
            return found->second;
        }
        // No play, and no global loop either.
        if (!pass.rested || pass.rest.done > place) {
            Mix rest;
            rest.globals = false;
            begin(pass.rest, rest, true);
            pass.rested = true;
        }
        step(pass.rest, true);
        return pass.stills.emplace(index, read(pass.rest.pose)).first->second;
    }
    const auto [found, fresh] = pass.moments.try_emplace(MomentOf(*mix));
    LinkPass::Moment& moment = found->second;
    if (fresh) {
        begin(moment, *mix, false);
    }
    if (moment.done > place) {
        // Stepped past it for a later stage: once more from the start, on the
        // carries the pass holds of the Links between.
        LinkPass::Moment again;
        begin(again, *mix, false);
        step(again, false);
        return read(again.pose);
    }
    step(moment, false);
    return read(moment.pose);
}

StageRunner::LinkCarry StageRunner::linkCarry(const Animator& animator, const Mix& mix, const PoseStage& stage,
                                              LinkPass& pass) const {
    const std::size_t index = static_cast<std::size_t>(&stage - model_->poseStages.data());
    std::pair<std::size_t, std::vector<i64>> key{index, MomentOf(mix)};
    if (const auto found = pass.carries.find(key); found != pass.carries.end()) {
        return found->second;
    }
    // At rest every carrier is offset so that it stands the node where its
    // parent puts it.
    const LinkReading still = linkReading(animator, nullptr, stage, pass);
    LinkCarry carry;
    for (const Matrix44f& carrier : still.carriers) {
        carry.offsets.push_back(still.carriers.front() * Matrix44f::inverse(carrier));
    }
    // The switches are where the sources' Enabled keys are, in the newest play
    // that keys any, up to where it plays. Where one changes the shares, every
    // carrier is rebased onto the blend the old shares made, so the node stays
    // put: `O_i' = K_old·C_i⁻¹` at that moment.
    const LinkSwitches switches = SwitchesOf(*document_, modelIndex_, stage, mix, pass.timeline);
    const auto shifted = [&](f32 t) {
        Mix moved = mix;
        const f32 shift = t - switches.now;
        for (Play& other : moved.plays) {
            other.seconds = std::max(other.seconds + shift, 0.0f);
        }
        moved.worldSeconds = std::max(moved.worldSeconds + shift, 0.0f);
        return moved;
    };
    constexpr f32 kMillisecond = 0.001f;
    std::vector<f32> held = still.shares;
    // On a timeline a switch is replayed once: from the last one kept, on.
    const auto keptAt = [&](f32 t) {
        return std::pair<u32, i64>{static_cast<u32>(index), std::llround(static_cast<f64>(t) * 1e6)};
    };
    std::size_t first = 0;
    for (std::size_t k = switches.times.size(); pass.kept != nullptr && k-- > 0;) {
        const auto found = pass.kept->offsets.find(keptAt(switches.times[k]));
        if (found != pass.kept->offsets.end() && found->second.size() == carry.offsets.size()) {
            carry.offsets = found->second;
            first = k + 1;
            break;
        }
    }
    for (std::size_t k = first; k < switches.times.size(); ++k) {
        const f32 t = switches.times[k];
        // The shares just before, as they played a millisecond earlier: a
        // stepped key's the last key's, an interpolated one's nearly its
        // own. At the clip's start, rest's.
        if (t >= kMillisecond) {
            Pose before;
            const Mix earlier = shifted(t - kMillisecond);
            if (pass.timeline != nullptr) {
                pass.timeline->sample(earlier.worldSeconds, before);
            } else {
                animator.sample(earlier, before, true);
            }
            held = CarrierShares(*model_, stage, before);
        }
        const Mix then = shifted(t);
        const LinkReading at = linkReading(animator, &then, stage, pass, switches.now - t);
        if (!SameShares(at.shares, held)) {
            const Matrix44f standing = BlendFrames(Carried(carry.offsets, at.carriers), held);
            for (std::size_t i = 0; i < at.carriers.size(); ++i) {
                carry.offsets[i] = standing * Matrix44f::inverse(at.carriers[i]);
            }
            held = at.shares;
        }
        if (pass.kept != nullptr) {
            pass.kept->offsets[keptAt(t)] = carry.offsets;
        }
    }
    pass.carries.emplace(std::move(key), carry);
    return carry;
}

void StageRunner::simulate(const Animator& animator, Pose& pose, const PoseStage& stage, f32 dt,
                           const StageHooks* hooks) {
    const NodeTree& tree = model_->nodes;
    if (IsIkStage(stage.kind)) {
        // An IK chain that springs (EDIT_MODE_IK_SOLVERS_DESIGN.md §17.4,
        // §19): a Rope's joints as masses between its top and the controls the
        // pose has, any other kind's about the shape its solve gives them.
        if (!IkReady(tree, stage)) {
            state_.bodies.erase(stage.id);
            return;
        }
        ChainSpring spring;
        spring.stiffness = stage.give.stiffness;
        spring.damping = stage.give.damping;
        spring.gravity = stage.give.gravity * DefaultGravity(GameOf(document_->defaultProfile));
        Body& body = state_.bodies[stage.id];
        ChainBody chain{std::move(body.position), std::move(body.velocity), std::move(body.shape)};
        if (stage.kind == StageKind::RopeIk) {
            const std::vector<u32> held = IkHeldJoints(tree, stage);
            const IkAsk ask = IkAskAt(tree, pose.frame, stage);
            if (held.size() != 1 || ask.inner.size() != 1) {
                state_.bodies.erase(stage.id);
                return;
            }
            std::vector<Vector3f> press;
            for (const u32 joint : stage.driven) {
                press.push_back(Origin(pose.frame[joint]));
            }
            RopeSetup setup;
            setup.held = held.front();
            setup.control = ask.inner.front();
            setup.up = stage.up;
            setup.stretch = IkStretchOf(stage);
            StepRope(chain, press, setup, spring, ask.goal.position, dt);
        } else {
            const IkShape shape = IkShapeAt(tree, pose.frame, stage);
            if (shape.points.empty()) {
                state_.bodies.erase(stage.id);
                return;
            }
            StepShape(chain, shape.points, shape.hold, spring, dt);
        }
        body.position = std::move(chain.position);
        body.velocity = std::move(chain.velocity);
        body.shape = std::move(chain.shape);
        body.primed = true;
        return;
    }
    if (stage.kind != StageKind::Spring) {
        if (hooks != nullptr && hooks->step) {
            StepHost(*hooks, *document_, modelIndex_, animator, stage, pose, dt);
        }
        return;
    }
    // A damped jiggle: each driven node's origin is a mass pulled toward where
    // the pose carries it.
    Body& body = state_.bodies[stage.id];
    const bool fresh = !body.primed || body.position.size() != stage.driven.size();
    body.position.resize(stage.driven.size());
    body.velocity.resize(stage.driven.size(), Vector3f{0, 0, 0});
    body.primed = true;
    const f32 pull = std::clamp(stage.stiffness, 0.0f, 1.0f) * 3600.0f;
    const f32 keep = std::clamp(stage.damping, 0.0f, 1.0f) * 60.0f;
    for (std::size_t k = 0; k < stage.driven.size(); ++k) {
        const u32 node = stage.driven[k];
        if (!ValidNode(tree, node)) {
            continue;
        }
        const Vector3f carried = Origin(pose.frame[node]);
        Vector3f& x = body.position[k];
        Vector3f& v = body.velocity[k];
        if (fresh) {
            x = carried;
            v = Vector3f{0, 0, 0};
        }
        const Vector3f accel = (carried - x) * pull - v * keep + Vector3f{0, 0, -stage.gravity};
        v = v + accel * dt;
        x = x + v * dt;
    }
}

void StageRunner::step(const Animator& animator, const Mix& mix, f32 at, f32 loop, const StageHooks* hooks) {
    // The carried pose at the step's own time: the layers and every
    // constraint, with the physics stages to come acting on it.
    Mix moved = mix;
    for (Play& play : moved.plays) {
        f32 when = play.seconds + (at - moved.worldSeconds);
        if (loop > 0.0f) {
            when = std::fmod(std::fmod(when, loop) + loop, loop);
        }
        play.seconds = std::max(when, 0.0f);
    }
    moved.worldSeconds = std::max(at, 0.0f);
    Pose carried;
    animator.evaluate(moved, carried);
    LinkPass pass(*model_);
    for (const std::size_t index : pass.order) {
        const PoseStage& stage = model_->poseStages[index];
        if (stage.enabled && !IsSteppedStage(stage)) {
            constrainOne(animator, moved, carried, stage, pass);
        }
    }
    // A chain that springs is laid where it swings before a stage stepped
    // after it that hangs under it, so that one swings from there.
    const NodeTree& tree = model_->nodes;
    const std::vector<const PoseStage*> stepped = SteppedOrder(*model_);
    for (std::size_t k = 0; k < stepped.size(); ++k) {
        const PoseStage& stage = *stepped[k];
        simulate(animator, carried, stage, kStep, hooks);
        if (!IsIkStage(stage.kind) || k + 1 == stepped.size()) {
            continue;
        }
        const std::vector<u32> written = IkWrittenNodes(tree, stage);
        const auto found = state_.bodies.find(stage.id);
        if (found == state_.bodies.end() ||
            std::none_of(stepped.begin() + static_cast<std::ptrdiff_t>(k) + 1, stepped.end(),
                         [&](const PoseStage* other) { return HangsUnder(tree, written, *other); })) {
            continue;
        }
        const f32 weight = StageWeight(*model_, stage, carried);
        if (weight > 0.0f) {
            LayBody(animator, tree, carried, stage, found->second.position, weight, carried.local);
        }
    }
    started_ = true;
}

void StageRunner::run(const Animator& animator, const Mix& mix, Pose& pose, f32 seconds, f32 loop,
                      const StageHooks* hooks) {
    if (empty()) {
        return;
    }
    const bool physics = std::any_of(model_->poseStages.begin(), model_->poseStages.end(),
                                     [](const PoseStage& stage) { return stage.enabled && IsSteppedStage(stage); });
    if (!physics) {
        constrain(animator, mix, pose);
        return;
    }
    // The animation's own: once the bodies are on, the stages run again on it.
    Pose tracks = pose;
    constrain(animator, mix, pose);
    // Fixed steps up to @p seconds; a looping timeline starts a cycle early,
    // so the first cycle shown is a warmed one.
    const i64 first = loop > 0.0f ? -static_cast<i64>(std::lround(loop / kStep)) : 0;
    const i64 wanted = static_cast<i64>(std::floor(seconds / kStep + 1e-4f));
    // A host's bodies are not in the snapshots: going back with one starts
    // over, warmed, which lands where a straight run does all the same.
    const bool hosted = std::any_of(model_->poseStages.begin(), model_->poseStages.end(), [](const PoseStage& s) {
        return s.enabled && IsPhysicsStage(s.kind) && s.kind != StageKind::Spring;
    });
    if (started_ && wanted < steps_ && hosted) {
        reset(hooks);
    }
    if (!started_ || wanted < steps_) {
        // Back in time, or a first run: the nearest snapshot at or before it.
        auto found = snapshots_.upper_bound(wanted);
        if (found != snapshots_.begin() && started_) {
            --found;
            state_ = found->second;
            steps_ = found->first;
        } else {
            state_ = State{};
            started_ = false;
            steps_ = first;
        }
    }
    Mix at = mix;
    at.worldSeconds = seconds;
    while (steps_ < wanted) {
        ++steps_;
        step(animator, at, static_cast<f32>(steps_) * kStep, loop, hooks);
        if (steps_ % kSnapshotEvery == 0) {
            snapshots_[steps_] = state_;
        }
    }
    // The state onto the pose: each spring's masses become its nodes' origins,
    // and a host's bodies are laid on without a step.
    const NodeTree& tree = model_->nodes;
    const std::vector<Transform> unlaid = pose.local;
    for (const PoseStage& stage : model_->poseStages) {
        if (stage.enabled && IsPhysicsStage(stage.kind) && stage.kind != StageKind::Spring && hooks != nullptr &&
            hooks->step) {
            StepHost(*hooks, *document_, modelIndex_, animator, stage, pose, 0.0f);
        }
    }
    for (const PoseStage& stage : model_->poseStages) {
        if (!stage.enabled || stage.kind != StageKind::Spring) {
            continue;
        }
        const auto found = state_.bodies.find(stage.id);
        if (found == state_.bodies.end()) {
            continue;
        }
        const f32 weight = StageWeight(*model_, stage, pose);
        for (std::size_t k = 0; k < stage.driven.size() && k < found->second.position.size(); ++k) {
            const u32 node = stage.driven[k];
            if (ValidNode(tree, node)) {
                Move(animator, tree, pose, node, found->second.position[k], weight);
            }
        }
    }
    // Each chain that springs laid on its nodes as the animation has them, a
    // chain before one that hangs under it; the pass above solved it once
    // already. Each node it lays is held, though one lands where that pass
    // left it.
    std::vector<bool> laid(tree.size(), false);
    for (const PoseStage* each : SteppedOrder(*model_)) {
        const PoseStage& stage = *each;
        if (!IsIkStage(stage.kind)) {
            continue;
        }
        const auto found = state_.bodies.find(stage.id);
        const f32 weight = StageWeight(*model_, stage, pose);
        if (found == state_.bodies.end() || weight <= 0.0f || !IkReady(tree, stage)) {
            continue;
        }
        LayBody(animator, tree, pose, stage, found->second.position, weight, tracks.local);
        for (const u32 node : IkWrittenNodes(tree, stage)) {
            laid[node] = true;
        }
    }
    // The constraints and IK again, holding what the bodies wrote, as
    // `SimulatedStages::after` does: a sword linked to a ragdolled hand goes
    // down with it, and a leg's IK under a ragdolled pelvis still reaches.
    std::vector<StageHold> held;
    for (u32 node = 0; node < tree.size() && node < pose.local.size() && node < unlaid.size(); ++node) {
        const Transform& now = pose.local[node];
        const Transform& was = unlaid[node];
        if (laid[node] || now.translation.x != was.translation.x || now.translation.y != was.translation.y ||
            now.translation.z != was.translation.z || now.rotation.x != was.rotation.x ||
            now.rotation.y != was.rotation.y || now.rotation.z != was.rotation.z || now.rotation.w != was.rotation.w) {
            held.push_back(StageHold{node, pose.frame[node]});
        }
    }
    if (held.empty()) {
        return;
    }
    for (const StageHold& hold : held) {
        tracks.local[hold.node].translation = pose.local[hold.node].translation;
        tracks.local[hold.node].rotation = pose.local[hold.node].rotation;
    }
    animator.compose(tracks);
    StageHolds holds;
    holds.now = held;
    constrain(animator, mix, tracks, holds);
    for (u32 node = 0; node < tree.size() && node < tracks.frame.size(); ++node) {
        if (tree.nodes[node].kind == NodeKind::ForceField) {
            tracks.frame[node] = pose.frame[node];
        }
    }
    pose = std::move(tracks);
}

void StageRunner::constrain(const Animator& animator, const Mix& mix, Pose& pose) const {
    constrain(animator, mix, pose, StageHolds{});
}

void StageRunner::constrain(const Animator& animator, const Mix& mix, Pose& pose, const StageHolds& held) const {
    constrainOn(animator, mix, pose, held, nullptr);
}

void StageRunner::constrain(const Animator& animator, const StageTimeline& timeline, f32 seconds, Pose& pose) const {
    if (!timeline.sample) {
        return;
    }
    // No play: the moment is the timeline's, by the world clock alone.
    Mix moment;
    moment.globals = false;
    moment.worldSeconds = seconds;
    constrainOn(animator, moment, pose, StageHolds{}, &timeline);
}

void StageRunner::constrainOn(const Animator& animator, const Mix& mix, Pose& pose, const StageHolds& held,
                              const StageTimeline* timeline) const {
    if (model_ == nullptr) {
        return;
    }
    LinkPass pass(*model_);
    pass.held = &held;
    pass.timeline = timeline;
    if (timeline != nullptr) {
        pass.kept = timeline->carries != nullptr ? timeline->carries : &pass.own;
    }
    const std::vector<StageHold> now = InOrder(model_->nodes, pose, held.now);
    for (const StageHold& hold : now) {
        Stand(animator, model_->nodes, pose, hold);
    }
    for (const std::size_t index : pass.order) {
        const PoseStage& stage = model_->poseStages[index];
        if (stage.enabled && !IsPhysicsStage(stage.kind)) {
            constrainHeld(animator, mix, pose, stage, pass, now);
        }
    }
}

void StageRunner::constrainHeld(const Animator& animator, const Mix& mix, Pose& pose, const PoseStage& stage,
                                LinkPass& pass, std::span<const StageHold> held) const {
    if (held.empty()) {
        constrainOne(animator, mix, pose, stage, pass);
        return;
    }
    const NodeTree& tree = model_->nodes;
    const auto holds = [&](u32 node) {
        return std::any_of(held.begin(), held.end(), [&](const StageHold& hold) { return hold.node == node; });
    };
    // A node it drives is held: what holds it has the stage's say. A chain
    // the simulation took a joint of is its own, and its other joints ride
    // on their keys: solved around the held one, they kept a turn the solve
    // gave for a pose that is not there.
    if (std::any_of(stage.driven.begin(), stage.driven.end(),
                    [&](u32 node) { return ValidNode(tree, node) && holds(node); })) {
        return;
    }
    constrainOne(animator, mix, pose, stage, pass);
    // What it moved or carried of the held nodes, back where they are held.
    for (const StageHold& hold : held) {
        u32 climbed = 0;
        for (u32 up = hold.node; up < tree.size() && climbed <= tree.size(); up = tree.nodes[up].parent, ++climbed) {
            if (std::find(stage.driven.begin(), stage.driven.end(), up) != stage.driven.end()) {
                Stand(animator, tree, pose, hold);
                break;
            }
        }
    }
}

void StageRunner::reset(const StageHooks* hooks) {
    state_ = State{};
    snapshots_.clear();
    started_ = false;
    steps_ = 0;
    if (hooks != nullptr && hooks->reset && model_ != nullptr) {
        for (const PoseStage& stage : model_->poseStages) {
            hooks->reset(modelIndex_, stage);
        }
    }
}

SimulatedStages::SimulatedStages(const Document& document, u32 model, SimulatedSteps& steps)
    : stages_(document, model), steps_(steps) {
    if (model >= document.models.size()) {
        return;
    }
    model_ = &document.models[model];
    const NodeTree& tree = model_->nodes;
    for (const PoseStage& stage : model_->poseStages) {
        if (!stage.enabled || IsPhysicsStage(stage.kind) || IsGameStage(stage.kind)) {
            continue;
        }
        // An IK's twist bones too: it turns them with the chain.
        for (const u32 node : IsIkStage(stage.kind) ? IkWrittenNodes(tree, stage) : stage.driven) {
            if (ValidNode(tree, node) && std::find(driven_.begin(), driven_.end(), node) == driven_.end()) {
                driven_.push_back(node);
            }
        }
    }
    std::stable_sort(driven_.begin(), driven_.end(),
                     [&](u32 a, u32 b) { return DepthOf(tree, a) < DepthOf(tree, b); });
    for (u32 n = 0; n < tree.size(); ++n) {
        if (tree.nodes[n].kind == NodeKind::ForceField) {
            fields_.push_back(n);
        }
    }
    // A Link reads back to its clip's start at most.
    for (const Clip& clip : document.clips) {
        if (clip.model == model) {
            keep_ = std::max(keep_, clip.duration);
        }
    }
    keep_ += 1.0f;
}

StageHolds SimulatedStages::holds(f32 seconds, std::span<const StageHold> now) const {
    StageHolds out;
    out.now = now;
    out.earlier = [this, seconds, now](f32 ago) -> std::span<const StageHold> {
        // Nearer this step than the last one kept: this step's.
        const f32 at = seconds - ago;
        if (steps_.times.empty() || at >= (steps_.times.back() + seconds) * 0.5f) {
            return now;
        }
        auto found = std::lower_bound(steps_.times.begin(), steps_.times.end(), at);
        if (found == steps_.times.end() || (found != steps_.times.begin() && at - *(found - 1) < *found - at)) {
            --found;
        }
        return steps_.held[static_cast<std::size_t>(found - steps_.times.begin())];
    };
    return out;
}

void SimulatedStages::before(const Animator& animator, const Mix& mix, f32 seconds, Pose& pose,
                             std::span<const u8> simulated) {
    steps_.led = false;
    if (empty()) {
        return;
    }
    steps_.tracks = pose;
    stages_.constrain(animator, mix, pose);
    // What the last step wrote and the coming one still moves.
    std::vector<StageHold> lag;
    if (!steps_.held.empty()) {
        for (const StageHold& hold : steps_.held.back()) {
            if (hold.node < simulated.size() && simulated[hold.node] != 0) {
                lag.push_back(hold);
            }
        }
    }
    if (lag.empty()) {
        return;
    }
    steps_.read = steps_.tracks;
    stages_.constrain(animator, mix, steps_.read, holds(seconds, lag));
    // The pose stays the animation's but for the constrained nodes, which
    // stand where the simulation puts what they read; one it moves itself is
    // its own.
    const NodeTree& tree = model_->nodes;
    std::vector<Matrix44f> fields;
    for (const u32 node : fields_) {
        fields.push_back(pose.frame[node]);
    }
    for (const u32 node : driven_) {
        const bool own = std::any_of(lag.begin(), lag.end(), [&](const StageHold& hold) { return hold.node == node; });
        if (!own) {
            Stand(animator, tree, pose, StageHold{node, steps_.read.frame[node]});
        }
    }
    for (std::size_t f = 0; f < fields_.size(); ++f) {
        pose.frame[fields_[f]] = fields[f];
    }
    steps_.led = true;
}

void SimulatedStages::after(const Animator& animator, const Mix& mix, f32 seconds, Pose& pose,
                            std::span<const u8> written) {
    if (empty()) {
        return;
    }
    std::vector<StageHold> held;
    for (u32 node = 0; node < written.size() && node < pose.frame.size(); ++node) {
        if (written[node] != 0) {
            held.push_back(StageHold{node, pose.frame[node]});
        }
    }
    // Nothing simulated and nothing led: the pose is the animation's already.
    if (!held.empty() || steps_.led) {
        steps_.read = steps_.tracks;
        for (const StageHold& hold : held) {
            steps_.read.local[hold.node].translation = pose.local[hold.node].translation;
            steps_.read.local[hold.node].rotation = pose.local[hold.node].rotation;
        }
        animator.compose(steps_.read);
        stages_.constrain(animator, mix, steps_.read, holds(seconds, held));
        for (const u32 node : fields_) {
            steps_.read.frame[node] = pose.frame[node];
        }
        std::swap(pose, steps_.read);
    }
    // Kept for as long as a Link can read back.
    if (steps_.times.size() > 64 && steps_.times[steps_.times.size() / 2] < seconds - keep_) {
        const auto half = static_cast<std::ptrdiff_t>(steps_.times.size() / 2);
        steps_.times.erase(steps_.times.begin(), steps_.times.begin() + half);
        steps_.held.erase(steps_.held.begin(), steps_.held.begin() + half);
    }
    steps_.times.push_back(seconds);
    steps_.held.push_back(std::move(held));
    steps_.led = false;
}

namespace {

/// The node channels a stage of @p kind writes: rotations for orientation,
/// look-at and IK; translation for position and spring; all three for a link
/// and a host's physics.
std::vector<Channel> WrittenBy(StageKind kind) {
    switch (kind) {
    case StageKind::Orientation:
    case StageKind::LookAt:
    case StageKind::LimbIk:
    case StageKind::ChainIk:
    case StageKind::NChainIk:
    case StageKind::AimIk:
    case StageKind::SplineIk:
    case StageKind::RopeIk:
        return {Channel::Rotation};
    case StageKind::Position:
    case StageKind::Spring:
        return {Channel::Translation};
    default:
        return {Channel::Translation, Channel::Rotation, Channel::Scale};
    }
}

/// The node channels @p stage writes: an IK stage's chain and riders
/// (`IkWrittenNodes`), any other stage's driven nodes. A chain that stretches
/// moves each of those under its top too.
std::vector<std::pair<u32, Channel>> WritesOf(const NodeTree& tree, const PoseStage& stage) {
    std::vector<std::pair<u32, Channel>> out;
    const std::vector<u32> nodes = IsIkStage(stage.kind) ? IkWrittenNodes(tree, stage) : stage.driven;
    const bool grows = StretchesBones(stage);
    for (const u32 node : nodes) {
        for (const Channel channel : WrittenBy(stage.kind)) {
            out.emplace_back(node, channel);
        }
        if (grows && node != stage.driven.front()) {
            out.emplace_back(node, Channel::Translation);
        }
    }
    return out;
}

/// Whether @p stage's weight is 0 from end to end of @p clip: it plays
/// nothing there, so the clip's own keys stand (EDIT_MODE_LIMB_IK_DESIGN.md
/// §3.1). Every key and tangent 0, or none and the stage's `restWeight` 0. A
/// physics stage carries state from clip to clip and is never left out.
bool OffThroughout(const Model& model, const PoseStage& stage, const Clip& clip) {
    if (IsSteppedStage(stage)) {
        return false;
    }
    const AnimChannel* channel = StageWeightChannel(model, stage);
    bool keyed = false;
    if (channel != nullptr) {
        for (const SubTrackContainer& container : clip.containers) {
            for (const SubTrack& track : container.subTracks) {
                if (track.channel != channel->id || track.times.empty()) {
                    continue;
                }
                keyed = true;
                for (std::size_t at = 0; at + sizeof(f32) <= track.values.size(); at += sizeof(f32)) {
                    f32 value = 0.0f;
                    std::memcpy(&value, track.values.data() + at, sizeof(f32));
                    if (value > 0.0f) {
                        return false;
                    }
                }
            }
        }
    }
    return keyed || stage.restWeight <= 0.0f;
}

/// @p model's channel for @p node's @p channel, declared when it has none.
u32 NodeChannel(Model& model, u32 node, Channel channel) {
    for (const AnimChannel& entry : model.animChannels.channels) {
        if (entry.target.kind == TrackTarget::Kind::Node && entry.target.node == node &&
            entry.target.channel == channel && entry.target.sub == 0) {
            return entry.id;
        }
    }
    AnimChannel made;
    made.id = model.animChannels.nextFreeId();
    made.target.kind = TrackTarget::Kind::Node;
    made.target.node = node;
    made.target.channel = channel;
    made.valueType = channel == Channel::Rotation ? geom::AttrType::Quat : geom::AttrType::F32x3;
    return model.animChannels.add(made);
}

template <class T>
void Append(std::vector<u8>& bytes, const T& value) {
    const u8* at = reinterpret_cast<const u8*>(&value);
    bytes.insert(bytes.end(), at, at + sizeof(T));
}

/// Whether @p target runs @p stage itself: the rig or cloth it names goes out
/// as records, and the bake leaves it to the game (WEM_PHYSICS_DESIGN.md §7).
bool RunsNatively(const Model& model, const PoseStage& stage, ProfileId target) {
    if (IsGameStage(stage.kind)) {
        return (Profile(target).nativeStages & (1u << static_cast<u32>(stage.kind))) != 0;
    }
    const PhysicsCaps& caps = Profile(target).physics;
    if (stage.kind == StageKind::Ragdoll) {
        return stage.rig != 0 && caps.shapeKinds != 0 && model.physics.rig(stage.rig) != nullptr;
    }
    return stage.kind == StageKind::Cloth && stage.cloth != 0 && caps.cloth &&
           model.physics.cloth(stage.cloth) != nullptr;
}

/// A natively run stage's weight as the switches the game reads: each rig
/// body's `PhysicsDynamic`, or the cloth's `ClothActive`, on wherever the
/// weight is over a half at the bake's rate. They replace the records' own.
void WeightToSwitches(Document& document, u32 m, const PoseStage& stage) {
    Model& model = document.models[m];
    const bool ragdoll = stage.kind == StageKind::Ragdoll;
    const Channel channel = ragdoll ? Channel::PhysicsDynamic : Channel::ClothActive;
    // No weight key means a weight of 1: on.
    std::vector<u32> switches;
    for (const u32 record : ragdoll ? model.physics.rig(stage.rig)->bodies : std::vector<u32>{stage.cloth}) {
        if (PhysicsBody* body = ragdoll ? model.physics.body(record) : nullptr) {
            body->simulates = true;
        } else if (Cloth* cloth = ragdoll ? nullptr : model.physics.cloth(record)) {
            cloth->active = true;
        } else {
            continue;
        }
        switches.push_back(PhysicsSwitchChannel(model, record, channel));
    }
    const AnimChannel* weight = StageWeightChannel(model, stage);
    const u32 weightId = weight != nullptr ? weight->id : 0;
    const f32 one = 1.0f;
    for (Clip& clip : document.clips) {
        if (clip.model != m || clip.containers.empty()) {
            continue;
        }
        for (SubTrackContainer& container : clip.containers) {
            std::erase_if(container.subTracks, [&](const SubTrack& track) {
                return std::find(switches.begin(), switches.end(), track.channel) != switches.end();
            });
        }
        const SubTrack* keyed = weight != nullptr ? FindSubTrack(clip, weightId) : nullptr;
        if (keyed == nullptr || keyed->times.empty()) {
            continue;
        }
        const u32 count = std::max<u32>(1, static_cast<u32>(std::ceil(clip.duration * kBakeRate)));
        std::vector<i32> timesMs;
        for (u32 k = 0; k <= count; ++k) {
            timesMs.push_back(static_cast<i32>(Milliseconds(std::min(static_cast<f32>(k) / kBakeRate, clip.duration))));
        }
        const std::vector<u8> sampled = SampleSubTrackBatch(
            clip, *keyed, geom::AttrType::F32, timesMs,
            std::span<const u8>(reinterpret_cast<const u8*>(&one), sizeof(one)));
        SubTrack track;
        track.interp = Interpolation::Step;
        for (u32 k = 0; k < timesMs.size() && (k + 1) * sizeof(f32) <= sampled.size(); ++k) {
            f32 w = 1.0f;
            std::memcpy(&w, sampled.data() + k * sizeof(f32), sizeof(f32));
            const f32 on = w > 0.5f ? 1.0f : 0.0f;
            f32 last = -1.0f;
            if (!track.values.empty()) {
                std::memcpy(&last, track.values.data() + track.values.size() - sizeof(f32), sizeof(f32));
            }
            if (on != last) {
                track.times.push_back(static_cast<f32>(timesMs[k]) / 1000.0f);
                Append(track.values, on);
            }
        }
        for (const u32 id : switches) {
            track.channel = id;
            clip.containers.front().subTracks.push_back(track);
        }
    }
}

/// Every stage and its own channels gone from @p model, with their sub-tracks
/// from every clip -- but a game stage @p target runs itself, which stays for
/// the export to write as its records (EDIT_MODE_SC2_PROFILE_PLAN.md P1). Its
/// weight goes: nothing in the game keys it.
void RemoveStages(Document& document, u32 model, ProfileId target) {
    Model& owner = document.models[model];
    std::set<u32> weights;
    for (const AnimChannel& channel : owner.animChannels.channels) {
        if (IsStageChannel(channel.target)) {
            weights.insert(channel.id);
        }
    }
    const auto kept = [&](const PoseStage& stage) {
        return IsGameStage(stage.kind) && RunsNatively(owner, stage, target);
    };
    std::erase_if(owner.animChannels.channels,
                  [&](const AnimChannel& channel) { return weights.count(channel.id) != 0; });
    for (Clip& clip : document.clips) {
        if (clip.model != model) {
            continue;
        }
        for (SubTrackContainer& container : clip.containers) {
            std::erase_if(container.subTracks,
                          [&](const SubTrack& track) { return weights.count(track.channel) != 0; });
        }
    }
    std::erase_if(owner.poseStages, [&](const PoseStage& stage) { return !kept(stage); });
}

/// What of a bake is written at one set of times. Under StarCraft II, where
/// every stage to bake is IK, each chain is, at the times its joints, their
/// lines and its goal are keyed rather than at `kBakeRate`: a limb rebuilt from
/// a 3ds Max export goes out about as densely as it moves
/// (EDIT_MODE_SC2_RIG_REBUILD_PLAN.md Q9).
struct BakeGroup {
    std::vector<std::pair<u32, Channel>> written;
    std::vector<u8> line; ///< The nodes whose keys give the times; empty: `kBakeRate`.
};

/// One node channel of a clip as the stages leave it, for whoever declares its
/// channel and writes it.
struct BakedTrack {
    u32 node = kInvalidNode;
    Channel channel = Channel::Rotation;
    SubTrack track;
};

/// The poses of a clip under its stages, each moment solved once whichever
/// chain asks: every chain is in every pose, and a bake that ran the clip again
/// for each grew with the square of their number.
class StagedPoses {
public:
    StagedPoses(const Document& source, u32 model, u32 clip, const Animator::Rests& rests, const StageHooks* hooks)
        : clip_(source.clips[clip]), index_(clip), animator_(source, model, rests), runner_(source, model),
          hooks_(hooks) {
        // Each clip starts from rest, whatever the host kept from the last.
        runner_.reset(hooks_);
        const std::size_t one = source.models[model].nodes.size() * (sizeof(Transform) + sizeof(Matrix44f));
        room_ = std::max<std::size_t>(64, kKeptBytes / std::max<std::size_t>(one, 1));
    }

    const Animator& animator() const {
        return animator_;
    }

    std::shared_ptr<const Pose> at(f32 seconds) {
        if (const auto found = kept_.find(seconds); found != kept_.end()) {
            return found->second;
        }
        Mix mix;
        // The last key is the clip's end: a loop read by StarCraft II's rule
        // wraps its duration to 0, and the span before it would slide to the
        // first pose.
        mix.plays.push_back(Play{index_, seconds, 1.0f, clip_.looping && seconds < clip_.duration});
        mix.worldSeconds = seconds;
        const auto pose = std::make_shared<Pose>();
        animator_.evaluate(mix, *pose);
        runner_.run(animator_, mix, *pose, seconds, clip_.looping ? clip_.duration : 0.0f, hooks_);
        // Read by nothing here, and the most of what a pose weighs.
        pose->channelValues = {};
        pose->skinning = {};
        if (kept_.size() >= room_) {
            kept_.clear();
        }
        kept_.emplace(seconds, pose);
        return pose;
    }

private:
    static constexpr std::size_t kKeptBytes = std::size_t{16} << 20;

    const Clip& clip_;
    u32 index_ = 0;
    Animator animator_;
    StageRunner runner_;
    const StageHooks* hooks_ = nullptr;
    std::map<f32, std::shared_ptr<const Pose>> kept_;
    std::size_t room_ = 0;
};

/// What a clip's bake keeps of its poses: the written nodes' transforms at
/// each time.
struct BakedSamples {
    std::vector<f32> times;
    std::vector<Transform> locals; ///< Per time, one for each written channel.
};

/// The times of @p clip the nodes on @p line are keyed at, and its two ends.
std::vector<f32> KeyedTimes(const Model& model, const Clip& clip, const std::vector<u8>& line) {
    std::set<f32> keyed{0.0f, clip.duration};
    for (const SubTrackContainer& container : clip.containers) {
        for (const SubTrack& track : container.subTracks) {
            const AnimChannel* channel = model.animChannels.find(track.channel);
            if (channel == nullptr || channel->target.kind != TrackTarget::Kind::Node ||
                channel->target.node >= line.size() || !line[channel->target.node]) {
                continue;
            }
            for (const f32 t : track.times) {
                if (t > 0.0f && t < clip.duration) {
                    keyed.insert(t);
                }
            }
        }
    }
    return {keyed.begin(), keyed.end()};
}

/// A limb's bake at the times its line is keyed, and between them.
///
/// A limb stage is a turn, not a line: where the key times leave a span the
/// keys would play otherwise than the stage does, its middle is kept, and each
/// half looked at again, down to the millisecond the game reads: a leg that
/// comes straight and bends again does both inside a frame. Limb stages hold no
/// state, so a sample taken late reads as one taken in order.
class LimbSamples {
public:
    LimbSamples(const Model& model, const BakeGroup& group, StagedPoses& poses)
        : group_(group), poses_(poses), reach_(kSplitShare * ModelHeight(model)), probe_(0.1f * ModelHeight(model)) {}

    BakedSamples take(const std::vector<f32>& grid, const std::function<bool()>& stopped) {
        std::shared_ptr<const Pose> from = poses_.at(grid.front());
        add(grid.front(), *from);
        for (std::size_t k = 1; k < grid.size() && !stopped(); ++k) {
            const std::shared_ptr<const Pose> to = poses_.at(grid[k]);
            refine(grid[k - 1], *from, grid[k], *to);
            add(grid[k], *to);
            from = to;
        }
        return std::move(out_);
    }

private:
    void add(f32 seconds, const Pose& pose) {
        out_.times.push_back(seconds);
        for (const auto& [node, channel] : group_.written) {
            out_.locals.push_back(node < pose.local.size() ? pose.local[node] : Transform{});
        }
    }

    f32 apart(const Matrix44f& x, const Matrix44f& y) const {
        f32 worst = (Origin(x) - Origin(y)).length();
        for (int row = 0; row < 3; ++row) {
            const Vector3f ax{x.data[row][0], x.data[row][1], x.data[row][2]};
            const Vector3f ay{y.data[row][0], y.data[row][1], y.data[row][2]};
            worst = std::max(worst, (Origin(x) + Normalized(ax) * probe_ - Origin(y) - Normalized(ay) * probe_).length());
        }
        return worst;
    }

    /// Whether what the written tracks play @p at of the way from @p from to
    /// @p to, everything else as @p mid has it, parts from @p mid.
    bool parts(const Pose& from, const Pose& to, const Pose& mid, f32 at) const {
        Pose played = mid;
        for (const auto& [node, channel] : group_.written) {
            if (node >= played.local.size()) {
                continue;
            }
            const Transform between = Blend(from.local[node], to.local[node], at);
            if (channel == Channel::Rotation) {
                played.local[node].rotation = between.rotation;
            } else if (channel == Channel::Translation) {
                played.local[node].translation = between.translation;
            } else if (channel == Channel::Scale) {
                played.local[node].scale = between.scale;
            }
        }
        poses_.animator().compose(played);
        for (const auto& [node, channel] : group_.written) {
            if (node < played.frame.size() && apart(played.frame[node], mid.frame[node]) > reach_) {
                return true;
            }
        }
        // And everything they carry: a toe at the end of a foot moves further
        // than the foot's own frame shows.
        for (std::size_t n = 0; n < played.frame.size() && n < mid.frame.size(); ++n) {
            if ((Origin(played.frame[n]) - Origin(mid.frame[n])).length() > reach_) {
                return true;
            }
        }
        return false;
    }

    void refine(f32 t0, const Pose& p0, f32 t1, const Pose& p1) {
        // On a whole millisecond, the clock a pose is read by.
        const f32 half = std::round(500.0f * (t0 + t1)) * 1e-3f;
        if (half - t0 < kFinestSplit || t1 - half < kFinestSplit) {
            return;
        }
        const std::shared_ptr<const Pose> mid = poses_.at(half);
        if (!parts(p0, p1, *mid, (half - t0) / (t1 - t0))) {
            return;
        }
        refine(t0, p0, half, *mid);
        add(half, *mid);
        refine(half, *mid, t1, p1);
    }

    const BakeGroup& group_;
    StagedPoses& poses_;
    f32 reach_ = 0.0f;
    f32 probe_ = 0.0f;
    BakedSamples out_;
};

/// @p clip of @p source with @p model's stages run over it: the channels they
/// write there, sampled. Reads @p source alone, so clips go side by side.
/// Empty for a clip no stage plays in, and where @p stopped says to stop.
std::vector<BakedTrack> BakeClipStages(const Document& source, u32 m, u32 c, const std::vector<BakeGroup>& groups,
                                       const Animator::Rests& rests, const StageHooks* hooks,
                                       const std::function<bool()>& stopped) {
    const Model& model = source.models[m];
    const Clip& clip = source.clips[c];
    std::vector<BakedTrack> out;
    // What a stage on somewhere in this clip writes. A stage whose weight is 0
    // from end to end plays nothing here, and the clip's own keys stand.
    std::set<std::pair<u32, Channel>> live;
    bool physical = false;
    for (const PoseStage& stage : model.poseStages) {
        physical = physical || (stage.enabled && IsSteppedStage(stage));
        if (stage.enabled && !IsGameStage(stage.kind) && !OffThroughout(model, stage, clip)) {
            for (const auto& entry : WritesOf(model.nodes, stage)) {
                live.insert(entry);
            }
        }
    }
    if (live.empty()) {
        return out;
    }
    StagedPoses poses(source, m, c, rests, hooks);
    for (const BakeGroup& group : groups) {
        if (std::none_of(group.written.begin(), group.written.end(),
                         [&](const auto& entry) { return live.contains(entry); })) {
            continue;
        }
        BakedSamples samples;
        const std::size_t width = group.written.size();
        if (!group.line.empty()) {
            samples = LimbSamples(model, group, poses).take(KeyedTimes(model, clip, group.line), stopped);
        } else {
            const u32 count = std::max<u32>(1, static_cast<u32>(std::ceil(clip.duration * kBakeRate)));
            for (u32 k = 0; k <= count && !stopped(); ++k) {
                const f32 at = std::min(static_cast<f32>(k) / kBakeRate, clip.duration);
                const std::shared_ptr<const Pose> pose = poses.at(at);
                samples.times.push_back(at);
                for (const auto& [node, channel] : group.written) {
                    samples.locals.push_back(node < pose->local.size() ? pose->local[node] : Transform{});
                }
            }
        }
        // A physics loop's seam, blended over its last tenth of a second back
        // into the first frame.
        if (physical && clip.looping && clip.duration > 0.0f) {
            for (std::size_t k = 0; k < samples.times.size(); ++k) {
                const f32 into = samples.times[k] - (clip.duration - kSeamSeconds);
                if (into <= 0.0f) {
                    continue;
                }
                const f32 w = std::min(into / kSeamSeconds, 1.0f);
                for (std::size_t n = 0; n < width; ++n) {
                    Transform& local = samples.locals[k * width + n];
                    local = Blend(local, samples.locals[n], w);
                }
            }
        }
        for (std::size_t n = 0; n < width; ++n) {
            const auto& [node, channel] = group.written[n];
            if (node >= model.nodes.size() || !live.contains({node, channel})) {
                continue;
            }
            BakedTrack& baked = out.emplace_back();
            baked.node = node;
            baked.channel = channel;
            SubTrack& track = baked.track;
            track.interp = channel == Channel::Rotation ? Interpolation::Slerp : Interpolation::Linear;
            // Every key in the hemisphere of the one before: a clip read by
            // StarCraft II's rule lerps a rotation's components raw, and a sign
            // the stage's solve flipped between two keys would turn the limb
            // through nothing.
            Quaternion last{0, 0, 0, 1};
            for (std::size_t k = 0; k < samples.times.size(); ++k) {
                track.times.push_back(samples.times[k]);
                const Transform& local = samples.locals[k * width + n];
                if (channel == Channel::Rotation) {
                    Quaternion q = local.rotation;
                    if (k > 0 && q.dot(last) < 0.0f) {
                        q = Quaternion{-q.x, -q.y, -q.z, -q.w};
                    }
                    last = q;
                    Append(track.values, q);
                } else if (channel == Channel::Translation) {
                    Append(track.values, local.translation);
                } else {
                    Append(track.values, local.scale);
                }
            }
        }
    }
    return out;
}

/// @p baked onto @p clip of @p owner. The stage's output is what plays, over
/// every layer: in the one StarCraft II's blend spends its weight on first, the
/// highest priority, so no opaque layer under it plays the channel's rest
/// instead. Anything else is one layer by now.
void WriteBaked(Model& owner, Clip& clip, std::vector<BakedTrack> baked) {
    for (BakedTrack& each : baked) {
        const u32 id = NodeChannel(owner, each.node, each.channel);
        each.track.channel = id;
        std::size_t top = 0;
        for (std::size_t l = 0; l < clip.containers.size(); ++l) {
            std::erase_if(clip.containers[l].subTracks, [&](const SubTrack& t) { return t.channel == id; });
            if (clip.containers[l].priority > clip.containers[top].priority) {
                top = l;
            }
        }
        clip.containers[top].subTracks.push_back(std::move(each.track));
    }
}

} // namespace

u32 BakeStageKeys(Document& document, ProfileId target, const StageHooks* hooks, Diagnostics& diagnostics,
                  const StageBakeWatch* watch) {
    u32 rewritten = 0;
    // StarCraft II plays every layer itself (§4): its clips go out as
    // authored. Anything else has one layer, flattened first so the stages
    // below write over the whole pose.
    if (GameOf(target) != Game::StarCraft) {
        rewritten += FlattenContainers(document, diagnostics);
    }
    for (u32 m = 0; m < document.models.size(); ++m) {
        if (document.models[m].poseStages.empty()) {
            continue;
        }
        // A game's own stage goes out as its records for the game that runs
        // it, and is dropped for any other: nothing else runs it, and it is
        // the game's behaviour, not an animation to bake.
        for (PoseStage& stage : document.models[m].poseStages) {
            if (!IsGameStage(stage.kind)) {
                continue;
            }
            const ElementRef where(ElementKind::Node, stage.driven.empty() ? kInvalidNode : stage.driven.front());
            if (!RunsNatively(document.models[m], stage, target)) {
                diagnostics.info(DiagCode::AnimStageNotBaked,
                                 "stage '" + stage.name + "' is StarCraft II's own; " + Profile(target).displayName +
                                     " does not run it, so it is left out",
                                 where);
                stage.enabled = false;
                continue;
            }
            const AnimChannel* weight = StageWeightChannel(document.models[m], stage);
            bool keyed = false;
            for (const Clip& clip : document.clips) {
                keyed = keyed || (weight != nullptr && clip.model == m && FindSubTrack(clip, weight->id) != nullptr);
            }
            if (keyed) {
                diagnostics.warn(DiagCode::AnimStageNotBaked,
                                 "stage '" + stage.name + "' has a keyed weight, which the game has no switch for",
                                 where);
            }
        }
        // A rig or cloth the target runs itself goes out as its records and
        // their switches, not as keys.
        for (PoseStage& stage : document.models[m].poseStages) {
            if (stage.enabled && !IsGameStage(stage.kind) && RunsNatively(document.models[m], stage, target)) {
                const ElementRef where(ElementKind::Node, stage.driven.empty() ? kInvalidNode : stage.driven.front());
                // A game with no switches runs what it builds from creation.
                if (Profile(target).physics.switches) {
                    WeightToSwitches(document, m, stage);
                    diagnostics.info(DiagCode::AnimStageBaked, "stage '" + stage.name + "' left to the game's physics",
                                     where);
                } else {
                    diagnostics.info(DiagCode::AnimStageBaked,
                                     "stage '" + stage.name +
                                         "' left to the game's physics, which runs from creation; its weight is not kept",
                                     where);
                }
                stage.enabled = false;
            }
        }
        // What can be baked here: every enabled stage but a host's physics
        // with no host to run it.
        const auto hosted = [&](StageKind kind) {
            return hooks != nullptr && static_cast<bool>(hooks->step) && (!hooks->steps || hooks->steps(kind));
        };
        for (PoseStage& stage : document.models[m].poseStages) {
            if (stage.enabled && (stage.kind == StageKind::Ragdoll || stage.kind == StageKind::Cloth) &&
                !hosted(stage.kind)) {
                diagnostics.error(DiagCode::AnimStageNotBaked,
                                  "stage '" + stage.name + "' needs the host's physics, which this export does not have",
                                  ElementRef(ElementKind::Node, stage.driven.empty() ? kInvalidNode : stage.driven.front()));
                stage.enabled = false;
            }
        }
        const Model& model = document.models[m];
        // A limb's twist bones turn with it where their record shares the
        // hand's turn (K5), so they are written with it.
        std::set<std::pair<u32, Channel>> written;
        for (const PoseStage& stage : model.poseStages) {
            if (!stage.enabled || IsGameStage(stage.kind)) {
                continue;
            }
            for (const auto& entry : WritesOf(model.nodes, stage)) {
                written.insert(entry);
            }
        }
        std::vector<BakeGroup> groups;
        if (GameOf(target) == Game::StarCraft &&
            std::all_of(model.poseStages.begin(), model.poseStages.end(), [](const PoseStage& s) {
                return !s.enabled || IsGameStage(s.kind) || IsIkStage(s.kind);
            })) {
            std::set<std::pair<u32, Channel>> placed;
            for (const PoseStage& stage : model.poseStages) {
                if (!stage.enabled || !IsIkStage(stage.kind)) {
                    continue;
                }
                BakeGroup group;
                group.line.assign(model.nodes.size(), 0);
                std::vector<u32> from = stage.driven;
                from.insert(from.end(), stage.targets.begin(), stage.targets.end());
                for (u32 node : from) {
                    for (u32 steps = 0; node < model.nodes.size() && steps <= model.nodes.size(); ++steps) {
                        group.line[node] = 1;
                        const u32 parent = model.nodes.nodes[node].parent;
                        if (parent == node) {
                            break;
                        }
                        node = parent;
                    }
                }
                std::set<u32> own(stage.driven.begin(), stage.driven.end());
                for (const u32 rider : IkRiders(model.nodes, stage)) {
                    own.insert(rider);
                }
                for (const auto& entry : written) {
                    if (own.contains(entry.first) && placed.insert(entry).second) {
                        group.written.push_back(entry);
                    }
                }
                if (!group.written.empty()) {
                    groups.push_back(std::move(group));
                }
            }
        } else if (!written.empty()) {
            groups.push_back(BakeGroup{std::vector<std::pair<u32, Channel>>(written.begin(), written.end()), {}});
        }
        if (!groups.empty()) {
            // Sampled on the document as it stands, then written.
            const Document source = document;
            std::vector<u32> clips;
            for (u32 c = 0; c < source.clips.size(); ++c) {
                const Clip& clip = source.clips[c];
                if (clip.model == m && !IsGlobalLoop(clip) && !clip.containers.empty()) {
                    clips.push_back(c);
                }
            }
            // The host steps one clip's bodies at a time; without them the
            // clips go side by side, and the hooks have nothing to do.
            const bool host = std::any_of(model.poseStages.begin(), model.poseStages.end(), [](const PoseStage& s) {
                return s.enabled && (s.kind == StageKind::Ragdoll || s.kind == StageKind::Cloth);
            });
            const Animator::Rests rests = Animator(source, m).resolveRests();
            const std::function<bool()> stopped = [&] {
                return watch != nullptr && watch->cancelled && watch->cancelled();
            };
            std::vector<std::vector<BakedTrack>> baked(clips.size());
            std::mutex telling;
            u32 done = 0;
            keys::Parallel(clips.size(), host ? 1 : 0, [&](std::size_t i) {
                if (stopped()) {
                    return;
                }
                baked[i] = BakeClipStages(source, m, clips[i], groups, rests, host ? hooks : nullptr, stopped);
                if (watch != nullptr && watch->progress) {
                    const std::lock_guard<std::mutex> lock(telling);
                    watch->progress(++done, static_cast<u32>(clips.size()));
                }
            });
            // In the clips' order: the channels are declared as they come.
            for (std::size_t i = 0; i < clips.size(); ++i) {
                if (!baked[i].empty()) {
                    WriteBaked(document.models[m], document.clips[clips[i]], std::move(baked[i]));
                    ++rewritten;
                }
            }
        }
        for (const PoseStage& stage : document.models[m].poseStages) {
            if (stage.enabled && !IsGameStage(stage.kind)) {
                diagnostics.info(DiagCode::AnimStageBaked, "stage '" + stage.name + "' baked into keys",
                                 ElementRef(ElementKind::Node, stage.driven.empty() ? kInvalidNode : stage.driven.front()));
            }
        }
        RemoveStages(document, m, target);
    }
    return rewritten;
}

} // namespace wem
} // namespace models
} // namespace whiteout
