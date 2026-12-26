// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file m2_wc3_billboards.h
 * @brief World of Warcraft's axis-locked billboards as Warcraft III's, inside WEM.
 *
 * Both games lock a bone to one of its own axes and swing the other two to the
 * camera, but not the same other one. Under World of Warcraft's X and Y locks
 * the bone's Z runs along the view (`AnimateBoneMT`), so what lies in its XY
 * plane is seen face on. Warcraft III's X lock points Y at the camera and its Y
 * lock points X (`RotateViewXAxisBillboarded`, `RotateViewYAxisBillboarded`), so
 * the same bone shows that plane edge on. The Z locks agree on an upright bone.
 */

#include <whiteout/common_types.h>
#include <whiteout/models/wem/diagnostics.h>
#include <whiteout/models/wem/document.h>

namespace whiteout {
namespace models {
namespace cross {

struct M2BillboardReport {
    u32 bones = 0; ///< Locked bones that took a parent of their own.
    wem::Diagnostics diagnostics;
};

/// Whether @p document holds a bone `CrossM2Billboards` would change: one a
/// `.m2` import made, locked to its X or Y axis.
bool CarriesM2AxisLocks(const wem::Document& document);

/**
 * @brief Splits every such bone in two: a new helper above it takes its place
 *        in the tree, its lock, its inherit flags and its move and turn keys,
 *        and the bone rides it a fixed quarter turn on.
 *
 * The bone keeps its skin, its children, its scale and everything else that
 * names it. Warcraft III's X lock is a mirrored frame, which no turn undoes: of
 * the bone's axes it is Z, the one along the view, that comes out reversed.
 */
M2BillboardReport CrossM2Billboards(wem::Document& document);

} // namespace cross
} // namespace models
} // namespace whiteout
