// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file chamfer.h
 * @brief Chamfer (EDIT_MODE_MODELLING_DESIGN.md §3.9).
 */

#include <whiteout/common_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// Chamfer's parameters (§3.9).
struct ChamferParams {
    u32 segments = 1;   ///< Strips across each edge, 1 to 64; past 1 they follow `profile`.
    f32 profile = 0.5f; ///< The strips' curve, the square of its middle's height: 0.25 flat, 0.5
                        ///< round, toward 1 square.
    /// A hole where each vertex was rather than a polygon. Built for vertices;
    /// at edges it is `NotBuiltYet`.
    bool open = false;
};

/**
 * @brief Chamfer (§3.9): each selected edge replaced by a strip, and each
 *        vertex the selection touches by a ring of points.
 *
 * At every touched vertex each of its edges gets a point: an unselected edge
 * gets one on itself, `amount / sin θ` along it where it shares a face with a
 * selected edge at an angle θ inside [1°, 179°] — so the offset line in that
 * face stays exactly `amount` from the selected edge — and `amount` otherwise,
 * the nearer of two such offsets winning. A face whose corner there lies
 * outside that band (a straight corner, a reflex one) gives a face point
 * instead, and a face whose two edges at the vertex are both selected gives the
 * miter point where its two offset lines meet. The points round the vertex are
 * its ring: three or more close into a patch, two leave the strips meeting
 * along one edge. Members of one point are chamfered as one vertex.
 *
 * `amountMax` is `AmountRange`'s, which covers the edge events *and* the miter
 * events an edge-only rule misses (a cube with all twelve edges chamfered stops
 * at 0.5, where its faces' inner squares run out).
 *
 * Edge and miter points carry `Resample`s, since their distance moves with the
 * amount; a strip's corners come from its own side faces, and across a `seam`
 * from one of them, so the seam stays crisp on the strip's far edge.
 *
 * Past one segment each strip end is a chain across `profile`, a superellipse
 * in the parallelogram its two points span with the old vertex. Strips that
 * end on the same two points share the chain; a face that held both points
 * takes it into its border, and a patch becomes a fan of triangles round the
 * mean of its ring and chains.
 *
 * A selected border edge is refused (`BorderEdgeChamfer`) while `open` is not
 * built: the rules assume a face on each side.
 *
 * Output selection: the strips.
 */
ModelPlan PlanChamferEdges(Mesh& mesh, const PointTable& points, const ElementSet& edges,
                           const ChamferParams& params = {});

/**
 * @brief Chamfer at the Vertex level (§3.9, 3ds Max's): each selected vertex
 *        cut off, a point on each of its edges `amount` along it and a polygon
 *        closing the ring they make.
 *
 * `PlanChamferEdges`' vertex rule with no edge selected: every edge at the
 * vertex gets a point, each face around it trades that corner for the two
 * points on its edges there, and the ring closes into a polygon -- at a border
 * vertex a polygon with a new border edge, and at a corner with two edges no
 * polygon at all. Two selected vertices on one edge each put a point on it, and
 * `amountMax` stops where the two meet. With `open` the polygons are left out
 * and each vertex leaves a hole; `segments` and `profile` are not read.
 *
 * Output selection: the new vertices, and the polygons.
 */
ModelPlan PlanChamferVertices(Mesh& mesh, const PointTable& points, const ElementSet& vertices,
                              const ChamferParams& params = {});

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
