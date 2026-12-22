// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file parts.h
 * @brief Duplicate, Detach and Detach to Element (EDIT_MODE_MODELLING_DESIGN.md
 *        §3.16), and Poke.
 */

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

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

/// Poke's spike past its fan: Extrude's shape (§3.8), ending in a point, and
/// where on each face it stands.
struct PokeParams {
    u32 segments = 1; ///< Rings up the spike, 1 to 64; 1 is the plain fan.
    /// The profile: ring k of n is the face at `(1 - k/n)(1 + taper·k/n)` of
    /// its size, so 0 is a straight cone, above it swells toward a dome and
    /// below it pinches toward a thorn. Held above -0.95.
    f32 taper = 0.0f;
    f32 twist = 0.0f; ///< Degrees the rings turn by the tip, about the normal, right-handed.
    /// Degrees the spike turns toward `bendToward` by its tip, along an arc the
    /// height long.
    f32 bend = 0.0f;
    Vector3f bendToward{1.0f, 0.0f, 0.0f}; ///< Its part along each face's normal is dropped.
    /// Each tip this far from `PokeCentre`, in its face's plane: `PokePoint`.
    Vector3f offset{0.0f, 0.0f, 0.0f};
};

/// Where Poke stands @p face's tip with no offset: its area-weighted
/// centroid, or its corners' mean where that would fall outside a concave
/// face. Needs connectivity.
Vector3f PokeCentre(const Mesh& mesh, FaceId face);

/// `PokeCentre` moved by @p offset's part in the face's plane, and held inside
/// the face: an offset that would leave it stops short of the edge it would
/// cross. Needs connectivity.
Vector3f PokePoint(const Mesh& mesh, FaceId face, const Vector3f& offset);

/**
 * @brief Poke (Blender's Poke Faces, 3ds Max's Insert Vertex on a polygon): each
 *        of @p faces a fan of triangles about a new vertex, its tip.
 *
 * The tip stands at `PokePoint`, its corners and skin sampled from the face
 * there. The amount lifts it along its face's normal: a spike, a stud or a
 * gem's facet up, a dent down. With segments, rings of quads climb to it, each
 * a copy of the face shrunk by the profile, turned by its share of the twist
 * and carried along the bend's arc, every corner sampled where it stands over
 * the face. All of it is linear in the height, which is the amount, and nothing
 * bounds it: a spike's faces are its own. Output selection: the faces made.
 */
ModelPlan PlanPoke(Mesh& mesh, const ElementSet& faces, const PokeParams& params = {});

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
