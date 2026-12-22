// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file connect.h
 * @brief Insert Vertex, Divide and Connect (EDIT_MODE_MODELLING_DESIGN.md §3.14).
 */

#include <whiteout/common_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// Insert Vertex (§3.14): @p edge split at @p t, `SplitEdge`'s vertex. Its
/// corners are lerped from one ordered pair, its skin blended, and it is a
/// point of its own. Nothing moves afterwards, so the plan has no amount.
/// Refused with `ZeroAmount` when @p t lands within the mesh's tolerance of an end.
ModelPlan PlanInsertVertex(Mesh& mesh, EdgeId edge, f32 t);

/// Divide (§3.14): every edge in @p edges cut into @p segments equal parts.
ModelPlan PlanDivide(Mesh& mesh, const ElementSet& edges, u32 segments = 2);

/// Connect's parameters (§3.14), re-planned when either moves (§5.4 step 3).
struct ConnectParams {
    u32 segments = 1; ///< How many new vertices each selected edge takes.
    f32 pinch = 0.0f; ///< Past 0: `NotBuiltYet` until the phase that spreads them.
};

/**
 * @brief Connect at the Vertex level (§3.14): each face holding two or more
 *        selected vertices split between them.
 *
 * With more than two in one face, each pair of consecutive selected corners in
 * loop order that do not already share an edge is joined — 3ds Max's rule,
 * which turns a hexagon's corners 0, 2 and 4 into an inner triangle. Refused
 * with `NotOneFace` when no face holds two, and with `DiagonalExists` when
 * every pair is already joined.
 *
 * Output selection: the new edges. Nothing moves, so there is no amount.
 */
ModelPlan PlanConnectVertices(Mesh& mesh, const PointTable& points, const ElementSet& vertices);

/**
 * @brief Connect at the Edge level (§3.14): `segments` vertices on every
 *        selected edge, joined across every face that holds exactly two.
 *
 * A face with three or more selected edges gets its edge vertices only, and
 * `kept` counts it. A crack's twin edges (Q5) are cut with each selected edge
 * and slide with it, so the crack stays shut. The amount is Slide, in [-1, 1]
 * of each new vertex's free length along its own edge; 0 is the centre, not a
 * cancel (§3.1).
 *
 * Output selection: the new edges.
 */
ModelPlan PlanConnectEdges(Mesh& mesh, const PointTable& points, const ElementSet& edges,
                           const ConnectParams& params = {});

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
