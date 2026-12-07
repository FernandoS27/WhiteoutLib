// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/anim/m3_math.h"

#include "m3_rebase.h"

#include <algorithm>
#include <cmath>

namespace whiteout {
namespace models {
namespace wem {

M3KeySpan M3LocateKey(std::span<const i32> times, i32 timeMs, bool loop, bool interpolate) {
    M3KeySpan span;
    if (times.empty())
        return span;
    span.valid = true;

    if (times.size() == 1) {
        span.i0 = span.i1 = 0;
        return span;
    }

    // A looping track wraps on its own last key, which is why the caller hands
    // in unwrapped time rather than the sequence-windowed value.
    if (loop) {
        const i32 period = times.back();
        if (period > 0) {
            timeMs %= period;
            if (timeMs < 0)
                timeMs += period;
        }
    }

    if (timeMs <= times.front()) {
        span.i0 = span.i1 = 0;
        return span;
    }
    if (timeMs >= times.back()) {
        span.i0 = span.i1 = times.size() - 1;
        return span;
    }

    const auto it = std::upper_bound(times.begin(), times.end(), timeMs);
    const std::size_t hi = static_cast<std::size_t>(it - times.begin());
    span.i0 = hi - 1;
    span.i1 = hi;

    if (!interpolate) {
        span.i1 = span.i0; // step: hold the left key
        return span;
    }
    const i32 t0 = times[span.i0];
    const i32 t1 = times[span.i1];
    const i32 dt = t1 - t0;
    span.frac = dt > 0 ? static_cast<f32>(timeMs - t0) / static_cast<f32>(dt)
                       : 0.0f;
    return span;
}

Quaternion M3LerpQuatRaw(const Quaternion& a,
                                     const Quaternion& b, f32 t) {
    // No normalise, no sign fix — see the header. Matching this exactly matters
    // on tracks whose adjacent keys are more than 90° apart, where a slerp and
    // this lerp disagree visibly.
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t};
}

namespace {

/// A span's arc as `M3SubdivideRotations` cuts it; no pieces where it is not
/// cut. The export and the read share it, so a piece starts at the same
/// millisecond with the same value in both.
struct Arc {
    Quaternion a;
    Quaternion b;
    i32 span = 0;
    i32 pieces = 0;
    f32 half = 0.0f; ///< Half the turn, radians.
    f32 sinHalf = 0.0f;

    /// Where piece @p k starts, from @p a's stamp.
    i32 stamp(i32 k) const {
        if (k <= 0) {
            return 0;
        }
        if (k >= pieces) {
            return span;
        }
        const f32 t = static_cast<f32>(k) / static_cast<f32>(pieces);
        return static_cast<i32>(std::lround(t * span));
    }

    /// The arc at piece @p k's stamp: on a fast turn a rounded millisecond is
    /// degrees of it.
    Quaternion at(i32 k) const {
        if (k <= 0) {
            return a;
        }
        if (k >= pieces) {
            return b;
        }
        const f32 t = static_cast<f32>(stamp(k)) / static_cast<f32>(span);
        const f32 wa = std::sin((1.0f - t) * half) / sinHalf;
        const f32 wb = std::sin(t * half) / sinHalf;
        return {a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb};
    }
};

Arc ArcOf(const Quaternion& a, const Quaternion& b, i32 span) {
    // The quaternion half-angle of the widest span.
    static const f32 kMaxSpanDot = std::cos(kM3MaxSpanDegrees * 0.5f * 3.14159265358979f / 180.0f);
    Arc arc{a, b, span};
    const f32 dot = std::clamp(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w, -1.0f, 1.0f);
    if (dot < 0.0f || dot >= kMaxSpanDot) {
        return arc;
    }
    arc.half = std::acos(dot);
    const f32 degrees = arc.half * 2.0f * 180.0f / 3.14159265358979f;
    // A stamp is a millisecond and two keys may not share one: a span too
    // short to hold the pieces keeps as many as it can.
    const auto wanted = static_cast<i32>(std::ceil(degrees / kM3PieceDegrees - 1e-3f));
    arc.pieces = std::min<i32>(wanted, span);
    arc.sinHalf = std::sin(arc.half);
    if (arc.pieces < 2 || arc.sinHalf <= 1e-6f) {
        arc.pieces = 0;
    }
    return arc;
}

} // namespace

void M3SubdivideRotations(std::vector<i32>& stamps, std::vector<Quaternion>& keys) {
    if (keys.size() < 2 || keys.size() != stamps.size()) {
        return;
    }
    std::vector<i32> outStamps;
    std::vector<Quaternion> outKeys;
    outStamps.reserve(keys.size());
    outKeys.reserve(keys.size());
    for (std::size_t k = 0; k + 1 < keys.size(); ++k) {
        outStamps.push_back(stamps[k]);
        outKeys.push_back(keys[k]);
        const Arc arc = ArcOf(keys[k], keys[k + 1], stamps[k + 1] - stamps[k]);
        for (i32 piece = 1; piece < arc.pieces; ++piece) {
            outStamps.push_back(stamps[k] + arc.stamp(piece));
            outKeys.push_back(arc.at(piece));
        }
    }
    outStamps.push_back(stamps.back());
    outKeys.push_back(keys.back());
    stamps = std::move(outStamps);
    keys = std::move(outKeys);
}

bool M3CutsSpan(const Quaternion& a, const Quaternion& b, i32 spanMs) {
    return ArcOf(a, b, spanMs).pieces != 0;
}

Quaternion M3LerpQuatArc(const Quaternion& a, const Quaternion& b, i32 spanMs, f32 t) {
    const Arc arc = ArcOf(a, b, spanMs);
    if (arc.pieces == 0) {
        return M3LerpQuatRaw(a, b, t);
    }
    // As `M3LocateKey` brackets the written stamps: on a piece's first
    // millisecond, that piece.
    const f32 at = t * static_cast<f32>(spanMs);
    i32 k = 0;
    while (k + 1 < arc.pieces && static_cast<f32>(arc.stamp(k + 1)) <= at) {
        ++k;
    }
    const i32 from = arc.stamp(k);
    const i32 to = arc.stamp(k + 1);
    const f32 u = to > from ? std::clamp((at - static_cast<f32>(from)) / static_cast<f32>(to - from), 0.0f, 1.0f)
                            : 0.0f;
    return M3LerpQuatRaw(arc.at(k), arc.at(k + 1), u);
}

Quaternion M3SlerpQuat(const Quaternion& a, const Quaternion& b,
                                   f32 t) {
    f32 dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    Quaternion e = b;
    if (dot < 0.0f) {
        dot = -dot;
        e = {-b.x, -b.y, -b.z, -b.w};
    }
    if (dot > 0.9995f)
        return M3LerpQuatRaw(a, e, t);

    const f32 theta = std::acos(dot);
    const f32 sinTheta = std::sin(theta);
    if (sinTheta <= 1e-6f)
        return M3LerpQuatRaw(a, e, t);
    const f32 wa = std::sin((1.0f - t) * theta) / sinTheta;
    const f32 wb = std::sin(t * theta) / sinTheta;
    return {a.x * wa + e.x * wb, a.y * wa + e.y * wb, a.z * wa + e.z * wb, a.w * wa + e.w * wb};
}

Matrix44f M3FrameOf(const Matrix44f& frame) {
    return m3_physics::UnrebaseConjugate(frame);
}

Matrix44f WemFrameOf(const Matrix44f& frame) {
    return m3_physics::RebaseConjugate(frame);
}

namespace m3_physics {

// ============================================================================
// The basis
// ============================================================================

// R = {{0,1,0,0},{-1,0,0,0},{0,0,1,0},{0,0,0,1}} (`v * R == Rebase(v)`), so
// `m * R` moves column 1 into column 0 negated and column 0 into column 1, and
// `R^T * m` does the same to the rows. Negation and moves are exact.

Matrix44f RebaseFrame(const Matrix44f& m) {
    Matrix44f out = m;
    for (int r = 0; r < 4; ++r) {
        out.data[r][0] = -m.data[r][1];
        out.data[r][1] = m.data[r][0];
    }
    return out;
}

Matrix44f UnrebaseFrame(const Matrix44f& m) {
    Matrix44f out = m;
    for (int r = 0; r < 4; ++r) {
        out.data[r][0] = m.data[r][1];
        out.data[r][1] = -m.data[r][0];
    }
    return out;
}

Matrix44f RebaseConjugate(const Matrix44f& m) {
    const Matrix44f cols = RebaseFrame(m);
    Matrix44f out = cols;
    for (int c = 0; c < 4; ++c) {
        out.data[0][c] = -cols.data[1][c];
        out.data[1][c] = cols.data[0][c];
    }
    return out;
}

Matrix44f UnrebaseConjugate(const Matrix44f& m) {
    const Matrix44f cols = UnrebaseFrame(m);
    Matrix44f out = cols;
    for (int c = 0; c < 4; ++c) {
        out.data[0][c] = cols.data[1][c];
        out.data[1][c] = -cols.data[0][c];
    }
    return out;
}

} // namespace m3_physics

} // namespace wem
} // namespace models
} // namespace whiteout
