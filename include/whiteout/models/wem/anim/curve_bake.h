// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file curve_bake.h
 * @brief A StarCraft II clip's smooth tracks restated as the lines the game
 *        plays (SC2_CURVE_LIFT_DESIGN.md §3.5): an `.m3` stream is held or
 *        lerped, so a Hermite or Bezier track lives in the document only.
 */

#include <vector>

#include <whiteout/common_types.h>

#include "../diagnostics.h"
#include "../document.h"
#include "key_reduce.h"

namespace whiteout {
namespace models {
namespace wem {

struct CurveBakeOptions {
    std::vector<u32> clips;    ///< Document clip indices; empty: every clip of the model.
    std::vector<u32> channels; ///< `AnimChannel::id`s; empty: every channel.
    f32 grid = 1.0f / 30.0f;   ///< The frame grid, in seconds; 0 halves only.
    /// `Wc3` clips too, each in every clip whatever `clips` says: a Warcraft
    /// III channel holds one controller (SC2_CURVE_LIFT_DESIGN.md §5.10).
    bool warcraft = false;
};

/// Each Hermite or Bezier sub-track of @p model's `Sc2` clips in scope made
/// `Linear`: keyed at its own keys and at every whole frame of the grid
/// between them, a piece still off the curve halved as `LinearisedTrack`
/// halves it. A track `ReduceKeys` could not thin (a layered clip's node
/// track, a channel held in one clip and interpolated in another, one the
/// reducer never touches) is halved alone, with no grid.
///
/// Returns the sub-tracks it put on the grid, by clip, for the thinning's
/// scope: no entry with an empty channel list, and nothing when it put none.
std::vector<ClipChannels> BakeCurves(Document& document, u32 model, const CurveBakeOptions& options,
                                     Diagnostics& diagnostics);

/// Whether any `Sc2` clip of @p document holds a Hermite or Bezier sub-track.
bool HoldsSc2Curves(const Document& document);

} // namespace wem
} // namespace models
} // namespace whiteout
