// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file parts.h
 * @brief Duplicate, Detach and Detach to Element (EDIT_MODE_MODELLING_DESIGN.md
 *        §3.16), and Poke.
 */

#include <whiteout/common_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/**
 * @brief Duplicate (§3.16): the selected faces copied inside their own mesh, as
 *        a shell of their own.
 *
 * Every vertex the copy needs is copied with it, once per fan of chosen faces
 * round it, with a fresh `mergeGroup`, so nothing welds the two together. The copies sit exactly on
 * the originals until something moves them — the viewer's Shift+Move does it in the same entry.
 *
 * Output selection: the copies.
 */
ModelPlan PlanDuplicate(Mesh& mesh, const ElementSet& faces);

/**
 * @brief Detach to a new mesh (§3.16): @p faces lifted out of @p mesh into
 *        @p made, which the caller appends to the model.
 *
 * @p made comes back as @p mesh with every other face deleted, so it carries
 * the source's props, its vertices' skin and every layer they had; a vertex the
 * faces left behind also use is copied by that deletion. With @p keep the
 * source is left as it was — Detach as a clone, which of every face is the
 * whole mesh again. Both keep the source's sections, a faceless one too, as
 * Blender's Separate and 3ds Max's Detach keep every material slot.
 *
 * Refused for every face of the mesh without @p keep (`AllFaces`: the Mesh
 * level is where a whole mesh is moved) and for none (`EmptySelection`).
 */
ModelPlan PlanDetach(Mesh& mesh, const ElementSet& faces, Mesh& made, bool keep);

/**
 * @brief Detach to element (§3.16): the selected faces split from the rest
 *        along their border, staying in the same mesh as their own shell.
 *
 * This is Flip's first step without the reversal: every border vertex of the
 * region is copied once per fan of selected faces, with a fresh `mergeGroup`.
 *
 * Refused for every face of the mesh (`AllFaces`) and for none
 * (`EmptySelection`).
 */
ModelPlan PlanDetachToElement(Mesh& mesh, const ElementSet& faces);

/**
 * @brief Poke (Blender's Poke Faces): each of @p faces a fan of triangles about
 *        a new vertex at its centre.
 *
 * The centre is the face's area-weighted centroid, its corners and skin sampled
 * from the face there. The amount lifts each centre along its face's normal: a
 * spike, a stud or a gem's facet up, a dent down. Output selection: the
 * triangles.
 */
ModelPlan PlanPoke(Mesh& mesh, const PointTable& points, const ElementSet& faces);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
