// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file cut_slice.h
 * @brief Cut and Slice (EDIT_MODE_MODELLING_DESIGN.md §3.14).
 */

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// Where one of Cut's clicks landed (§3.14): on a vertex, on a point along an
/// edge, or on a point inside a face. The viewer's pick says which.
struct CutPoint {
    u32 vertex = kInvalidId; ///< Set: the click took this vertex.
    u32 edge = kInvalidId;   ///< Set: a point along this edge, at `t` from its first end.
    u32 face = kInvalidId;   ///< Set: a point inside this face, at `at`.
    f32 t = 0.5f;
    Vector3f at{0.0f, 0.0f, 0.0f};
};

/**
 * @brief Cut (§3.14): the surface cut from @p from to @p to, under the
 *        screen-space line between them.
 *
 * @p plane is the plane through the eye and the two points — in an orthographic
 * view, the one holding the view direction. The cut starts in the first point's
 * face and crosses every edge that plane crosses on the way to the second,
 * making a vertex at each crossing and an edge between consecutive ones. A
 * point on an edge is `SplitEdge`'s vertex; a point on a vertex is that vertex.
 *
 * A point inside a face is the viewer's to hold: the kernel cannot keep an edge
 * that ends inside one, so such a point is only realised once the chain leaves
 * the face again (§3.14), and this takes the pair it leaves on.
 *
 * Refused with `NothingToSlice` when the two points are the same or the walk
 * reaches no crossing, and with `WouldFold` when a cut would repeat an edge.
 *
 * Output selection: the edges of the cut, and the one vertex it ended on.
 */
ModelPlan PlanCut(Mesh& mesh, const PointTable& points, const CutPoint& from, const CutPoint& to,
                  const Vector3f& plane);

/// What Slice does with the cut it made (§3.14).
enum class SliceMode : u8 {
    Cut,    ///< Leave both sides joined along it.
    Split,  ///< Part them: the vertices along the cut are doubled.
    Remove, ///< Drop one side, through Delete's rebuild.
};

/// Slice's plane and mode (§3.14). The plane is the gizmo's widget, or
/// QuickSlice's two clicks.
struct SliceParams {
    Vector3f origin{0.0f, 0.0f, 0.0f};
    Vector3f normal{0.0f, 0.0f, 1.0f};
    SliceMode mode = SliceMode::Cut;
    bool keepPositive = true; ///< Remove: the side the normal points at stays.
};

/**
 * @brief Slice (§3.14): @p faces cut along a plane — every face when @p faces
 *        is empty.
 *
 * Every edge the plane crosses strictly gets a vertex at the crossing; a vertex
 * within the mesh's own tolerance of the plane is snapped onto it and used as
 * the crossing instead, so no sliver is made. Each crossed face is split
 * between its crossings, paired in order along the plane's line through it — a
 * concave face can cross four times. `Split` then parts the two sides and
 * `Remove` drops one.
 *
 * Refused with `NothingToSlice` when the plane crosses no selected face.
 *
 * Output selection: the edges along the cut.
 */
ModelPlan PlanSlice(Mesh& mesh, const PointTable& points, const ElementSet& faces,
                    const SliceParams& params);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
