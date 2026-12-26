// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file strip_slide.h
 * @brief A strip dragged along the faces it meets
 *        (EDIT_MODE_MODELLING_DESIGN.md §3.8, "Concave corners").
 *
 * A strip pulled by a drag gives every border edge a wall. An edge that runs
 * the drag's own way -- the flank of a tooth in a stepped rim -- would sweep
 * along itself: a sliver, lying back over the face it grew from. So the concave
 * corner at its foot slides up the flank instead, the wall beside it joins the
 * flank, and the flank grows no wall: 3ds Max's Smart Extrude and Blender's
 * Extrude Manifold, for a border.
 */

#include <span>
#include <utility>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "../mesh.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// One concave corner of a strip and the flank it slides along: one border edge
/// or several in a row, from the corner to the flank's tip.
struct StripSlide {
    std::vector<u32> flank;  ///< The border vertices, the corner first, the tip last.
    std::vector<u32> copies; ///< The strip's copy of each.
    std::vector<u32> walls;  ///< The flank's own walls, which it does without.
    std::vector<u32> faces;  ///< The face behind each of its edges.
    u32 foot = kInvalidId;   ///< The wall that joins the flank, from the corner's other edge.
    u32 tip = kInvalidId;    ///< The wall past the flank's tip.
    bool leaves = false;     ///< The flank leaves the end of `foot`'s edge, not its start.
    /// Where each copy ends up: itself, the flank's vertex it has come level
    /// with, or `kInvalidId` when the flank already covers its place.
    std::vector<u32> stands;
    u32 passed = 0; ///< The flank's vertices the corner's copy is past, the corner included.
};

/// What a strip does at its concave corners, where a drag has it.
struct StripSlides {
    std::vector<StripSlide> slides;
    /// The copies that do not stand where the drag put them, and where they do.
    std::vector<std::pair<u32, Vector3f>> places;
    /// Two of one strip with equal shapes have the same faces: only `places`
    /// tells them apart. Empty when nothing slides.
    std::vector<u32> shape;

    bool empty() const {
        return slides.empty();
    }
};

/**
 * @brief The concave corners of a border strip that slide, for a strip whose
 *        vertices the drag has at @p at.
 *
 * @p strip and @p plan are `PlanExtrudeBorder`'s or `PlanExtrudeEdges`'s, as it
 * left them; @p at is a place per vertex of @p strip.
 *
 * A border edge's wall goes forward when it carries on the face behind it: the
 * drag more than 10° out of the edge. An edge whose wall does not is a flank
 * when it runs within 35° of the drag. Its corner slides when the walls on the
 * corner's other side and past the flank's tip both go forward: a rim dragged
 * sideways, or back over its own faces, is left as the drag makes it. Past the
 * tip the corner goes on along the drag.
 *
 * @p pinned are copies that stay where the drag has them -- the one a snap has
 * landed on its target: no slide moves them.
 */
StripSlides SlidesOf(const Mesh& strip, const ModelPlan& plan, std::span<const Vector3f> at,
                     std::span<const u32> pinned = {});

/**
 * @brief @p strip rebuilt with @p slides' faces, and @p plan carried onto it.
 *
 * The flanks' walls go. A wall beside a flank runs up it, cut into quads across
 * where both its ends pass as many vertices; a corner short of the tip becomes
 * a corner of the face behind the flank. No vertex is made or renumbered, and
 * no face but the strip's; a copy with no place left is in the plan's `loose`.
 * The selection is the strip's far side still, up the flank where that is it.
 *
 * @return false, with @p strip and @p plan untouched, when the result is no
 *         mesh: the drag's own strip then stands.
 */
bool SlideStrip(Mesh& strip, ModelPlan& plan, const StripSlides& slides);

/// `places` written, and the corners on the flanks sampled where they now are:
/// all that changes between two drags of one `shape`.
void PlaceSlides(Mesh& strip, const ModelPlan& plan, const StripSlides& slides);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
