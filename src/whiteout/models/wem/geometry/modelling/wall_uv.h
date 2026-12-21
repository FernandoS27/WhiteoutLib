// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Extrude's wall UVs (`WallUv`): the walls a plan laid, laid again at each amount.

#include <memory>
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
        std::vector<Vector2f> anchor; ///< Per set: what the first wall's top-left corner keeps.
        std::vector<f32> density;     ///< Per set: UV per model unit.
    };
    std::vector<u32> sets; ///< The `uvN` laid.
    std::vector<Wall> walls;
    std::vector<Strip> strips;
    bool project = false;
    u32 axis = 2;
};

namespace modellingdetail {

// wall_uv.cpp
void layWalls(Mesh& mesh, const WallLayout& layout);
std::shared_ptr<WallLayout> planWalls(const Mesh& mesh, const PointTable& points,
                                      const Twins& twins,
                                      const std::vector<std::vector<u32>>& regions,
                                      const std::vector<Grown>& rings, u32 segments, WallUv mode,
                                      u32 axis);

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
