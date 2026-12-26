// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file collapse_remove.h
 * @brief Collapse and Remove (EDIT_MODE_MODELLING_DESIGN.md §3.7).
 */

#include <whiteout/common_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/**
 * @brief Collapse (§3.7): each connected part of @p selection, over points,
 *        becomes one vertex at its centroid.
 *
 * The survivor's skin is `BlendInfluences` over the part's vertices at equal
 * weight, and per UV island its corners take the centre of that island's UV
 * bounding box from before the collapse, which keeps the seams where they were.
 * Atomic: planned on a copy, and any part the kernel would have to keep apart
 * refuses the whole (`CollapseIllegal`).
 */
ModelPlan PlanCollapse(Mesh& mesh, const PointTable& points, const ElementSet& selection);

/// Remove's one parameter (§3.7): 3ds Max's Ctrl+Backspace, which takes the
/// valence-2 vertices a dissolve leaves with it.
struct RemoveParams {
    bool cleanVertices = false;
};

/**
 * @brief Remove (§3.7): the selected edges dissolved, and the selected vertices
 *        replaced by one face over their ring, so the surface stays closed.
 *
 * A border edge is refused (`BorderEdgeRemove`): Remove closes a surface, and a
 * hole's edge has nothing to close. A vertex's ring is refused when it would
 * repeat a vertex, when the faces around it differ in section, and when the
 * ring's own projection folds. Atomic, as Collapse is.
 */
ModelPlan PlanRemove(Mesh& mesh, const PointTable& points, const ElementSet& selection,
                     const RemoveParams& params = {});

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
