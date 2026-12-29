// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file m3_math.h
 * @brief StarCraft II's track read and layer blend arithmetic.
 *
 * Moved here from the viewer's `io/m3/m3_animation.h`, which keeps the parts
 * tied to M3's own structures and forwards these, so the M3 adapter and the
 * `Animator` share one copy (WEM_ANIMATION_RUNTIME_DESIGN.md §3.1, §3.3).
 */

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include <cstddef>
#include <span>
#include <vector>

namespace whiteout {
namespace models {
namespace wem {

/// @brief Where a time lands in a keyframe block.
struct M3KeySpan {
    /// @brief Indices of the bracketing keys; equal when the time is pinned to
    ///        a single key.
    std::size_t i0 = 0;
    std::size_t i1 = 0;
    f32 frac = 0.0f;
    bool valid = false;
};

/// @brief Bracket @p timeMs inside @p times, by the engine's own bisection
///        (SC2 4.8 `0x10292B160`), so its answers on a stamp are the engine's:
///
///  - two keys on a track's first stamp: the second;
///  - two keys on a later stamp: whichever the bisection lands on;
///  - a step track on its last stamp: still the key before it.
///
/// @param interpolate false ⇒ hold the left key (a step track).
M3KeySpan M3LocateKey(std::span<const i32> times, i32 timeMs, bool interpolate);

/// @brief @p timeMs on a looping track's block, which wraps on the end frame
///        the block states and not on its last key. One that states none never
///        wraps.
inline i32 M3WrapTime(i32 timeMs, i32 endFrame) {
    return endFrame > 0 ? timeMs % endFrame : timeMs;
}

/// @brief Componentwise quaternion lerp — deliberately not a slerp.
///
/// Reproduces `M3Anim_EvalTrackQuat`, which does a plain SSE lerp with no
/// normalisation and no hemisphere correction. Real slerping happens one level
/// up, when several layers are combined.
Quaternion M3LerpQuatRaw(const Quaternion& a, const Quaternion& b, f32 t);

/// @brief The widest turn, in degrees, one span of an `.m3` rotation stream
///        is written with as keyed. The raw lerp sags to |q| = cos(turn/4)
///        mid-span, and the engine's unit-formula basis shrinks with it: under
///        1% here, which the game's own files play, and far more past it.
inline constexpr f32 kM3MaxSpanDegrees = 30.0f;
/// @brief The widest piece a span past `kM3MaxSpanDegrees` is cut into: one
///        that sags by half `CrossingTolerance::length`.
inline constexpr f32 kM3PieceDegrees = 7.5f;

/// @brief Fills a rotation stream in so no span between two keys in one
///        hemisphere turns more than `kM3MaxSpanDegrees`: such a span is cut
///        on its arc, slerped, into pieces of `kM3PieceDegrees` at most,
///        stamped at whole milliseconds, never more pieces than the span has
///        milliseconds. A pair in opposite hemispheres is left as it is: the
///        raw lerp plays it as a motion of its own.
void M3SubdivideRotations(std::vector<i32>& stamps, std::vector<Quaternion>& keys);

/// @brief Whether `M3SubdivideRotations` cuts the span from @p a to @p b,
///        @p spanMs long: if so it reads as no line of its components.
bool M3CutsSpan(const Quaternion& a, const Quaternion& b, i32 spanMs);

/// @brief What a stream `M3SubdivideRotations` wrote plays between keys @p a
///        and @p b, @p spanMs apart, at @p t of the span: the raw lerp within
///        the piece of the arc @p t falls in.
Quaternion M3LerpQuatArc(const Quaternion& a, const Quaternion& b, i32 spanMs, f32 t);

/// @brief Slerp used to combine two layers' rotations, with the shortest-arc
///        sign fix the track-level lerp omits.
Quaternion M3SlerpQuat(const Quaternion& a, const Quaternion& b, f32 t);

/// @brief The blend factor one contribution applies, given the weight already
///        accumulated below it.
///
/// `t = w / (acc + w)`, shaped by `t²(3 − 2t)`. Constants verified in the
/// binary (`-2.0f`, `3.0f`); a plain normalised mean is visibly different on
/// any three-way blend.
inline f32 M3SmoothstepFactor(f32 accumulated, f32 w) {
    const f32 denom = accumulated + w;
    if (denom <= 0.0f)
        return 1.0f;
    const f32 t = w / denom;
    return t * t * (3.0f - 2.0f * t);
}

/// @brief @p frame, a model-space frame in WEM's axes, in the axes an `.m3`
///        states its bones in: the conjugation `toM3` writes a bind with. What
///        a host that poses an `.m3` actor from a WEM pose hands it.
Matrix44f M3FrameOf(const Matrix44f& frame);
/// @brief The inverse: a frame in an `.m3`'s axes — a record's own, under the
///        bone it rides — in WEM's.
Matrix44f WemFrameOf(const Matrix44f& frame);

/// @brief Budget the weight walk starts with, and the epsilon it stops at.
inline constexpr f32 kM3StartBudget = 1.0f;
inline constexpr f32 kM3BudgetEpsilon = 1e-5f;
/// @brief Above this remaining budget the first contribution is returned as-is.
inline constexpr f32 kM3SettledBudget = 0.99999f;

} // namespace wem
} // namespace models
} // namespace whiteout
