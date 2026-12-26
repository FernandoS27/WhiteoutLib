// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file planar.h
 * @brief Make Planar and the plane that fits a selection
 *        (EDIT_MODE_MODELLING_DESIGN.md §3.17).
 */

#include <span>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/**
 * @brief Make Planar (§3.17): @p vertices moved onto the plane that fits them
 *        best, or onto the axis plane through their centre.
 *
 * With `axis` 0, 1 or 2 the plane is the one square to that axis through the
 * selection's centre; with 3 it is the least-squares fit of the points
 * themselves, which is what flattening a dented face wants; points along a
 * line fit none, refused `NoPlane`.
 *
 * The amount takes each point from where it is (0) to the plane (1).
 */
ModelPlan PlanMakePlanar(Mesh& mesh, const PointTable& points, const ElementSet& selection,
                         u32 axis);

/**
 * @brief The least-squares plane through @p points -- §3.17's *Best fit*.
 *
 * @p origin comes back as their centre and @p normal as the smallest
 * eigenvector of their scatter, found by Jacobi rotations.
 * Both are always written, so a caller may use them without checking.
 *
 * @return false when the scatter has no smallest direction -- fewer than three
 *         points, all of them in one place, or all of them along one line. The
 *         normal is then `{0, 0, 1}`, which is a plane but not a fitted one, and
 *         a caller drawing the fit should say nothing rather than draw that.
 */
bool FitPlane(std::span<const Vector3f> points, Vector3f* origin, Vector3f* normal);

/**
 * @brief Make Planar onto the plane the caller names (§3.17): @p origin a point
 *        on it, @p normal its direction.
 *
 * What the axis form does once it has resolved its axis into a plane, and what
 * a plane a hand has placed calls instead. The amount takes each point from
 * where it is (0) to that plane (1), as it does there.
 *
 * Refused with `ZeroAmount` for a zero-length @p normal, which names no plane.
 * One point is enough here, where the fit wants three.
 */
ModelPlan PlanMakePlanar(Mesh& mesh, const PointTable& points, const ElementSet& selection,
                         const Vector3f& origin, const Vector3f& normal);

/// One part of a Make Planar and the plane it goes onto: a point on it and its
/// direction.
struct PlanarPart {
    std::vector<u32> vertices;
    Vector3f origin{0.0f, 0.0f, 0.0f};
    Vector3f normal{0.0f, 0.0f, 1.0f};
};

/**
 * @brief Make Planar with a plane per part (§3.17's *Each part*): every part's
 *        vertices onto its own plane, as the caller found it.
 *
 * The amount is the other forms': 0 where each point is, 1 on its plane. A
 * part with a zero-length normal is skipped and counted in `kept`
 * (`keptBecause` `NoPlane`); with none left, refused `NoPlane`. With every
 * point on its plane to rounding, refused `ZeroAmount`.
 */
ModelPlan PlanMakePlanar(Mesh& mesh, std::span<const PlanarPart> parts);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
