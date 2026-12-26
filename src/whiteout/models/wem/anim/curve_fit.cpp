// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/anim/curve_fit.h>

#include <whiteout/models/wem/anim/animator.h>
#include <whiteout/models/wem/anim/key_exact.h>
#include <whiteout/models/wem/anim/stages.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <set>

#include "curve_solve.h"
#include "key_reduce_common.h"
#include "key_reduce_work.h"

namespace whiteout {
namespace models {
namespace wem {

namespace {

using namespace keys;

constexpr u32 kMisses = 6;      // §5.2
constexpr f64 kSplitCost = 0.5; // §5.2: half a key's stored values.
constexpr u32 kHealPasses = 2;  // §5.5
constexpr f64 kRefineReach = 2.5; // §5.6: the misses Refine tries.
constexpr u32 kRefineRounds = 3;
/// The most times a span's solve compares at. A cubic's two slopes read no
/// more out of the hundreds a long span has; the span is judged at them all.
constexpr std::size_t kSolveSamples = 32;
// §6: the screen's bounds, as shares of `worthShare`. A split on central
// slopes past the first, in keys, or a search on data slopes past the second,
// in stored values, ends a track before its full fit.
constexpr f64 kScreenKeys = 1.0;
constexpr f64 kScreenValues = 4.0 / 3.0;

// ---- Slopes read off the data (§5.1) ---------------------------------------------------

/// Per key: the slope of the spline through every key, and of the parabolas
/// through it and the two keys before it, or after it.
struct DataSlopes {
    std::vector<D4> central;
    std::vector<D4> oneIn;
    std::vector<D4> oneOut;
};

/// The derivative at each of @p x of the not-a-knot cubic spline through
/// (@p x, @p y), four points or more. The two end rows are taken off their
/// neighbours, which leaves a diagonally dominant tridiagonal system.
std::vector<f64> SplineSlopes(const std::vector<f64>& x, const std::vector<f64>& y) {
    const std::size_t n = x.size();
    std::vector<f64> dx(n - 1);
    std::vector<f64> delta(n - 1);
    for (std::size_t i = 0; i + 1 < n; ++i) {
        dx[i] = x[i + 1] - x[i];
        delta[i] = (y[i + 1] - y[i]) / dx[i];
    }
    const f64 d0 = x[2] - x[0];
    const f64 dl = x[n - 1] - x[n - 3];
    const f64 r0 = ((dx[0] + 2.0 * d0) * dx[1] * delta[0] + dx[0] * dx[0] * delta[1]) / d0;
    const f64 rl = (dx[n - 2] * dx[n - 2] * delta[n - 3] + (2.0 * dl + dx[n - 2]) * dx[n - 3] * delta[n - 2]) / dl;
    const std::size_t m = n - 2;
    std::vector<f64> sub(m);
    std::vector<f64> diag(m);
    std::vector<f64> sup(m);
    std::vector<f64> rhs(m);
    for (std::size_t k = 0; k < m; ++k) {
        const std::size_t i = k + 1;
        sub[k] = dx[i];
        diag[k] = 2.0 * (dx[i - 1] + dx[i]);
        sup[k] = dx[i - 1];
        rhs[k] = 3.0 * (dx[i] * delta[i - 1] + dx[i - 1] * delta[i]);
    }
    diag[0] -= d0;
    rhs[0] -= r0;
    diag[m - 1] -= dl;
    rhs[m - 1] -= rl;
    for (std::size_t k = 1; k < m; ++k) {
        const f64 f = sub[k] / diag[k - 1];
        diag[k] -= f * sup[k - 1];
        rhs[k] -= f * rhs[k - 1];
    }
    std::vector<f64> out(n);
    out[m] = rhs[m - 1] / diag[m - 1];
    for (std::size_t k = m - 1; k-- > 0;) {
        out[k + 1] = (rhs[k] - sup[k] * out[k + 2]) / diag[k];
    }
    out[0] = (r0 - d0 * out[1]) / dx[1];
    out[n - 1] = (rl - dl * out[n - 2]) / dx[n - 3];
    return out;
}

/// The slope at its last point of the parabola through three points.
f64 ParabolaEnd(f64 x0, f64 x1, f64 x2, f64 y0, f64 y1, f64 y2) {
    const f64 d0 = (y1 - y0) / (x1 - x0);
    const f64 d1 = (y2 - y1) / (x2 - x1);
    return d1 + (d1 - d0) / (x2 - x0) * (x2 - x1);
}

/// The slope at its first point of the parabola through three points.
f64 ParabolaStart(f64 x0, f64 x1, f64 x2, f64 y0, f64 y1, f64 y2) {
    const f64 d0 = (y1 - y0) / (x1 - x0);
    const f64 d1 = (y2 - y1) / (x2 - x1);
    return d0 - (d1 - d0) / (x2 - x0) * (x1 - x0);
}

/// A derivative of @p q's components as a slope: a vector's own, a rotation's
/// `vec(q̄ ⊗ q′)`.
D4 SlopeOf(bool quat, const D4& q, const D4& derivative) {
    if (!quat) {
        return derivative;
    }
    D4 w = QMul(QConj(QUnit(q)), derivative);
    w[3] = 0.0;
    return w;
}

/// The straight span's own slope from @p va to @p vc over @p h seconds.
D4 Chord(bool quat, const D4& va, const D4& vc, f64 h) {
    return quat ? Scale(SpanLog(va, vc), 1.0 / h) : Scale(Minus(vc, va), 1.0 / h);
}

DataSlopes ReadSlopes(const Track& t, const std::vector<D4>& v) {
    const std::size_t n = v.size();
    const std::size_t comps = t.quat ? 4 : kFloatsOf(t.type);
    std::vector<f64> x(n);
    for (std::size_t k = 0; k < n; ++k) {
        x[k] = static_cast<f64>(t.orig[k].ms) / 1000.0;
    }
    std::vector<D4> central(n, D4{});
    std::vector<D4> oneIn(n, D4{});
    std::vector<D4> oneOut(n, D4{});
    std::vector<f64> y(n);
    for (std::size_t c = 0; c < comps; ++c) {
        for (std::size_t k = 0; k < n; ++k) {
            y[k] = v[k][c];
        }
        const std::vector<f64> m = SplineSlopes(x, y);
        for (std::size_t k = 0; k < n; ++k) {
            central[k][c] = m[k];
            oneIn[k][c] = k >= 2   ? ParabolaEnd(x[k - 2], x[k - 1], x[k], y[k - 2], y[k - 1], y[k])
                          : k == 1 ? (y[1] - y[0]) / (x[1] - x[0])
                                   : m[k];
            oneOut[k][c] = k + 2 < n   ? ParabolaStart(x[k], x[k + 1], x[k + 2], y[k], y[k + 1], y[k + 2])
                           : k + 1 < n ? (y[k + 1] - y[k]) / (x[k + 1] - x[k])
                                       : m[k];
        }
    }
    DataSlopes out;
    for (std::size_t k = 0; k < n; ++k) {
        out.central.push_back(SlopeOf(t.quat, v[k], central[k]));
        out.oneIn.push_back(SlopeOf(t.quat, v[k], oneIn[k]));
        out.oneOut.push_back(SlopeOf(t.quat, v[k], oneOut[k]));
    }
    // A rotation's neighbour on its chord is the turn itself, not the spline's
    // chord through four components.
    if (t.quat) {
        if (n > 1) {
            const f64 h0 = x[1] - x[0];
            out.oneIn[1] = Chord(true, v[0], v[1], h0);
            const f64 hl = x[n - 1] - x[n - 2];
            out.oneOut[n - 2] = Chord(true, v[n - 2], v[n - 1], hl);
        }
    }
    return out;
}

// ---- One track's fit ------------------------------------------------------------------

struct Fit {
    ClipWork& w;
    Context ctx; ///< ε the track's share of it (§4.4).
    Track& t;
    std::vector<D4> v;
    DataSlopes slopes;
    bool refine = false;
    /// Warcraft III (§5.10): keys at or past the window's edge, a bracket or
    /// one the window does not read. A span touching one stays on its chord.
    const std::vector<u8>* edge = nullptr;
    bool cancelled = false; ///< Stopped part way: its track is as it was.
};

/// @p t's fit, @p shares each node's share of ε (§4.4).
Fit FitOf(ClipWork& w, const Context& base, const std::vector<f64>& shares, Track& t, bool refine,
          const std::vector<u8>* edge = nullptr) {
    Fit f{w, base, t, {}, {}, refine, edge};
    if (t.kind == Kind::Node && t.node < shares.size()) {
        f.ctx.epsilon = base.epsilon * shares[t.node];
    }
    f.v.reserve(t.orig.size());
    for (const FKey& key : t.orig) {
        f.v.push_back(ToD(key.value));
    }
    return f;
}

bool Stopped(Fit& f) {
    f.cancelled = f.cancelled || Cancelled(f.ctx);
    return f.cancelled;
}

bool AtEdge(const Fit& f, u32 a, u32 c) {
    return f.edge != nullptr && ((*f.edge)[a] != 0 || (*f.edge)[c] != 0);
}

FKey KeyAt(const Fit& f, u32 k) {
    FKey key = f.t.orig[k];
    key.value = ToFv(f.v[k]);
    return key;
}

f64 SpanSeconds(const Fit& f, u32 a, u32 c) {
    return static_cast<f64>(f.t.orig[c].ms - f.t.orig[a].ms) / 1000.0;
}

/// The keys @p a and @p c with the tangents slopes @p wa and @p wc stand for.
std::pair<FKey, FKey> SpanKeys(const Fit& f, u32 a, u32 c, const D4& wa, const D4& wc) {
    FKey ka = KeyAt(f, a);
    FKey kc = KeyAt(f, c);
    const f64 h = SpanSeconds(f, a, c);
    ka.out = ToFv(OutTangent(f.t.quat, f.v[a], f.v[c], wa, h));
    kc.in = ToFv(InTangent(f.t.quat, f.v[a], f.v[c], wc, h));
    return {ka, kc};
}

/// The span's cost (§4.1): at most 1 fits.
f64 Cost(Fit& f, u32 a, u32 c, const D4& wa, const D4& wc) {
    const auto [ka, kc] = SpanKeys(f, a, c, wa, wc);
    return f.t.kind == Kind::Node ? NodeCost(f.w, f.ctx, f.t, ka, kc, false) : ChannelCost(f.t, ka, kc);
}

bool Fits(Fit& f, u32 a, u32 c, const D4& wa, const D4& wc) {
    return Cost(f, a, c, wa, wc) <= 1.0;
}

/// The times a span's solve compares at: the checks it is judged at, or
/// `kSolveSamples` of them spread evenly.
std::vector<i32> Samples(const Fit& f, i32 from, i32 to) {
    const bool node = f.t.kind == Kind::Node;
    const std::vector<i32> channel = node ? std::vector<i32>{} : ChannelSamples(f.t, from, to);
    const auto [lo, hi] = node ? CheckRange(f.w, from, to) : std::pair<std::size_t, std::size_t>{0, channel.size()};
    const std::size_t count = hi - lo;
    const std::size_t used = std::min(count, kSolveSamples);
    std::vector<i32> out;
    out.reserve(used);
    for (std::size_t k = 0; k < used; ++k) {
        const std::size_t i = lo + (used < count ? k * (count - 1) / (used - 1) : k);
        out.push_back(node ? f.w.checkMs[i] + f.w.origin : channel[i]);
    }
    return out;
}

/// One span of a solve: its keys, and which of the slopes are its out and in.
struct SolveSpan {
    u32 a = 0;
    u32 c = 0;
    u32 out = 0;
    u32 in = 0;
};

/// What a solve compares each of its spans with.
using SolveSamples = std::vector<std::vector<SolveSample>>;

SolveSamples SamplesOf(const Fit& f, const std::vector<SolveSpan>& spans) {
    SolveSamples out;
    for (const SolveSpan& s : spans) {
        const i32 from = f.t.orig[s.a].ms;
        const i32 to = f.t.orig[s.c].ms;
        out.push_back(ReadOriginal(f.t, from, to, Samples(f, from, to)));
    }
    return out;
}

/// The slopes @p free of @p slopes by least squares over @p spans (§5.3),
/// each residual scaled by the root of its weight in @p weights where given.
void Solve(const Fit& f, std::vector<D4>& slopes, const std::vector<u32>& free, const std::vector<SolveSpan>& spans,
           const SolveSamples& samples, const std::vector<f64>* weights = nullptr) {
    const std::size_t comps = f.t.quat ? 3 : kFloatsOf(f.t.type);
    std::vector<f64> x;
    for (const u32 v : free) {
        for (std::size_t c = 0; c < comps; ++c) {
            x.push_back(slopes[v][c]);
        }
    }
    const auto place = [&](const std::vector<f64>& p) {
        for (std::size_t i = 0; i < free.size(); ++i) {
            for (std::size_t c = 0; c < comps; ++c) {
                slopes[free[i]][c] = p[i * comps + c];
            }
        }
    };
    GaussNewton(
        x,
        [&](const std::vector<f64>& p, std::vector<f64>& out) {
            out.clear();
            place(p);
            for (std::size_t i = 0; i < spans.size(); ++i) {
                const SolveSpan& s = spans[i];
                SpanResidual(f.t, KeyAt(f, s.a), KeyAt(f, s.c), slopes[s.out], slopes[s.in], samples[i], out);
            }
            if (weights && weights->size() == out.size()) {
                for (std::size_t i = 0; i < out.size(); ++i) {
                    out[i] *= std::sqrt((*weights)[i]);
                }
            }
        },
        f.t.quat ? 3 : 1);
    place(x);
}

/// The worst span cost of @p spans on @p slopes: at most 1 fits.
f64 WorstCost(Fit& f, const std::vector<D4>& slopes, const std::vector<SolveSpan>& spans) {
    f64 worst = 0.0;
    for (const SolveSpan& s : spans) {
        worst = std::max(worst, Cost(f, s.a, s.c, slopes[s.out], slopes[s.in]));
    }
    return worst;
}

/// Solve, and with Refine on (§5.6) where it misses by less than
/// `kRefineReach`, Lawson's reweighting: each residual's weight times its
/// size, toward the smallest worst error. The best round stands.
void SolveRefined(Fit& f, std::vector<D4>& slopes, const std::vector<u32>& free,
                  const std::vector<SolveSpan>& spans) {
    const SolveSamples samples = SamplesOf(f, spans);
    Solve(f, slopes, free, spans, samples);
    if (!f.refine) {
        return;
    }
    f64 best = WorstCost(f, slopes, spans);
    if (best <= 1.0 || best > kRefineReach) {
        return;
    }
    std::vector<D4> kept = slopes;
    std::vector<f64> weights;
    std::vector<f64> r;
    for (u32 round = 0; round < kRefineRounds; ++round) {
        r.clear();
        for (std::size_t i = 0; i < spans.size(); ++i) {
            const SolveSpan& s = spans[i];
            SpanResidual(f.t, KeyAt(f, s.a), KeyAt(f, s.c), slopes[s.out], slopes[s.in], samples[i], r);
        }
        if (weights.size() != r.size()) {
            weights.assign(r.size(), 1.0);
        }
        f64 sum = 0.0;
        for (std::size_t i = 0; i < r.size(); ++i) {
            weights[i] *= std::fabs(r[i]);
            sum += weights[i];
        }
        if (!(sum > 0.0)) {
            break;
        }
        for (f64& w : weights) {
            w = w * static_cast<f64>(weights.size()) / sum + 1e-12;
        }
        Solve(f, slopes, free, spans, samples, &weights);
        const f64 cost = WorstCost(f, slopes, spans);
        if (cost < best) {
            best = cost;
            kept = slopes;
        }
        if (best <= 1.0) {
            break;
        }
    }
    slopes = std::move(kept);
}

/// One way a span fits, as §5.2's table offers it.
struct Edge {
    bool outCentral = false;
    bool inCentral = false;
    D4 out{};
    D4 in{};
};

/// The kinds of span that could still shorten the path into its end (§5.2):
/// the rest are not worth fitting. A span on both central slopes always is.
struct Wanted {
    bool splitEnd = true;   ///< Central out of `a`, `c` split.
    bool splitStart = true; ///< `a` split, central into `c`.
    bool splitBoth = true;

    bool all() const {
        return splitEnd && splitStart && splitBoth;
    }
};

/// The ways span @p a to @p c fits, of the kinds @p wanted; with @p solve off,
/// on the data's slopes and chords alone (§6, step 2).
std::vector<Edge> Edges(Fit& f, u32 a, u32 c, bool solve, const Wanted& wanted) {
    const DataSlopes& s = f.slopes;
    std::vector<Edge> out;
    if (AtEdge(f, a, c)) {
        if (!wanted.splitBoth) {
            return out;
        }
        const D4 chord = Chord(f.t.quat, f.v[a], f.v[c], SpanSeconds(f, a, c));
        if (Fits(f, a, c, chord, chord)) {
            out.push_back(Edge{false, false, chord, chord});
        }
        return out;
    }
    if (Fits(f, a, c, s.central[a], s.central[c])) {
        out.push_back(Edge{true, true, s.central[a], s.central[c]});
        return out;
    }
    const D4 chord = Chord(f.t.quat, f.v[a], f.v[c], SpanSeconds(f, a, c));
    // `c` split: the central slope out of `a`.
    for (const D4& wc : {s.oneIn[c], chord}) {
        if (wanted.splitEnd && Fits(f, a, c, s.central[a], wc)) {
            out.push_back(Edge{true, false, s.central[a], wc});
            break;
        }
    }
    if (out.empty() && solve && wanted.splitEnd) {
        std::vector<D4> solved{s.central[a], s.central[c]};
        SolveRefined(f, solved, {1}, {SolveSpan{a, c, 0, 1}});
        if (Fits(f, a, c, solved[0], solved[1])) {
            out.push_back(Edge{true, false, solved[0], solved[1]});
        }
    }
    // `a` split: the central slope into `c`.
    const std::size_t before = out.size();
    for (const D4& wa : {s.oneOut[a], chord}) {
        if (wanted.splitStart && Fits(f, a, c, wa, s.central[c])) {
            out.push_back(Edge{false, true, wa, s.central[c]});
            break;
        }
    }
    if (out.size() == before && solve && wanted.splitStart) {
        std::vector<D4> solved{s.central[a], s.central[c]};
        SolveRefined(f, solved, {0}, {SolveSpan{a, c, 0, 1}});
        if (Fits(f, a, c, solved[0], solved[1])) {
            out.push_back(Edge{false, true, solved[0], solved[1]});
        }
    }
    if (!out.empty() || !wanted.splitBoth) {
        return out;
    }
    // Both split, only when no kind above fits.
    for (const D4& wa : {s.oneOut[a], chord}) {
        for (const D4& wc : {s.oneIn[c], chord}) {
            if (Fits(f, a, c, wa, wc)) {
                out.push_back(Edge{false, false, wa, wc});
                return out;
            }
        }
    }
    if (!solve) {
        return out;
    }
    std::vector<D4> solved{s.central[a], s.central[c]};
    SolveRefined(f, solved, {0, 1}, {SolveSpan{a, c, 0, 1}});
    if (Fits(f, a, c, solved[0], solved[1])) {
        out.push_back(Edge{false, false, solved[0], solved[1]});
    }
    return out;
}

/// A key the search keeps, with its two slopes.
struct PathKey {
    u32 key = 0;
    D4 in{};
    D4 out{};
    bool whole = true;
};

/// The way into a key with its in-slope central (0) or not (1).
struct Step {
    f64 cost = kInfeasible;
    u32 from = ~0u;
    u8 fromState = 0;
    bool outCentral = false;
    D4 out{};
    D4 in{};
};

/// The shortest path over the track's keys (§5.2): a key costs 1 and a split
/// one 0.5 more; the first and last are never split. False when some span
/// fits in no kind, or the run is cancelled.
///
/// A span is fitted only where it could shorten the path into its end. On a
/// track whose long spans all fit, a still one or any at a wide tolerance,
/// every pair of keys would be fitted over every check between them, which
/// grows with the cube of the keys. Arriving split is no use at the price of
/// arriving whole: every way on costs at least as much.
bool Search(Fit& f, std::vector<PathKey>& path, bool solve = true) {
    const u32 n = static_cast<u32>(f.t.orig.size());
    std::vector<std::array<Step, 2>> best(n);
    best[0][0].cost = 1.0;
    for (u32 j = 1; j < n; ++j) {
        u32 misses = 0;
        for (u32 i = j; i-- > 0;) {
            if (Stopped(f)) {
                return false;
            }
            const bool reached = best[i][0].cost < kInfeasible || best[i][1].cost < kInfeasible;
            const f64 splitCost = i != 0 ? kSplitCost : 0.0;
            const f64 leastWhole = std::min(best[i][0].cost, best[i][1].cost + splitCost) + 1.0;
            const f64 leastSplit = std::min(best[i][0].cost, best[i][1].cost) + splitCost + 1.0;
            const f64 intoWhole = best[j][0].cost;
            const f64 intoSplit = std::min(best[j][0].cost, best[j][1].cost);
            const Wanted wanted{leastWhole < intoSplit, leastSplit < intoWhole, leastSplit < intoSplit};
            const bool useful = leastWhole < intoWhole;
            const std::vector<Edge> edges = reached && useful ? Edges(f, i, j, solve, wanted) : std::vector<Edge>{};
            if (edges.empty()) {
                // Only a span no kind fits is a miss, not one left unfitted.
                if ((!reached || (useful && wanted.all())) && ++misses >= kMisses) {
                    break;
                }
            } else {
                misses = 0;
                for (const Edge& e : edges) {
                    for (u8 si = 0; si < 2; ++si) {
                        if (!(best[i][si].cost < kInfeasible)) {
                            continue;
                        }
                        const f64 split = i != 0 && !(si == 0 && e.outCentral) ? kSplitCost : 0.0;
                        const f64 cost = best[i][si].cost + split + 1.0;
                        Step& to = best[j][e.inCentral ? 0 : 1];
                        if (cost < to.cost) {
                            to = Step{cost, i, si, e.outCentral, e.out, e.in};
                        }
                    }
                }
            }
            // A key that must stay is never jumped.
            if (f.t.fixed[i] != 0) {
                break;
            }
        }
    }
    u8 s = best[n - 1][0].cost <= best[n - 1][1].cost ? 0 : 1;
    if (Stopped(f) || !(best[n - 1][s].cost < kInfeasible)) {
        return false;
    }
    path.clear();
    PathKey cur;
    cur.key = n - 1;
    bool inCentral = s == 0;
    for (u32 j = n - 1;;) {
        if (j == 0) {
            path.push_back(cur);
            break;
        }
        const Step& step = best[j][s];
        cur.in = step.in;
        cur.whole = cur.whole && inCentral;
        path.push_back(cur);
        PathKey prev;
        prev.key = step.from;
        prev.out = step.out;
        prev.whole = step.outCentral;
        inCentral = step.fromState == 0;
        j = step.from;
        s = step.fromState;
        cur = prev;
    }
    std::reverse(path.begin(), path.end());
    path.front().in = path.front().out;
    path.front().whole = true;
    path.back().out = path.back().in;
    path.back().whole = true;
    return true;
}

/// Each split key tried with one slope for both its spans, solved with the
/// facing slopes of a neighbour that is split or an end (§5.5).
void Heal(Fit& f, std::vector<PathKey>& path) {
    const std::size_t last = path.size() - 1;
    for (u32 pass = 0; pass < kHealPasses; ++pass) {
        for (std::size_t k = 1; k < last; ++k) {
            PathKey& key = path[k];
            if (key.whole) {
                continue;
            }
            if (Stopped(f)) {
                return;
            }
            PathKey& p = path[k - 1];
            PathKey& n = path[k + 1];
            if (AtEdge(f, p.key, key.key) || AtEdge(f, key.key, n.key)) {
                continue;
            }
            std::vector<D4> slopes{p.out, f.slopes.central[key.key], n.in};
            std::vector<u32> free{1};
            if (k - 1 == 0 || !p.whole) {
                free.push_back(0);
            }
            if (k + 1 == last || !n.whole) {
                free.push_back(2);
            }
            SolveRefined(f, slopes, free, {SolveSpan{p.key, key.key, 0, 1}, SolveSpan{key.key, n.key, 1, 2}});
            if (Fits(f, p.key, key.key, slopes[0], slopes[1]) && Fits(f, key.key, n.key, slopes[1], slopes[2])) {
                p.out = slopes[0];
                key.in = key.out = slopes[1];
                key.whole = true;
                n.in = slopes[2];
            }
        }
    }
    path.front().in = path.front().out;
    path.back().out = path.back().in;
}

/// A looping track whose first and last keys read alike: its two end slopes
/// solved as one, so the wrap has no corner (§5.9). Kept where both end spans
/// still fit; the facing slope of a split neighbour moves with it.
void Seam(Fit& f, std::vector<PathKey>& path) {
    const std::size_t last = path.size() - 1;
    const D4& first = f.v[path.front().key];
    const D4& end = f.v[path.back().key];
    const D4 gap = Minus(first, end);
    const f64 size = std::max({1.0, std::sqrt(QDot(first, first)), std::sqrt(QDot(end, end))});
    if (std::sqrt(QDot(gap, gap)) > 1e-5 * size) {
        return;
    }
    std::vector<D4> slopes{Scale(Plus(path.front().out, path.back().in), 0.5), path[1].in, path[last - 1].out};
    std::vector<u32> free{0};
    std::vector<SolveSpan> spans;
    if (last == 1) {
        spans.push_back(SolveSpan{path[0].key, path[1].key, 0, 0});
    } else {
        if (!path[1].whole) {
            free.push_back(1);
        }
        if (!path[last - 1].whole) {
            free.push_back(2);
        }
        spans.push_back(SolveSpan{path[0].key, path[1].key, 0, 1});
        spans.push_back(SolveSpan{path[last - 1].key, path[last].key, 2, 0});
    }
    SolveRefined(f, slopes, free, spans);
    if (WorstCost(f, slopes, spans) > 1.0) {
        return;
    }
    path.front().in = path.front().out = slopes[0];
    path.back().in = path.back().out = slopes[0];
    if (last > 1) {
        path[1].in = slopes[1];
        path[last - 1].out = slopes[2];
    }
}

/// What the path stores: 2 a whole key, 3 a split one (§5.7).
u64 Stored(const std::vector<PathKey>& path, u64& split) {
    u64 stored = 0;
    split = 0;
    for (std::size_t k = 0; k < path.size(); ++k) {
        const bool end = k == 0 || k + 1 == path.size();
        stored += end || path[k].whole ? 2 : 3;
        split += end || path[k].whole ? 0 : 1;
    }
    return stored;
}

/// The key inside @p a to @p c that the span on central slopes misses most,
/// in the track's own units: where the screen's split adds one.
u32 WorstKey(const Fit& f, u32 a, u32 c) {
    const f64 h = SpanSeconds(f, a, c);
    const f64 length = static_cast<f64>(f.t.orig[c].ms - f.t.orig[a].ms);
    u32 worst = (a + c) / 2;
    f64 most = -1.0;
    for (u32 k = a + 1; k < c; ++k) {
        const f64 s = static_cast<f64>(f.t.orig[k].ms - f.t.orig[a].ms) / length;
        const D4 read = ReadD(f.t.quat, f.v[a], f.v[c], f.slopes.central[a], f.slopes.central[c], h, s);
        const D4 miss = Minus(read, f.v[k]);
        const f64 by = f.t.quat ? 1.0 - std::fabs(QDot(QUnit(read), QUnit(f.v[k]))) : QDot(miss, miss);
        if (by > most) {
            most = by;
            worst = k;
        }
    }
    return worst;
}

/// §6's screen: false where a cheap fit says the full one would not pay. A
/// split on central slopes, a key added where a span misses, past
/// `kScreenKeys` of the worth in keys; or the search on data slopes alone past
/// `kScreenValues` of it in stored values.
bool Promising(Fit& f, f64 worth) {
    const u32 n = static_cast<u32>(f.t.orig.size());
    const f64 keys = kScreenKeys * worth * static_cast<f64>(n);
    std::vector<u32> kept{0, n - 1};
    for (bool missed = true; missed;) {
        missed = false;
        std::vector<u32> next{kept.front()};
        for (std::size_t k = 0; k + 1 < kept.size(); ++k) {
            const u32 a = kept[k];
            const u32 c = kept[k + 1];
            if (Stopped(f)) {
                return false;
            }
            if (c - a > 1 && !Fits(f, a, c, f.slopes.central[a], f.slopes.central[c])) {
                next.push_back(WorstKey(f, a, c));
                missed = true;
            }
            next.push_back(c);
        }
        kept = std::move(next);
        if (static_cast<f64>(kept.size()) > keys) {
            return false;
        }
    }
    std::vector<PathKey> path;
    if (!Search(f, path, false)) {
        return false;
    }
    u64 split = 0;
    return static_cast<f64>(Stored(path, split)) <= kScreenValues * worth * static_cast<f64>(n);
}

/// The path into the track's keys, and a node's poses after it: what its
/// children are fitted against.
void Commit(Fit& f, const std::vector<PathKey>& path) {
    Track& t = f.t;
    t.kept.assign(t.orig.size(), 0);
    for (const PathKey& key : path) {
        t.kept[key.key] = 1;
        t.cur[key.key] = KeyAt(f, key.key);
    }
    for (std::size_t k = 0; k + 1 < path.size(); ++k) {
        const u32 a = path[k].key;
        const u32 c = path[k + 1].key;
        const auto [ka, kc] = SpanKeys(f, a, c, path[k].out, path[k + 1].in);
        t.cur[a].out = ka.out;
        t.cur[c].in = kc.in;
        t.next[a] = c;
        t.prev[c] = a;
        if (t.kind == Kind::Node) {
            NodeCost(f.w, f.ctx, t, ka, kc, true);
        }
    }
    FKey& first = t.cur[path.front().key];
    FKey& end = t.cur[path.back().key];
    first.in = t.quat ? first.value : first.out;
    end.out = t.quat ? end.value : end.in;
}

/// Lines: a rotation's are `Slerp`.
bool IsLinear(Interpolation interp) {
    return interp == Interpolation::Linear || interp == Interpolation::Slerp;
}

/// A track the fit may lift (§4.3): under the StarCraft II rule, or the
/// Warcraft III one, whose channels `FitWc3` decides across the clips.
bool Liftable(const Track& t) {
    if (!t.reducible || t.kind == Kind::Exact || t.type == geom::AttrType::U32 || t.rule == ReadRule::Wow) {
        return false;
    }
    if (!IsLinear(t.stored) || !IsLinear(t.origInterp) || t.orig.size() < 4) {
        return false;
    }
    for (std::size_t k = 1; k < t.orig.size(); ++k) {
        if (t.orig[k].ms <= t.orig[k - 1].ms) {
            return false;
        }
        // The game lerps a pair in opposite hemispheres through the origin.
        if (t.quat && t.rule == ReadRule::Sc2 && QDot(ToD(t.orig[k - 1].value), ToD(t.orig[k].value)) < 0.0) {
            return false;
        }
    }
    return true;
}

/// A lifted track into its sub-track (§5.8): the kept keys, three values a key.
void WriteLifted(Clip& clip, const Track& t, Interpolation vectors) {
    SubTrack& sub = clip.containers[t.container].subTracks[t.index];
    const std::size_t size = geom::AttrTypeSize(t.type);
    const std::size_t floats = kFloatsOf(t.type);
    const bool bezier = !t.quat && vectors == Interpolation::Bezier;
    std::vector<i32> of(sub.times.size(), -1);
    for (std::size_t k = 0; k < t.cur.size(); ++k) {
        const i32 source = t.cur[k].source;
        if (source >= 0 && static_cast<std::size_t>(source) < of.size()) {
            of[static_cast<std::size_t>(source)] = static_cast<i32>(k);
        }
    }
    std::vector<std::size_t> stay;
    for (std::size_t s = 0; s < of.size(); ++s) {
        if (of[s] < 0 || t.kept[static_cast<std::size_t>(of[s])] != 0) {
            stay.push_back(s);
        }
    }
    const auto raw = [&](std::size_t s) {
        FValue v{};
        std::memcpy(v.data(), sub.values.data() + s * size, size);
        return v;
    };
    std::vector<f32> times;
    std::vector<u8> values;
    for (std::size_t i = 0; i < stay.size(); ++i) {
        const std::size_t s = stay[i];
        FValue value{};
        FValue in{};
        FValue out{};
        if (of[s] >= 0) {
            const FKey& k = t.cur[static_cast<std::size_t>(of[s])];
            value = k.value;
            in = k.in;
            out = k.out;
        } else {
            // A key no rule reads stays, with tangents on its chords.
            value = raw(s);
            const FValue before = i > 0 ? (of[stay[i - 1]] >= 0 ? t.cur[static_cast<std::size_t>(of[stay[i - 1]])].value
                                                                 : raw(stay[i - 1]))
                                        : value;
            const FValue after = i + 1 < stay.size()
                                     ? (of[stay[i + 1]] >= 0 ? t.cur[static_cast<std::size_t>(of[stay[i + 1]])].value
                                                             : raw(stay[i + 1]))
                                     : value;
            for (std::size_t c = 0; c < floats; ++c) {
                in[c] = t.quat ? value[c] : value[c] - before[c];
                out[c] = t.quat ? value[c] : after[c] - value[c];
            }
        }
        if (bezier) {
            for (std::size_t c = 0; c < floats; ++c) {
                in[c] = value[c] - in[c] / 3.0f;
                out[c] = value[c] + out[c] / 3.0f;
            }
        }
        times.push_back(sub.times[s]);
        for (const FValue* part : {&value, &in, &out}) {
            const u8* bytes = reinterpret_cast<const u8*>(part->data());
            values.insert(values.end(), bytes, bytes + size);
        }
    }
    sub.interp = bezier ? Interpolation::Bezier : Interpolation::Hermite;
    sub.times = std::move(times);
    sub.values = std::move(values);
    sub.tcb.clear();
}

// ---- One clip ---------------------------------------------------------------------------

/// What every clip's fit reads and none writes.
struct Shared {
    const Document& document;
    u32 model;
    const Animator::Rests& rests;
    const std::vector<MeshData>& meshes;
    u32 nodes;
    const Skeleton& sk;
    f64 epsilon;
    f64 height;
    const std::set<u32>& agreeing;
    const KeyReduceOptions& reduce;
    const CurveFitOptions& options;
};

/// One track tried: what it stored, and whether it was lifted.
struct Tally {
    u32 node = kInvalidNode;
    u32 container = 0;
    u32 track = 0; ///< Of `container`'s sub-tracks.
    bool lifted = false;
    u64 split = 0;
    u64 valuesBefore = 0;
    u64 valuesAfter = 0;
};

/// Each node's share of ε (§4.4), from the nodes with a track tried: its
/// place `j` down its chain over the longest chain `D` through it.
std::vector<f64> Shares(const Skeleton& sk, const std::vector<u8>& scoped) {
    const std::size_t count = sk.order.parent.size();
    std::vector<u32> place(count, 0);
    std::vector<u32> below(count, 0);
    for (const u32 n : sk.order.order) {
        const u32 p = sk.order.parent[n];
        place[n] = scoped[n] + (p < count ? place[p] : 0);
    }
    for (std::size_t i = sk.order.order.size(); i-- > 0;) {
        const u32 n = sk.order.order[i];
        const u32 p = sk.order.parent[n];
        if (p < count) {
            below[p] = std::max(below[p], scoped[n] + below[n]);
        }
    }
    std::vector<f64> out(count, 1.0);
    for (std::size_t n = 0; n < count; ++n) {
        const f64 depth = static_cast<f64>(place[n] + below[n]);
        if (scoped[n] != 0 && depth > 0.0) {
            out[n] = static_cast<f64>(place[n]) / depth;
        }
    }
    return out;
}

/// Told a track's keys as each is done with.
using KeysDone = std::function<void(u64)>;

/// Fits clip @p clip's tracks at @p share of ε and writes the lifted ones to
/// @p own; false when cancelled, @p own then as it was.
bool FitClip(const Shared& shared, Clip& own, u32 clip, f64 share, std::vector<Tally>& tallies,
             const KeysDone& keysDone) {
    const CurveFitOptions& options = shared.options;
    Animator animator(shared.document, shared.model, shared.rests);
    animator.keepTracksPrepared();
    animator.normaliseRotations();
    BuildFlags flags;
    flags.denseChecks = true;
    flags.turns = true;
    ClipWork w = BuildClip(shared.document, shared.model, clip, animator, shared.agreeing, shared.reduce, flags);
    Context base;
    base.sk = &shared.sk;
    base.animator = &animator;
    base.epsilon = shared.epsilon * share;
    base.measure = KeyReduceOptions::Measure::Skeleton;
    base.cancelled = &options.cancelled;

    const Skeleton& sk = shared.sk;
    const std::size_t count = sk.order.parent.size();
    std::vector<u32> order;
    std::vector<u8> scoped(count, 0);
    for (u32 i = 0; i < w.tracks.size(); ++i) {
        const Track& t = w.tracks[i];
        if (Liftable(t)) {
            order.push_back(i);
            if (t.kind == Kind::Node && t.node < count) {
                scoped[t.node] = 1;
            }
        }
    }
    const std::vector<f64> shares = Shares(sk, scoped);
    std::vector<u32> rank(count, 0);
    for (std::size_t i = 0; i < sk.order.order.size(); ++i) {
        rank[sk.order.order[i]] = static_cast<u32>(i);
    }
    std::stable_sort(order.begin(), order.end(), [&](u32 a, u32 b) {
        const Track& x = w.tracks[a];
        const Track& y = w.tracks[b];
        const u32 rx = x.kind == Kind::Node && x.node < count ? rank[x.node] : ~0u;
        const u32 ry = y.kind == Kind::Node && y.node < count ? rank[y.node] : ~0u;
        return rx < ry;
    });

    std::vector<u32> lifted;
    for (const u32 index : order) {
        Track& t = w.tracks[index];
        Tally tally;
        tally.node = t.kind == Kind::Node ? t.node : kInvalidNode;
        tally.container = t.container;
        tally.track = t.index;
        tally.valuesBefore = t.orig.size();
        tally.valuesAfter = tally.valuesBefore;
        Fit f = FitOf(w, base, shares, t, options.refine);
        f.slopes = ReadSlopes(t, f.v);
        t.interp = Interpolation::Hermite;
        t.refit = true;
        std::vector<PathKey> path;
        bool pays = (!options.screen || Promising(f, options.worthShare)) && Search(f, path);
        if (f.cancelled) {
            return false;
        }
        if (pays) {
            Heal(f, path);
            if (shared.document.clips[clip].looping) {
                Seam(f, path);
            }
            u64 split = 0;
            const u64 stored = Stored(path, split);
            pays = static_cast<f64>(stored) <= options.worthShare * static_cast<f64>(t.orig.size());
            if (pays) {
                Commit(f, path);
                tally.lifted = true;
                tally.split = split;
                tally.valuesAfter = stored;
                lifted.push_back(index);
            }
        }
        if (!pays) {
            t.interp = t.origInterp;
            t.refit = false;
        }
        tallies.push_back(tally);
        keysDone(t.orig.size());
    }
    for (const u32 index : lifted) {
        WriteLifted(own, w.tracks[index], options.vectors);
    }
    return true;
}

/// The nodes that feed the stages standing a node over @p limit in
/// @p measured: what each reads and what it turns, and with @p above every
/// node over those, which makes what the stages read the clip's own. A stage
/// magnifies what its nodes move: a leg all but straight turns over for a
/// hair at its goal, so its tracks have to be exact where the rest need not.
std::vector<u8> FeedsOver(const Model& owner, const Skeleton& sk, const Measured& measured, f64 limit, bool above) {
    const std::size_t count = sk.order.parent.size();
    std::vector<u8> out(count, 0);
    std::vector<u8> over(count, 0);
    for (std::size_t n = 0; n < count && n < measured.nodeMax.size(); ++n) {
        over[n] = measured.nodeMax[n] > limit ? 1 : 0;
    }
    for (std::size_t i = sk.order.order.size(); i-- > 0;) {
        const u32 n = sk.order.order[i];
        const u32 parent = sk.order.parent[n];
        if (parent < count && over[n] != 0) {
            over[parent] = 1;
        }
    }
    const auto anyOf = [&](const PoseStage& stage, const std::vector<u8>& marked) {
        return std::any_of(stage.driven.begin(), stage.driven.end(),
                           [&](u32 node) { return node < count && marked[node] != 0; });
    };
    // A stage may turn what another is fed by: until none adds one.
    std::vector<u8> taken(owner.poseStages.size(), 0);
    for (bool added = true; added;) {
        added = false;
        for (std::size_t s = 0; s < owner.poseStages.size(); ++s) {
            const PoseStage& stage = owner.poseStages[s];
            const std::vector<u32> read = StageReadNodes(owner, stage);
            if (taken[s] != 0 || !stage.enabled || read.empty() || !(anyOf(stage, over) || anyOf(stage, out))) {
                continue;
            }
            taken[s] = 1;
            added = true;
            for (const std::vector<u32>* nodes : {&stage.driven, &read}) {
                for (const u32 node : *nodes) {
                    for (u32 n = node; n < count && out[n] == 0; n = above ? sk.order.parent[n] : kInvalidNode) {
                        out[n] = 1;
                    }
                }
            }
        }
    }
    return out;
}

/// Those of @p tallies whose tracks are on @p nodes no longer lifted; false
/// where none was. @p clip holds their sub-tracks.
bool LeaveLines(const Model& owner, const std::vector<u8>& nodes, const std::vector<SubTrackContainer>& clip,
                std::vector<Tally>& tallies) {
    bool any = false;
    for (Tally& tally : tallies) {
        const AnimChannel* channel =
            owner.animChannels.find(clip[tally.container].subTracks[tally.track].channel);
        if (tally.lifted && channel != nullptr && channel->target.kind == TrackTarget::Kind::Node &&
            channel->target.node < nodes.size() && nodes[channel->target.node] != 0) {
            tally.lifted = false;
            tally.split = 0;
            tally.valuesAfter = tally.valuesBefore;
            any = true;
        }
    }
    return any;
}

struct ClipOutcome {
    Measured measured;
    bool repaired = false;
    bool kept = false;
    std::vector<Tally> tallies;
};

/// The times a clip is checked at, and its poses there as @p pose gives them
/// before the fit: @p times, and every millisecond between two of them across
/// which something a stage turns moves by more than ε. A leg coming straight
/// can turn over and back between two samples that show nothing of it.
template <class PoseAtTimes>
std::vector<std::vector<Matrix44f>> CheckedPoses(const Shared& shared, bool staged, std::vector<i32>& times,
                                                 const PoseAtTimes& pose) {
    std::vector<std::vector<Matrix44f>> was = pose(times);
    std::vector<u32> turned;
    for (const PoseStage& stage : shared.document.models[shared.model].poseStages) {
        if (staged && stage.enabled) {
            turned.insert(turned.end(), stage.driven.begin(), stage.driven.end());
        }
    }
    std::vector<i32> added;
    for (std::size_t i = 0; i + 1 < times.size(); ++i) {
        if (std::any_of(turned.begin(), turned.end(), [&](u32 node) {
                return node < was[i].size() && node < was[i + 1].size() &&
                       BoundError(shared.sk, node, was[i][node], was[i + 1][node]) > shared.epsilon;
            })) {
            for (i32 ms = times[i] + 1; ms < times[i + 1]; ++ms) {
                added.push_back(ms);
            }
        }
    }
    std::vector<std::vector<Matrix44f>> between = pose(added);
    for (std::size_t i = 0; i < added.size(); ++i) {
        times.push_back(added[i]);
        was.push_back(std::move(between[i]));
    }
    return was;
}

/// One clip fitted and checked against the skinned mesh, posed through the
/// stages where any runs (§4.5). Where it is over, what feeds a stage that
/// stands a node over keeps its lines (§15.7); then the clip again at ε/2, and
/// left linear where that is over too (§4.2).
/// @p again is told before the second fit: its keys are all to do once more.
ClipOutcome FitCheckedClip(const Shared& shared, Clip& own, u32 c, const KeysDone& keysDone,
                           const std::function<void()>& again) {
    ClipOutcome out;
    std::vector<i32> dense = DenseTimes(own);
    const StageRunner runner(shared.document, shared.model);
    const StageRunner* stages = runner.empty() ? nullptr : &runner;
    const auto posed = [&](const std::vector<i32>& times) {
        Animator animator(shared.document, shared.model, shared.rests);
        animator.keepTracksPrepared();
        animator.normaliseRotations();
        return Palettes(animator, c, times, stages);
    };
    const std::vector<std::vector<Matrix44f>> was = CheckedPoses(shared, stages != nullptr, dense, posed);
    const auto palettes = [&] { return posed(dense); };
    const std::vector<SubTrackContainer> original = own.containers;
    const f64 slack = shared.epsilon * (1.0 + 1e-3) + 1e-6 * shared.height;
    for (const f64 share : {1.0, 0.5}) {
        if (share != 1.0) {
            own.containers = original;
            again();
        }
        std::vector<Tally> tallies;
        if (!FitClip(shared, own, c, share, tallies, keysDone)) {
            own.containers = original;
            out.kept = true;
            return out;
        }
        out.tallies = std::move(tallies);
        out.measured = Compare(shared.meshes, shared.nodes, was, palettes());
        if (out.measured.maxError <= slack) {
            return out;
        }
        if (stages != nullptr) {
            const Model& owner = shared.document.models[shared.model];
            const Measured over = out.measured;
            for (const bool above : {false, true}) {
                if (LeaveLines(owner, FeedsOver(owner, shared.sk, over, slack, above), original, out.tallies)) {
                    for (const Tally& tally : out.tallies) {
                        if (!tally.lifted) {
                            own.containers[tally.container].subTracks[tally.track] =
                                original[tally.container].subTracks[tally.track];
                        }
                    }
                    out.measured = Compare(shared.meshes, shared.nodes, was, palettes());
                }
                if (out.measured.maxError <= slack) {
                    return out;
                }
            }
        }
        out.repaired = true;
    }
    own.containers = original;
    out.measured = Compare(shared.meshes, shared.nodes, was, palettes());
    out.kept = true;
    for (Tally& tally : out.tallies) {
        tally.lifted = false;
        tally.split = 0;
        tally.valuesAfter = tally.valuesBefore;
    }
    return out;
}

// ---- Warcraft III: a channel decided across the clips (§5.10) ---------------------------

/// A linear sub-track restated as Hermite (or Bezier) on its chords: the same
/// line, or the same slerp. The keys that face @p window's wrap, its first
/// and last inside, take the wrap's chord.
void RestateChords(SubTrack& sub, geom::AttrType type, bool quat, Interpolation vectors, const SampleWindow& window) {
    const std::size_t size = geom::AttrTypeSize(type);
    const std::size_t floats = kFloatsOf(type);
    const std::size_t n = sub.times.size();
    if (n == 0 || sub.values.size() < n * size) {
        return;
    }
    const bool bezier = !quat && vectors == Interpolation::Bezier;
    const auto at = [&](std::size_t k) {
        FValue v{};
        std::memcpy(v.data(), sub.values.data() + k * size, size);
        return v;
    };
    std::size_t first = n;
    std::size_t last = n;
    for (std::size_t k = 0; k < n; ++k) {
        const i32 ms = static_cast<i32>(std::floor(sub.times[k] * 1000.0f + 0.5f));
        if (ms >= window.startMs && ms <= window.endMs) {
            first = first == n ? k : first;
            last = k;
        }
    }
    std::vector<u8> values;
    for (std::size_t k = 0; k < n; ++k) {
        FValue value = at(k);
        FValue in{};
        FValue out{};
        for (std::size_t c = 0; c < floats; ++c) {
            if (quat) {
                in[c] = out[c] = value[c];
                continue;
            }
            const f32 wrap = first < n ? at(first)[c] - at(last)[c] : 0.0f;
            in[c] = k == first ? wrap : k > 0 ? value[c] - at(k - 1)[c] : 0.0f;
            out[c] = k == last ? wrap : k + 1 < n ? at(k + 1)[c] - value[c] : 0.0f;
            if (bezier) {
                in[c] = value[c] - in[c] / 3.0f;
                out[c] = value[c] + out[c] / 3.0f;
            }
        }
        for (const FValue* part : {&value, &in, &out}) {
            const u8* bytes = reinterpret_cast<const u8*>(part->data());
            values.insert(values.end(), bytes, bytes + size);
        }
    }
    sub.interp = bezier ? Interpolation::Bezier : Interpolation::Hermite;
    sub.values = std::move(values);
    sub.tcb.clear();
}

/// A lifted Warcraft III track's two tangents that face the wrap, its first
/// and last keys inside the window, on the wrap's chord (§5.10).
void WrapChords(Track& t, const std::vector<u8>& edge) {
    const std::size_t n = t.cur.size();
    std::size_t first = n;
    std::size_t last = n;
    for (std::size_t k = 0; k < n; ++k) {
        if (edge[k] == 0) {
            first = first == n ? k : first;
            last = k;
        }
    }
    if (first == n) {
        return;
    }
    const std::size_t floats = kFloatsOf(t.type);
    for (std::size_t c = 0; c < floats; ++c) {
        if (t.quat) {
            t.cur[first].in[c] = t.cur[first].value[c];
            t.cur[last].out[c] = t.cur[last].value[c];
        } else {
            const f32 wrap = t.cur[first].value[c] - t.cur[last].value[c];
            t.cur[first].in[c] = wrap;
            t.cur[last].out[c] = wrap;
        }
    }
}

/// A track tried, waiting for its channel's decision.
struct Tried {
    u32 index = 0;
    std::vector<PathKey> path;
    u64 stored = 0;
    u64 split = 0;
    bool found = false;
    bool lifted = false;
};

/// One clip's tracks on one channel, tried and written together.
struct Trial {
    u32 fit = 0; ///< Of the clips in hand.
    u64 keys = 0;
    std::vector<Tried> tracks;
};

/// One clip's side of the Warcraft III fit, kept from node to node.
struct Wc3Clip {
    u32 clip = 0;
    std::unique_ptr<Animator> animator;
    ClipWork w;
    Context base;
    std::vector<f64> shares;
    std::vector<std::vector<u8>> edges; ///< Per track.
    std::vector<u32> lifted;
    std::vector<Tally> tallies;
};

u32 ChannelOf(const Document& document, const Wc3Clip& c, const Track& t) {
    return document.clips[c.clip].containers[t.container].subTracks[t.index].channel;
}

/// The Warcraft III fit (§5.10): down the tree a level at a time, a node's
/// tracks fitted in every clip, its channels one after another, each lifted in
/// every clip or in none, and only then its children. The nodes of a level
/// carry none of each other, so they are fitted side by side. A lifted
/// channel's tracks that are not lifted are restated on their chords; a Step
/// track blocks its channel.
std::vector<ClipOutcome> FitWc3(const Shared& shared, Document& document, const std::vector<u32>& clips) {
    const CurveFitOptions& options = shared.options;
    const Skeleton& sk = shared.sk;
    const std::size_t count = sk.order.parent.size();
    std::vector<ClipOutcome> outcomes(clips.size());
    std::vector<std::unique_ptr<Wc3Clip>> fits(clips.size());
    std::atomic<bool> cancelled{false};
    Parallel(clips.size(), options.threads, [&](std::size_t at) {
        if (cancelled || (options.cancelled && options.cancelled())) {
            cancelled = true;
            return;
        }
        const u32 c = clips[at];
        auto fit = std::make_unique<Wc3Clip>();
        fit->clip = c;
        fit->animator = std::make_unique<Animator>(shared.document, shared.model, shared.rests);
        fit->animator->keepTracksPrepared();
        BuildFlags flags;
        flags.denseChecks = true;
        fit->w = BuildClip(shared.document, shared.model, c, *fit->animator, shared.agreeing, shared.reduce, flags);
        fit->base.sk = &sk;
        fit->base.animator = fit->animator.get();
        fit->base.epsilon = shared.epsilon;
        fit->base.measure = KeyReduceOptions::Measure::Skeleton;
        fit->base.cancelled = &options.cancelled;
        fit->edges.resize(fit->w.tracks.size());
        const SampleWindow window = ClipWindow(document.clips[c], 0, -1);
        std::vector<u8> scoped(count, 0);
        for (u32 i = 0; i < fit->w.tracks.size(); ++i) {
            const Track& t = fit->w.tracks[i];
            if (!Liftable(t)) {
                continue;
            }
            if (t.kind == Kind::Node && t.node < count) {
                scoped[t.node] = 1;
            }
            std::vector<u8>& edge = fit->edges[i];
            for (const FKey& key : t.orig) {
                edge.push_back(key.source < 0 || key.ms < window.startMs || key.ms > window.endMs ? 1 : 0);
            }
        }
        fit->shares = Shares(sk, scoped);
        fits[at] = std::move(fit);
    });
    const auto leaveAll = [&] {
        for (ClipOutcome& outcome : outcomes) {
            outcome.kept = true;
        }
        return outcomes;
    };
    if (cancelled) {
        return leaveAll();
    }
    // Every channel's trials, and the channels in lanes: a node's go one after
    // another, each decided and committed before the next is fitted against it,
    // as the StarCraft II fit commits a node's tracks in turn. Any other
    // channel moves no node, and has a lane of its own.
    std::map<u32, std::vector<Trial>> trials;
    std::map<u32, std::set<u32>> nodeChannels;
    std::vector<std::vector<std::vector<u32>>> levels(1);
    u32 total = 0;
    for (u32 i = 0; i < fits.size(); ++i) {
        for (u32 index = 0; index < fits[i]->w.tracks.size(); ++index) {
            const Track& t = fits[i]->w.tracks[index];
            if (!Liftable(t)) {
                continue;
            }
            const u32 channel = ChannelOf(document, *fits[i], t);
            std::vector<Trial>& of = trials[channel];
            if (t.kind == Kind::Node && t.node < count) {
                nodeChannels[t.node].insert(channel);
            } else if (of.empty()) {
                levels[0].push_back({channel});
            }
            if (of.empty() || of.back().fit != i) {
                of.push_back(Trial{i, 0, {}});
            }
            of.back().tracks.push_back(Tried{index, {}, 0, 0, false, false});
            of.back().keys += t.orig.size();
            total += static_cast<u32>(t.orig.size());
        }
    }
    std::vector<std::size_t> depth(count, 0);
    for (const u32 n : sk.order.order) {
        const u32 parent = sk.order.parent[n];
        depth[n] = parent < count ? depth[parent] + 1 : 0;
        if (const auto found = nodeChannels.find(n); found != nodeChannels.end()) {
            levels.resize(std::max(levels.size(), depth[n] + 1));
            levels[depth[n]].emplace_back(found->second.begin(), found->second.end());
        }
    }
    // Channels a Step sub-track holds in any clip: no curve plays a hold.
    std::set<u32> stepped;
    for (const u32 c : clips) {
        for (const SubTrackContainer& container : document.clips[c].containers) {
            for (const SubTrack& sub : container.subTracks) {
                if (sub.interp == Interpolation::Step) {
                    stepped.insert(sub.channel);
                }
            }
        }
    }
    std::set<u32> liftedChannels;
    std::mutex progressLock;
    u32 done = 0;
    const auto attempt = [&](Trial& trial) {
        Wc3Clip& c = *fits[trial.fit];
        for (Tried& tried : trial.tracks) {
            Track& t = c.w.tracks[tried.index];
            Fit f = FitOf(c.w, c.base, c.shares, t, options.refine, &c.edges[tried.index]);
            f.slopes = ReadSlopes(t, f.v);
            t.interp = Interpolation::Hermite;
            t.refit = true;
            tried.found = (!options.screen || Promising(f, options.worthShare)) && Search(f, tried.path);
            if (tried.found) {
                Heal(f, tried.path);
                tried.stored = Stored(tried.path, tried.split);
            }
            if (Stopped(f)) {
                cancelled = true;
                return;
            }
        }
        if (options.progress) {
            const std::lock_guard<std::mutex> lock(progressLock);
            done += static_cast<u32>(trial.keys);
            options.progress(done, total);
        }
    };
    const auto settle = [&](Trial& trial, bool channelLifted) {
        Wc3Clip& c = *fits[trial.fit];
        for (Tried& tried : trial.tracks) {
            Track& t = c.w.tracks[tried.index];
            tried.lifted = channelLifted && tried.found && tried.stored < t.orig.size();
            if (!tried.lifted) {
                t.interp = t.origInterp;
                t.refit = false;
                continue;
            }
            Fit f = FitOf(c.w, c.base, c.shares, t, options.refine, &c.edges[tried.index]);
            Commit(f, tried.path);
            WrapChords(t, c.edges[tried.index]);
        }
    };
    for (const std::vector<std::vector<u32>>& lanes : levels) {
        for (std::size_t round = 0;; ++round) {
            std::vector<std::pair<u32, Trial*>> now;
            for (const std::vector<u32>& lane : lanes) {
                if (round < lane.size()) {
                    for (Trial& trial : trials[lane[round]]) {
                        now.push_back({lane[round], &trial});
                    }
                }
            }
            if (now.empty()) {
                break;
            }
            // The longest first, so none is left to run on alone.
            std::stable_sort(now.begin(), now.end(),
                             [](const auto& a, const auto& b) { return a.second->keys > b.second->keys; });
            Parallel(now.size(), options.threads, [&](std::size_t i) {
                if (!cancelled) {
                    attempt(*now[i].second);
                }
            });
            if (cancelled) {
                return leaveAll();
            }
            // A channel's total, each track at the better of its lift and its keys.
            for (const std::vector<u32>& lane : lanes) {
                if (round >= lane.size() || stepped.count(lane[round]) != 0) {
                    continue;
                }
                f64 stored = 0.0;
                f64 linear = 0.0;
                for (const Trial& trial : trials[lane[round]]) {
                    for (const Tried& tried : trial.tracks) {
                        const f64 keys = static_cast<f64>(fits[trial.fit]->w.tracks[tried.index].orig.size());
                        stored += tried.found ? std::min(static_cast<f64>(tried.stored), keys) : keys;
                        linear += keys;
                    }
                }
                if (linear > 0.0 && stored <= options.worthShare * linear) {
                    liftedChannels.insert(lane[round]);
                }
            }
            Parallel(now.size(), options.threads,
                     [&](std::size_t i) { settle(*now[i].second, liftedChannels.count(now[i].first) != 0); });
        }
    }
    for (const auto& [channel, of] : trials) {
        for (const Trial& trial : of) {
            Wc3Clip& c = *fits[trial.fit];
            for (const Tried& tried : trial.tracks) {
                const Track& t = c.w.tracks[tried.index];
                Tally tally;
                tally.node = t.kind == Kind::Node ? t.node : kInvalidNode;
                tally.container = t.container;
                tally.track = t.index;
                tally.lifted = tried.lifted;
                tally.split = tried.lifted ? tried.split : 0;
                tally.valuesBefore = t.orig.size();
                tally.valuesAfter = tried.lifted ? tried.stored : tally.valuesBefore;
                c.tallies.push_back(tally);
                if (tried.lifted) {
                    c.lifted.push_back(tried.index);
                }
            }
        }
    }
    // Written, and checked against the skinned mesh; a clip over ε keeps its
    // lines, restated on their chords where its channel was lifted.
    const StageRunner runner(shared.document, shared.model);
    const StageRunner* stages = runner.empty() ? nullptr : &runner;
    const f64 slack = shared.epsilon * (1.0 + 1e-3) + 1e-6 * shared.height;
    Parallel(fits.size(), options.threads, [&](std::size_t i) {
        Wc3Clip& c = *fits[i];
        Clip& own = document.clips[c.clip];
        std::vector<i32> dense = DenseTimes(own);
        const auto posed = [&](const std::vector<i32>& times) {
            Animator animator(shared.document, shared.model, shared.rests);
            animator.keepTracksPrepared();
            return Palettes(animator, c.clip, times, stages);
        };
        const std::vector<std::vector<Matrix44f>> was = CheckedPoses(shared, stages != nullptr, dense, posed);
        const auto palettes = [&] { return posed(dense); };
        const std::vector<SubTrackContainer> original = own.containers;
        const SampleWindow window = ClipWindow(own, 0, -1);
        const auto restate = [&](const std::vector<u32>& keep) {
            for (u32 k = 0; k < own.containers.size(); ++k) {
                for (u32 s = 0; s < own.containers[k].subTracks.size(); ++s) {
                    SubTrack& sub = own.containers[k].subTracks[s];
                    const bool written = std::any_of(keep.begin(), keep.end(), [&](u32 index) {
                        return c.w.tracks[index].container == k && c.w.tracks[index].index == s;
                    });
                    const AnimChannel* channel = shared.document.models[shared.model].animChannels.find(sub.channel);
                    if (!written && channel != nullptr && liftedChannels.count(sub.channel) != 0 &&
                        IsLinear(sub.interp)) {
                        RestateChords(sub, channel->valueType, channel->valueType == geom::AttrType::Quat,
                                      options.vectors, window);
                    }
                }
            }
        };
        ClipOutcome& out = outcomes[i];
        out.tallies = std::move(c.tallies);
        const auto write = [&] {
            own.containers = original;
            std::vector<u32> keep;
            for (const u32 index : c.lifted) {
                const Track& t = c.w.tracks[index];
                if (std::any_of(out.tallies.begin(), out.tallies.end(), [&](const Tally& tally) {
                        return tally.lifted && tally.container == t.container && tally.track == t.index;
                    })) {
                    WriteLifted(own, t, options.vectors);
                    keep.push_back(index);
                }
            }
            restate(keep);
            out.measured = Compare(shared.meshes, shared.nodes, was, palettes());
        };
        write();
        // What feeds a stage that stands a node over, as `FitCheckedClip`.
        const Model& owner = shared.document.models[shared.model];
        const Measured over = out.measured;
        for (const bool above : {false, true}) {
            if (stages != nullptr && out.measured.maxError > slack &&
                LeaveLines(owner, FeedsOver(owner, shared.sk, over, slack, above), original, out.tallies)) {
                write();
            }
        }
        if (out.measured.maxError > slack) {
            own.containers = original;
            restate({});
            out.measured = Compare(shared.meshes, shared.nodes, was, palettes());
            out.kept = true;
            for (Tally& tally : out.tallies) {
                tally.lifted = false;
                tally.split = 0;
                tally.valuesAfter = tally.valuesBefore;
            }
        }
    });
    return outcomes;
}

void AddTally(CurveFitRow& row, const Tally& tally) {
    row.splitKeys += tally.split;
    (tally.lifted ? row.tracksLifted : row.tracksLeft) += 1;
}

f32 Rms(f64 squared, f64 weight) {
    return weight > 0.0 ? static_cast<f32>(std::sqrt(squared / weight)) : 0.0f;
}

} // namespace

CurveFitReport FitCurves(Document& document, u32 model, const CurveFitOptions& options) {
    CurveFitReport report;
    if (model >= document.models.size()) {
        return report;
    }
    const Model& owner = document.models[model];
    const f64 height = ModelHeight(owner);
    const f64 epsilon = options.tolerance > 0.0f    ? static_cast<f64>(options.tolerance)
                        : options.heightShare > 0.0f ? options.heightShare * height
                                                     : 0.005 * height;
    report.tolerance = static_cast<f32>(epsilon);
    // Under Warcraft III a channel is lifted in every clip or in none (§5.10).
    const bool wc3 = std::any_of(document.clips.begin(), document.clips.end(), [&](const Clip& clip) {
        return clip.model == model && clip.readRule == ReadRule::Wc3;
    });
    const std::vector<u32> clips = ClipsOf(document, model, wc3 ? std::vector<u32>{} : options.clips);
    if (clips.empty() || !(epsilon > 0.0)) {
        return report;
    }
    KeyReduceOptions reduce;
    reduce.floorShare = options.floorShare;
    reduce.importantShare = options.importantShare;
    reduce.refitTangents = false;
    reduce.clips = wc3 ? std::vector<u32>{} : options.clips;
    reduce.channels = options.channels;
    reduce.clipChannels = options.clipChannels;
    reduce.kept = options.kept;
    reduce.companions = options.companions;
    const KeyCounts before = CountsOf(document, model, clips);
    const std::set<u32> agreeing = AgreeingChannels(document, model);
    const std::vector<MeshData> meshes = MeshesOf(owner);
    const Animator shape(document, model);
    const Skeleton sk = SkeletonOf(document, model, shape, height, reduce);
    const u32 nodes = owner.nodes.size();
    // Found once, as `ReduceKeys` finds them: a lift empties no sub-track.
    const Animator::Rests rests = shape.resolveRests();
    const Shared shared{document, model, rests, meshes, nodes, sk, epsilon, height, agreeing, reduce, options};

    std::vector<ClipOutcome> outcomes(clips.size());
    std::mutex progressLock;
    // In keys, as they go: one long animation can be most of the work.
    u64 total = std::max<u64>(1, std::accumulate(before.clips.begin(), before.clips.end(), u64{0}));
    u64 done = 0;
    std::vector<std::size_t> order(clips.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return before.clips[a] > before.clips[b]; });
    if (wc3) {
        outcomes = FitWc3(shared, document, clips);
        order.clear();
    }
    Parallel(order.size(), options.threads, [&](std::size_t at) {
        const std::size_t i = order[at];
        if (options.cancelled && options.cancelled()) {
            outcomes[i].kept = true;
            return;
        }
        u64 left = before.clips[i];
        const KeysDone keysDone = [&](u64 keys) {
            const u64 told = std::min(keys, left);
            left -= told;
            if (options.progress && told > 0) {
                const std::lock_guard<std::mutex> lock(progressLock);
                done += told;
                options.progress(static_cast<u32>(done), static_cast<u32>(total));
            }
        };
        const auto again = [&] {
            keysDone(left);
            left = before.clips[i];
            const std::lock_guard<std::mutex> lock(progressLock);
            total += left;
        };
        outcomes[i] = FitCheckedClip(shared, document.clips[clips[i]], clips[i], keysDone, again);
        keysDone(left);
    });

    const KeyCounts after = CountsOf(document, model, clips);
    std::vector<CurveFitRow> nodeRows(nodes);
    std::vector<u8> tried(nodes, 0);
    std::vector<f64> nodeSquared(nodes, 0.0);
    std::vector<f64> nodeWeight(nodes, 0.0);
    f64 squared = 0.0;
    f64 weight = 0.0;
    for (std::size_t i = 0; i < clips.size(); ++i) {
        const ClipOutcome& outcome = outcomes[i];
        if (outcome.repaired && !outcome.kept) {
            report.repaired.push_back(clips[i]);
        }
        if (outcome.kept) {
            report.kept.push_back(clips[i]);
        }
        CurveFitRow row;
        row.index = clips[i];
        row.keysBefore = before.clips[i];
        row.keysAfter = after.clips[i];
        row.maxError = outcome.measured.maxError;
        row.rmsError = Rms(outcome.measured.squared, outcome.measured.weight);
        for (const Tally& tally : outcome.tallies) {
            AddTally(row, tally);
            report.valuesBefore += tally.lifted ? tally.valuesBefore : 0;
            report.valuesAfter += tally.lifted ? tally.valuesAfter : 0;
            if (tally.node < nodes) {
                tried[tally.node] = 1;
                AddTally(nodeRows[tally.node], tally);
            }
        }
        report.keysBefore += row.keysBefore;
        report.keysAfter += row.keysAfter;
        report.splitKeys += row.splitKeys;
        report.tracksLifted += row.tracksLifted;
        report.tracksLeft += row.tracksLeft;
        report.maxError = std::max(report.maxError, row.maxError);
        squared += outcome.measured.squared;
        weight += outcome.measured.weight;
        const Measured& m = outcome.measured;
        for (std::size_t n = 0; n < nodes && n < m.nodeMax.size(); ++n) {
            nodeRows[n].maxError = std::max(nodeRows[n].maxError, m.nodeMax[n]);
            nodeSquared[n] += m.nodeSquared[n];
            nodeWeight[n] += m.nodeWeight[n];
        }
        report.vertexError.resize(std::max(report.vertexError.size(), m.vertexMax.size()));
        for (std::size_t k = 0; k < m.vertexMax.size(); ++k) {
            std::vector<f32>& into = report.vertexError[k];
            into.resize(std::max(into.size(), m.vertexMax[k].size()), 0.0f);
            for (std::size_t v = 0; v < m.vertexMax[k].size(); ++v) {
                into[v] = std::max(into[v], m.vertexMax[k][v]);
            }
        }
        report.clips.push_back(row);
    }
    report.rmsError = Rms(squared, weight);
    for (u32 n = 0; n < nodes; ++n) {
        if (tried[n] == 0) {
            continue;
        }
        CurveFitRow& row = nodeRows[n];
        row.index = n;
        row.keysBefore = before.nodes[n];
        row.keysAfter = after.nodes[n];
        row.rmsError = Rms(nodeSquared[n], nodeWeight[n]);
        report.nodes.push_back(row);
    }
    return report;
}

std::optional<f32> ThinningTolerance(const SubTrack& track, geom::AttrType type, f32 frame) {
    if (!IsLinear(track.interp) || type == geom::AttrType::U32 || !track.wellSized(type)) {
        return std::nullopt;
    }
    const std::size_t size = geom::AttrTypeSize(type);
    const std::size_t floats = size / sizeof(f32);
    const bool quat = type == geom::AttrType::Quat;
    const auto at = [&](std::size_t k) {
        D4 v{};
        for (std::size_t c = 0; c < floats; ++c) {
            f32 x = 0.0f;
            std::memcpy(&x, track.values.data() + k * size + c * sizeof(f32), sizeof(f32));
            v[c] = x;
        }
        return v;
    };
    const f64 slackSeconds = 0.002;
    f64 best = kInfeasible;
    for (std::size_t k = 1; k + 1 < track.times.size(); ++k) {
        const f64 before = static_cast<f64>(track.times[k]) - track.times[k - 1];
        const f64 after = static_cast<f64>(track.times[k + 1]) - track.times[k];
        if (std::fabs(before - frame) > slackSeconds || std::fabs(after - frame) > slackSeconds) {
            continue;
        }
        const f64 s = before / (before + after);
        const D4 a = at(k - 1);
        const D4 b = at(k + 1);
        const D4 v = at(k);
        D4 line = Plus(a, Scale(Minus(quat ? Aligned(a, b) : b, a), s));
        f64 distance = 0.0;
        if (quat) {
            line = QUnit(line);
            distance = 2.0 * std::acos(std::min(1.0, std::fabs(QDot(line, QUnit(v)))));
        } else {
            const D4 d = Minus(v, line);
            distance = std::sqrt(QDot(d, d));
        }
        best = std::min(best, distance);
    }
    return best < kInfeasible ? std::optional<f32>(static_cast<f32>(best)) : std::nullopt;
}

std::optional<f32> ThinnedAt(const Document& document, u32 model, const CurveFitOptions& options) {
    if (model >= document.models.size()) {
        return std::nullopt;
    }
    const Model& owner = document.models[model];
    KeyReduceOptions reduce;
    reduce.floorShare = options.floorShare;
    reduce.importantShare = options.importantShare;
    const Animator shape(document, model);
    const Skeleton sk = SkeletonOf(document, model, shape, ModelHeight(owner), reduce);
    std::vector<f32> found;
    for (const u32 c : ClipsOf(document, model, options.clips)) {
        std::vector<u32> channels = options.channels;
        for (const ClipChannels& scoped : options.clipChannels) {
            if (scoped.clip == c) {
                channels = scoped.channels;
            }
        }
        for (const SubTrackContainer& container : document.clips[c].containers) {
            for (const SubTrack& track : container.subTracks) {
                const AnimChannel* channel = owner.animChannels.find(track.channel);
                if (channel == nullptr || channel->target.kind != TrackTarget::Kind::Node ||
                    channel->target.node >= sk.reach.size() || !InList(channels, track.channel)) {
                    continue;
                }
                const std::optional<f32> bound = ThinningTolerance(track, channel->valueType);
                if (!bound) {
                    continue;
                }
                const bool moves = channel->target.channel == Channel::Translation;
                found.push_back(moves ? *bound : static_cast<f32>(*bound * sk.reach[channel->target.node]));
            }
        }
    }
    if (found.empty()) {
        return std::nullopt;
    }
    std::nth_element(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(found.size() / 2), found.end());
    return found[found.size() / 2];
}

} // namespace wem
} // namespace models
} // namespace whiteout
