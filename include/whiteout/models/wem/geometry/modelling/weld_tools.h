// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file weld_tools.h
 * @brief Target Weld and Weld (EDIT_MODE_MODELLING_DESIGN.md §3.6).
 */

#include <whiteout/common_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// Target Weld (§3.6): the point of @p source onto the point of @p target.
ModelPlan PlanTargetWeld(Mesh& mesh, const PointTable& points, VertexId source, VertexId target);

/// Target Weld at the Border level: border edge @p source onto border edge
/// @p target, `from` onto `to` and `to` onto `from`.
ModelPlan PlanTargetWeldEdges(Mesh& mesh, const PointTable& points, EdgeId source, EdgeId target);

/// Weld's default threshold: `CoincidenceTolerance` x 100.
f32 DefaultWeldThreshold(const Mesh& mesh);

/// Weld (§3.6): every selected vertex within @p threshold of another merges, the
/// members of one point included, all at once; each cluster keeps its most
/// central vertex at the cluster's centroid.
ModelPlan PlanWeld(Mesh& mesh, const PointTable& points, const ElementSet& selection,
                   f32 threshold);

/// Weld's `onto` form (Weld on Snap): each vertex of @p sources merges onto one
/// vertex of @p targets within @p threshold, one to one, preferring the one bound
/// alike, then the nearest; never two sources together, so the twins of a crease
/// moved as one point stay apart. Both lists are taken as given, whole points
/// named by the caller: after a Snap the point table would make them one.
ModelPlan PlanWeld(Mesh& mesh, const PointTable& points, const ElementSet& sources,
                   const ElementSet& targets, f32 threshold);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
