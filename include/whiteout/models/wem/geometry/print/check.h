// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file check.h
 * @brief The print report's measurements (PRINT_EXPORT_DESIGN §12), after the
 *        checks of Blender's 3D-Print Toolbox. The host words them.
 */

#include "surface.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {
namespace print {

struct CheckOptions {
    f32 wall = 1.0f; ///< The minimum wall, in the surface's units.
    /// Faces a ray is cast from for the wall measure, spread evenly; 0 is all.
    u32 wallSamples = 40000;
};

enum class PrintLevel : u8 {
    Broken,  ///< An error row is not empty: the file breaks 3MF's rule for a model.
    Closed,  ///< Every shell closed and outward; shells or folds cross.
    OneSkin, ///< Nothing crosses.
};

struct PrintReport {
    // Errors.
    u32 openEdges = 0;        ///< Edges with one face.
    u32 nonManifoldEdges = 0; ///< Edges with three or more.
    u32 misWoundEdges = 0;    ///< Edges whose two faces run them the same way.
    u32 inwardShells = 0;   ///< Wound inward and inside no other shell.
    u32 zeroAreaFaces = 0;
    bool tooFewTriangles = false;
    // Level.
    u32 shells = 0;
    u32 crossingBetween = 0; ///< Face pairs from different shells that cross.
    u32 crossingWithin = 0;  ///< Face pairs of one shell that cross: folds at bent joints.
    // Warnings.
    f32 thinShare = 0.0f; ///< Share of the area whose wall is under the minimum.
    f32 thinnest = 0.0f;  ///< The thinnest wall measured; 0 when none is thin.
    u32 loosePieces = 0;  ///< Shells joined to the largest piece by no crossing and no nesting.
    u32 cavities = 0;     ///< Shells wound inward inside another: voids the union closed in.
    // Notes.
    u32 triangles = 0;
    Vector3f size{0.0f, 0.0f, 0.0f};
    f64 volume = 0.0; ///< Of the closed shells, outward ones adding.
    f64 area = 0.0;

    PrintLevel level = PrintLevel::Broken;
    bool errors() const {
        return openEdges != 0 || nonManifoldEdges != 0 || misWoundEdges != 0 || inwardShells != 0 ||
               zeroAreaFaces != 0 || tooFewTriangles;
    }
};

PrintReport CheckSolid(const Surface& surface, const CheckOptions& options);

} // namespace print
} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
