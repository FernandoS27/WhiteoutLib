// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file curve_solve.h
 * @brief A span's slopes and the least-squares solve behind them
 *        (SC2_CURVE_LIFT_DESIGN.md §5.1, §5.3): the curve fit's, and the key
 *        reducer's refit of a squad. Internal.
 *
 * A slope is a key's rate of change per second. A vector span stores it times
 * the span's length; a rotation span stores control quaternions, and its
 * slope is half the body rate, `W = vec(q̄ ⊗ q′)`:
 * `outTan(a) = q_a ⊗ exp((W_a·h − L)/2)`, `inTan(b) = q_b ⊗ exp((L − W_b·h)/2)`,
 * `L = log(q_a⁻¹ ⊗ q_b)` — `TcbTangents`' control points.
 */

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

#include "key_reduce_work.h"

namespace whiteout {
namespace models {
namespace wem {
namespace keys {

/// Up to four components in double: a vector's, or a quaternion's `x y z w`.
using D4 = std::array<f64, 4>;

inline D4 ToD(const FValue& v) {
    return {v[0], v[1], v[2], v[3]};
}

inline FValue ToFv(const D4& v) {
    return {static_cast<f32>(v[0]), static_cast<f32>(v[1]), static_cast<f32>(v[2]), static_cast<f32>(v[3])};
}

inline D4 QMul(const D4& a, const D4& b) {
    return {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
            a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
            a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}

inline D4 QConj(const D4& q) {
    return {-q[0], -q[1], -q[2], q[3]};
}

inline f64 QDot(const D4& a, const D4& b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
}

inline D4 QUnit(const D4& q) {
    const f64 length = std::sqrt(QDot(q, q));
    return length > 0.0 ? D4{q[0] / length, q[1] / length, q[2] / length, q[3] / length} : D4{0, 0, 0, 1};
}

/// `θ·axis` of a unit turn `(axis·sin θ, cos θ)`, the short way round.
inline D4 QLog(const D4& q) {
    D4 u = QUnit(q);
    if (u[3] < 0.0) {
        u = {-u[0], -u[1], -u[2], -u[3]};
    }
    const f64 s = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    const f64 theta = std::atan2(s, u[3]);
    const f64 k = s > 1e-12 ? theta / s : 1.0;
    return {u[0] * k, u[1] * k, u[2] * k, 0.0};
}

/// The unit turn whose `QLog` is @p v.
inline D4 QExp(const D4& v) {
    const f64 theta = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    const f64 k = theta > 1e-12 ? std::sin(theta) / theta : 1.0;
    return {v[0] * k, v[1] * k, v[2] * k, std::cos(theta)};
}

inline D4 Scale(const D4& v, f64 k) {
    return {v[0] * k, v[1] * k, v[2] * k, v[3] * k};
}

inline D4 Plus(const D4& a, const D4& b) {
    return {a[0] + b[0], a[1] + b[1], a[2] + b[2], a[3] + b[3]};
}

inline D4 Minus(const D4& a, const D4& b) {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2], a[3] - b[3]};
}

/// @p b on @p a's side: the same turn, its dot with @p a not negative.
inline D4 Aligned(const D4& a, const D4& b) {
    return QDot(a, b) < 0.0 ? Scale(b, -1.0) : b;
}

/// `log(q_a⁻¹ ⊗ q_b)`, @p b taken on @p a's side.
inline D4 SpanLog(const D4& a, const D4& b) {
    return QLog(QMul(QConj(QUnit(a)), QUnit(Aligned(a, b))));
}

/// The stored out tangent of @p a for a span to @p b of @p h seconds with slope @p w.
inline D4 OutTangent(bool quat, const D4& a, const D4& b, const D4& w, f64 h) {
    if (!quat) {
        return Scale(w, h);
    }
    const D4 l = SpanLog(a, b);
    return QMul(QUnit(a), QExp(Scale(Minus(Scale(w, h), l), 0.5)));
}

/// The stored in tangent of @p b for a span from @p a of @p h seconds with slope @p w.
inline D4 InTangent(bool quat, const D4& a, const D4& b, const D4& w, f64 h) {
    if (!quat) {
        return Scale(w, h);
    }
    const D4 l = SpanLog(a, b);
    const D4 bb = QUnit(Aligned(a, b));
    return QMul(bb, QExp(Scale(Minus(l, Scale(w, h)), 0.5)));
}

/// The slope @p a's stored out tangent @p s stands for: `OutTangent`'s inverse.
inline D4 OutSlope(bool quat, const D4& a, const D4& b, const D4& s, f64 h) {
    if (!quat) {
        return Scale(s, 1.0 / h);
    }
    const D4 l = SpanLog(a, b);
    const D4 aa = QUnit(a);
    return Scale(Plus(l, Scale(QLog(QMul(QConj(aa), Aligned(aa, QUnit(s)))), 2.0)), 1.0 / h);
}

/// The slope @p b's stored in tangent @p s stands for: `InTangent`'s inverse.
inline D4 InSlope(bool quat, const D4& a, const D4& b, const D4& s, f64 h) {
    if (!quat) {
        return Scale(s, 1.0 / h);
    }
    const D4 l = SpanLog(a, b);
    const D4 bb = QUnit(Aligned(a, b));
    return Scale(Minus(l, Scale(QLog(QMul(QConj(bb), Aligned(bb, QUnit(s)))), 2.0)), 1.0 / h);
}

using Residual = std::function<void(const std::vector<f64>&, std::vector<f64>&)>;

/// Solves `A·x = b` for a small dense @p a (row major, n×n) in place; false
/// where it is singular.
inline bool SolveDense(std::vector<f64>& a, std::vector<f64>& b, std::size_t n) {
    for (std::size_t c = 0; c < n; ++c) {
        std::size_t pivot = c;
        for (std::size_t r = c + 1; r < n; ++r) {
            if (std::fabs(a[r * n + c]) > std::fabs(a[pivot * n + c])) {
                pivot = r;
            }
        }
        if (!(std::fabs(a[pivot * n + c]) > 1e-300)) {
            return false;
        }
        if (pivot != c) {
            for (std::size_t k = 0; k < n; ++k) {
                std::swap(a[c * n + k], a[pivot * n + k]);
            }
            std::swap(b[c], b[pivot]);
        }
        for (std::size_t r = c + 1; r < n; ++r) {
            const f64 f = a[r * n + c] / a[c * n + c];
            for (std::size_t k = c; k < n; ++k) {
                a[r * n + k] -= f * a[c * n + k];
            }
            b[r] -= f * b[c];
        }
    }
    for (std::size_t c = n; c-- > 0;) {
        f64 sum = b[c];
        for (std::size_t k = c + 1; k < n; ++k) {
            sum -= a[c * n + k] * b[k];
        }
        b[c] = sum / a[c * n + c];
    }
    return true;
}

/// Least squares of @p residual by Gauss-Newton from @p x, a numeric Jacobian,
/// at most @p steps steps; a step that does not lower the cost ends it. A
/// residual linear in @p x is solved by the first step.
inline void GaussNewton(std::vector<f64>& x, const Residual& residual, u32 steps) {
    const std::size_t n = x.size();
    std::vector<f64> r;
    std::vector<f64> trial;
    residual(x, r);
    const auto cost = [](const std::vector<f64>& v) {
        f64 out = 0.0;
        for (const f64 e : v) {
            out += e * e;
        }
        return out;
    };
    f64 now = cost(r);
    const std::size_t m = r.size();
    if (n == 0 || m == 0 || !std::isfinite(now)) {
        return;
    }
    std::vector<f64> jacobian(m * n);
    for (u32 step = 0; step < steps; ++step) {
        for (std::size_t j = 0; j < n; ++j) {
            std::vector<f64> moved = x;
            const f64 delta = 1e-5 * std::max(1.0, std::fabs(x[j]));
            moved[j] += delta;
            residual(moved, trial);
            for (std::size_t i = 0; i < m && i < trial.size(); ++i) {
                jacobian[i * n + j] = (trial[i] - r[i]) / delta;
            }
        }
        std::vector<f64> a(n * n, 0.0);
        std::vector<f64> g(n, 0.0);
        f64 trace = 0.0;
        for (std::size_t i = 0; i < m; ++i) {
            for (std::size_t j = 0; j < n; ++j) {
                g[j] -= jacobian[i * n + j] * r[i];
                for (std::size_t k = 0; k < n; ++k) {
                    a[j * n + k] += jacobian[i * n + j] * jacobian[i * n + k];
                }
            }
        }
        for (std::size_t j = 0; j < n; ++j) {
            trace += a[j * n + j];
        }
        for (std::size_t j = 0; j < n; ++j) {
            a[j * n + j] += 1e-12 * trace + 1e-300;
        }
        if (!SolveDense(a, g, n)) {
            return;
        }
        std::vector<f64> next = x;
        for (std::size_t j = 0; j < n; ++j) {
            next[j] += g[j];
        }
        residual(next, trial);
        const f64 then = cost(trial);
        if (!(then < now)) {
            return;
        }
        x = std::move(next);
        r = trial;
        now = then;
    }
}

/// `Wc3Slerp` in double: a normalised lerp once the raw dot reaches 0.9.
inline D4 SlerpD(const D4& a, const D4& b, f64 t) {
    f64 d = QDot(a, b);
    if (d >= 0.9) {
        return QUnit(Plus(a, Scale(Minus(b, a), t)));
    }
    d = std::clamp(d, -1.0, 1.0);
    D4 end = b;
    if (d < 0.0) {
        d = -d;
        end = Scale(b, -1.0);
    }
    const f64 theta0 = std::acos(d);
    const f64 sine = std::sin(theta0);
    if (sine < 1e-6) {
        return a;
    }
    return Plus(Scale(a, std::sin(theta0 - theta0 * t) / sine), Scale(end, std::sin(theta0 * t) / sine));
}

/// `Wc3Squad` in double.
inline D4 SquadD(const D4& a, const D4& outA, const D4& inB, const D4& b, f64 t) {
    return SlerpD(SlerpD(a, b, t), SlerpD(outA, inB, t), 2.0 * t * (1.0 - t));
}

/// A smooth span from @p va to @p vc, @p h seconds long, with slopes @p wa out
/// of its start and @p wc into its end, at @p s of the way: what `PairF` reads
/// of the tangents those slopes stand for, in double.
inline D4 ReadD(bool quat, const D4& va, const D4& vc, const D4& wa, const D4& wc, f64 h, f64 s) {
    if (quat) {
        return SquadD(va, OutTangent(true, va, vc, wa, h), InTangent(true, va, vc, wc, h), vc, s);
    }
    const f64 s2 = s * s;
    const f64 s3 = s2 * s;
    const f64 h00 = 2.0 * s3 - 3.0 * s2 + 1.0;
    const f64 h01 = -2.0 * s3 + 3.0 * s2;
    const f64 h10 = (s3 - 2.0 * s2 + s) * h;
    const f64 h11 = (s3 - s2) * h;
    return Plus(Plus(Scale(va, h00), Scale(vc, h01)), Plus(Scale(wa, h10), Scale(wc, h11)));
}

/// A time a span is solved at: how far along it, and what the original reads
/// there, a rotation as its inverse.
struct SolveSample {
    f64 s = 0.0;
    D4 was{};
};

/// @p t's original from @p from to @p to at @p samples, read once for every
/// trial of a solve.
inline std::vector<SolveSample> ReadOriginal(const Track& t, i32 from, i32 to, const std::vector<i32>& samples) {
    std::vector<SolveSample> out;
    out.reserve(samples.size());
    for (const i32 ms : samples) {
        const D4 was = ToD(OrigAt(t, ms));
        out.push_back({to > from ? static_cast<f64>(ms - from) / static_cast<f64>(to - from) : 0.0,
                       t.quat ? QConj(QUnit(was)) : was});
    }
    return out;
}

/// How far @p t read as a smooth span from key @p a to key @p c, slopes @p wa
/// and @p wc, strays from its original at @p samples, appended to @p out: a
/// vector's components, a rotation's turn as `2·log(original⁻¹ ⊗ read)`.
inline void SpanResidual(const Track& t, const FKey& a, const FKey& c, const D4& wa, const D4& wc,
                         const std::vector<SolveSample>& samples, std::vector<f64>& out) {
    const std::size_t n = kFloatsOf(t.type);
    const f64 h = static_cast<f64>(c.ms - a.ms) / 1000.0;
    const D4 va = ToD(a.value);
    const D4 vc = ToD(c.value);
    if (t.quat) {
        const D4 outA = OutTangent(true, va, vc, wa, h);
        const D4 inC = InTangent(true, va, vc, wc, h);
        for (const SolveSample& sample : samples) {
            const D4 turn = QLog(QMul(sample.was, QUnit(SquadD(va, outA, inC, vc, sample.s))));
            out.insert(out.end(), {2.0 * turn[0], 2.0 * turn[1], 2.0 * turn[2]});
        }
        return;
    }
    for (const SolveSample& sample : samples) {
        const D4 read = ReadD(false, va, vc, wa, wc, h, sample.s);
        for (std::size_t i = 0; i < n; ++i) {
            out.push_back(read[i] - sample.was[i]);
        }
    }
}

/// A squad span's two facing control points refit to the original at
/// @p samples, through the slopes they stand for: the rotation half of the
/// reducer's `Refit` (SC2_CURVE_LIFT_DESIGN.md §5.3).
inline void RefitSquad(const Track& t, FKey& a, FKey& c, const std::vector<i32>& samples) {
    const f64 h = static_cast<f64>(c.ms - a.ms) / 1000.0;
    if (!(h > 0.0) || samples.empty()) {
        return;
    }
    const D4 qa = ToD(a.value);
    const D4 qc = ToD(c.value);
    std::vector<f64> x;
    for (const D4& w : {OutSlope(true, qa, qc, ToD(a.out), h), InSlope(true, qa, qc, ToD(c.in), h)}) {
        x.insert(x.end(), {w[0], w[1], w[2]});
    }
    const std::vector<SolveSample> original = ReadOriginal(t, a.ms, c.ms, samples);
    GaussNewton(
        x,
        [&](const std::vector<f64>& p, std::vector<f64>& out) {
            out.clear();
            SpanResidual(t, a, c, {p[0], p[1], p[2], 0.0}, {p[3], p[4], p[5], 0.0}, original, out);
        },
        3);
    a.out = ToFv(OutTangent(true, qa, qc, {x[0], x[1], x[2], 0.0}, h));
    c.in = ToFv(InTangent(true, qa, qc, {x[3], x[4], x[5], 0.0}, h));
}

} // namespace keys
} // namespace wem
} // namespace models
} // namespace whiteout
