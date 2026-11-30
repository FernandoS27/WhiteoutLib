// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file m3_keys.h
 * @brief The node native keys the M3 converter and the editor agree on.
 *
 * Hand-written: `m3_native.h` is generated and includes this file, so a
 * regeneration keeps these.
 */

namespace whiteout {
namespace models {
namespace wem {

/// A node native key: this node draws only while its parent does, so a
/// visibility on the parent needs no leaf bone to keep it off this node --
/// the helper an effect crossing plants under its emitter says so.
inline constexpr const char* kNodeSharesParentVisibility = "sharesParentVisibility";

/// A node native key: the editor relinked this node under another parent and
/// keyed it there (EDIT_MODE_SC2_RIG_REBUILD_PLAN.md R2), so its transform keys
/// mean nothing under the parent it shipped with. A `.m3` export writes them
/// under new animation ids, which a shared `.m3a` keyed by the old ones cannot
/// drive (the plan's Q7).
inline constexpr const char* kNodeRelinked = "relinked";

/// A node native key: the node is a `BONE` of the file as well as its own
/// record -- `M3ImportOptions::foldRecordBones` made the two one -- so `toM3`
/// writes it a bone whatever its transform says.
inline constexpr const char* kNodeM3Bone = "m3Bone";
/// Its text: that bone's name, where it is not the node's.
inline constexpr const char* kNodeM3BoneName = "m3BoneName";
/// A node native key: where its record stood among its kind's in the file,
/// which is the order `toM3` writes them in; a node without one goes after
/// every node with one, in node order.
inline constexpr const char* kNodeM3Place = "m3Place";
/// A node native key: a StarCraft II event object whose keys the file placed
/// at the model's origin (an identity transform) where most place theirs at
/// the bone's rest; `toM3` keeps them there.
inline constexpr const char* kNodeM3EventAtOrigin = "m3EventAtOrigin";

} // namespace wem
} // namespace models
} // namespace whiteout
