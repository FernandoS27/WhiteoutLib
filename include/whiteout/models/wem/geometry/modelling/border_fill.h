// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file border_fill.h
 * @brief Cap (EDIT_MODE_MODELLING_DESIGN.md §3.10), Create Polygon
 *        and Bridge (§3.16).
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
 * @brief Cap (§3.10): the border loop @p edge lies on closed with one polygon.
 *
 * Each corner copies the corner of the face beside the border edge leaving that
 * vertex, so the cap is continuous with its rim, and the cap takes the section
 * and smoothing group of the lowest-numbered rim face. Refused for a loop of
 * fewer than three edges (`CapTooShort`), one whose projection folds
 * (`WouldFold`), and one whose vertices are already a face's
 * (`WouldDuplicateFace`).
 */
ModelPlan PlanCap(Mesh& mesh, const PointTable& points, EdgeId edge);

/**
 * @brief Create Polygon (§3.16): one new face on @p loop, which must be border
 *        vertices in their border order.
 *
 * Each edge of the new face is either new or an existing border edge used
 * against its direction, so it gains its second face wound consistently. Its
 * corners copy the face beside each vertex, as Cap's do, and its section is the
 * lowest-numbered of those.
 *
 * Refused with `WouldPinch` for an interior edge (a third face), with
 * `WouldRepeatVertex` for a repeated vertex, `WouldFold` for a fold,
 * `CapTooShort` under three vertices, and `WindingDisagrees` when a border edge
 * it uses runs the same way it does.
 */
ModelPlan PlanCreatePolygon(Mesh& mesh, const PointTable& points, const std::vector<u32>& loop);

/// One corner of a polygon drawn a point at a time: an existing `vertex`, or a
/// new one at `at` -- on `face`, whose corners and skin it is sampled from, or
/// in space when `face` is invalid, copying its neighbour's.
struct PolygonCorner {
    u32 vertex = kInvalidId;
    Vector3f at{0.0f, 0.0f, 0.0f};
    u32 face = kInvalidId;
};

/**
 * @brief Create Polygon drawn point by point: one face through @p corners, a
 *        new vertex made for each corner that names none.
 *
 * The winding is found rather than given. A border edge the face runs along
 * must be used against its own direction, so those edges vote, and must agree
 * (`WindingDisagrees`); with none to vote, the face turns toward @p facing.
 * Refused otherwise as the loop form is, and with `NoSourceSide` when no
 * corner names a vertex or a face to copy from.
 */
ModelPlan PlanCreatePolygon(Mesh& mesh, const PointTable& points,
                            std::span<const PolygonCorner> corners, const Vector3f& facing);

/// Bridge's parameters (§3.16). `segments` is refused past 1 until the phase
/// that builds it; `twist` offsets which pair the loops start from.
struct BridgeParams {
    u32 segments = 1;
    i32 twist = 0;
};

/**
 * @brief Bridge (§3.16): two border loops of one mesh joined by a band of
 *        quads, one per edge pair.
 *
 * The loops are matched in opposite directions, as a consistent bridge needs,
 * and the starting pair is the one whose connecting edges are shortest in sum;
 * `twist` steps it round. Loops of different lengths are joined where they
 * have run the same share of their length, a triangle wherever one steps on
 * alone. Each face copies its rim faces' corners at the two loops, as Extrude's
 * walls do.
 *
 * Refused with `SameLoop` for one loop twice or loops that share a point,
 * `EmptySelection` when either is not a border loop, and `NotBuiltYet` past one
 * segment.
 */
ModelPlan PlanBridge(Mesh& mesh, const PointTable& points, EdgeId first, EdgeId second,
                     const BridgeParams& params = {});

/**
 * @brief Bridge at the Polygon level (§3.16): two faces of one mesh replaced by
 *        a band of quads between their rims.
 *
 * §3.16's second form -- "two selected faces, which are deleted first, leaving
 * their loops" -- done in one rebuild rather than as a delete and then a
 * bridge, so it is one plan, one refusal and one journal entry. The loops are
 * the two faces' own, taken the way the borders their removal leaves would run,
 * matched in opposite directions and started from the pair whose connecting
 * edges are shortest in sum; `twist` steps it round, as it does there.
 *
 * Each quad copies its corners from the face it grew out of, at both ends: the
 * band wears the two faces' own values, which is what makes a bridge through a
 * textured surface keep the surface's look.
 *
 * Faces of different valence are joined as `PlanBridge` joins loops of
 * different lengths. Refused with `SameLoop` for one face twice or two faces
 * that share a point, `EmptySelection` for a face that is not there, and
 * `NotBuiltYet` past one segment. Two faces that
 * are the whole mesh are not refused: what is left is the band, which is a
 * mesh -- bridging the two ends of nothing is how a tube is made.
 */
ModelPlan PlanBridgeFaces(Mesh& mesh, const PointTable& points, FaceId first, FaceId second,
                          const BridgeParams& params = {});

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
