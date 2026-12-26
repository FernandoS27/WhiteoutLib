// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Extrude's and Edge Extrude's wall UVs (`WallUv`): the walls a plan laid, laid
/// again at each amount.

#include <memory>
#include <span>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/extrude.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "regions.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// A face's UV map carried over the edge a wall stands on, affine in (s, d):
/// `s` along the edge from the wall's from-column, `d` across the wall away
/// from that edge.
struct WallFold {
    Vector2f origin{0.0f, 0.0f};
    Vector2f along{0.0f, 0.0f};
    Vector2f across{0.0f, 0.0f};
};

struct WallLayout {
    struct Wall {
        std::vector<u32> rows; ///< Row faces, bottom first.
        std::vector<u32> from; ///< The from-vertex's column, bottom first: one more than `rows`.
        std::vector<u32> to;
        u32 strip = 0;
        bool extend = false;         ///< Laid by `folds`, else by its strip.
        bool fromTop = false;        ///< The fold hangs from the top edge, not the foot.
        std::vector<WallFold> folds; ///< Per set.
    };
    /// The walls along one boundary loop, or along a run of one, in its order.
    struct Strip {
        std::vector<u32> walls;
        /// Per set: what the first wall's top-left corner keeps, or its foot's
        /// from corner with `fromFoot`.
        std::vector<Vector2f> anchor;
        std::vector<f32> density; ///< Per set: UV per model unit.
        bool fromFoot = false;    ///< Laid up from the foot, not down from the top.
    };
    /// A strip's far side closed by one polygon, laid flat at the strip's scale.
    struct Cap {
        u32 face = kInvalidId;
        std::vector<u32> corners; ///< In the face's order.
        u32 wall = 0;             ///< One of the walls it closes.
    };
    std::vector<u32> sets; ///< The `uvN` laid.
    std::vector<Wall> walls;
    std::vector<Strip> strips;
    std::vector<Cap> caps;
    bool project = false;
    u32 axis = 2;
};

namespace modellingdetail {

// wall_uv.cpp
void layWalls(Mesh& mesh, const WallLayout& layout);
std::shared_ptr<WallLayout> planWalls(const RegionBuild& region, const std::vector<Grown>& rings,
                                      u32 segments, WallUv mode, u32 axis);

/// One edge's wall of an edge strip, by the face behind the edge.
struct EdgeWall {
    HalfedgeId inside; ///< The edge's halfedge along that face.
    HalfedgeId from;   ///< The face's corners at the wall's two ends.
    HalfedgeId to;
    bool interior = false; ///< A face lies past the edge too.
    std::vector<u32> rows; ///< Row faces, foot first.
    std::vector<u32> fromColumn;
    std::vector<u32> toColumn;
};
/// Edge Extrude's walls for `WallUv`, each of @p runs (indices into @p walls) at
/// its own faces' texel density, and @p caps with them. Read off the mesh before
/// its rebuild; the ids are the rebuilt mesh's. Null with no UV set.
std::shared_ptr<WallLayout> planEdgeWalls(const Mesh& mesh, const PointTable& points,
                                          const Twins& twins, std::span<const EdgeWall> walls,
                                          std::span<const std::vector<u32>> runs,
                                          std::vector<WallLayout::Cap> caps, WallUv mode, u32 axis);

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
