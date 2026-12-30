// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file sc2_wc3_lights.h
 * @brief StarCraft II's and Diablo III's point lights in Warcraft III's terms,
 *        inside WEM.
 *
 * StarCraft II adds a point light to the picture's own values, in gamma, as
 * `colour * intensity * saturate((range - d) / (range - start))^2`
 * (`deferredlight.fx`). Warcraft III 3.0 adds
 * `colour * intensity * exp(-damping d^2) / (1 + linear d + quadratic d^2)` to
 * linear light and reads no start or range. Taken as they stood, such a light
 * kept Warcraft III's default falloff, which the rescale had made a ten
 * thousandth of what it is, and lit the whole map.
 */

#include <optional>

#include <whiteout/common_types.h>
#include <whiteout/models/cross/m2_wc3_lights.h>
#include <whiteout/models/wem/diagnostics.h>
#include <whiteout/models/wem/document.h>

namespace whiteout {
namespace models {
namespace cross {

/// The gamma StarCraft II's picture is in, which its lights are added under.
inline constexpr f32 kSc2LightGamma = 2.2f;

/// @brief The falloff that looks nearest `saturate((end - d) / (end - start))^2`
///        in gamma, by the ground the light covers at each distance. Warcraft
///        III's cannot be flat and then end, so a light that is flat far out
///        dims sooner and ends later. Nothing for a light that reaches nothing.
std::optional<Wc3Falloff> Wc3FalloffForGamma(f32 start, f32 end);

struct Sc2LightReport {
    u32 restated = 0; ///< Point lights given a falloff of their range.
    u32 spots = 0;    ///< Of them, spots written with their cone's share of the light.
    u32 dark = 0;     ///< Of them, those whose range is nothing, turned off.
    wem::Diagnostics diagnostics;
};

/// Every point light of a `.m3`, the ones carrying their `LITE`, takes its
/// colour and intensity as the linear light they are and the falloff of its
/// range, in the document's own units; a spot its cone's share. A Diablo III
/// light takes the falloff alone. A falloff somebody has set stays, and
/// Warcraft III's own lights are left as authored.
Sc2LightReport CrossSc2Lights(wem::Document& document);

/// Whether @p document has a light @ref CrossSc2Lights restates.
bool CarriesSc2Lights(const wem::Document& document);

} // namespace cross
} // namespace models
} // namespace whiteout
