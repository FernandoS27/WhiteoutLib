// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file delete_flip.h
 * @brief Delete (EDIT_MODE_MODELLING_DESIGN.md §3.7), Flip, Hard and Soft
 *        (§3.10).
 */

#include <whiteout/common_types.h>

#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/**
 * @brief Delete (§3.7): the face set without @p selection's faces, the faces
 *        using any of its vertices and the faces either side of any of its
 *        edges, through the rebuild -- 3ds Max's Delete at every level.
 *
 * The repair splits every vertex the deletion pinched, one per fan, and the
 * twins keep the original's `mergeGroup`, so the file still writes one vertex
 * wherever their corners agree. Isolated vertices go, and with them the
 * selected vertices and edges. Deleting every face is refused (`AllFaces`).
 */
ModelPlan PlanDelete(Mesh& mesh, const ElementSet& selection);

/**
 * @brief Flip (§3.10): @p faces reversed, detaching cleanly along their border.
 *
 * Every border vertex of the region is duplicated once per fan of flipped
 * faces, with a fresh `mergeGroup`, before the region is reversed: the kernel
 * cannot hold two faces that disagree on an edge's direction, and leaving it to
 * the repair would shatter the region instead. Each flipped corner's normal is
 * negated and its tangent's `w` with it, so the bitangent is kept, and each
 * stored triangle is reversed. The file does not see any of it: the vertices
 * are coincident and keep their skin.
 */
ModelPlan PlanFlip(Mesh& mesh, const ElementSet& faces);

/// Hard and Soft (§3.10): `sharp` set or cleared on @p edges, whose faces the
/// finish re-shades. Nothing else moves, and nothing renumbers.
ModelPlan PlanSharpen(Mesh& mesh, const ElementSet& edges, bool hard);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
