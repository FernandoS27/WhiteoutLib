// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/rigging/ik_joints.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <span>

#include "whiteout/models/wem/anim/animator.h"
#include "whiteout/models/wem/anim/key_exact.h"
#include "whiteout/models/wem/anim/track_read.h"

namespace whiteout {
namespace models {
namespace wem {

namespace {

constexpr f32 kDegrees = 57.2957795f;
/// The chain test's bars (EDIT_MODE_SC2_RIG_REBUILD_PLAN.md §1.3), as shares
/// of the model's height.
constexpr f32 kLimbTravel = 0.05f;
constexpr f32 kPivotAtJoint = 0.02f;
constexpr f32 kJointOffHost = 0.03f;
constexpr f32 kConnector = 0.02f;

Vector3f OriginOf(const Matrix44f& m) {
    return Vector3f{m.data[3][0], m.data[3][1], m.data[3][2]};
}

Vector3f AxisOf(const Matrix44f& m, int row) {
    return Vector3f{m.data[row][0], m.data[row][1], m.data[row][2]};
}

bool IsJoint(const Node& node) {
    return node.kind == NodeKind::Bone || node.kind == NodeKind::Helper;
}

Vector3f RestPoint(const NodeTree& tree, u32 node) {
    return tree.rig == RigConvention::PivotRelative ? tree.nodes[node].pivot : tree.worldBind(node).translation;
}

/// The model's clips read at their own key times: each moment's frames, and
/// the inverses of the joints'.
struct Moments {
    std::vector<u32> clip;
    std::vector<std::vector<Matrix44f>> frames;
    std::vector<std::vector<Matrix44f>> inverses;
    std::vector<std::vector<std::size_t>> ofClip; ///< By document clip.
};

Moments ReadMoments(const Document& document, u32 model, std::span<const u32> clips, std::span<const u8> joint,
                    u32 maxMoments) {
    const Model& owner = document.models[model];
    const u32 n = static_cast<u32>(owner.nodes.size());
    std::vector<std::vector<f32>> times;
    std::size_t total = 0;
    for (const u32 c : clips) {
        const Clip& clip = document.clips[c];
        std::vector<f32> at;
        for (const SubTrackContainer& container : clip.containers)
            for (const SubTrack& track : container.subTracks) {
                const AnimChannel* channel = owner.animChannels.find(track.channel);
                if (!channel || channel->target.kind != TrackTarget::Kind::Node || channel->target.node >= n ||
                    !joint[channel->target.node] ||
                    static_cast<u8>(channel->target.channel) > static_cast<u8>(Channel::Scale))
                    continue;
                for (const f32 t : track.times)
                    if (t >= 0.0f && t <= clip.duration)
                        at.push_back(std::round(t * 1000.0f) / 1000.0f);
            }
        std::sort(at.begin(), at.end());
        at.erase(std::unique(at.begin(), at.end()), at.end());
        if (at.empty())
            at = {0.0f, clip.duration * 0.5f};
        total += at.size();
        times.push_back(std::move(at));
    }
    Moments out;
    out.ofClip.resize(document.clips.size());
    const f64 keep = std::min(1.0, static_cast<f64>(maxMoments) / static_cast<f64>(std::max<std::size_t>(total, 1)));
    Animator animator(document, model);
    animator.keepTracksPrepared();
    Pose pose;
    for (std::size_t k = 0; k < clips.size(); ++k) {
        const std::vector<f32>& at = times[k];
        const std::size_t count = std::max<std::size_t>(2, static_cast<std::size_t>(static_cast<f64>(at.size()) * keep));
        for (std::size_t i = 0; i < count; ++i) {
            Mix mix;
            mix.globals = false;
            mix.plays.push_back(Play{clips[k], at[std::min(at.size() - 1, i * at.size() / count)], 1.0f, false});
            // The node transforms alone: all a skeleton needs, and a `.m3` keys many
            // more channels than its bones.
            animator.sample(mix, pose, true);
            animator.compose(pose);
            out.ofClip[clips[k]].push_back(out.clip.size());
            out.clip.push_back(clips[k]);
            std::vector<Matrix44f> inverse(n, Matrix44f::identity());
            for (u32 j = 0; j < n && j < pose.frame.size(); ++j)
                if (joint[j])
                    inverse[j] = Matrix44f::inverse(pose.frame[j]);
            out.frames.push_back(pose.frame);
            out.inverses.push_back(std::move(inverse));
        }
    }
    return out;
}

/// The one point fixed in @p host's frame and @p node's that keeps them closest
/// over @p at: each moment gives three rows of `A_h q_h - A_n q_n = o_n - o_h`,
/// solved by the 6x6 normal equations with a little ridge for two frames that
/// hardly turn apart. Returns their widest turn over @p at, in degrees.
f32 SolveJoint(const Moments& moments, u32 node, u32 host, std::span<const std::size_t> at, Vector3f& atHost,
               Vector3f& atNode) {
    f64 m[6][7] = {};
    f32 turn = 0.0f;
    f32 first[3][3] = {};
    for (std::size_t k = 0; k < at.size(); ++k) {
        const std::vector<Matrix44f>& frames = moments.frames[at[k]];
        const Vector3f b = OriginOf(frames[node]) - OriginOf(frames[host]);
        for (int r = 0; r < 3; ++r) {
            f64 row[6];
            for (int a = 0; a < 3; ++a) {
                row[a] = AxisOf(frames[host], a).data[r];
                row[3 + a] = -static_cast<f64>(AxisOf(frames[node], a).data[r]);
            }
            for (int i = 0; i < 6; ++i) {
                for (int j = 0; j < 6; ++j)
                    m[i][j] += row[i] * row[j];
                m[i][6] += row[i] * b.data[r];
            }
        }
        f32 c[3][3];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                c[i][j] = AxisOf(frames[node], i).normalized().dot(AxisOf(frames[host], j).normalized());
        if (k == 0)
            std::copy(&c[0][0], &c[0][0] + 9, &first[0][0]);
        f32 trace = 0.0f;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                trace += c[i][j] * first[i][j];
        turn = std::max(turn, std::acos(std::clamp((trace - 1.0f) * 0.5f, -1.0f, 1.0f)) * kDegrees);
    }
    f64 diagonal = 0.0;
    for (int i = 0; i < 6; ++i)
        diagonal += m[i][i];
    for (int i = 0; i < 6; ++i)
        m[i][i] += 1e-9 * diagonal + 1e-12;
    for (int c = 0; c < 6; ++c) {
        int pivot = c;
        for (int r = c + 1; r < 6; ++r)
            if (std::abs(m[r][c]) > std::abs(m[pivot][c]))
                pivot = r;
        for (int j = 0; j < 7; ++j)
            std::swap(m[c][j], m[pivot][j]);
        if (m[c][c] == 0.0)
            continue;
        for (int r = 0; r < 6; ++r) {
            if (r == c)
                continue;
            const f64 f = m[r][c] / m[c][c];
            for (int j = c; j < 7; ++j)
                m[r][j] -= f * m[c][j];
        }
    }
    for (int a = 0; a < 3; ++a) {
        atHost.data[a] = static_cast<f32>(m[a][a] != 0.0 ? m[a][6] / m[a][a] : 0.0);
        atNode.data[a] = static_cast<f32>(m[3 + a][3 + a] != 0.0 ? m[3 + a][6] / m[3 + a][3 + a] : 0.0);
    }
    return turn;
}

f32 Miss(const std::vector<Matrix44f>& frames, u32 node, u32 host, const Vector3f& atHost, const Vector3f& atNode) {
    return (transform_point(atHost, frames[host]) - transform_point(atNode, frames[node])).length();
}

/// How far @p node wanders from the one place in @p host's frame that keeps it
/// closest, in nine moments of ten.
f32 Wander(const Moments& moments, u32 node, u32 host) {
    const std::size_t count = moments.frames.size();
    Vector3f mean{0, 0, 0};
    for (std::size_t s = 0; s < count; ++s)
        mean = mean + transform_point(OriginOf(moments.frames[s][node]), moments.inverses[s][host]);
    mean = mean / static_cast<f32>(count);
    std::vector<f32> misses(count);
    for (std::size_t s = 0; s < count; ++s)
        misses[s] = (transform_point(mean, moments.frames[s][host]) - OriginOf(moments.frames[s][node])).length();
    const std::size_t at = count * 9 / 10;
    std::nth_element(misses.begin(), misses.begin() + at, misses.end());
    return misses[at];
}

/// The joint @p node shares with @p host: per clip a fit, the consensus the
/// fit nearest the median of them all, and the clips whose median miss there
/// is under @p hold.
IkJoint JointOf(const Moments& moments, std::span<const u32> clips, u32 node, u32 host, f32 hold, f32 fitTurn) {
    IkJoint out;
    out.node = node;
    out.host = host;
    std::vector<std::array<f32, 6>> fits;
    std::vector<f32> turns(clips.size(), 0.0f);
    for (std::size_t k = 0; k < clips.size(); ++k) {
        const std::vector<std::size_t>& at = moments.ofClip[clips[k]];
        if (at.size() < 3)
            continue;
        Vector3f h, n;
        turns[k] = SolveJoint(moments, node, host, at, h, n);
        if (turns[k] >= fitTurn)
            fits.push_back({h.x, h.y, h.z, n.x, n.y, n.z});
    }
    if (fits.empty())
        return out;
    std::array<f32, 6> middle{};
    for (int i = 0; i < 6; ++i) {
        std::vector<f32> values;
        values.reserve(fits.size());
        for (const auto& fit : fits)
            values.push_back(fit[i]);
        std::nth_element(values.begin(), values.begin() + values.size() / 2, values.end());
        middle[i] = values[values.size() / 2];
    }
    std::size_t nearest = 0;
    f32 closest = std::numeric_limits<f32>::max();
    for (std::size_t k = 0; k < fits.size(); ++k) {
        f32 d = 0.0f;
        for (int i = 0; i < 6; ++i)
            d += (fits[k][i] - middle[i]) * (fits[k][i] - middle[i]);
        if (d < closest)
            closest = d, nearest = k;
    }
    out.atHost = Vector3f{fits[nearest][0], fits[nearest][1], fits[nearest][2]};
    out.atNode = Vector3f{fits[nearest][3], fits[nearest][4], fits[nearest][5]};
    std::vector<f32> kept;
    std::size_t heldMoments = 0;
    for (std::size_t k = 0; k < clips.size(); ++k) {
        const std::vector<std::size_t>& at = moments.ofClip[clips[k]];
        if (at.empty())
            continue;
        std::vector<f32> misses;
        misses.reserve(at.size());
        for (const std::size_t s : at)
            misses.push_back(Miss(moments.frames[s], node, host, out.atHost, out.atNode));
        std::sort(misses.begin(), misses.end());
        if (misses[misses.size() / 2] >= hold)
            continue;
        out.clips.push_back(clips[k]);
        out.turnedClips += turns[k] >= fitTurn;
        heldMoments += misses.size();
        kept.insert(kept.end(), misses.begin(), misses.end());
    }
    out.held = static_cast<f32>(heldMoments) / static_cast<f32>(moments.frames.size());
    if (!kept.empty()) {
        std::nth_element(kept.begin(), kept.begin() + kept.size() / 2, kept.end());
        out.miss = kept[kept.size() / 2];
    }
    return out;
}

/// The joints from @p host up to the nearest branch (a joint with two joint
/// children, or a root), a connector not counted; 0 when none is reached.
u32 ChainJoints(const NodeTree& tree, std::span<const u8> joint, u32 host, f32 connector) {
    const u32 n = tree.size();
    std::vector<u32> jointChildren(n, 0);
    for (u32 i = 0; i < n; ++i)
        if (joint[i] && tree.nodes[i].parent < n)
            ++jointChildren[tree.nodes[i].parent];
    u32 count = 0;
    for (u32 at = host, steps = 0; at < n && steps <= n; ++steps) {
        if (!joint[at])
            return 0;
        if (at != host && jointChildren[at] >= 2)
            return count;
        const u32 parent = tree.nodes[at].parent;
        const bool onParent =
            parent < n && (RestPoint(tree, at) - RestPoint(tree, parent)).length() < connector;
        if (!(at != host && onParent && jointChildren[at] == 1))
            ++count;
        if (parent >= n)
            return count;
        at = parent;
    }
    return 0;
}

} // namespace

std::vector<IkJoint> FindIkJoints(const Document& document, u32 model, const IkJointOptions& options) {
    std::vector<IkJoint> out;
    if (model >= document.models.size())
        return out;
    const Model& owner = document.models[model];
    const NodeTree& tree = owner.nodes;
    const u32 n = tree.size();
    std::vector<u8> joint(n, 0);
    for (u32 i = 0; i < n; ++i)
        joint[i] = IsJoint(tree.nodes[i]) ? 1 : 0;
    std::vector<u32> clips;
    for (u32 c = 0; c < document.clips.size(); ++c) {
        const Clip& clip = document.clips[c];
        if (clip.model == model && clip.duration > 0.0f && !IsGlobalLoop(clip))
            clips.push_back(c);
    }
    if (clips.empty())
        return out;
    const auto parentOf = [&](u32 i) {
        const u32 p = tree.nodes[i].parent;
        return p < n && p != i ? p : kInvalidNode;
    };
    const auto above = [&](u32 top, u32 node) {
        for (u32 p = parentOf(node), steps = 0; p != kInvalidNode && steps <= n; p = parentOf(p), ++steps)
            if (p == top)
                return true;
        return false;
    };
    std::vector<u8> skins(n, 0), skinBelow(n, 0);
    for (const Mesh& mesh : owner.meshes)
        for (const geom::Influence& in : mesh.skin.influences)
            if (in.weight > 0.0f && in.bone < n)
                skins[in.bone] = 1;
    for (u32 i = 0; i < n; ++i)
        if (skins[i])
            for (u32 p = parentOf(i), steps = 0; p != kInvalidNode && steps <= n; p = parentOf(p), ++steps)
                skinBelow[p] = 1;

    const Moments moments = ReadMoments(document, model, clips, joint, options.maxMoments);
    if (moments.frames.empty())
        return out;
    const f32 height = ModelHeight(owner);
    const f32 hold = options.holdShare * height;
    for (u32 node = 0; node < n; ++node) {
        const u32 parent = parentOf(node);
        if (!joint[node] || parent == kInvalidNode || !joint[parent])
            continue;
        const f32 travel = Wander(moments, node, parent);
        if (travel < options.moveShare * height)
            continue;
        IkJoint best;
        for (u32 host = 0; host < n; ++host) {
            if (!joint[host] || host == node || above(host, node) || above(node, host))
                continue;
            IkJoint found = JointOf(moments, clips, node, host, hold, options.fitTurnDegrees);
            if (best.host == kInvalidNode || found.held > best.held ||
                (found.held == best.held && found.miss < best.miss))
                best = std::move(found);
        }
        if (best.host == kInvalidNode || best.held <= 0.0f)
            continue;
        best.travel = travel / height;
        best.miss /= height;
        if (skins[node]) {
            best.part = node;
        } else {
            u32 skinned = 0;
            for (u32 c = 0; c < n; ++c)
                if (parentOf(c) == node && joint[c] && (skins[c] || skinBelow[c]))
                    ++skinned, best.part = c;
            if (skinned != 1)
                best.part = kInvalidNode;
        }
        best.chainJoints = ChainJoints(tree, joint, best.host, kConnector * height);
        best.chain = best.travel >= kLimbTravel && best.atNode.length() <= kPivotAtJoint * height &&
                     best.atHost.length() >= kJointOffHost * height && best.held >= 0.5f &&
                     best.turnedClips >= 2 && clips.size() >= 3 && best.chainJoints >= 2 && best.chainJoints <= 3;
        out.push_back(std::move(best));
    }
    return out;
}

} // namespace wem
} // namespace models
} // namespace whiteout
