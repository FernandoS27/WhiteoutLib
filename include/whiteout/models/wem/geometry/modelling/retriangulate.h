// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file retriangulate.h
 * @brief Turn, Edit Triangulation, Retriangulate and Triangulate
 *        (EDIT_MODE_MODELLING_DESIGN.md §3.4), and Turn on a real edge (§3.14).
 */

#include <whiteout/common_types.h>

#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// Turn (§3.4): the drawn diagonal @p a - @p b of @p face swapped for the other
/// diagonal of its two triangles. Rows only.
ModelPlan PlanTurn(Mesh& mesh, FaceId face, VertexId a, VertexId b);

/// Edit Triangulation (§3.4): the diagonal @p a - @p b added to @p face's cut;
/// the diagonals it crosses are re-cut by the automatic rule on each side.
ModelPlan PlanEditTriangulation(Mesh& mesh, FaceId face, VertexId a, VertexId b);

/// Retriangulate (§3.4): @p faces re-cut by the automatic rule and stored.
ModelPlan PlanRetriangulate(Mesh& mesh, const ElementSet& faces);

/// Triangulate (§3.4): @p faces split into their drawn triangles. A face whose
/// cut uses a diagonal that already is an edge stays a polygon, counted in `kept`.
ModelPlan PlanTriangulate(Mesh& mesh, const ElementSet& faces);

/// Turn on a real edge (§3.14): rotated to the next corners round its two
/// faces, Blender's Rotate Edge; between two triangles that is `FlipEdge`.
/// Refused with `DiagonalExists` when the new edge is already there, and
/// `WouldFold` when either new face would fold.
ModelPlan PlanTurnEdge(Mesh& mesh, EdgeId edge);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
