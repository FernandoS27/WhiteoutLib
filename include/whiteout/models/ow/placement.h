// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file placement.h
 * @brief What puts Overwatch's models somewhere, and with which look: the maps'
 *        lists (`0BC`) and effects (`00D`, `08E`, `08F`). Nothing in a model says
 *        how it is dressed.
 */

#include <whiteout/common_types.h>
#include <whiteout/models/ow/guid.h>

namespace whiteout::models::ow {

struct Placement {
    Guid object = 0; ///< A model, or an entity, which has a look of its own.
    Guid look = 0;   ///< What it wears there; 0 when nothing is said.
    u32 count = 1;
};

/// What a file of type `0BC` lists; its GUID has this above the map's index.
enum class PlacementKind : u16 {
    ModelGroups = 0x01, ///< Many of one model at a time.
    Entities = 0x0B,
    Models = 0x25,
};
constexpr PlacementKind placementKind(Guid guid) {
    return static_cast<PlacementKind>((guid >> 32) & 0xFFFF);
}

} // namespace whiteout::models::ow
