// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file selection.h
 * @brief What a tool reads a selection as: whole points, and connected parts.
 */

#include <vector>

#include <whiteout/common_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/**
 * @brief The element-to-vertex step a tool takes first (Q5, X14): a crack's
 *        twins act as one vertex.
 *
 * Each selected vertex brings every live member of its point, and each selected
 * edge every live edge between the same two points -- its twin across a crack.
 * Faces are as given. Copies a tool made apart are points of their own
 * (`MarkApart`), so they are not brought.
 */
ElementSet PointClosed(const Mesh& mesh, const PointTable& points, const ElementSet& selection);

/**
 * @brief The connected parts of @p selection, over points (§3.17's *Each
 *        part*).
 *
 * Its vertices, joined across what was selected -- a selected face's edges, a
 * selected edge, a mesh edge between two selected vertices -- and across the
 * members of one point. Two groups of faces with an unselected face between
 * them are two parts, though that face's edges join their points. A lone point
 * is a part of its own. Sorted, each part and the list.
 */
std::vector<std::vector<u32>> SelectionParts(const Mesh& mesh, const PointTable& points,
                                             const ElementSet& selection);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
