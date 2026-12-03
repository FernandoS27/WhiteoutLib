// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file place.h
 * @brief The print solid on the plate (PRINT_EXPORT_DESIGN §10): the base, the
 *        ground, the file's grid. Units are millimetres from here on.
 */

#include "surface.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {
namespace print {

enum class BaseShape : u8 { None, Round, Square };

struct BaseOptions {
    BaseShape shape = BaseShape::None;
    f32 margin = 3.0f;    ///< Beyond the footprint, each side.
    f32 thickness = 3.0f;
    f32 sink = 0.2f;      ///< How far the base's top reaches into the soles.
};

/// Adds a closed base under the model's footprint (its points in the lowest
/// twentieth of its height, at least a millimetre), tagged `Made::Base`.
/// Returns false when there is nothing to stand on it.
bool AddBase(Surface& surface, const BaseOptions& options);

/// Moves the surface so its lowest point is on z = 0 and its box's low corner
/// on the origin. Returns the offset applied.
Vector3f PutOnGround(Surface& surface);

struct SnapResult {
    u32 collapsed = 0; ///< Faces the snap left flat, collapsed along their shortest edge.
};

/// Rounds every point to @p step and collapses each face left with no area
/// along its shortest edge, so a closed surface stays closed. Points that land
/// together and share no face stay apart.
SnapResult SnapToGrid(Surface& surface, f32 step);

} // namespace print
} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
