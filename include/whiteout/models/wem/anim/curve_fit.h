// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file curve_fit.h
 * @brief Linear tracks lifted to curves that play the same within a tolerance
 *        (SC2_CURVE_LIFT_DESIGN.md §4 to §7).
 *
 * A track's keys are searched for the fewest that, with slopes read off the
 * data or solved for, give spans whose curve stays within ε of the lines in
 * model space. A track is lifted only where its stored values fall far enough
 * (§5.7); every other track stays exactly as it was.
 */

#include <functional>
#include <optional>
#include <vector>

#include <whiteout/common_types.h>

#include "../diagnostics.h"
#include "../document.h"
#include "key_reduce.h"

namespace whiteout {
namespace models {
namespace wem {

struct CurveFitOptions {
    /// ε in model units; 0 means @ref heightShare of `ModelHeight`.
    f32 tolerance = 0.0f;
    f32 heightShare = 0.005f;
    f32 floorShare = 0.10f;     ///< As `KeyReduceOptions`.
    f32 importantShare = 0.5f;  ///< As `KeyReduceOptions`.
    /// What a vector track is written as: Hermite, or Bezier, the same curve.
    Interpolation vectors = Interpolation::Hermite;
    /// A track is lifted when its stored values fall to this share of its
    /// linear keys: a whole key stores 2, a split one 3 (§5.7).
    f32 worthShare = 0.75f;
    /// A cheap fit first (§6), which ends a track that would not pay; off,
    /// every track gets the full fit.
    bool screen = true;
    /// §5.6: a solve that misses ε by less than 2.5 times is pushed toward
    /// the smallest worst error by three rounds of Lawson's reweighting. Some
    /// fewer keys, for a slower run.
    bool refine = false;
    std::vector<u32> clips;    ///< Document clip indices; empty: every clip of the model.
    std::vector<u32> channels; ///< `AnimChannel::id`s; empty: every channel.
    std::vector<ClipChannels> clipChannels;
    std::vector<KeptKeys> kept;
    KeyCompanionTolerances companions;
    u32 threads = 0;
    /// Asked ahead of every span, from any of the threads: true stops, and the
    /// clips not yet done stay as they were.
    std::function<bool()> cancelled;
    /// How many of the keys in scope are done with, one call at a time. A clip
    /// fitted again at half the tolerance adds its keys to @p total again.
    std::function<void(u32 done, u32 total)> progress;
};

struct CurveFitRow {
    u32 index = kInvalidIndex; ///< A clip or a node.
    u64 keysBefore = 0;
    u64 keysAfter = 0;
    u64 splitKeys = 0;
    u32 tracksLifted = 0;
    u32 tracksLeft = 0;
    f32 maxError = 0.0f;
    f32 rmsError = 0.0f;
};

struct CurveFitReport {
    f32 tolerance = 0.0f; ///< The ε used, in model units.
    u64 keysBefore = 0;
    u64 keysAfter = 0;
    u64 splitKeys = 0;
    /// Values the lifted tracks store, and what they stored as lines.
    u64 valuesAfter = 0;
    u64 valuesBefore = 0;
    u32 tracksLifted = 0;
    u32 tracksLeft = 0; ///< Tried and not lifted.
    f32 maxError = 0.0f;
    f32 rmsError = 0.0f;
    std::vector<CurveFitRow> clips; ///< Per clip in scope.
    std::vector<CurveFitRow> nodes; ///< Per node with a track tried.
    /// Clips the final check found over ε, fitted again at ε/2.
    std::vector<u32> repaired;
    /// Clips left linear: a repair that still failed, or a run cancelled
    /// before them.
    std::vector<u32> kept;
    std::vector<std::vector<f32>> vertexError;
    Diagnostics diagnostics;
};

/// Lifts the linear tracks of @p model that pay (§5.7) to curves that play the
/// same within ε, and says how far everything moved.
CurveFitReport FitCurves(Document& document, u32 model, const CurveFitOptions& options = {});

/// An upper bound on the tolerance a thinned linear track was exported at
/// (§6.1), in the track's units (a rotation's in radians); nothing where no
/// key has both neighbours a frame away.
std::optional<f32> ThinningTolerance(const SubTrack& track, geom::AttrType type, f32 frame = 1.0f / 30.0f);

/// §6.1's advice over @p options' scope: the median of its node tracks'
/// `ThinningTolerance`, in model units, a turn's or a scale's at its node's
/// reach. At or under it a lift saves little; it decides nothing.
std::optional<f32> ThinnedAt(const Document& document, u32 model, const CurveFitOptions& options = {});

} // namespace wem
} // namespace models
} // namespace whiteout
