// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file environment.h
 * @brief What Overwatch lights a map with: the map's file (`002`) names a cube
 *        of its surroundings and its environment (`117`), which holds the sun
 *        and how the picture is turned into display colours.
 */

#include <whiteout/common_types.h>
#include <whiteout/models/ow/guid.h>
#include <whiteout/vector_types.h>

#include <algorithm>
#include <cmath>

namespace whiteout::models::ow {

struct Map {
    /// A texture of whole cubes in BC6H, one for the map and then one for each
    /// place that has its own. Each mip is blurred for a rougher surface, up to
    /// the one 4 texels wide for a fully rough one. A cube is looked up with the
    /// direction's Z negated.
    Guid reflections = 0;
    Guid environment = 0;
};

/// `f(x) / f(white)`, f being Hable's filmic curve
/// `(x(Ax + CB) + DE) / (x(Ax + B) + DF) - E/F`.
struct ToneCurve {
    f32 a = 0.1f; ///< Shoulder.
    f32 b = 0.3f; ///< The straight part, and
    f32 c = 0.1f; ///< its angle.
    f32 d = 0.3f; ///< Toe.
    f32 e = 0.01f;
    f32 f = 0.3f;
    f32 white = 2.5f; ///< What becomes white.
};

/// How the game sets its exposure by the light there is, as an eye does.
struct Adaptation {
    f32 darkEv = -0.5f;    ///< Aimed at in a scene of luminance `dark`,
    f32 brightEv = -0.25f; ///< and of `bright`: a mean of `0.5 * 2^ev`.
    f32 dark = 0.15f;
    f32 bright = 0.5f;
    f32 darkest = 0.2f; ///< The exposure follows the scene between these two only.
    f32 brightest = 4.0f;

    /// The exposure the game settles on in a scene of mean @p luminance.
    f32 exposure(f32 luminance) const {
        const f32 t = bright > dark ? (luminance - dark) / (bright - dark) : 1.0f;
        const f32 ev = darkEv + (brightEv - darkEv) * std::clamp(t, 0.0f, 1.0f);
        const f32 least = 1.0f / std::max(brightest, 1e-3f);
        const f32 most = std::max(1.0f / std::max(darkest, 1e-3f), least);
        return luminance > 0.0f ? std::clamp(0.5f * std::exp2(ev) / luminance, least, most)
                                : std::clamp(1.0f, least, most);
    }
};

struct Environment {
    /// Linear, times its intensity. A white surface that faces it is lit to
    /// this: the game does not divide by pi.
    Vector3f sun{0.0f, 0.0f, 0.0f};
    f32 exposure = 1.0f; ///< Scales the picture ahead of the curve, over the adaptation's own.
    Adaptation adaptation;
    ToneCurve tone;
    /// The display colour, past its gamma of 2.2, is raised to `10^(1 - 2 * contrast)`.
    f32 contrast = 0.5f;
    f32 ambient = 1.0f; ///< Scales the light a hero gathers from around.
    /// A 32x32x32 table as a strip of its 32 blue slices, over the toned colour
    /// raised to 1/2.2. 0 for none.
    Guid grading = 0;
};

} // namespace whiteout::models::ow
