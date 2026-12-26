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

/// A bone shorter than this share of its chain has no heading to turn its joint
/// by: SC2 rigs stand a joint on its parent (a Box_ on the shoulder, the waist
/// on the Root), and the float noise between them turned the parent anywhere.
/// Its joint keeps its turn and the next bone's carries the chain.
constexpr f64 kSteerShare = 1e-4;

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
    // bends to — and that side is set by the press alone, so it never flips
    // during a drag. A setup that names the side (`sideFromSetup`) picks it.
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
        // `one` is past straight positively about the hinge.
        f64 gapOne = std::abs(one);
        f64 gapOther = std::abs(other);
        if (setup.sideFromSetup && setup.bendLimitsDeg.has_value()) {
            constexpr f64 kDeg = 3.14159265358979323846 / 180.0;
            const f64 middle = 0.5 * (setup.bendLimitsDeg->first + setup.bendLimitsDeg->second) * kDeg;
            gapOne = std::abs(Wrap(setup.bendDeg * kDeg + one - middle));
            gapOther = std::abs(Wrap(setup.bendDeg * kDeg + other - middle));
        } else if (setup.sideFromSetup) {
            gapOne = 0.0;
            gapOther = 1.0;
        }
        // A tie is a limb pressed straight, and that bends positively.
        if (std::abs(gapOne - gapOther) < 1e-12)
            phi = std::max(one, other);
        else
            phi = gapOne < gapOther ? one : other;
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
    // Stretch (§19): that shape, every bone grown by the share that takes the
    // End from where it leaves it onto the goal.
    f64 grow = 1.0;
    if (setup.stretch > 1.0f && Len(bent) > length * 1e-9)
        grow = std::clamp(dist / Len(bent), 1.0, static_cast<f64>(setup.stretch));
    if (grow <= 1.0 + 1e-9)
        grow = 1.0;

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
    const D3 lowerAt = upper + Turn(upperTurn, u) * grow;
    const D3 endAt = lowerAt + Turn(limb, v) * grow;
    solve.lower = ToF(lowerAt);
    solve.end = ToF(endAt);
    if (press.hock.has_value())
        solve.hock = ToF(lowerAt + Turn(limb, ToD(*press.hock) - lower) * grow);
    if (goal.holdOrientation)
        solve.endDelta = ToF(ToD(goal.orientation) * Conj(limb * ToD(press.endWorld)));
    solve.reached = Len(endAt - ToD(goal.position)) <= length * grow * 1e-4;
    solve.grow = static_cast<f32>(grow);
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
        const f64 steers = total * kSteerShare;
        const Qd turn = Len(from) > steers && Len(to) > steers ? BetweenD(from, to) : Qd{};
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
    f64 past = high; // Past where it stops: between `high` and here it is nearest.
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
                past = from + (high - from) * step / kScan;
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
        f64 lo = low, hi = high;
        if (reach <= lay(high) && past > high) {
            // Folded as far as it goes, or all but: refined between the steps
            // beside the nearest one, so a goal that near folds the limb a
            // little and not by a step of the scan.
            const f64 step = past - high;
            lo = std::max(low, high - step);
            hi = past;
            for (int pass = 0; pass < 48; ++pass) {
                const f64 m1 = lo + (hi - lo) / 3.0;
                const f64 m2 = hi - (hi - lo) / 3.0;
                if (lay(m1) <= lay(m2))
                    hi = m2;
                else
                    lo = m1;
            }
            high = 0.5 * (lo + hi);
            lo = std::max(low, high - 2.0 * step);
            hi = high;
        }
        if (reach <= lay(high)) {
            s = high;
        } else {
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
    // Which side of the plane faces `side`: the way the limb rests, else the
    // profile's farthest joint off its line. Taken from the profile, not the
    // solved shape, so a zigzag whose farthest joint changes as s moves does
    // not flip over.
    lay(1.0);
    level();
    f64 leans = 0.0;
    if (setup.facing.size() == inner) {
        for (std::size_t j = 0; j < inner; ++j)
            leans += setup.facing[j] * ys[j + 1];
    } else {
        std::size_t knee = 1;
        for (std::size_t i = 2; i + 1 < count; ++i)
            if (std::abs(ys[i]) > std::abs(ys[knee]))
                knee = i;
        leans = ys[knee];
    }
    const f64 flip = leans < 0.0 ? -1.0 : 1.0;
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
    // Stretch (§19): a tip left short of the goal grows every bone by the
    // share that reaches it.
    f64 grow = 1.0;
    if (setup.stretch > 1.0f && tip > total * 1e-9)
        grow = std::clamp(dist / tip, 1.0, static_cast<f64>(setup.stretch));
    if (grow > 1.0 + 1e-9) {
        for (D3& point : points)
            point = root + (point - root) * grow;
        solve.stretched = true;
    } else {
        grow = 1.0;
    }

    // The plane the solved turns are taken about: the press's `normal` must
    // land on it, or a bend that faces the other way is every joint bent
    // backward against its hinge.
    const D3 solvedNormal = Cross(axis, across * flip);
    Qd carried{};
    bool planed = false;
    for (std::size_t i = 0; i + 1 < count; ++i) {
        const D3 from = Turn(carried, was[i + 1] - was[i]);
        const D3 to = points[i + 1] - points[i];
        const f64 steers = total * kSteerShare;
        const bool steering = Len(from) > steers && Len(to) > steers;
        Qd turn = steering ? BetweenD(from, to) : Qd{};
        // The first bone that steers lays the plane.
        if (!planed && steering) {
            planed = true;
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
    solve.reached = std::abs(tip * grow - dist) <= total * kChainTolerance;
    solve.ok = true;
    return solve;
}

// ---- A chain held by several controls (EDIT_MODE_IK_SOLVERS_DESIGN.md §4.3) --------

namespace {

/// A Catmull-Rom spline through (@p us[k], @p values[k]) at @p u, its ends
/// natural: the slope at an end is the one a parabola through the end and the
/// next knot's slope has.
D3 CatmullRom(std::span<const f64> us, std::span<const D3> values, f64 u) {
    const std::size_t knots = us.size();
    std::size_t k = 0;
    while (k + 2 < knots && u >= us[k + 1])
        ++k;
    const f64 h = us[k + 1] - us[k];
    if (h <= 1e-12)
        return values[k];
    const f64 t = (u - us[k]) / h;
    const D3 chord = (values[k + 1] - values[k]) * (1.0 / h);
    const auto inner = [&](std::size_t i) { return (values[i + 1] - values[i - 1]) * (1.0 / (us[i + 1] - us[i - 1])); };
    const bool first = k == 0;
    const bool last = k + 2 == knots;
    D3 m0 = chord;
    D3 m1 = chord;
    if (!first && us[k + 1] - us[k - 1] > 1e-12)
        m0 = inner(k);
    if (!last && us[k + 2] - us[k] > 1e-12)
        m1 = inner(k + 1);
    if (first && !last)
        m0 = chord * 1.5 - m1 * 0.5;
    if (last && !first)
        m1 = chord * 1.5 - m0 * 0.5;
    const f64 t2 = t * t;
    const f64 t3 = t2 * t;
    return values[k] * (2 * t3 - 3 * t2 + 1) + m0 * ((t3 - 2 * t2 + t) * h) + values[k + 1] * (-2 * t3 + 3 * t2) +
           m1 * ((t3 - t2) * h);
}

/// One span of a held chain: its reference bones' shape as turns a bend factor
/// scales, and where its points stand at a factor.
struct NChainSpan {
    D3 first;                 ///< The reference's first bone, a unit direction.
    std::vector<f64> bones;   ///< Each bone's true length.
    std::vector<D3> turns;    ///< Each inner joint's reference turn, a rotation vector in the frame the turns before it leave.
    std::vector<D3> own;      ///< The press's turn there, the same way: what a stiff joint keeps.
    std::vector<D3> even;     ///< The even bend's share at each inner joint, the same way.
    std::vector<f64> free;    ///< 1 less each inner joint's stiffness.
    f64 total = 0.0;

    D3 turnAt(std::size_t j, f64 s) const {
        return own[j] * (1.0 - free[j]) + (turns[j] * s + even[j] * std::max(0.0, s - 1.0)) * free[j];
    }
    /// The points after the start, about a start at the origin.
    void shape(f64 s, std::vector<D3>& out) const {
        out.clear();
        Qd frame{};
        D3 at{};
        for (std::size_t i = 0; i < bones.size(); ++i) {
            if (i > 0) {
                const D3 turn = turnAt(i - 1, s);
                const f64 angle = Len(turn);
                if (angle > 1e-15)
                    frame = frame * AxisAngle(turn * (1.0 / angle), angle);
            }
            at = at + Turn(frame, first) * bones[i];
            out.push_back(at);
        }
    }
    f64 reach(f64 s, std::vector<D3>& scratch) const {
        shape(s, scratch);
        return Len(scratch.back());
    }
};

/// The bend factor at which @p span's end is @p want from its start: of those
/// that fit, the one nearest 1, the reference's own shape; where none does,
/// the one that comes nearest. @p most is how far the factor may go.
f64 NChainFactor(const NChainSpan& span, f64 want, f64 most) {
    std::vector<D3> scratch;
    const auto miss = [&](f64 s) { return span.reach(s, scratch) - want; };
    const f64 atOne = miss(1.0);
    if (std::abs(atOne) <= 1e-12 * span.total)
        return 1.0;
    // The nodes: even steps over the range, and 1 itself, so the fit beside
    // the reference's own shape is never stepped over.
    const std::size_t inner = span.turns.size();
    const std::size_t steps = std::min<std::size_t>(240, 36 + 12 * inner);
    std::vector<f64> nodes;
    for (std::size_t i = 0; i <= steps; ++i)
        nodes.push_back(most * static_cast<f64>(i) / static_cast<f64>(steps));
    nodes.push_back(1.0);
    std::sort(nodes.begin(), nodes.end());
    nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());
    std::vector<f64> at(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i)
        at[i] = nodes[i] == 1.0 ? atOne : miss(nodes[i]);

    bool found = false;
    f64 best = 1.0;
    for (std::size_t i = 0; i + 1 < nodes.size(); ++i) {
        if ((at[i] > 0.0) == (at[i + 1] > 0.0))
            continue;
        f64 lo = nodes[i];
        f64 hi = nodes[i + 1];
        const bool above = at[i] > 0.0;
        for (int pass = 0; pass < 60; ++pass) {
            const f64 mid = 0.5 * (lo + hi);
            if ((miss(mid) > 0.0) == above)
                lo = mid;
            else
                hi = mid;
        }
        const f64 root = 0.5 * (lo + hi);
        if (!found || std::abs(root - 1.0) < std::abs(best - 1.0))
            best = root;
        found = true;
    }
    if (found)
        return best;
    // Out of reach, or nearer than the span folds: the factor that comes
    // nearest, refined between the nodes beside the nearest one so a control
    // crossing the edge of reach moves the span a little and not a node's step.
    std::size_t nearest = 0;
    for (std::size_t i = 1; i < nodes.size(); ++i)
        if (std::abs(at[i]) < std::abs(at[nearest]))
            nearest = i;
    f64 lo = nodes[nearest > 0 ? nearest - 1 : nearest];
    f64 hi = nodes[nearest + 1 < nodes.size() ? nearest + 1 : nearest];
    for (int pass = 0; pass < 48 && hi - lo > 1e-12; ++pass) {
        const f64 a = lo + (hi - lo) / 3.0;
        const f64 b = hi - (hi - lo) / 3.0;
        if (std::abs(miss(a)) <= std::abs(miss(b)))
            hi = b;
        else
            lo = a;
    }
    return 0.5 * (lo + hi);
}

} // namespace

ChainSolve SolveNChain(std::span<const Vector3f> press, const NChainSetup& setup, const Quaternion& endWorld,
                       const IkGoal& goal) {
    ChainSolve solve;
    const std::size_t count = press.size();
    if (count < 2 || setup.held.size() != setup.controls.size())
        return solve;
    // The held points, the tip's last: rising, the top never one of them.
    std::vector<std::size_t> held;
    std::vector<D3> controls;
    for (std::size_t k = 0; k < setup.held.size(); ++k) {
        const std::size_t point = setup.held[k];
        if (point == 0 || point + 1 >= count || (!held.empty() && point <= held.back()))
            return solve;
        held.push_back(point);
        controls.push_back(ToD(setup.controls[k]));
    }
    held.push_back(count - 1);
    controls.push_back(ToD(goal.position));

    std::vector<D3> was(count);
    for (std::size_t i = 0; i < count; ++i)
        was[i] = ToD(press[i]);
    std::vector<f64> lengths(count - 1);
    std::vector<f64> along(count, 0.0);
    for (std::size_t i = 0; i + 1 < count; ++i) {
        lengths[i] = Len(was[i + 1] - was[i]);
        along[i + 1] = along[i] + lengths[i];
    }
    const f64 total = along.back();
    if (total < kTiny)
        return solve;

    // The reference: the press moved by the controls' offsets, joined along
    // the chain's length. The top's offset is nothing.
    std::vector<f64> us{0.0};
    std::vector<D3> offsets{D3{}};
    for (std::size_t k = 0; k < held.size(); ++k) {
        us.push_back(along[held[k]]);
        offsets.push_back(controls[k] - was[held[k]]);
    }
    std::vector<D3> reference(count);
    for (std::size_t i = 0; i < count; ++i)
        reference[i] = was[i] + CatmullRom(us, offsets, along[i]);

    const auto stiffness = [&](std::size_t point) {
        return point < setup.stiffness.size() ? std::clamp(static_cast<f64>(setup.stiffness[point]), 0.0, 1.0) : 0.0;
    };
    std::vector<D3> points(count);
    points[0] = was[0];
    std::vector<D3> shaped;
    bool reached = true;
    bool stretched = false;
    std::size_t from = 0;
    for (std::size_t k = 0; k < held.size(); ++k) {
        const std::size_t to = held[k];
        NChainSpan span;
        std::vector<D3> dirs;
        std::vector<D3> pressed;
        const auto steers = [&](std::size_t i) { return lengths[i] > kSteerShare * total; };
        const auto headings = [&](std::size_t i) {
            pressed.push_back(Unit(was[i + 1] - was[i]));
            // A reference bone squeezed to nothing keeps the press's heading.
            const D3 bone = reference[i + 1] - reference[i];
            dirs.push_back(Len(bone) > 1e-12 * total ? Unit(bone) : pressed.back());
        };
        std::size_t lead = from;
        while (lead < to && !steers(lead))
            ++lead;
        for (std::size_t i = from; i < to; ++i) {
            // A bone that does not steer bends nothing: it borrows the heading
            // of the bone before it, or at the span's start the first that steers.
            if (steers(i)) {
                headings(i);
            } else if (!pressed.empty()) {
                pressed.push_back(pressed.back());
                dirs.push_back(dirs.back());
            } else if (lead < to) {
                headings(lead);
            } else {
                pressed.push_back(D3{1, 0, 0});
                dirs.push_back(D3{1, 0, 0});
            }
            span.bones.push_back(lengths[i]);
            span.total += lengths[i];
        }
        span.first = dirs.front();
        // Each inner joint's turn, in the frame the turns before it leave, so
        // the span's shape does not depend on where it points: the
        // reference's, and the press's seen from the reference's first bone.
        f64 whole = 0.0;
        const auto turnsOf = [&](const std::vector<D3>& bones, const Qd& seen, std::vector<D3>& out, f64* sum) {
            Qd carried{};
            for (std::size_t i = 1; i < bones.size(); ++i) {
                const D3 axis = Cross(bones[i - 1], bones[i]);
                const f64 sine = Len(axis);
                const f64 angle = std::atan2(sine, Dot(bones[i - 1], bones[i]));
                if (sum)
                    *sum += angle;
                if (sine < 1e-12) {
                    out.push_back(D3{});
                    continue;
                }
                const D3 unit = axis * (1.0 / sine);
                out.push_back(Turn(seen, Turn(Conj(carried), unit)) * angle);
                carried = AxisAngle(unit, angle) * carried;
            }
        };
        turnsOf(dirs, Qd{}, span.turns, &whole);
        turnsOf(pressed, BetweenD(pressed.front(), dirs.front()), span.own, nullptr);
        for (std::size_t i = 1; i < dirs.size(); ++i)
            span.free.push_back(1.0 - stiffness(from + i));
        // The less shape the span has, the more of an even bend it takes when
        // pushed shorter: about the lean, square to the span's own heading.
        const std::size_t inner = span.turns.size();
        span.even.assign(inner, D3{});
        const f64 unshaped =
            1.0 - std::clamp((whole - kNChainNoShapeBend) / (kNChainShapeBend - kNChainNoShapeBend), 0.0, 1.0);
        if (inner > 0 && unshaped > 0.0) {
            const D3 heading = Unit(reference[to] - reference[from]);
            const auto square = [&](const Vector3f& axis) {
                const D3 a = ToD(axis);
                return a - heading * Dot(a, heading);
            };
            D3 lean = square(setup.lean);
            if (Len(lean) < 0.1 * Len(ToD(setup.lean)) || Len(lean) < 1e-9)
                lean = square(setup.leanElse);
            if (Len(lean) > 1e-9) {
                lean = Unit(lean);
                const f64 each = unshaped * kNChainShapeBend / static_cast<f64>(inner);
                Qd frame{};
                for (std::size_t j = 0; j < inner; ++j) {
                    span.even[j] = Turn(Conj(frame), lean) * each;
                    const f64 angle = Len(span.turns[j]);
                    if (angle > 1e-15)
                        frame = frame * AxisAngle(span.turns[j] * (1.0 / angle), angle);
                }
            }
        }
        // How far the factor may go: to where the first joint has turned as
        // far as a joint may, and never short of the reference's own shape.
        f64 most = 1.0;
        bool bends = false;
        f64 room = 0.0;
        for (std::size_t j = 0; j < inner; ++j) {
            const f64 rate = span.free[j] * (Len(span.turns[j]) + Len(span.even[j]));
            if (rate <= 1e-12)
                continue;
            const f64 left = std::max(0.0, (kNChainTurnMost - Len(span.turnAt(j, 1.0))) / rate);
            room = bends ? std::min(room, left) : left;
            bends = true;
        }
        if (bends)
            most = 1.0 + room;

        const D3 start = points[from];
        const D3 control = controls[k];
        f64 want = Len(control - start);
        if (inner > 0) {
            // A straight span's slack: a hair of shortening is eased in from
            // nothing, and past the slack the control is met exactly.
            const f64 own = span.reach(1.0, shaped);
            const f64 slack = kNChainSlack * span.total * std::clamp(1.0 - whole / kNChainSlackBend, 0.0, 1.0);
            if (const f64 less = own - want; less > 0.0 && less < slack) {
                const f64 t = less / slack;
                want = own - less * t * t * (3.0 - 2.0 * t);
            }
        }
        const f64 s = inner == 0 ? 1.0 : NChainFactor(span, want, most);
        span.shape(s, shaped);
        // Stretch (§19): a span whose end falls short of its control grows,
        // all its bones by one share.
        f64 grow = 1.0;
        if (const f64 got = Len(shaped.back()); setup.stretch > 1.0f && got > span.total * 1e-9 && got < want)
            grow = std::min(want / got, static_cast<f64>(setup.stretch));
        if (grow > 1.0 + 1e-9) {
            for (D3& point : shaped)
                point = point * grow;
            stretched = true;
        } else {
            grow = 1.0;
        }
        // Turned about its start so its end points at the control.
        const D3 end = shaped.back();
        const Qd turn =
            Len(end) > 1e-12 * total && want > 1e-12 * total ? BetweenD(end, control - start) : Qd{};
        for (std::size_t i = 0; i < shaped.size(); ++i)
            points[from + 1 + i] = start + Turn(turn, shaped[i]);
        reached = reached && std::abs(Len(points[to] - start) - want) <= total * kChainTolerance &&
                  want <= span.total * grow * (1.0 + kChainTolerance);
        from = to;
    }

    Qd carried{};
    for (std::size_t i = 0; i + 1 < count; ++i) {
        const D3 had = Turn(carried, was[i + 1] - was[i]);
        const D3 wants = points[i + 1] - points[i];
        const f64 steers = total * kSteerShare;
        const Qd turn = Len(had) > steers && Len(wants) > steers ? BetweenD(had, wants) : Qd{};
        solve.deltas.push_back(ToF(turn));
        carried = turn * carried;
    }
    for (const D3& point : points)
        solve.points.push_back(ToF(point));
    if (goal.holdOrientation)
        solve.endDelta = ToF(ToD(goal.orientation) * Conj(carried * ToD(endWorld)));
    solve.reached = reached;
    solve.stretched = stretched;
    solve.ok = true;
    return solve;
}

// ---- A chain laid along a curve (EDIT_MODE_IK_SOLVERS_DESIGN.md §14) ---------------

namespace {

/// The curve through @p knots as a polyline, @ref kSplineSamples pieces to a
/// span; empty where the knots span no length.
std::vector<D3> CurveLine(std::span<const D3> knots) {
    std::vector<D3> line;
    const std::size_t count = knots.size();
    if (count < 2)
        return line;
    f64 span = 0.0;
    for (std::size_t i = 0; i + 1 < count; ++i)
        span += Len(knots[i + 1] - knots[i]);
    if (span < kTiny)
        return line;
    // Centripetal: a knot's parameter runs by the square root of the chord, so
    // the curve neither loops nor cusps between two knots however unevenly
    // they stand. Two knots on one place still get a step apart.
    std::vector<f64> ts(count, 0.0);
    for (std::size_t i = 0; i + 1 < count; ++i)
        ts[i + 1] = ts[i] + std::sqrt(std::max(Len(knots[i + 1] - knots[i]), span * 1e-9));
    const auto chord = [&](std::size_t i) { return (knots[i + 1] - knots[i]) * (1.0 / (ts[i + 1] - ts[i])); };
    std::vector<D3> slopes(count);
    for (std::size_t i = 1; i + 1 < count; ++i)
        slopes[i] = chord(i - 1) - (knots[i + 1] - knots[i - 1]) * (1.0 / (ts[i + 1] - ts[i - 1])) + chord(i);
    // Natural ends: the slope a parabola through the end and the next knot's
    // slope has.
    slopes[0] = count > 2 ? chord(0) * 1.5 - slopes[1] * 0.5 : chord(0);
    slopes[count - 1] = count > 2 ? chord(count - 2) * 1.5 - slopes[count - 2] * 0.5 : chord(0);

    line.reserve((count - 1) * kSplineSamples + 1);
    line.push_back(knots[0]);
    for (std::size_t k = 0; k + 1 < count; ++k) {
        const f64 h = ts[k + 1] - ts[k];
        for (u32 s = 1; s <= kSplineSamples; ++s) {
            if (s == kSplineSamples) {
                line.push_back(knots[k + 1]);
                break;
            }
            const f64 t = static_cast<f64>(s) / kSplineSamples;
            const f64 t2 = t * t;
            const f64 t3 = t2 * t;
            line.push_back(knots[k] * (2 * t3 - 3 * t2 + 1) + slopes[k] * ((t3 - 2 * t2 + t) * h) +
                           knots[k + 1] * (-2 * t3 + 3 * t2) + slopes[k + 1] * ((t3 - t2) * h));
        }
    }
    return line;
}

/// A chain of bones @p lengths long stepped along @p line from its first
/// point: each joint the first place farther along that is a bone's length
/// from the joint above. Past the line's end the chain goes straight on the
/// way the line ended. @p heading, where given, takes the way the line heads
/// where the last joint stands: each point's the direction across its two
/// pieces, blended along the piece, so it turns evenly as the joint moves;
/// @p travelled, how far along the line, past its end too, the last joint
/// stands.
std::vector<D3> StepAlong(std::vector<D3> line, std::span<const f64> lengths, D3* heading = nullptr,
                          f64* travelled = nullptr) {
    std::vector<D3> joints{line.front()};
    f64 run = 0.0;
    for (std::size_t i = 0; i + 1 < line.size(); ++i)
        run += Len(line[i + 1] - line[i]);
    for (const f64 length : lengths)
        run += length;
    // The way it ended: its last piece with a length.
    D3 ended{};
    for (std::size_t i = line.size() - 1; i-- > 0 && Len(ended) <= 0.0;)
        ended = Unit(line.back() - line[i]);
    line.push_back(line.back() + ended * (run + 1.0));

    std::size_t piece = 0;
    f64 along = 0.0; // Where on its piece the last joint stands, 0 to 1.
    for (const f64 length : lengths) {
        const D3 centre = joints.back();
        D3 placed = line.back();
        for (std::size_t s = piece; s + 1 < line.size(); ++s) {
            // The piece's start is within the bone's length of the joint: the
            // joint itself, or a point the pieces before left inside.
            const D3 a = s == piece ? line[s] + (line[s + 1] - line[s]) * along : line[s];
            const D3 b = line[s + 1];
            if (Len(b - centre) < length)
                continue;
            const D3 ab = b - a;
            const D3 ac = a - centre;
            const f64 qa = Dot(ab, ab);
            const f64 qb = 2.0 * Dot(ab, ac);
            const f64 qc = Dot(ac, ac) - length * length;
            const f64 u =
                qa > 0.0 ? std::clamp((-qb + std::sqrt(std::max(qb * qb - 4.0 * qa * qc, 0.0))) / (2.0 * qa), 0.0, 1.0)
                         : 0.0;
            placed = a + ab * u;
            along = s == piece ? along + (1.0 - along) * u : u;
            piece = s;
            break;
        }
        joints.push_back(placed);
    }
    if (travelled != nullptr) {
        *travelled = 0.0;
        for (std::size_t s = 0; s < piece && s + 1 < line.size(); ++s)
            *travelled += Len(line[s + 1] - line[s]);
        if (piece + 1 < line.size())
            *travelled += Len(line[piece + 1] - line[piece]) * along;
    }
    if (heading != nullptr) {
        const auto across = [&](std::size_t point) {
            const D3 way = line[std::min(point + 1, line.size() - 1)] - line[point > 0 ? point - 1 : 0];
            return Len(way) > 0.0 ? Unit(way) : Unit(line[piece + 1] - line[piece]);
        };
        *heading = Unit(across(piece) * (1.0 - along) + across(piece + 1) * along);
    }
    return joints;
}

/// The points of a chain laid along the curve through @p knots, its top the
/// first knot; empty where the knots span no length.
std::vector<D3> LaidAlong(std::span<const D3> knots, std::span<const f64> lengths, D3* heading = nullptr) {
    std::vector<D3> line = CurveLine(knots);
    return line.empty() ? line : StepAlong(std::move(line), lengths, heading);
}

/// @p a x = @p b for a symmetric @p a of @p n rows, by elimination with a
/// pivot; false where it has none.
bool SolveDense(std::vector<f64>& a, std::vector<f64>& b, std::size_t n) {
    for (std::size_t col = 0; col < n; ++col) {
        std::size_t pivot = col;
        for (std::size_t row = col + 1; row < n; ++row)
            if (std::abs(a[row * n + col]) > std::abs(a[pivot * n + col]))
                pivot = row;
        if (std::abs(a[pivot * n + col]) < 1e-300)
            return false;
        if (pivot != col) {
            for (std::size_t k = 0; k < n; ++k)
                std::swap(a[col * n + k], a[pivot * n + k]);
            std::swap(b[col], b[pivot]);
        }
        for (std::size_t row = col + 1; row < n; ++row) {
            const f64 f = a[row * n + col] / a[col * n + col];
            if (f == 0.0)
                continue;
            for (std::size_t k = col; k < n; ++k)
                a[row * n + k] -= f * a[col * n + k];
            b[row] -= f * b[col];
        }
    }
    for (std::size_t col = n; col-- > 0;) {
        for (std::size_t k = col + 1; k < n; ++k)
            b[col] -= a[col * n + k] * b[k];
        b[col] /= a[col * n + col];
    }
    return true;
}

} // namespace

std::vector<Vector3f> SplineCurve(std::span<const Vector3f> knots) {
    std::vector<D3> at;
    for (const Vector3f& knot : knots)
        at.push_back(ToD(knot));
    std::vector<Vector3f> out;
    for (const D3& point : CurveLine(at))
        out.push_back(ToF(point));
    return out;
}

ChainSolve SolveSpline(std::span<const Vector3f> press, std::span<const Vector3f> controls,
                       const Quaternion& endWorld, const IkGoal& goal, f32 stretch) {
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

    std::vector<D3> knots{was[0]};
    for (const Vector3f& control : controls)
        knots.push_back(ToD(control));
    knots.push_back(ToD(goal.position));
    const std::vector<D3> line = CurveLine(knots);
    if (line.empty())
        return solve;
    D3 heading{};
    f64 run = 0.0;
    std::vector<D3> points = StepAlong(line, lengths, &heading, &run);
    // Stretch (§19): a tip short of the curve's end grows every bone by the
    // share that takes it there, found by halving: each joint steps farther
    // along as the bones grow.
    f64 curve = 0.0;
    for (std::size_t i = 0; i + 1 < line.size(); ++i)
        curve += Len(line[i + 1] - line[i]);
    if (stretch > 1.0f && run < curve - total * 1e-9) {
        std::vector<f64> grown(lengths.size());
        const auto runAt = [&](f64 share) {
            for (std::size_t i = 0; i < lengths.size(); ++i)
                grown[i] = lengths[i] * share;
            f64 at = 0.0;
            StepAlong(line, grown, nullptr, &at);
            return at;
        };
        f64 lo = 1.0;
        f64 hi = static_cast<f64>(stretch);
        if (runAt(hi) > curve) {
            for (int pass = 0; pass < 60; ++pass) {
                const f64 mid = 0.5 * (lo + hi);
                (runAt(mid) < curve ? lo : hi) = mid;
            }
        }
        if (hi > 1.0 + 1e-9) {
            for (std::size_t i = 0; i < lengths.size(); ++i)
                grown[i] = lengths[i] * hi;
            points = StepAlong(line, grown, &heading, &run);
            solve.stretched = true;
        }
    }
    if (points.size() != count)
        return solve;

    Qd carried{};
    for (std::size_t i = 0; i + 1 < count; ++i) {
        const D3 had = Turn(carried, was[i + 1] - was[i]);
        const D3 wants = points[i + 1] - points[i];
        const f64 steers = total * kSteerShare;
        const Qd turn = Len(had) > steers && Len(wants) > steers ? BetweenD(had, wants) : Qd{};
        solve.deltas.push_back(ToF(turn));
        carried = turn * carried;
    }
    for (const D3& point : points)
        solve.points.push_back(ToF(point));
    if (goal.holdOrientation)
        solve.endDelta = ToF(ToD(goal.orientation) * Conj(carried * ToD(endWorld)));
    // The last bone with a length says where the chain ends up heading.
    for (std::size_t i = count - 1; i-- > 0;)
        if (const D3 bone = points[i + 1] - points[i]; Len(bone) > total * kSteerShare) {
            if (Len(heading) > 0.5)
                solve.tipTurn = ToF(BetweenD(bone, heading));
            break;
        }
    solve.reached = Len(points[count - 1] - knots.back()) <= total * kChainTolerance;
    solve.ok = true;
    return solve;
}

std::vector<Vector3f> FitSplineControls(std::span<const Vector3f> press, u32 inner) {
    const std::size_t count = press.size();
    std::vector<Vector3f> out;
    if (count < 2 || inner == 0)
        return out;
    std::vector<D3> was(count);
    for (std::size_t i = 0; i < count; ++i)
        was[i] = ToD(press[i]);
    std::vector<f64> lengths(count - 1);
    std::vector<f64> run(count, 0.0);
    for (std::size_t i = 0; i + 1 < count; ++i) {
        lengths[i] = Len(was[i + 1] - was[i]);
        run[i + 1] = run[i] + lengths[i];
    }
    const f64 total = run.back();

    // On the chain, at even shares of its length.
    const std::size_t unknowns = static_cast<std::size_t>(inner) * 3;
    std::vector<f64> start(unknowns);
    for (u32 k = 0; k < inner; ++k) {
        const f64 at = total * (k + 1) / (inner + 1);
        std::size_t bone = 0;
        while (bone + 2 < count && run[bone + 1] <= at)
            ++bone;
        const f64 u = lengths[bone] > 0.0 ? (at - run[bone]) / lengths[bone] : 0.0;
        const D3 place = was[bone] + (was[bone + 1] - was[bone]) * u;
        start[k * 3] = place.x;
        start[k * 3 + 1] = place.y;
        start[k * 3 + 2] = place.z;
    }
    const auto give = [&](const std::vector<f64>& x) {
        out.clear();
        for (u32 k = 0; k < inner; ++k)
            out.push_back(ToF(D3{x[k * 3], x[k * 3 + 1], x[k * 3 + 2]}));
        return out;
    };
    if (total < kTiny)
        return give(start);

    // Each joint's miss, then each control's way from where it started.
    const std::size_t rows = (count - 1) * 3 + unknowns;
    std::vector<D3> knots(inner + 2);
    knots.front() = was.front();
    knots.back() = was.back();
    const auto misses = [&](const std::vector<f64>& x, std::vector<f64>& r) {
        for (u32 k = 0; k < inner; ++k)
            knots[k + 1] = D3{x[k * 3], x[k * 3 + 1], x[k * 3 + 2]};
        const std::vector<D3> laid = LaidAlong(knots, lengths);
        r.assign(rows, 0.0);
        f64 sum = 0.0;
        for (std::size_t i = 1; i < count && i < laid.size(); ++i) {
            const D3 off = laid[i] - was[i];
            r[(i - 1) * 3] = off.x;
            r[(i - 1) * 3 + 1] = off.y;
            r[(i - 1) * 3 + 2] = off.z;
        }
        for (std::size_t j = 0; j < unknowns; ++j)
            r[(count - 1) * 3 + j] = (x[j] - start[j]) * kSplineFitHold;
        for (const f64 each : r)
            sum += each * each;
        return sum;
    };

    std::vector<f64> x = start;
    std::vector<f64> r;
    f64 cost = misses(x, r);
    // A straight chain lies along its curve already.
    if (cost <= total * total * 1e-14)
        return give(x);
    constexpr u32 kPasses = 4;
    constexpr u32 kTries = 6;
    const f64 nudge = total * 1e-4;
    f64 damping = 1e-3;
    std::vector<f64> jacobian(rows * unknowns);
    std::vector<f64> moved;
    std::vector<f64> tried;
    for (u32 pass = 0; pass < kPasses; ++pass) {
        for (std::size_t j = 0; j < unknowns; ++j) {
            std::vector<f64> at = x;
            at[j] += nudge;
            misses(at, moved);
            for (std::size_t row = 0; row < rows; ++row)
                jacobian[row * unknowns + j] = (moved[row] - r[row]) / nudge;
        }
        std::vector<f64> normal(unknowns * unknowns, 0.0);
        std::vector<f64> slope(unknowns, 0.0);
        for (std::size_t row = 0; row < rows; ++row)
            for (std::size_t a = 0; a < unknowns; ++a) {
                const f64 ja = jacobian[row * unknowns + a];
                if (ja == 0.0)
                    continue;
                slope[a] -= ja * r[row];
                for (std::size_t b = 0; b < unknowns; ++b)
                    normal[a * unknowns + b] += ja * jacobian[row * unknowns + b];
            }
        // Levenberg-Marquardt: a step that does not help is tried shorter.
        bool stepped = false;
        for (u32 attempt = 0; attempt < kTries && !stepped; ++attempt) {
            std::vector<f64> a = normal;
            std::vector<f64> step = slope;
            for (std::size_t d = 0; d < unknowns; ++d)
                a[d * unknowns + d] += damping * (normal[d * unknowns + d] + 1e-12);
            damping *= 10.0;
            if (!SolveDense(a, step, unknowns))
                continue;
            std::vector<f64> next = x;
            for (std::size_t j = 0; j < unknowns; ++j)
                next[j] += step[j];
            const f64 nextCost = misses(next, tried);
            if (nextCost >= cost)
                continue;
            // Settled: the step no longer buys anything.
            const bool settled = cost - nextCost <= cost * 1e-9;
            x = std::move(next);
            r = tried;
            cost = nextCost;
            damping *= 0.03;
            stepped = true;
            if (settled)
                return give(x);
        }
        if (!stepped)
            break;
    }
    return give(x);
}

// ---- A chain that hangs as a rope (EDIT_MODE_IK_SOLVERS_DESIGN.md §16) ------------

namespace {

/// A run of rope sags by the square root of its slack, so the float noise in
/// where a control is keyed would shake a taut one. Slack under this share of
/// the run's length eases in from none instead, `slack² / kRopeEase`: its far
/// end lands within a quarter of it of where it was asked, and past it the
/// run hangs as slack as it is.
constexpr f64 kRopeEase = 1e-5;

/// Slack under this share of a run's length, eased, is none: it lies straight.
constexpr f64 kRopeTaut = 1e-13;

/// The shortest a run of bones @p lengths long folds to: its longest bone less
/// all the others.
f64 FoldedReach(std::span<const f64> lengths) {
    f64 sum = 0.0;
    f64 longest = 0.0;
    for (const f64 length : lengths) {
        sum += length;
        longest = std::max(longest, length);
    }
    return std::max(0.0, 2.0 * longest - sum);
}

/// A unit direction square to unit @p axis: @p hint's part square to it,
/// else any.
D3 SquareTo(const D3& axis, const D3& hint) {
    const D3 off = hint - axis * Dot(hint, axis);
    if (Len(off) > 1e-9 * std::max(Len(hint), 1.0))
        return Unit(off);
    const D3 seed = std::abs(axis.x) < 0.9 ? D3{1, 0, 0} : D3{0, 1, 0};
    return Unit(Cross(axis, seed));
}

/**
 * A run of bones @p lengths long hung from @p from to @p to, away from unit
 * @p up, its points from @p from to @p to. Taut, a straight line. Slack, the
 * rest shape of rigid links whose weight is their length, pinned at both
 * ends: each link lies along the pull through its middle, whose rise against
 * the level grows evenly with the length hung above it. So link @em i's slope
 * is `u · s_i + b`, @em s_i the length to its middle; @em u and @em b are
 * found so the last point lands on @p to, or as near as @ref kRopeEase
 * leaves it. A chord straight up or down hangs toward @p side.
 */
std::vector<D3> HangBetween(const D3& from, D3 to, std::span<const f64> lengths, const D3& up, const D3& side) {
    std::vector<D3> out{from};
    f64 total = 0.0;
    for (const f64 length : lengths)
        total += length;
    D3 chord = to - from;
    const f64 apart = Len(chord);
    f64 slack = total - apart;
    if (slack < kRopeEase * total)
        slack = slack > 0.0 ? slack * slack / (kRopeEase * total) : 0.0;
    if (lengths.size() < 2 || slack <= kRopeTaut * total) {
        const D3 way = apart > total * 1e-12 ? chord * (1.0 / apart) : SquareTo(up, side);
        f64 run = 0.0;
        for (const f64 length : lengths) {
            run += length;
            out.push_back(from + way * run);
        }
        return out;
    }
    if (apart > total * 1e-12) {
        to = from + chord * ((total - slack) / apart);
        chord = to - from;
    }

    // In shares of the run's length: the rise to the far end, how far it
    // stands across, and each link's share and the share hung above its middle.
    const f64 rise = Dot(chord, up) / total;
    const D3 flat = chord - up * Dot(chord, up);
    const f64 across = Len(flat) / total;
    const D3 level = across > 1e-12 ? Unit(flat) : SquareTo(up, side);
    std::vector<f64> shares;
    std::vector<f64> mids;
    f64 hung = 0.0;
    for (const f64 length : lengths) {
        shares.push_back(length / total);
        mids.push_back(hung + 0.5 * shares.back());
        hung += shares.back();
    }
    const auto riseAt = [&](f64 u, f64 b, f64* slope) {
        f64 y = 0.0;
        f64 dy = 0.0;
        for (std::size_t i = 0; i < shares.size(); ++i) {
            const f64 tilt = u * mids[i] + b;
            const f64 norm = std::sqrt(1.0 + tilt * tilt);
            y += shares[i] * tilt / norm;
            dy += shares[i] / (norm * norm * norm);
        }
        if (slope)
            *slope = dy;
        return y;
    };
    const auto acrossAt = [&](f64 u, f64 b) {
        f64 x = 0.0;
        for (std::size_t i = 0; i < shares.size(); ++i) {
            const f64 tilt = u * mids[i] + b;
            x += shares[i] / std::sqrt(1.0 + tilt * tilt);
        }
        return x;
    };
    // The rise climbs with b whatever u is: b for u, bracketed and stepped by
    // Newton, a bisection where a step leaves the bracket.
    const auto levelFor = [&](f64 u) {
        const f64 steep = std::abs(rise) / std::sqrt(std::max(1.0 - rise * rise, 1e-300)) + 1.0;
        f64 lo = -u - steep;
        f64 hi = steep;
        f64 b = std::clamp(0.0, lo, hi);
        for (u32 step = 0; step < 200; ++step) {
            f64 slope = 0.0;
            const f64 miss = riseAt(u, b, &slope) - rise;
            if (std::abs(miss) <= 1e-15)
                break;
            (miss > 0.0 ? hi : lo) = b;
            f64 next = slope > 0.0 ? b - miss / slope : 0.5 * (lo + hi);
            if (!(next > lo && next < hi))
                next = 0.5 * (lo + hi);
            if (std::abs(next - b) <= 1e-16 * (1.0 + std::abs(b))) {
                b = next;
                break;
            }
            b = next;
        }
        return b;
    };
    // Then u, where the far end stands as far across as asked: straight at 0,
    // nearer the more it sags. Bracketed, then closed in from both sides.
    const auto missAt = [&](f64 u) { return acrossAt(u, levelFor(u)) - across; };
    f64 lo = 0.0;
    f64 hi = 1.0;
    f64 loMiss = missAt(lo);
    f64 hiMiss = missAt(hi);
    while (hiMiss > 0.0 && hi < 1e9) {
        lo = hi;
        loMiss = hiMiss;
        hi *= 4.0;
        hiMiss = missAt(hi);
    }
    f64 u = hi;
    if (hiMiss <= 0.0 && loMiss > 0.0) {
        // Regula falsi, the Illinois way: the end kept twice is halved.
        int kept = 0;
        for (u32 step = 0; step < 200; ++step) {
            u = (lo * hiMiss - hi * loMiss) / (hiMiss - loMiss);
            const f64 miss = missAt(u);
            if (std::abs(miss) <= 1e-14 || hi - lo <= 1e-15 * hi)
                break;
            if (miss > 0.0) {
                lo = u;
                loMiss = miss;
                if (kept == -1)
                    hiMiss *= 0.5;
                kept = -1;
            } else {
                hi = u;
                hiMiss = miss;
                if (kept == 1)
                    loMiss *= 0.5;
                kept = 1;
            }
        }
    } else if (loMiss <= 0.0) {
        u = lo;
    }
    const f64 b = levelFor(u);
    for (std::size_t i = 0; i < lengths.size(); ++i) {
        const f64 tilt = u * mids[i] + b;
        out.push_back(out.back() + (level + up * tilt) * (lengths[i] / std::sqrt(1.0 + tilt * tilt)));
    }
    // What the slopes leave: float noise, or a far end nearer than this
    // family of shapes folds (a bone longer than the gap, its ends straight
    // up from one another). Passes that pin both ends take it up.
    for (u32 pass = 0; pass < 64 && Len(out.back() - to) > total * 1e-12; ++pass) {
        out.back() = to;
        for (std::size_t i = lengths.size(); i-- > 1;) {
            const D3 back = out[i] - out[i + 1];
            out[i] = out[i + 1] + (Len(back) > 0.0 ? Unit(back) : level * -1.0) * lengths[i];
        }
        out.front() = from;
        for (std::size_t i = 0; i < lengths.size(); ++i) {
            const D3 on = out[i + 1] - out[i];
            out[i + 1] = out[i] + (Len(on) > 0.0 ? Unit(on) : level) * lengths[i];
        }
    }
    return out;
}

/// The place nearest @p want for a point @p a and @p b between
/// `[aLeast, aMost]` from @p a and `[bLeast, bMost]` from @p b: @p want where
/// it is so; else on one bound, straight out from its centre; else on the
/// circle two bounds meet in, toward @p want, or toward @p side when @p want
/// lies on the line through both centres.
D3 NearestBetween(const D3& a, f64 aLeast, f64 aMost, const D3& b, f64 bLeast, f64 bMost, const D3& want,
                  const D3& side, f64 slack) {
    const auto fits = [&](const D3& p) {
        const f64 fromA = Len(p - a);
        const f64 fromB = Len(p - b);
        return fromA >= aLeast - slack && fromA <= aMost + slack && fromB >= bLeast - slack && fromB <= bMost + slack;
    };
    if (fits(want))
        return want;
    std::vector<D3> tried;
    const auto out = [&](const D3& centre, f64 radius) {
        const D3 way = want - centre;
        tried.push_back(centre + (Len(way) > 0.0 ? Unit(way) : Unit(side)) * radius);
    };
    for (const f64 radius : {aLeast, aMost})
        out(a, radius);
    for (const f64 radius : {bLeast, bMost})
        out(b, radius);
    const f64 apart = Len(b - a);
    if (apart > slack) {
        const D3 axis = (b - a) * (1.0 / apart);
        for (const f64 ra : {aLeast, aMost})
            for (const f64 rb : {bLeast, bMost}) {
                const f64 along = (apart * apart + ra * ra - rb * rb) / (2.0 * apart);
                const f64 square = ra * ra - along * along;
                if (square < -slack * slack)
                    continue;
                const D3 centre = a + axis * along;
                D3 toward = want - centre;
                toward = toward - axis * Dot(toward, axis);
                tried.push_back(centre + SquareTo(axis, Len(toward) > slack ? toward : side) *
                                             std::sqrt(std::max(square, 0.0)));
            }
    }
    D3 best = want;
    f64 nearest = -1.0;
    for (const D3& p : tried)
        if (fits(p) && (nearest < 0.0 || Len(p - want) < nearest)) {
            best = p;
            nearest = Len(p - want);
        }
    return best;
}

/// What a rope's solve and its spring both read off the press: each bone's
/// length, the way up, the side it hangs to where nothing else says, and
/// where its tip and held point land. No `was` where it cannot be laid.
struct RopeLay {
    std::vector<D3> was;
    std::vector<f64> lengths;
    f64 total = 0.0;
    D3 up;
    D3 side;
    D3 end;
    D3 middle;
};

/// @p press read as a rope of @p setup whose tip is asked to @p asked: the tip
/// on it where the rope reaches, its bones grown by up to `setup.stretch`, else
/// as near; the held point likewise as near its control as it reaches.
RopeLay LayRope(std::span<const Vector3f> press, const RopeSetup& setup, const D3& asked) {
    RopeLay lay;
    const std::size_t count = press.size();
    const std::size_t held = setup.held;
    if (count < 3 || held < 1 || held + 1 >= count)
        return lay;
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
        return lay;
    const f64 grow = std::max(1.0, static_cast<f64>(setup.stretch));
    const std::span<const f64> above(lengths.data(), held);
    const std::span<const f64> below(lengths.data() + held, count - 1 - held);
    f64 aboveMost = 0.0;
    for (const f64 length : above)
        aboveMost += length;
    const f64 belowMost = total - aboveMost;
    const f64 aboveLeast = FoldedReach(above);
    const f64 belowLeast = FoldedReach(below);
    D3 up = Unit(ToD(setup.up));
    if (Len(up) < 0.5)
        up = D3{0, 0, 1};
    const D3 top = was[0];
    const D3 control = ToD(setup.control);
    // Where nothing else says, a rope hangs: the side the press bends to
    // across the line from its top to its tip, else down.
    const D3 line = Unit(was[count - 1] - top);
    D3 side = was[held] - top;
    side = side - line * Dot(side, line);
    if (Len(side) <= total * 1e-9)
        side = up * -1.0;

    // The tip on its goal where the whole rope reaches it, else as near.
    D3 end = asked;
    const D3 toEnd = asked - top;
    const f64 least = std::max({0.0, aboveLeast - belowMost * grow, belowLeast - aboveMost * grow});
    const D3 way = Len(toEnd) > total * 1e-12 ? Unit(toEnd) : (Len(line) > 0.0 ? line : up * -1.0);
    if (Len(toEnd) > total * grow)
        end = top + way * (total * grow);
    else if (Len(toEnd) < least)
        end = top + way * least;
    const f64 slack = total * 1e-9;
    lay.middle = NearestBetween(top, aboveLeast, aboveMost * grow, end, belowLeast, belowMost * grow, control, side,
                                slack);
    lay.was = std::move(was);
    lay.lengths = std::move(lengths);
    lay.total = total;
    lay.up = up;
    lay.side = side;
    lay.end = end;
    return lay;
}

/// A half of a rope, bones @p lengths long, from @p from to @p to: hung where
/// it is slack and, where @p grows and its ends stand farther apart than it is
/// long, straight, each bone grown by the same share.
std::vector<D3> HalfOf(const D3& from, const D3& to, std::span<const f64> lengths, const D3& up, const D3& side,
                       bool grows, bool& stretched) {
    f64 sum = 0.0;
    for (const f64 length : lengths)
        sum += length;
    const f64 apart = Len(to - from);
    if (!grows || apart <= sum * (1.0 + 1e-9))
        return HangBetween(from, to, lengths, up, side);
    stretched = true;
    std::vector<D3> out{from};
    const D3 way = (to - from) * (1.0 / apart);
    f64 run = 0.0;
    for (const f64 length : lengths) {
        run += length * (apart / sum);
        out.push_back(from + way * run);
    }
    out.back() = to;
    return out;
}

} // namespace

ChainSolve SolveRope(std::span<const Vector3f> press, const RopeSetup& setup, const Quaternion& endWorld,
                     const IkGoal& goal) {
    ChainSolve solve;
    const D3 asked = ToD(goal.position);
    const RopeLay lay = LayRope(press, setup, asked);
    if (lay.was.empty())
        return solve;
    const std::size_t count = press.size();
    const std::size_t held = setup.held;
    const std::vector<D3>& was = lay.was;
    const f64 total = lay.total;
    const bool grows = setup.stretch > 1.0f;
    const std::span<const f64> above(lay.lengths.data(), held);
    const std::span<const f64> below(lay.lengths.data() + held, count - 1 - held);

    // The lower half from where the upper's eased slack leaves the held point.
    std::vector<D3> points = HalfOf(was[0], lay.middle, above, lay.up, lay.side, grows, solve.stretched);
    const std::vector<D3> lower = HalfOf(points.back(), lay.end, below, lay.up, lay.side, grows, solve.stretched);
    points.insert(points.end(), lower.begin() + 1, lower.end());
    if (points.size() != count)
        return solve;

    Qd carried{};
    for (std::size_t i = 0; i + 1 < count; ++i) {
        const D3 had = Turn(carried, was[i + 1] - was[i]);
        const D3 wants = points[i + 1] - points[i];
        const f64 steers = total * kSteerShare;
        const Qd turn = Len(had) > steers && Len(wants) > steers ? BetweenD(had, wants) : Qd{};
        solve.deltas.push_back(ToF(turn));
        carried = turn * carried;
    }
    for (const D3& point : points)
        solve.points.push_back(ToF(point));
    if (goal.holdOrientation)
        solve.endDelta = ToF(ToD(goal.orientation) * Conj(carried * ToD(endWorld)));
    solve.reached = Len(points[count - 1] - asked) <= total * kChainTolerance &&
                    Len(points[held] - ToD(setup.control)) <= total * kChainTolerance;
    solve.ok = true;
    return solve;
}

// ---- A rope that springs (§17.4) --------------------------------------------------

f64 SpringBounceHz(f32 stiffness) {
    return std::exp2(6.0 * std::clamp(static_cast<f64>(stiffness), 0.0, 1.0));
}

namespace {

/// How often a chain that springs is stepped, a second.
constexpr f64 kSpringStepsPerSecond = 480.0;

/// How many sweeps hold each bone between its length and its longest after a
/// step, each down the chain and back.
constexpr u32 kSpringLimitSweeps = 8;

/// A 3 × 3 matrix in doubles, by rows.
struct M3 {
    f64 m[3][3] = {};
};

M3 Scaled(f64 s) {
    M3 out;
    for (int r = 0; r < 3; ++r)
        out.m[r][r] = s;
    return out;
}
M3 operator+(const M3& a, const M3& b) {
    M3 out;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            out.m[r][c] = a.m[r][c] + b.m[r][c];
    return out;
}
M3 operator-(const M3& a, const M3& b) {
    M3 out;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            out.m[r][c] = a.m[r][c] - b.m[r][c];
    return out;
}
M3 operator*(const M3& a, f64 s) {
    M3 out;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            out.m[r][c] = a.m[r][c] * s;
    return out;
}
M3 operator*(const M3& a, const M3& b) {
    M3 out;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            out.m[r][c] = a.m[r][0] * b.m[0][c] + a.m[r][1] * b.m[1][c] + a.m[r][2] * b.m[2][c];
    return out;
}
D3 operator*(const M3& a, const D3& v) {
    return {a.m[0][0] * v.x + a.m[0][1] * v.y + a.m[0][2] * v.z, a.m[1][0] * v.x + a.m[1][1] * v.y + a.m[1][2] * v.z,
            a.m[2][0] * v.x + a.m[2][1] * v.y + a.m[2][2] * v.z};
}
/// @p v times its own transpose.
M3 Outer(const D3& v) {
    const f64 e[3] = {v.x, v.y, v.z};
    M3 out;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            out.m[r][c] = e[r] * e[c];
    return out;
}
/// The inverse of @p a, which is never singular here: a mass on its diagonal
/// and a bone's stiffness, which is never negative, added.
M3 Inverse(const M3& a) {
    const auto& m = a.m;
    M3 out;
    out.m[0][0] = m[1][1] * m[2][2] - m[1][2] * m[2][1];
    out.m[0][1] = m[0][2] * m[2][1] - m[0][1] * m[2][2];
    out.m[0][2] = m[0][1] * m[1][2] - m[0][2] * m[1][1];
    out.m[1][0] = m[1][2] * m[2][0] - m[1][0] * m[2][2];
    out.m[1][1] = m[0][0] * m[2][2] - m[0][2] * m[2][0];
    out.m[1][2] = m[0][2] * m[1][0] - m[0][0] * m[1][2];
    out.m[2][0] = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    out.m[2][1] = m[0][1] * m[2][0] - m[0][0] * m[2][1];
    out.m[2][2] = m[0][0] * m[1][1] - m[0][1] * m[1][0];
    const f64 det = m[0][0] * out.m[0][0] + m[0][1] * out.m[1][0] + m[0][2] * out.m[2][0];
    return out * (1.0 / det);
}

} // namespace

void StepRope(ChainBody& body, std::span<const Vector3f> press, const RopeSetup& setup, const ChainSpring& spring,
              const Vector3f& goal, f32 seconds) {
    const RopeLay lay = LayRope(press, setup, ToD(goal));
    const std::size_t count = press.size();
    if (lay.was.empty()) {
        body = ChainBody{};
        return;
    }
    if (body.position.size() != count || body.velocity.size() != count) {
        IkGoal at;
        at.position = goal;
        const ChainSolve laid = SolveRope(press, setup, Quaternion{0, 0, 0, 1}, at);
        body.position = laid.ok ? laid.points : std::vector<Vector3f>(press.begin(), press.end());
        body.velocity.assign(count, Vector3f{0, 0, 0});
        return;
    }
    if (!(seconds > 0.0f))
        return;
    const std::size_t held = setup.held;
    const std::vector<f64>& lengths = lay.lengths;
    const f64 grow = std::max(1.0, static_cast<f64>(setup.stretch));
    std::vector<D3> x(count);
    std::vector<D3> v(count);
    for (std::size_t i = 0; i < count; ++i) {
        x[i] = ToD(body.position[i]);
        v[i] = ToD(body.velocity[i]);
    }
    // The pins go from where the last step left them to where they stand now,
    // evenly through the step.
    const std::size_t pins[3] = {0, held, count - 1};
    const D3 to[3] = {lay.was[0], lay.middle, lay.end};
    const D3 from[3] = {x[0], x[held], x[count - 1]};
    D3 pinSpeed[3];
    for (int k = 0; k < 3; ++k)
        pinSpeed[k] = (to[k] - from[k]) * (1.0 / seconds);
    const auto pinned = [&](std::size_t i) { return i == 0 || i == held || i + 1 == count; };

    // Each joint weighs half the bones beside it, a unit of mass to a unit of
    // length. A bone is a band of stiffness `EA / length`, EA the square of
    // the speed a stretch runs along the rope at, which bounces it, held at
    // both ends, at `SpringBounceHz`.
    std::vector<f64> mass(count, 0.0);
    for (std::size_t i = 0; i + 1 < count; ++i) {
        mass[i] += 0.5 * lengths[i];
        mass[i + 1] += 0.5 * lengths[i];
    }
    const f64 wave = 2.0 * lay.total * SpringBounceHz(spring.stiffness);
    const f64 band = wave * wave;
    // Damping is the share of its own speed a joint loses each tenth of a
    // second, against what the pins at the ends of its half carry it by.
    const f64 lose = -10.0 * std::log(1.0 - std::clamp(static_cast<f64>(spring.damping), 0.0, 0.9999));
    const D3 weight = lay.up * -static_cast<f64>(spring.gravity);
    std::vector<f64> along(count, 0.0);
    for (const auto& [a, b] : {std::pair<std::size_t, std::size_t>{0, held}, {held, count - 1}}) {
        f64 run = 0.0;
        f64 span = 0.0;
        for (std::size_t j = a; j < b; ++j)
            span += lengths[j];
        for (std::size_t i = a; i <= b; ++i) {
            along[i] = span > 0.0 ? run / span : 0.0;
            if (i < b)
                run += lengths[i];
        }
    }

    const u32 steps = std::max<u32>(1u, static_cast<u32>(std::ceil(seconds * kSpringStepsPerSecond - 1e-9)));
    const f64 h = static_cast<f64>(seconds) / steps;
    std::vector<M3> stiff(count - 1);
    std::vector<D3> pull(count - 1);
    std::vector<M3> diag;
    std::vector<M3> upper;
    std::vector<D3> rhs;
    std::vector<D3> before(count);
    for (u32 s = 1; s <= steps; ++s) {
        const f64 t = static_cast<f64>(s) / steps;
        for (int k = 0; k < 3; ++k) {
            x[pins[k]] = from[k] + (to[k] - from[k]) * t;
            v[pins[k]] = pinSpeed[k];
        }
        // Each bone's pull on its upper end, and how that pull changes as the
        // end moves, negated: a band pulls when longer than it rests, never
        // pushes.
        for (std::size_t j = 0; j + 1 < count; ++j) {
            const D3 d = x[j + 1] - x[j];
            const f64 len = Len(d);
            const f64 rest = lengths[j];
            pull[j] = D3{};
            stiff[j] = M3{};
            if (rest <= 0.0 || len <= rest)
                continue;
            const f64 k = band / rest;
            const D3 n = d * (1.0 / len);
            pull[j] = n * (k * (len - rest));
            stiff[j] = Outer(n) * k + (Scaled(1.0) - Outer(n)) * (k * (1.0 - rest / len));
        }
        // Each half's free joints by backward Euler: one block-tridiagonal
        // system, solved down the half and back.
        for (const auto& [a, b] : {std::pair<std::size_t, std::size_t>{0, held}, {held, count - 1}}) {
            if (b <= a + 1)
                continue;
            const std::size_t free = b - a - 1;
            const D3 speedA = a == 0 ? pinSpeed[0] : pinSpeed[1];
            const D3 speedB = b == held ? pinSpeed[1] : pinSpeed[2];
            diag.assign(free, M3{});
            upper.assign(free, M3{});
            rhs.assign(free, D3{});
            for (std::size_t r = 0; r < free; ++r) {
                const std::size_t i = a + 1 + r;
                const D3 carried = speedA * (1.0 - along[i]) + speedB * along[i];
                diag[r] = Scaled(mass[i] * (1.0 + h * lose)) + (stiff[i - 1] + stiff[i]) * (h * h);
                upper[r] = stiff[i] * (-h * h);
                const D3 force = pull[i] - pull[i - 1] + weight * mass[i] + carried * (lose * mass[i]);
                rhs[r] = v[i] * mass[i] + force * h;
            }
            for (std::size_t r = 1; r < free; ++r) {
                const M3 w = upper[r - 1] * Inverse(diag[r - 1]);
                diag[r] = diag[r] - w * upper[r - 1];
                rhs[r] = rhs[r] - w * rhs[r - 1];
            }
            for (std::size_t r = free; r-- > 0;) {
                const D3 next = r + 1 < free ? v[a + 2 + r] : D3{};
                v[a + 1 + r] = Inverse(diag[r]) * (r + 1 < free ? rhs[r] - upper[r] * next : rhs[r]);
            }
            for (std::size_t i = a + 1; i < b; ++i)
                x[i] = x[i] + v[i] * h;
        }
        // No bone shorter than it rests nor longer than its longest: each
        // moved back along itself, its free ends sharing the move by mass,
        // and the move taken off the joints' speed.
        before = x;
        for (u32 sweep = 0; sweep < kSpringLimitSweeps; ++sweep) {
            for (int way = 0; way < 2; ++way) {
                for (std::size_t q = 0; q + 1 < count; ++q) {
                    const std::size_t j = way == 0 ? q : count - 2 - q;
                    const f64 rest = lengths[j];
                    const D3 d = x[j + 1] - x[j];
                    const f64 len = Len(d);
                    const f64 want = std::clamp(len, rest, rest * grow);
                    if (std::abs(len - want) <= rest * 1e-12)
                        continue;
                    const f64 wa = pinned(j) ? 0.0 : 1.0 / mass[j];
                    const f64 wb = pinned(j + 1) ? 0.0 : 1.0 / mass[j + 1];
                    if (wa + wb <= 0.0)
                        continue;
                    const D3 n = len > rest * 1e-9 ? d * (1.0 / len) : Unit(lay.side);
                    const D3 move = n * (len - want);
                    x[j] = x[j] + move * (wa / (wa + wb));
                    x[j + 1] = x[j + 1] - move * (wb / (wa + wb));
                }
            }
        }
        for (std::size_t i = 0; i < count; ++i)
            if (!pinned(i))
                v[i] = v[i] + (x[i] - before[i]) * (1.0 / h);
    }
    for (std::size_t i = 0; i < count; ++i) {
        body.position[i] = ToF(x[i]);
        body.velocity[i] = ToF(v[i]);
    }
}

// ---- A chain that springs about its kind's shape (§19) ----------------------------

namespace {

/// A damped spring's offset @p z and its speed @p u, @p h seconds on, for a
/// mass bounced at @p omega radians a second losing @p lose of its speed a
/// second: the exact solution, so no step is too long for it.
void Oscillate(D3& z, D3& u, f64 omega, f64 lose, f64 h) {
    const f64 a = 0.5 * lose;
    const f64 decay = std::exp(-a * h);
    const f64 gap = omega * omega - a * a;
    if (gap > omega * omega * 1e-12) {
        const f64 b = std::sqrt(gap);
        const f64 c = std::cos(b * h);
        const f64 sn = std::sin(b * h);
        const D3 B = (u + z * a) * (1.0 / b);
        const D3 zh = (z * c + B * sn) * decay;
        const D3 uh = ((B * b - z * a) * c - (B * a + z * b) * sn) * decay;
        z = zh;
        u = uh;
    } else if (gap < -omega * omega * 1e-12) {
        const f64 g = std::sqrt(-gap);
        const f64 r1 = -a + g;
        const f64 r2 = -a - g;
        const D3 c1 = (u - z * r2) * (1.0 / (r1 - r2));
        const D3 c2 = z - c1;
        const f64 e1 = std::exp(r1 * h);
        const f64 e2 = std::exp(r2 * h);
        z = c1 * e1 + c2 * e2;
        u = c1 * (r1 * e1) + c2 * (r2 * e2);
    } else {
        const D3 k = u + z * a;
        const D3 zh = (z + k * h) * decay;
        u = (u - k * (a * h)) * decay;
        z = zh;
    }
}

} // namespace

void StepShape(ChainBody& body, std::span<const Vector3f> shape, const ShapeHold& hold, const ChainSpring& spring,
               f32 seconds) {
    const std::size_t count = shape.size();
    if (count < 2 || hold.lengths.size() + 1 != count || hold.longest.size() + 1 != count) {
        body = ChainBody{};
        return;
    }
    if (body.position.size() != count || body.velocity.size() != count || body.shape.size() != count) {
        body.position.assign(shape.begin(), shape.end());
        body.velocity.assign(count, Vector3f{0, 0, 0});
        body.shape.assign(shape.begin(), shape.end());
        return;
    }
    if (!(seconds > 0.0f))
        return;
    std::vector<bool> pinned(count, false);
    pinned[0] = true;
    for (const u32 pin : hold.pins)
        if (pin < count)
            pinned[pin] = true;
    std::vector<bool> weighs(count, true);
    for (const u32 point : hold.weightless)
        if (point < count)
            weighs[point] = false;
    // Each point weighs half the bones beside it, as a rope's joints do: the
    // share of a bone's correction each end takes.
    std::vector<f64> mass(count, 0.0);
    for (std::size_t i = 0; i + 1 < count; ++i) {
        mass[i] += 0.5 * hold.lengths[i];
        mass[i + 1] += 0.5 * hold.lengths[i];
    }
    const f64 omega = 2.0 * 3.14159265358979323846 * SpringBounceHz(spring.stiffness);
    const f64 lose = -10.0 * std::log(1.0 - std::clamp(static_cast<f64>(spring.damping), 0.0, 0.9999));
    D3 up = Unit(ToD(hold.up));
    if (Len(up) < 0.5)
        up = D3{0, 0, 1};
    // Its weight holds a mass this far below its place.
    const D3 sag = up * (-static_cast<f64>(spring.gravity) / (omega * omega));

    std::vector<D3> x(count), v(count), from(count), to(count);
    for (std::size_t i = 0; i < count; ++i) {
        x[i] = ToD(body.position[i]);
        v[i] = ToD(body.velocity[i]);
        from[i] = ToD(body.shape[i]);
        to[i] = ToD(shape[i]);
    }
    std::vector<D3> moving(count);
    for (std::size_t i = 0; i < count; ++i)
        moving[i] = (to[i] - from[i]) * (1.0 / seconds);

    const u32 steps = std::max<u32>(1u, static_cast<u32>(std::ceil(seconds * kSpringStepsPerSecond - 1e-9)));
    const f64 h = static_cast<f64>(seconds) / steps;
    std::vector<D3> before(count);
    for (u32 s = 1; s <= steps; ++s) {
        const f64 t = static_cast<f64>(s) / steps;
        for (std::size_t i = 0; i < count; ++i) {
            const D3 place = from[i] + (to[i] - from[i]) * t;
            if (pinned[i]) {
                x[i] = place;
                v[i] = moving[i];
                continue;
            }
            // About where its place will be at the step's end, its place
            // moving evenly through it.
            const D3 rest = place - moving[i] * h + (weighs[i] ? sag : D3{});
            D3 z = x[i] - rest;
            D3 u = v[i] - moving[i];
            Oscillate(z, u, omega, lose, h);
            x[i] = rest + moving[i] * h + z;
            v[i] = moving[i] + u;
        }
        // No bone shorter than it is nor longer than its longest, each moved
        // back along itself, its free ends sharing the move by mass.
        before = x;
        for (u32 sweep = 0; sweep < kSpringLimitSweeps; ++sweep) {
            for (int way = 0; way < 2; ++way) {
                for (std::size_t q = 0; q + 1 < count; ++q) {
                    const std::size_t j = way == 0 ? q : count - 2 - q;
                    const f64 least = hold.lengths[j];
                    const f64 most = std::max(least, static_cast<f64>(hold.longest[j]));
                    const D3 d = x[j + 1] - x[j];
                    const f64 len = Len(d);
                    const f64 want = std::clamp(len, least, most);
                    if (std::abs(len - want) <= least * 1e-12 || len <= least * 1e-9)
                        continue;
                    const f64 wa = pinned[j] ? 0.0 : 1.0 / std::max(mass[j], 1e-12);
                    const f64 wb = pinned[j + 1] ? 0.0 : 1.0 / std::max(mass[j + 1], 1e-12);
                    if (wa + wb <= 0.0)
                        continue;
                    const D3 move = d * ((len - want) / len);
                    x[j] = x[j] + move * (wa / (wa + wb));
                    x[j + 1] = x[j + 1] - move * (wb / (wa + wb));
                }
            }
        }
        for (std::size_t i = 0; i < count; ++i)
            if (!pinned[i])
                v[i] = v[i] + (x[i] - before[i]) * (1.0 / h);
    }
    for (std::size_t i = 0; i < count; ++i) {
        body.position[i] = ToF(x[i]);
        body.velocity[i] = ToF(v[i]);
        body.shape[i] = shape[i];
    }
}

// ---- A line of sight turned to a target (§6.2) -----------------------------------

ChainSolve SolveAim(std::span<const Vector3f> press, const AimSetup& setup, const Vector3f& target) {
    ChainSolve solve;
    const std::size_t count = press.size();
    if (count < 1)
        return solve;
    std::vector<D3> points(count);
    for (std::size_t i = 0; i < count; ++i)
        points[i] = ToD(press[i]);
    // Stretch (§19): a target farther off than the setup's reach grows every
    // bone above the End by the share it is farther.
    if (count >= 2 && setup.stretch > 1.0f && setup.reach > 0.0f) {
        const f64 grow = std::clamp(Len(ToD(target) - points[count - 1]) / static_cast<f64>(setup.reach), 1.0,
                                    static_cast<f64>(setup.stretch));
        if (grow > 1.0 + 1e-9) {
            for (std::size_t i = 1; i < count; ++i)
                points[i] = points[0] + (points[i] - points[0]) * grow;
            solve.stretched = true;
        }
    }
    D3 sight = Unit(ToD(setup.sight));
    const D3 toTarget = ToD(target) - points[count - 1];
    const f64 distance = Len(toTarget);
    solve.deltas.assign(count - 1, Quaternion{0, 0, 0, 1});
    solve.ok = true;
    solve.reached = true;
    for (const D3& point : points)
        solve.points.push_back(ToF(point));
    if (Len(sight) < 0.5 || distance < kTiny)
        return solve;

    constexpr f64 kPi = 3.14159265358979323846;
    const f64 limit = std::clamp(static_cast<f64>(setup.limit), 0.0, kPi);
    const D3 pressed = sight;
    // Where the sight is wanted with the End where the turns so far leave it:
    // toward the target, as far from the press's sight as the limit lets it.
    bool reached = true;
    const auto wanted = [&]() {
        const D3 to = ToD(target) - points[count - 1];
        if (Len(to) < kTiny)
            return pressed;
        const D3 wish = Unit(to);
        const D3 across = Cross(pressed, wish);
        const f64 asked = std::atan2(Len(across), Dot(pressed, wish));
        // Held to the limit, eased over its last tenth so the sight slows
        // into the stop.
        f64 turned = asked;
        const f64 knee = limit * (1.0 - kAimEase);
        if (asked > knee) {
            const f64 soft = limit - knee;
            turned = soft > 1e-9 ? knee + soft * (1.0 - std::exp(-(asked - knee) / soft)) : limit;
        }
        // Falling back to nothing over the last stretch before dead behind,
        // where the side to turn to flips.
        if (asked > kPi - kAimBehind) {
            const f64 t = std::clamp((kPi - asked) / kAimBehind, 0.0, 1.0);
            turned *= t * t * (3.0 - 2.0 * t);
        }
        reached = asked - turned <= 1e-6;
        if (turned < 1e-12 || Len(across) < 1e-12)
            return pressed;
        return Turn(AxisAngle(Unit(across), turned), pressed);
    };
    const auto arcTo = [&](f64 share) {
        const D3 wants = wanted();
        const D3 axis = Cross(sight, wants);
        const f64 sine = Len(axis);
        if (sine < 1e-12)
            return Qd{};
        return AxisAngle(axis * (1.0 / sine), std::atan2(sine, Dot(sight, wants)) * share);
    };
    for (std::size_t j = 0; j + 1 < count; ++j) {
        const f64 stiff = j < setup.stiffness.size() ? std::clamp(static_cast<f64>(setup.stiffness[j]), 0.0, 1.0) : 0.0;
        const Qd turn = arcTo((1.0 - stiff) / static_cast<f64>(count - j));
        for (std::size_t i = j + 1; i < count; ++i)
            points[i] = points[j] + Turn(turn, points[i] - points[j]);
        sight = Turn(turn, sight);
        solve.deltas[j] = ToF(turn);
    }
    solve.endDelta = ToF(arcTo(1.0));
    solve.reached = reached;
    solve.points.clear();
    for (const D3& point : points)
        solve.points.push_back(ToF(point));
    return solve;
}

} // namespace wem
} // namespace models
} // namespace whiteout
