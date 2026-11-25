// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/rigging/followers.h"

#include <algorithm>
#include <cmath>

#include "whiteout/models/wem/nodes/node.h"

namespace whiteout {
namespace models {
namespace wem {

namespace {

constexpr f32 kTwoPi = 6.28318530717958647692f;

Vector3f OriginOf(const Matrix44f& m) {
    return Vector3f{m.data[3][0], m.data[3][1], m.data[3][2]};
}

Vector3f Row(const Matrix44f& m, int r) {
    return Vector3f{m.data[r][0], m.data[r][1], m.data[r][2]};
}

/// Whether @p node is @p ancestor or hangs under it.
bool Under(const NodeTree& tree, u32 node, u32 ancestor) {
    for (u32 steps = 0; node < tree.size() && steps <= tree.size(); ++steps) {
        if (node == ancestor) {
            return true;
        }
        const u32 parent = tree.nodes[node].parent;
        if (parent == node) {
            return false;
        }
        node = parent;
    }
    return false;
}

/// The Lower-to-End line at @p frames, unit; zero for no line.
Vector3f ForearmAxis(std::span<const Matrix44f> frames, const Limb& limb) {
    const Vector3f line = OriginOf(frames[limb.end]) - OriginOf(frames[limb.lower]);
    return line.length() > 1e-6f ? line.normalized() : Vector3f{0, 0, 0};
}

} // namespace

std::vector<Matrix44f> RestFrames(const NodeTree& tree) {
    std::vector<Matrix44f> out(tree.size(), Matrix44f::identity());
    for (u32 n = 0; n < tree.size(); ++n) {
        out[n] = tree.rig == RigConvention::PivotRelative ? Matrix44f::translation(tree.nodes[n].pivot)
                                                         : ToMatrix(tree.worldBind(n));
    }
    return out;
}

f32 TwistAbout(const Matrix44f& outer, const Matrix44f& inner, const Vector3f& axis) {
    const auto across = [&](const Matrix44f& m, int r) {
        const Vector3f v = Row(m, r);
        return v - axis * v.dot(axis);
    };
    const int r = std::abs(Row(inner, 0).normalized().dot(axis)) > 0.9f ? 1 : 0;
    const Vector3f a = across(inner, r);
    const Vector3f b = across(outer, r);
    return std::atan2(axis.dot(cross(a, b)), a.dot(b));
}

std::vector<u32> ForearmTwists(const NodeTree& tree, const Limb& limb, std::span<const Matrix44f> rest) {
    std::vector<u32> out;
    if (limb.lower >= tree.size() || limb.end >= tree.size()) {
        return out;
    }
    for (u32 n = 0; n < tree.size(); ++n) {
        if (n == limb.lower || n == limb.end || tree.nodes[n].removed || tree.nodes[n].rig.role != RigRole::Twist) {
            continue;
        }
        // Under the Lower and above or beside the End, never under it.
        if (Under(tree, n, limb.lower) && !Under(tree, n, limb.end)) {
            out.push_back(n);
        }
    }
    const Vector3f elbow = OriginOf(rest[limb.lower]);
    std::sort(out.begin(), out.end(), [&](u32 a, u32 b) {
        return (OriginOf(rest[a]) - elbow).length() < (OriginOf(rest[b]) - elbow).length();
    });
    return out;
}

f32 ForearmTwist(std::span<const Matrix44f> frames, std::span<const Matrix44f> rest, const Limb& limb, u32 node) {
    const Vector3f axis = ForearmAxis(frames, limb);
    const Vector3f restAxis = ForearmAxis(rest, limb);
    if (axis.length_squared() < 0.5f || restAxis.length_squared() < 0.5f) {
        return 0.0f;
    }
    const f32 a = TwistAbout(frames[node], frames[limb.lower], axis) - TwistAbout(rest[node], rest[limb.lower], restAxis);
    return std::remainder(a, kTwoPi);
}

Quaternion TwistFollowTurn(std::span<const Matrix44f> frames, std::span<const Matrix44f> rest, const Limb& limb,
                           u32 node, f32 share, f32 endTwist) {
    const Vector3f axis = ForearmAxis(frames, limb);
    if (axis.length_squared() < 0.5f) {
        return Quaternion::identity();
    }
    const f32 turn = std::remainder(share * endTwist - ForearmTwist(frames, rest, limb, node), kTwoPi);
    return Quaternion::from_axis_angle(axis, turn).normalized();
}

std::vector<TwistMeasure> MeasureTwistShares(const NodeTree& tree, const Limb& limb,
                                             std::span<const std::vector<Matrix44f>> poses,
                                             std::span<const Matrix44f> rest, f32 minSpreadRad) {
    std::vector<TwistMeasure> out;
    for (const u32 node : ForearmTwists(tree, limb, rest)) {
        TwistMeasure measure;
        measure.node = node;
        f64 ee = 0.0;
        f64 eb = 0.0;
        f64 bb = 0.0;
        f32 low = 0.0f;
        f32 high = 0.0f;
        bool any = false;
        for (const std::vector<Matrix44f>& frames : poses) {
            if (frames.size() < tree.size()) {
                continue;
            }
            const f32 e = ForearmTwist(frames, rest, limb, limb.end);
            const f32 b = ForearmTwist(frames, rest, limb, node);
            ee += static_cast<f64>(e) * e;
            eb += static_cast<f64>(e) * b;
            bb += static_cast<f64>(b) * b;
            low = any ? std::min(low, e) : e;
            high = any ? std::max(high, e) : e;
            any = true;
        }
        if (any && high - low >= minSpreadRad && ee > 0.0) {
            measure.measured = true;
            measure.share = static_cast<f32>(eb / ee);
            measure.steadiness = bb > 0.0 ? static_cast<f32>((eb * eb) / (ee * bb)) : 0.0f;
        }
        out.push_back(measure);
    }
    return out;
}

} // namespace wem
} // namespace models
} // namespace whiteout
