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
 *
 * Warcraft III's X lock is a mirrored frame as well, which no turn undoes, so an
 * X lock goes there as a Y lock lying on its side.
 *
 * On to StarCraft II the flags then cross as any Warcraft III node's do, but
 * for one thing: its billboard throws away the turn a bone's own keys give it,
 * unless the bone is a root. World of Warcraft spins a glow that way. Its X lock
 * is not mirrored and stays one.
 */

#include <whiteout/common_types.h>
#include <whiteout/models/wem/diagnostics.h>
#include <whiteout/models/wem/document.h>

namespace whiteout {
namespace models {
namespace cross {

struct M2BillboardReport {
    u32 bones = 0;    ///< Locked bones that took a parent of their own.
    u32 spinning = 0; ///< Facing bones that did, to keep their turn (StarCraft II).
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
 * names it. For Warcraft III an X lock takes two helpers: the upper one has the
 * keys, and the one between lies across it, locked to its Y axis.
 *
 * @p forStarCraft2 leaves the X lock on the one helper, and splits a `.m2` bone
 * that faces the camera on every axis and turns by its own keys too: the helper
 * faces, the bone keeps its turn and rides it.
 */
M2BillboardReport CrossM2Billboards(wem::Document& document, bool forStarCraft2 = false);

} // namespace cross
} // namespace models
} // namespace whiteout
