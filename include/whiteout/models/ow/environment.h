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
    f32 a = 0.3f; ///< Shoulder.
    f32 b = 0.1f; ///< The straight part, and
    f32 c = 0.1f; ///< its angle.
    f32 d = 0.3f; ///< Toe.
    f32 e = 0.01f;
    f32 f = 0.3f;
    f32 white = 2.5f; ///< What becomes white.
};

struct Environment {
    /// Linear, times its intensity. A white surface that faces it is lit to
    /// this: the game does not divide by pi.
    Vector3f sun{0.0f, 0.0f, 0.0f};
    f32 exposure = 1.0f; ///< Scales the picture ahead of the curve.
    ToneCurve tone;
    /// A 32x32x32 table as a strip of its 32 blue slices, over the toned colour
    /// raised to 1/2.2. 0 for none.
    Guid grading = 0;
};

} // namespace whiteout::models::ow
