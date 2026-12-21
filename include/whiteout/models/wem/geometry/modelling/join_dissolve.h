// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file join_dissolve.h
 * @brief To Quads and To Polygons (EDIT_MODE_MODELLING_DESIGN.md §3.2, §3.3).
 */

#include <whiteout/common_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// To Quads (§3.2): Blender's Triangles to Quads.
struct JoinTrianglesParams {
    f32 faceAngle = 0.698131701f;  ///< 40 degrees: the two normals differ by at most this.
    f32 shapeAngle = 0.698131701f; ///< 40 degrees: every quad corner within this of 90.
    bool delimitFlagged = true;    ///< Never across a `seam` or `sharp` edge.
    f32 topologyInfluence = 0.0f;  ///< Blender 4.4's grid propagation; a later phase builds it.
    bool deselectJoined = false;   ///< Output the triangles left over instead.
};

/// Joins pairs of triangles among @p faces into quads, cheapest first, never
/// across a section, smoothing group or corner-value difference (§3.2). Each
/// quad keeps both triangles as its row, so what the file gets is unchanged.
/// `JoinDiagonals` (`select.h`) marks, without joining, the pairs it would.
ModelPlan PlanJoinTriangles(Mesh& mesh, const PointTable& points, const ElementSet& faces,
                            const JoinTrianglesParams& params = {});

/// To Polygons (§3.3).
struct LimitedDissolveParams {
    f32 angle = 0.0872664626f; ///< 5 degrees.
    bool delimitFlagged = true;
};

/// Dissolves interior edges between faces of @p faces, flattest first, keeping
/// every vertex; refuses each dissolve whose union row is not a valid cut or
/// strays more than `angle` from the merged face's normal.
ModelPlan PlanLimitedDissolve(Mesh& mesh, const PointTable& points, const ElementSet& faces,
                              const LimitedDissolveParams& params = {});

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
