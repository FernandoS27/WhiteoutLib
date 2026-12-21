// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file symmetry.h
 * @brief Symmetrize and Mirror (EDIT_MODE_MODELLING_DESIGN.md §3.15).
 */

#include <span>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "../select.h"
#include "plan.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// Symmetrize's options (§3.15): which plane, and which side is the source.
/// The axis is Skin's own `MirrorAxis` as a number: 0 X, 1 Y, 2 Z.
struct SymmetrizeParams {
    u32 axis = 1;
    bool fromPositive = true; ///< + to -, or the other way.
    /// The plane the two halves meet on, when it is not an axis plane through
    /// the model's origin: a point on it and its direction.
    ///
    /// A zero-length `normal` -- the default -- means `axis`'s plane through
    /// the origin, which is what a mirrored model means and what Skin's own
    /// mirror axis says. A model whose symmetry does not run through the origin
    /// names its own plane here, and `origin` is then read too.
    ///
    /// `axis` still chooses the bone map either way: a bone's mirror is named
    /// (`Left`/`Right` in the skeleton), not measured, so a free plane cannot
    /// tell which bone mirrors which and the nearest axis is what does.
    Vector3f origin{0.0f, 0.0f, 0.0f};
    Vector3f normal{0.0f, 0.0f, 0.0f};
    /// The seam weld (3ds Max's Weld Seam threshold): a border vertex this
    /// close to the plane is put on it and shared, as a share of the mesh's
    /// bounds' diagonal, so the same model welds alike at any scale.
    f32 weld = 0.005f;
};

/**
 * @brief Symmetrize (§3.15): @p mesh made symmetric from one side of a plane.
 *
 * The far side is sliced away, and the near one is copied reflected: the copy's
 * winding is reversed, since a reflection flips orientation, its normals are
 * reflected and each tangent's `w` is negated, because the copy is a mirrored
 * island. A vertex on the plane is not copied at all — the two halves share it,
 * which is what welds the seam exactly rather than to a tolerance.
 *
 * UVs are copied as they are, so the mirrored half samples the same texture,
 * which is how Warcraft III's mirrored textures work.
 *
 * With @p boneMirror (per bone, its mirror, or `kInvalidId`) the copy's skin is
 * mapped through it; a bone with no mirror keeps itself and `kept` counts the
 * vertices that happened to.
 *
 * Refused with `NoSourceSide` when the source side holds no face.
 */
ModelPlan PlanSymmetrize(Mesh& mesh, const PointTable& points, const SymmetrizeParams& params,
                         std::span<const u32> boneMirror = {});

/// Mirror's plane: a point on it and its direction.
struct MirrorParams {
    Vector3f origin{0.0f, 0.0f, 0.0f};
    Vector3f normal{1.0f, 0.0f, 0.0f};
};

/**
 * @brief Mirror: every vertex of @p mesh reflected in a plane, in place.
 *
 * Symmetrize's copy step over the whole mesh, with nothing kept: a reflection
 * turns the winding round, so every face is rebuilt reversed with its corners,
 * each corner's normal and binormal reflected and its tangent reflected with
 * `w` negated. The stored triangulation comes back reversed with its loop and
 * every edge keeps its flags, so nothing is re-shaded or re-creased.
 *
 * With @p boneMirror the skin, and every rigid section's node, go through it; a
 * bone with no mirror keeps itself, and `kept` counts the influences that did.
 *
 * Refused with `ZeroAmount` for a zero-length normal.
 */
ModelPlan PlanMirror(Mesh& mesh, const MirrorParams& params, std::span<const u32> boneMirror = {});

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
