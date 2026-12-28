// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file material_upgrade.h
 * @brief An old standard material as StarCraft II reads it
 *
 * The 4.8 client rewrites every `MAT_` older than its own on load
 * (0x102A4A6F0). Several flag bits changed meaning on the way, so the raw word
 * of a v15 record says things the game never does. The parser keeps the record
 * as read, for a Save As; whoever draws or edits it applies this first.
 */

#include "structures.h"

namespace whiteout {
namespace m3 {

/// The version an upgraded record states: the newest both clients read, and
/// the first whose flags all mean what `MaterialFlag` names.
inline constexpr i32 kUpgradedStandardMaterialVersion = 19;

/// Brings @p material up to `kUpgradedStandardMaterialVersion`. One already
/// there, or with no version (built, not read), is left as it is.
/// @return Whether it was upgraded.
bool UpgradeStandardMaterial(StandardMaterial& material);

} // namespace m3
} // namespace whiteout
