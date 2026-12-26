// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file extrude.h
 * @brief Extrude, Border Extrude and Hinge (EDIT_MODE_MODELLING_DESIGN.md §3.8).
 */

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// Extrude's three ways of aiming what it moves (§3.8), 3ds Max's.
enum class ExtrudeType : u8 {
    Group,       ///< One direction per region: its area-weighted mean normal.
    LocalNormal, ///< Per vertex: the mean of its selected faces' normals.
    ByPolygon,   ///< Each face on its own, along its own normal.
};

/// How Extrude and Edge Extrude lay their walls' UVs, in every UV set.
enum class WallUv : u8 {
    /// Each wall copies the region face's corners at its edge: a line of the
    /// texture, until it is unwrapped.
    Preserve,
    /// The face outside the edge folded up over the wall, so its texture runs on
    /// with no seam at the foot; the region face folded down where there is none.
    Extend,
    /// Each loop of walls one strip, true to its lengths at the region's texel
    /// density, hung from the region face's corner.
    Strip,
    /// Projected along `ExtrudeParams::projectAxis` at the region's texel density.
    Project,
    /// Extend where the texture already ran on across the edge, Strip elsewhere.
    Automatic,
};

/// Extrude past its type: 3ds Max's Extrude Along Spline segments, taper and
/// twist, a bend for a horn, an aim of the caller's, and Blender's even
/// thickness. The defaults are the plain extrude, to the bit.
struct ExtrudeParams {
    ExtrudeType type = ExtrudeType::Group;
    u32 segments = 1; ///< Rows of walls up the side, 1 to 64; each row its share of the height.
    /// The top's size against the bottom's, less one: -0.5 halves it, 1 doubles
    /// it. Held above -0.95.
    f32 taper = 0.0f;
    f32 twist = 0.0f; ///< Degrees the top turns about the direction, right-handed.
    /// Degrees the path turns toward `bendToward` by the top, along an arc the
    /// height long.
    f32 bend = 0.0f;
    Vector3f bendToward{1.0f, 0.0f, 0.0f}; ///< Its part along each region's direction is dropped.
    /// Every region along this instead of its normals; zero for the type's own.
    Vector3f direction{0.0f, 0.0f, 0.0f};
    /// Local Normal: each point moved further where its faces meet at an angle,
    /// so every face stands the full height off its old plane.
    bool evenThickness = false;
    WallUv wallUv = WallUv::Preserve;
    u32 projectAxis = 2; ///< `Project`'s: 0 X, 1 Y, 2 Z.
};

/**
 * @brief Extrude (§3.8): @p faces lifted, with a wall on every boundary edge,
 *        the walls cut into `segments` rows.
 *
 * A region is the selected faces connected across edges *and across twin edges*
 * (§2.2), so a crease the weld kept apart extrudes as one: one direction, no
 * pair of walls back to back inside the solid, and the twins' copies stay
 * twins. A vertex inside a region moves with it; a boundary vertex is copied
 * once per fan of selected faces around it, which keeps a region that touches
 * itself manifold; and every boundary edge grows one wall quad wound to match
 * its region face, a boundary edge on a hole included.
 *
 * `Group` falls back to `LocalNormal` for a region whose mean normal is shorter
 * than 0.1 (a band, or a closed region, where the normals cancel) or one of
 * whose boundary edges lies within a degree of parallel to it (the wall would
 * have zero area at every height); `fellBack` then says so.
 *
 * Each region turns about its own centre (its faces' centroid, area weighted)
 * and its own direction: row k of n is twisted by `twist·k/n`, scaled by
 * `1 + taper·k/n`, and carried along the bend's arc to `k/n` of the height. All
 * of it is linear in the height, which is the amount. A taper, twist or bend
 * leaves the plan unbounded: its walls cross themselves near 0 by design.
 *
 * Output selection: the extruded faces.
 */
ModelPlan PlanExtrudeFaces(Mesh& mesh, const PointTable& points, const ElementSet& faces,
                           const ExtrudeParams& params);

/// Edge Extrude's three ways of aiming what it grows.
enum class EdgeExtrudeType : u8 {
    Local,  ///< Per vertex: the mean of its edges' ways.
    Group,  ///< One way per run of edges: the mean of theirs, each by its length.
    ByEdge, ///< Each edge a strip of its own, along its own way.
};

/// What Edge Extrude makes of a strip's far side.
enum class EdgeExtrudeEnd : u8 {
    Open,
    Cap,   ///< A closed run's far side one polygon.
    Point, ///< Each run's far side one vertex: a run is a spike, and by edge a row of teeth.
};

/// Edge Extrude past its distance: Extrude's segments, taper, twist, bend, aim
/// and wall UVs, for a strip; and what only a strip has -- its angle off the
/// surface, its curl, an even width, a level end, and an end closed by a cap or
/// a point. The defaults are the plain strip, to the bit.
struct EdgeExtrudeParams {
    EdgeExtrudeType type = EdgeExtrudeType::Local;
    u32 segments = 1; ///< Rows of polygons across the strip, 1 to 64.
    /// Degrees each edge's strip turns about the edge: at 0 a border's carries on
    /// the surface, at 90 it stands up along the normal and at -90 it hangs down.
    /// An interior edge's stands along the normal at 0 and leans to one side of
    /// its run. Not with `direction`.
    f32 angle = 0.0f;
    /// Degrees the strip has rolled by its far side, about the edges and the way
    /// `angle` turns, along an arc the distance long: a lip, a cuff.
    f32 curl = 0.0f;
    /// The far side's size against the edges', less one, about each run's own
    /// centre. Held above -0.95. With `Point`, how far the sides bulge (over 0)
    /// or hollow (under 0).
    f32 taper = 0.0f;
    f32 twist = 0.0f; ///< Degrees the far side turns about the run's direction, right-handed.
    f32 bend = 0.0f;  ///< Degrees the whole run's way turns toward `bendToward` by the far side.
    Vector3f bendToward{1.0f, 0.0f, 0.0f}; ///< Its part along each run's direction is dropped.
    /// Every run along this instead of its own way; zero for the type's own.
    Vector3f direction{0.0f, 0.0f, 0.0f};
    /// Local: a corner goes further, so every new edge stands the full distance
    /// from its old one.
    bool evenWidth = false;
    /// Each run's far side on one plane square to its direction, as far along it
    /// as the edges reach.
    bool levelEnd = false;
    EdgeExtrudeEnd end = EdgeExtrudeEnd::Open;
    /// As Extrude's, laid from the edge outward. `Automatic` runs a border's
    /// texture on, and an interior edge's where it already ran on across it;
    /// that edge's strip is laid flat elsewhere.
    WallUv wallUv = WallUv::Preserve;
    u32 projectAxis = 2; ///< `Project`'s: 0 X, 1 Y, 2 Z.
};

/**
 * @brief Border Extrude (§3.8): a strip grown from the border runs in @p edges.
 *
 * Every border vertex of each selected loop or open run is copied, with one
 * quad per border edge, and aimed along the mean of those edges' OUTWARD
 * directions: per edge, away from the centre of the face behind it, in that
 * face's plane and square to the edge -- so the answer does not depend on how
 * the face is triangulated. The amount is the distance.
 *
 * So the strip continues the surface rather than standing up off it: a plane
 * extruded at its border gets wider, a tube's rim runs on along the tube, and a
 * hole's border closes inward. (Until 2026-09-24 the aim was the face NORMAL,
 * which grew a collar instead: `angle` 90 now.) The offset is mitred at a corner
 * with `evenWidth` alone: without it a vertex shared by two edges meeting at 2θ
 * travels its full amount along the bisector and clears the surface by
 * `amount·cos θ`.
 *
 * A run is the edges given that share a point, border and interior apart; with
 * `ByEdge` each edge is one. It turns about its own centre (its edges' middles,
 * each by its length) and its own direction, the mean of its edges' ways; where
 * those cancel, as round a plane's border, its surface's normal, and round a
 * tube the tube's axis. Every position is linear in the distance. A taper, twist,
 * bend, curl, level end or point leaves the plan unbounded above: its walls may
 * cross themselves by design. `Group` falls back to `Local` for a run whose ways
 * cancel or that has an edge along the mean; `fellBack` then says so.
 *
 * Output selection: the copies of the edges given -- the strip's far edges, one
 * per extruded edge -- ready for the gizmo after Apply. Not the side edges at
 * an open run's two ends, border though they are: a second extrude then runs
 * the strip on instead of growing flaps off it, and a Shift-drag's clone is
 * the selection it moves. (The whole rim until 2026-09-24.) With `Point`, the
 * tips' vertices.
 */
ModelPlan PlanExtrudeBorder(Mesh& mesh, const PointTable& points, const ElementSet& edges,
                            const EdgeExtrudeParams& params = {});

/// Extend borders outward and grow interior strips along the adjacent normals.
/// The strip's base shares point groups with the original two-sided edge.
ModelPlan PlanExtrudeEdges(Mesh& mesh, const PointTable& points, const ElementSet& edges,
                           const EdgeExtrudeParams& params = {});

/**
 * @brief Hinge (§3.8; 3ds Max's Hinge From Edge): @p faces swung about
 *        @p hingeEdge, which must be a boundary edge of the selection -- one
 *        side in it, the other not (`HingeNotOnBoundary` otherwise).
 *
 * Extrude's regions, copies and walls, with the hinge's two vertices PINNED:
 * never copied and never moved, so the region's faces keep them, the hinge
 * edge grows no wall, and the wall on each boundary edge beside it is a
 * triangle. Every selected region turns about the one axis; only the region
 * the hinge is on stays attached at it.
 *
 * The amount is the angle in degrees, and the plan's `hinge` runs from the
 * edge's `from` along the region face's own halfedge, so a positive angle
 * lifts the region along its normal. Unbounded. Output selection: the faces.
 */
ModelPlan PlanHingeFaces(Mesh& mesh, const PointTable& points, const ElementSet& faces,
                         u32 hingeEdge);

/**
 * @brief Hinge at a vertex (§3.8, §5.3's Shift+Rotate at the Border and Edge
 *        levels): the strip `PlanExtrudeBorder` grows from @p edges, swung
 *        about @p hingeVertex -- an end of one of them (`HingeNotOnBoundary`
 *        otherwise) -- along @p axis, which a vertex cannot supply itself.
 *
 * The hinge vertex is pinned and the two quads at it are triangles. The amount
 * is the angle in degrees; unbounded. Output selection: the far edges, the
 * hinge's own end included.
 */
ModelPlan PlanHingeBorder(Mesh& mesh, const PointTable& points, const ElementSet& edges,
                          u32 hingeVertex, const Vector3f& axis);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
