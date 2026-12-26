// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file inset.h
 * @brief Inset (EDIT_MODE_MODELLING_DESIGN.md §3.8).
 */

#include <whiteout/common_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// Inset's two ways (§3.8): one ring per region, or one per face.
enum class InsetType : u8 { Group, ByPolygon };

/// Inset past its type, Blender's options and two of its own. The defaults are
/// the plain inset, to the bit.
struct InsetParams {
    InsetType type = InsetType::Group;
    /// Each corner mitred so every inner edge lies the amount from its outer
    /// one (Blender's Offset Even); off, a corner moves the amount along its
    /// bisector.
    bool even = true;
    /// The amount a share of the two edges at each corner (Blender's Offset
    /// Relative), so a small face gets a narrow rim and a large one a wide one.
    bool relative = false;
    /// The ring built outside the faces, in the ones around them, which give
    /// way; the faces keep their size. Always one group, and never along a hole.
    bool outset = false;
    /// A region edge on a hole is inset too (Blender's Boundary). Off, it is
    /// kept, and the corner at each end of it slides along it.
    bool borders = true;
    /// The amount stops short of any face folding (`AmountRange`); off, only 0
    /// bounds it.
    bool clamp = true;
    /// The inner faces raised along their normals by this much, or sunk below 0.
    f32 depth = 0.0f;
    /// Each convex inner corner of a face rounded into this many arcs, of the
    /// amount's radius. A corner several faces of a group meet at stays sharp.
    u32 cornerSegments = 0;
};

/**
 * @brief Inset (§3.8): extrude's topology at height 0, the inner vertices moved
 *        in their tangent plane.
 *
 * With `even`, each inner vertex slides along the bisector of its two boundary
 * edges within its own fan, scaled by 1 / sin(half the corner angle), so every
 * inner edge ends up exactly the amount from its outer twin: Blender's even
 * offset. With `borders`, as Blender has it, a region edge on a hole gets its
 * ring quad too.
 *
 * `amountMax` is `AmountRange`'s (D14), which covers an inner edge collapsing,
 * a face inverting, and a reflex inner vertex crossing an inner edge that is
 * not its own. The inner vertices' corners and skin are `Resample`'s (§2.4), so
 * the texture and the binding stay where they were on the surface.
 *
 * Output selection: the inner faces, or with `outset` the faces as they were.
 */
ModelPlan PlanInset(Mesh& mesh, const PointTable& points, const ElementSet& faces,
                    const InsetParams& params);

/// Which side of its edges an edge inset goes to. An open border has one side
/// alone, so this asks nothing of it.
enum class InsetSide : u8 { Inside, Outside, Both };

/// Inset's options at edges (§3.8). The defaults are one even rim.
struct EdgeInsetParams {
    InsetSide side = InsetSide::Inside;
    /// As `InsetParams`: every point of the new edges the amount from the edge
    /// it came from; the amount a share of the edges there; no fold.
    bool even = true;
    bool relative = false;
    bool clamp = true;
    /// The new edges raised off the surface by this much, or sunk below 0. The
    /// faces past them follow at those edges alone.
    f32 depth = 0.0f;
    /// Rows the rim is cut into, 1 to 64.
    u32 segments = 1;
};

/**
 * @brief Inset along edges (§3.8): a rim of faces beside each run of @p edges,
 *        in the surface, the faces there giving way to it.
 *
 * Where two edges meet, the corner is `PlanInset`'s even miter, laid back on
 * the surface when the faces there are not flat. Where a run ends, the new
 * edge ends on the next edge round, which it is slid along: the face past it
 * takes the new corner, so nothing opens. At the corner of a sheet that next
 * edge is the sheet's own border.
 *
 * `Inside`, for a run with a face on either side: away from an open border the
 * run lies along, else into what a closed run encloses (the smaller side),
 * else into the bend of an open one, else to the larger faces. A net, where
 * three edges meet at a point, has no one inside: it gets a rim on every side,
 * whatever @p params says. A crack's twins are one edge with two sides (Q5).
 *
 * Output selection: the new edges, those furthest from @p edges. Refuses
 * `EmptySelection` with no edge beside a face, and `WouldFold` when no rim fits.
 */
ModelPlan PlanInsetEdges(Mesh& mesh, const PointTable& points, const ElementSet& edges,
                         const EdgeInsetParams& params);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
