// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/rigging/ik.h"

#include <algorithm>
#include <cstddef>
#include <cmath>

namespace whiteout {
namespace models {
namespace wem {

namespace {

/// Below this a length is a point, and a direction from it is noise.
constexpr f32 kTiny = 1e-6f;

// ---- Auto IK, in doubles ---------------------------------------------------------
//
// A drag taken back to the press has to give the press back to 1e-5, and the
// bend comes out of an arccosine that is ill-conditioned exactly where a limb
// is nearly straight. Doubles put that error far below anything a key keeps.

struct D3 {
    f64 x = 0, y = 0, z = 0;
};

D3 operator+(const D3& a, const D3& b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
D3 operator-(const D3& a, const D3& b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
D3 operator*(const D3& a, f64 s) {
    return {a.x * s, a.y * s, a.z * s};
}
f64 Dot(const D3& a, const D3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
D3 Cross(const D3& a, const D3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
f64 Len(const D3& a) {
    return std::sqrt(Dot(a, a));
}
D3 Unit(const D3& a) {
    const f64 l = Len(a);
    return l > 0.0 ? a * (1.0 / l) : D3{};
}
D3 ToD(const Vector3f& v) {
    return {v.x, v.y, v.z};
}
Vector3f ToF(const D3& v) {
    return Vector3f{static_cast<f32>(v.x), static_cast<f32>(v.y), static_cast<f32>(v.z)};
}

/// A rotation, Hamilton's convention: `a * b` turns by `b`, then by `a`.
struct Qd {
    f64 x = 0, y = 0, z = 0, w = 1;
};

Qd operator*(const Qd& a, const Qd& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
Qd Conj(const Qd& q) {
    return {-q.x, -q.y, -q.z, q.w};
}
Qd AxisAngle(const D3& unitAxis, f64 angle) {
    const f64 s = std::sin(angle * 0.5);
    return {unitAxis.x * s, unitAxis.y * s, unitAxis.z * s, std::cos(angle * 0.5)};
}
D3 Turn(const Qd& q, const D3& v) {
    const D3 u{q.x, q.y, q.z};
    const D3 t = Cross(u, v) * 2.0;
    return v + t * q.w + Cross(u, t);
}
Qd ToD(const Quaternion& q) {
    const f64 l = std::sqrt(static_cast<f64>(q.x) * q.x + static_cast<f64>(q.y) * q.y +
                            static_cast<f64>(q.z) * q.z + static_cast<f64>(q.w) * q.w);
    if (l <= 0.0)
        return {};
    return {q.x / l, q.y / l, q.z / l, q.w / l};
}
Quaternion ToF(const Qd& q) {
    return Quaternion{static_cast<f32>(q.x), static_cast<f32>(q.y), static_cast<f32>(q.z),
                      static_cast<f32>(q.w)};
}

/// The shortest turn taking direction @p from onto direction @p to.
Qd BetweenD(const D3& from, const D3& to) {
    const D3 u = Unit(from);
    const D3 v = Unit(to);
    const D3 axis = Cross(u, v);
    const f64 sine = Len(axis);
    const f64 cosine = Dot(u, v);
    if (sine < 1e-12) {
        if (cosine > 0.0)
            return {};
        const D3 seed = std::abs(u.x) < 0.9 ? D3{1, 0, 0} : D3{0, 1, 0};
        return AxisAngle(Unit(Cross(u, seed)), 3.14159265358979323846);
    }
    return AxisAngle(axis * (1.0 / sine), std::atan2(sine, cosine));
}

/// @p angle brought into (-pi, pi].
f64 Wrap(f64 angle) {
    constexpr f64 kTwoPi = 6.28318530717958647692;
    angle = std::fmod(angle, kTwoPi);
    if (angle > kTwoPi * 0.5)
        angle -= kTwoPi;
    if (angle <= -kTwoPi * 0.5)
        angle += kTwoPi;
    return angle;
}

/// Soft reach (§5): a target @p dist from the Upper becomes the distance the End
/// is sent. Nothing changes below the soft zone; inside it the reach eases
/// toward @p length and never arrives. The zone starts at `L − s` or at the
/// press's own reach @p pressed, whichever is further, so a limb pressed nearly
/// straight does not pull in the moment it is grabbed.
f64 SoftReach(f64 dist, f64 pressed, f64 length) {
    const f64 knee = std::max(length * (1.0 - kSoftReach), std::min(pressed, length));
    if (dist <= knee)
        return dist;
    const f64 soft = length - knee;
    if (soft <= length * 1e-9)
        return std::min(dist, length);
    return knee + soft * (1.0 - std::exp(-(dist - knee) / soft));
}

/// Below this fraction of a unit the hinge's direction across the aim line is
/// too short to steer by, and the swivel correction fades out rather than
/// spinning the limb about a line that is nearly the hinge itself.
constexpr f64 kHingeFade = 0.25;

} // namespace

Vector3f Rotate(const Quaternion& q, const Vector3f& v) {
    const Vector3f u{q.x, q.y, q.z};
    const Vector3f t = ::whiteout::cross(u, v) * 2.0f;
    return v + t * q.w + ::whiteout::cross(u, t);
}

// ---- Auto IK ---------------------------------------------------------------------

LimbSolve SolveLimb(const LimbPress& press, const LimbSetup& setup, const IkGoal& goal) {
    LimbSolve solve;
    const D3 upper = ToD(press.upper);
    const D3 lower = ToD(press.lower);
    // A three-joint leg's Hock keeps its bend, so the Lower to the End is one
    // rigid segment and the two-joint solve places it whole (§5).
    const D3 u = lower - upper;
    const D3 v = ToD(press.end) - lower;
    const f64 a = Len(u);
    const f64 b = Len(v);
    const D3 hinge = Unit(ToD(setup.hinge));
    if (a < kTiny || b < kTiny || Len(hinge) < 0.5)
        return solve;
    const f64 length = a + b;

    // Where the End is going, from the Upper. A target on the Upper keeps the
    // way the limb already points: the least surprising non-answer.
    const D3 pressed = u + v;
    const D3 toward = ToD(goal.position) - upper;
    const f64 dist = Len(toward);
    const D3 aim = dist > length * 1e-9 ? toward * (1.0 / dist)
                                        : Unit(Len(pressed) > length * 1e-9 ? pressed : u);
    const f64 reach = SoftReach(dist, Len(pressed), length);

    // The bend. The Lower turned by phi about the hinge puts the End
    // `|u + R(phi) v|` from the Upper, whose square is
    // `a² + b² + 2(along + across·cos phi + side·sin phi)`: solved for the
    // reach, on the branch nearest no turn, which is the side the limb already
    // bends to — and that side is set by the press alone, so it never flips.
    const D3 vAlong = hinge * Dot(v, hinge);
    const f64 along = Dot(u, vAlong);
    const f64 across = Dot(u, v - vAlong);
    const f64 side = Dot(u, Cross(hinge, v));
    const f64 amplitude = std::hypot(across, side);
    f64 phi = 0.0;
    if (amplitude > a * b * 1e-9) {
        const f64 needed = (reach * reach - a * a - b * b) * 0.5 - along;
        const f64 straightest = std::atan2(side, across);
        const f64 spread = std::acos(std::clamp(needed / amplitude, -1.0, 1.0));
        const f64 one = Wrap(straightest + spread);
        const f64 other = Wrap(straightest - spread);
        // A tie is a limb pressed straight, and that bends positively.
        if (std::abs(std::abs(one) - std::abs(other)) < 1e-12)
            phi = std::max(one, other);
        else
            phi = std::abs(one) < std::abs(other) ? one : other;
    }
    if (setup.bendLimitsDeg.has_value()) {
        constexpr f64 kDeg = 3.14159265358979323846 / 180.0;
        const f64 now = setup.bendDeg * kDeg;
        f64 low = setup.bendLimitsDeg->first * kDeg;
        f64 high = setup.bendLimitsDeg->second * kDeg;
        if (low > high)
            std::swap(low, high);
        // A bend the clip already has outside the limits stays; the limits only
        // stop the drag taking it further out.
        low = std::min(low, now);
        high = std::max(high, now);
        phi = std::clamp(now + phi, low, high) - now;
    }
    const Qd bend = AxisAngle(hinge, phi);
    const D3 bent = u + Turn(bend, v);

    // The Upper aims the End with the shortest arc, then turns about the aim
    // line until the hinge sits as near its press direction as the line lets
    // it: that is the swivel kept. Both are measured across the aim line, and
    // as the line nears the hinge itself that measure shrinks to nothing, so
    // the correction fades out with it instead of spinning the limb.
    const Qd aimTurn = BetweenD(bent, aim);
    Qd upperTurn = aimTurn;
    const D3 carried = Turn(aimTurn, hinge);
    const D3 want = hinge - aim * Dot(hinge, aim);
    const D3 have = carried - aim * Dot(carried, aim);
    const f64 wantLength = Len(want);
    const f64 haveLength = Len(have);
    if (wantLength > 1e-9 && haveLength > 1e-9) {
        const f64 psi = std::atan2(Dot(aim, Cross(have, want)), Dot(have, want));
        const f64 weight = std::min(1.0, std::min(wantLength, haveLength) / kHingeFade);
        upperTurn = AxisAngle(aim, psi * weight) * aimTurn;
    }

    // The Lower's turn is the bend, about the hinge where the Upper's turn left
    // it; everything below the Lower then turned by `limb`.
    const Qd limb = upperTurn * bend;
    solve.upperDelta = ToF(upperTurn);
    solve.lowerDelta = ToF(upperTurn * bend * Conj(upperTurn));
    const D3 lowerAt = upper + Turn(upperTurn, u);
    const D3 endAt = lowerAt + Turn(limb, v);
    solve.lower = ToF(lowerAt);
    solve.end = ToF(endAt);
    if (press.hock.has_value())
        solve.hock = ToF(lowerAt + Turn(limb, ToD(*press.hock) - lower));
    if (goal.holdOrientation)
        solve.endDelta = ToF(ToD(goal.orientation) * Conj(limb * ToD(press.endWorld)));
    solve.reached = Len(endAt - ToD(goal.position)) <= length * 1e-4;
    solve.ok = true;
    return solve;
}

f32 AskedReach(f32 wanted, f32 pressed, f32 length) {
    // `SoftReach` backwards: the same knee, the same zone.
    const f64 l = length;
    const f64 knee = std::max(l * (1.0 - kSoftReach), std::min<f64>(pressed, l));
    if (wanted <= knee)
        return wanted;
    const f64 soft = l - knee;
    if (soft <= l * 1e-9)
        return static_cast<f32>(std::min<f64>(wanted, l));
    // e^-6.9 is 1e-3 of the zone, 5e-5 of the length when the zone is the
    // full 5 %: inside the 1e-4 `SolveLimb` calls reached.
    constexpr f64 kZones = 6.9;
    const f64 share = (wanted - knee) / soft;
    const f64 t = share >= 1.0 ? kZones : std::min(kZones, -std::log(1.0 - share));
    return static_cast<f32>(knee + soft * t);
}

LimbSolve SwivelLimb(const LimbPress& press, f32 angleRad) {
    LimbSolve solve;
    const D3 upper = ToD(press.upper);
    const D3 lower = ToD(press.lower);
    const D3 line = ToD(press.end) - upper;
    if (Len(lower - upper) < kTiny || Len(ToD(press.end) - lower) < kTiny || Len(line) < kTiny)
        return solve;
    // The End is on the line, so it stays; its rotation is turned back.
    const Qd turn = AxisAngle(Unit(line), angleRad);
    solve.upperDelta = ToF(turn);
    solve.endDelta = ToF(Conj(turn));
    solve.lower = ToF(upper + Turn(turn, lower - upper));
    solve.end = ToF(upper + Turn(turn, line));
    if (press.hock.has_value())
        solve.hock = ToF(upper + Turn(turn, ToD(*press.hock) - upper));
    solve.ok = true;
    solve.reached = true;
    return solve;
}

Vector3f FallbackHinge(const LimbPress& press, const LimbPress& rest, const Vector3f& forward,
                       bool bendsForward) {
    for (const LimbPress* at : {&press, &rest}) {
        const D3 u = ToD(at->lower) - ToD(at->upper);
        const D3 v = ToD(at->end) - ToD(at->lower);
        const D3 n = Cross(u, v);
        // Bent by more than a few hundredths of a degree: a plane worth taking.
        if (Len(n) > 1e-3 * Len(u) * Len(v))
            return ToF(Unit(n));
    }
    const D3 limb = ToD(press.end) - ToD(press.upper);
    if (Len(limb) < kTiny)
        return Vector3f{0, 0, 0};
    const D3 dir = Unit(limb);
    D3 across = Cross(dir, Unit(ToD(forward)));
    if (Len(across) < 1e-6) {
        // A limb pointing along forward: any side will do.
        const D3 seed = std::abs(dir.x) < 0.9 ? D3{1, 0, 0} : D3{0, 1, 0};
        across = Cross(dir, seed);
    }
    // `limb × -forward` bends the Lower toward forward: a positive turn about it
    // swings the End back, and the aim then carries the Lower out in front.
    return ToF(Unit(bendsForward ? across * -1.0 : across));
}

ChainSolve SolveChain(std::span<const Vector3f> press, const Quaternion& endWorld,
                      const IkGoal& goal) {
    ChainSolve solve;
    const std::size_t count = press.size();
    if (count < 2)
        return solve;
    std::vector<D3> was(count);
    for (std::size_t i = 0; i < count; ++i)
        was[i] = ToD(press[i]);
    std::vector<f64> lengths(count - 1);
    f64 total = 0.0;
    for (std::size_t i = 0; i + 1 < count; ++i) {
        lengths[i] = Len(was[i + 1] - was[i]);
        total += lengths[i];
    }
    if (total < kTiny)
        return solve;

    const D3 root = was[0];
    const D3 target = ToD(goal.position);
    const f64 tolerance = total * kChainTolerance;
    std::vector<D3> points = was;
    // A point @p length from @p from toward @p toward; a segment with no
    // direction left keeps the one it had at the press.
    const auto place = [](const D3& from, const D3& toward, f64 length, const D3& pressed) {
        const D3 dir = toward - from;
        const f64 l = Len(dir);
        return from + (l > 1e-12 ? dir * (1.0 / l) : Unit(pressed)) * length;
    };
    if (Len(target - root) >= total) {
        // Out of reach: straight toward the target, every length kept.
        const D3 dir = Unit(target - root);
        f64 run = 0.0;
        for (std::size_t i = 1; i < count; ++i) {
            run += lengths[i - 1];
            points[i] = root + dir * run;
        }
    } else {
        for (u32 pass = 0; pass < kChainIterations && Len(points[count - 1] - target) > tolerance;
             ++pass) {
            points[count - 1] = target;
            for (std::size_t i = count - 1; i-- > 0;)
                points[i] = place(points[i + 1], points[i], lengths[i], was[i] - was[i + 1]);
            points[0] = root;
            for (std::size_t i = 0; i + 1 < count; ++i)
                points[i + 1] = place(points[i], points[i + 1], lengths[i], was[i + 1] - was[i]);
        }
    }

    // One turn per joint, root down, each from where the turns above left its
    // segment: the shortest arc, so none of them twists a bone about itself.
    Qd carried{};
    for (std::size_t i = 0; i + 1 < count; ++i) {
        const D3 from = Turn(carried, was[i + 1] - was[i]);
        const D3 to = points[i + 1] - points[i];
        const Qd turn = Len(from) > 1e-12 && Len(to) > 1e-12 ? BetweenD(from, to) : Qd{};
        solve.deltas.push_back(ToF(turn));
        carried = turn * carried;
    }
    for (const D3& point : points)
        solve.points.push_back(ToF(point));
    if (goal.holdOrientation)
        solve.endDelta = ToF(ToD(goal.orientation) * Conj(carried * ToD(endWorld)));
    solve.reached = Len(points[count - 1] - target) <= tolerance;
    solve.ok = true;
    return solve;
}

ChainSolve SolveBend(std::span<const Vector3f> press, const BendSetup& setup, const Quaternion& endWorld,
                     const IkGoal& goal) {
    ChainSolve solve;
    const std::size_t count = press.size();
    if (count < 3 || setup.profile.size() != count - 2)
        return solve;
    std::vector<D3> was(count);
    for (std::size_t i = 0; i < count; ++i)
        was[i] = ToD(press[i]);
    std::vector<f64> lengths(count - 1);
    f64 total = 0.0;
    for (std::size_t i = 0; i + 1 < count; ++i) {
        lengths[i] = Len(was[i + 1] - was[i]);
        total += lengths[i];
    }
    if (total < kTiny)
        return solve;

    // Each inner joint's turn at s is a + b·s.
    const std::size_t inner = count - 2;
    std::vector<f64> a(inner), b(inner);
    for (std::size_t j = 0; j < inner; ++j) {
        const f64 k = j < setup.stiffness.size() ? std::clamp<f64>(setup.stiffness[j], 0.0, 1.0) : 0.0;
        a[j] = setup.profile[j] * k;
        b[j] = setup.profile[j] * (1.0 - k);
    }
    // The planar chain at s, the top at the origin heading along +x.
    std::vector<f64> xs(count), ys(count);
    const auto lay = [&](f64 s) {
        f64 heading = 0.0;
        xs[0] = ys[0] = 0.0;
        for (std::size_t i = 0; i + 1 < count; ++i) {
            if (i > 0)
                heading += a[i - 1] + b[i - 1] * s;
            xs[i + 1] = xs[i] + lengths[i] * std::cos(heading);
            ys[i + 1] = ys[i] + lengths[i] * std::sin(heading);
        }
        return std::hypot(xs[count - 1], ys[count - 1]);
    };

    // The range of s: from 0 until the chain's heading has turned half a
    // circle, a joint half a circle, or a joint meets its limit; then cut where
    // the tip stops nearing the top.
    constexpr f64 kHalfTurn = 3.14159265358979323846;
    f64 low = 0.0;
    f64 high = 1e9;
    // Keeps s where `from <= fixed + free·s <= to`.
    const auto bound = [&](f64 fixed, f64 free, f64 from, f64 to) {
        if (std::abs(free) < 1e-12)
            return;
        const f64 s0 = (from - fixed) / free;
        const f64 s1 = (to - fixed) / free;
        low = std::max(low, std::min(s0, s1));
        high = std::min(high, std::max(s0, s1));
    };
    f64 heading = 0.0, headingFree = 0.0;
    for (std::size_t j = 0; j < inner; ++j) {
        heading += a[j];
        headingFree += b[j];
        bound(a[j], b[j], -kHalfTurn, kHalfTurn);
        if (j < setup.limits.size() && setup.limits[j])
            bound(a[j], b[j], setup.limits[j]->first, setup.limits[j]->second);
    }
    bound(heading, headingFree, -kHalfTurn, kHalfTurn);
    if (high >= 1e9)
        high = low;
    high = std::max(high, low);
    // It starts where the tip stands farthest from the top: s = 0 unless a
    // stiff joint is bent, and the free ones leaning against it first
    // lengthen the chain (a Hock's leg, whose knee lines up with the hock's
    // chord before it folds).
    {
        constexpr int kScan = 64;
        const f64 span = high - low;
        int peak = 0;
        f64 best = lay(low);
        for (int step = 1; step <= kScan; ++step) {
            const f64 d = lay(low + span * step / kScan);
            if (d <= best)
                break;
            best = d;
            peak = step;
        }
        if (peak > 0) {
            f64 lo = low + span * (peak - 1) / kScan;
            f64 hi = std::min(high, low + span * (peak + 1) / kScan);
            for (int pass = 0; pass < 60; ++pass) {
                const f64 m1 = lo + (hi - lo) / 3.0;
                const f64 m2 = hi - (hi - lo) / 3.0;
                if (lay(m1) < lay(m2))
                    lo = m1;
                else
                    hi = m2;
            }
            low = 0.5 * (lo + hi);
        }
        const f64 from = low;
        f64 last = lay(from);
        for (int step = 1; step <= kScan; ++step) {
            const f64 d = lay(from + (high - from) * step / kScan);
            if (d >= last) {
                high = from + (high - from) * (step - 1) / kScan;
                break;
            }
            last = d;
        }
    }

    // The s that lands the tip the soft goal distance from the top: one root,
    // the tip's distance falling as s rises over the range.
    const D3 root = was[0];
    const D3 target = ToD(goal.position);
    const f64 dist = Len(target - root);
    const f64 longest = lay(low);
    const f64 reach = SoftReach(dist, Len(was[count - 1] - root), longest);
    f64 s = low;
    if (reach < longest) {
        if (reach <= lay(high)) {
            s = high;
        } else {
            f64 lo = low, hi = high;
            for (int pass = 0; pass < 60; ++pass) {
                const f64 mid = 0.5 * (lo + hi);
                (lay(mid) > reach ? lo : hi) = mid;
            }
            s = 0.5 * (lo + hi);
        }
    }
    // The tip laid along +x.
    const auto level = [&] {
        const f64 along = std::atan2(ys[count - 1], xs[count - 1]);
        const f64 c = std::cos(-along), sn = std::sin(-along);
        for (std::size_t i = 0; i < count; ++i) {
            const f64 x = xs[i] * c - ys[i] * sn;
            ys[i] = xs[i] * sn + ys[i] * c;
            xs[i] = x;
        }
    };
    // Which side of the plane faces `side`: the profile's farthest joint off
    // its line. Taken from the profile, not the solved shape, so a zigzag whose
    // farthest joint changes as s moves does not flip over.
    lay(1.0);
    level();
    std::size_t knee = 1;
    for (std::size_t i = 2; i + 1 < count; ++i)
        if (std::abs(ys[i]) > std::abs(ys[knee]))
            knee = i;
    const f64 flip = ys[knee] < 0.0 ? -1.0 : 1.0;
    const f64 tip = lay(s);
    level();

    // Into the world: the tip along the top-to-goal line.
    const D3 axis = dist > total * 1e-9 ? (target - root) * (1.0 / dist) : Unit(was[count - 1] - root);
    D3 across = ToD(setup.side);
    across = across - axis * Dot(across, axis);
    if (Len(across) < 1e-9) {
        const D3 seed = std::abs(axis.x) < 0.9 ? D3{1, 0, 0} : D3{0, 1, 0};
        across = Cross(axis, seed);
    }
    across = Unit(across);
    std::vector<D3> points(count);
    for (std::size_t i = 0; i < count; ++i)
        points[i] = root + axis * xs[i] + across * (ys[i] * flip);

    // The plane the solved turns are taken about: the press's `normal` must
    // land on it, or a bend that faces the other way is every joint bent
    // backward against its hinge.
    const D3 solvedNormal = Cross(axis, across * flip);
    Qd carried{};
    for (std::size_t i = 0; i + 1 < count; ++i) {
        const D3 from = Turn(carried, was[i + 1] - was[i]);
        const D3 to = points[i + 1] - points[i];
        Qd turn = Len(from) > 1e-12 && Len(to) > 1e-12 ? BetweenD(from, to) : Qd{};
        if (i == 0 && Len(to) > 1e-12) {
            const D3 along = Unit(to);
            D3 had = Turn(turn, ToD(setup.normal));
            had = had - along * Dot(had, along);
            const D3 wants = solvedNormal - along * Dot(solvedNormal, along);
            if (Len(had) > 1e-9 && Len(wants) > 1e-9)
                turn = AxisAngle(along, std::atan2(Dot(Cross(had, wants), along), Dot(had, wants))) * turn;
        }
        solve.deltas.push_back(ToF(turn));
        carried = turn * carried;
    }
    for (const D3& point : points)
        solve.points.push_back(ToF(point));
    if (goal.holdOrientation)
        solve.endDelta = ToF(ToD(goal.orientation) * Conj(carried * ToD(endWorld)));
    solve.reached = std::abs(tip - dist) <= total * kChainTolerance;
    solve.ok = true;
    return solve;
}

} // namespace wem
} // namespace models
} // namespace whiteout
