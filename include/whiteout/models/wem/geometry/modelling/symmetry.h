// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file symmetry.h
 * @brief Symmetrize and Mirror (EDIT_MODE_MODELLING_DESIGN.md §3.15), and what
 *        keeps a mesh symmetric while it is edited (EDIT_MODE_SYMMETRY_DESIGN.md).
 */

#include <optional>
#include <span>
#include <vector>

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
ModelPlan PlanSymmetrize(Mesh& mesh, const SymmetrizeParams& params,
                         std::span<const u32> boneMirror = {});

/// One plane a symmetric mesh is mirrored in: a point on it, and the direction
/// of the side that is the source.
struct SymmetryPlane {
    Vector3f origin{0.0f, 0.0f, 0.0f};
    Vector3f normal{0.0f, 1.0f, 0.0f};
};

/// Radial symmetry: wedges round a line, the first from @p start on, turning
/// from it as the axis has it (3ds Max's Symmetry, Radial).
struct SymmetryTurns {
    Vector3f origin{0.0f, 0.0f, 0.0f};
    Vector3f axis{0.0f, 0.0f, 1.0f};
    Vector3f start{1.0f, 0.0f, 0.0f}; ///< Put square to the axis.
    u32 count = 6;                    ///< From 2 on.
    /// Each wedge is its own mirror image too: the source is half of one, and
    /// every seam lies in a plane, so all of them close. Without it a wedge's
    /// two sides are two cuts of the model, and close where they meet within
    /// the weld.
    bool mirrored = true;
};

/// What the copies do with the source's UVs. The flips are the reflected
/// copies' alone, for a texture painted symmetric across its middle; Offset
/// moves copy `c` by `c` tiles, so each can have texels of its own.
enum class CopyUvs : u8 { Same, FlipU, FlipV, Offset };

/// How a mesh is symmetric: mirrored in one to three planes square to each
/// other, the source on every one's near side; or turned round a line.
struct SymmetryForm {
    std::vector<SymmetryPlane> planes = {};
    std::optional<SymmetryTurns> turns = std::nullopt; ///< In the planes' place.
    CopyUvs uvs = CopyUvs::Same;

    /// How many copies it makes, the source not counted; 0 for a form that
    /// makes none.
    u32 copies() const;
};

/// What bounds the source of @p form, each facing into it: the planes, or the
/// two sides of the wedge the source fills, its first side first.
std::vector<SymmetryPlane> SymmetrySides(const SymmetryForm& form);

/// Symmetrize by @p form. @p boneMirrors holds each plane's bone map, or nothing
/// for no skin mapping; a turned copy keeps its bones. With @p keepSeams the
/// seams' own edge flags are kept and the crease rule does not run on them: what
/// live symmetry asks for, which makes the same seam again after every edit.
ModelPlan PlanSymmetrize(Mesh& mesh, const SymmetryForm& form, f32 weld,
                         std::span<const std::vector<u32>> boneMirrors = {},
                         bool keepSeams = false);

/**
 * @brief Where the copies of a symmetrized mesh lie in its arrays.
 *
 * Symmetrize writes the source's vertices and faces first and each copy's after
 * them. Copy `c` is the source mirrored in every plane whose bit `c` has, in
 * the planes' order; or, radial, mirrored in the wedge's middle when `c` is odd
 * and then turned by `c / 2` wedges. Copy 0 is the source itself.
 */
struct SymmetryLayout {
    SymmetryForm form;
    u32 vertices = 0; ///< The source's, `[0, vertices)`.
    u32 faces = 0;
    /// Per copy from 1, each source vertex's copy: itself where a seam shares it.
    std::vector<std::vector<u32>> vertexOf;
    std::vector<std::vector<u32>> faceOf;

    bool empty() const {
        return vertexOf.empty();
    }
    /// How many copies there are, the source not counted.
    u32 copies() const {
        return static_cast<u32>(vertexOf.size());
    }
    /// Per side of the source (`SymmetrySides`), the copy that is its mirror image.
    std::vector<u32> across;

    /// Whether source vertex @p v lies on side @p side's seam.
    bool onSeam(u32 v, u32 side) const {
        const std::vector<u32>& twin = vertexOf[across[side] - 1];
        return v < twin.size() && twin[v] == v;
    }
};

/// @p mesh's layout by @p form, read back from its numbering and checked against
/// its places. None when it is not a mesh `PlanSymmetrize` left, or was changed
/// on one side alone since, and for wedges that are not mirrored: a point on one
/// side of such a wedge is the other side's too, so no part of it is the source
/// alone.
std::optional<SymmetryLayout> FindSymmetry(const Mesh& mesh, const SymmetryForm& form);
/// The same from the numbering alone, wherever the mesh stands: @p form stays the
/// layout's, and `StandsMirrored` or `RefitForm` says whether it holds.
std::optional<SymmetryLayout> FindCopies(const Mesh& mesh, const SymmetryForm& form);
/// Whether every copy stands where @p layout's form puts it.
bool StandsMirrored(const Mesh& mesh, const SymmetryLayout& layout);
/// @p layout's form read again off where its copies stand: what a move of the
/// whole mesh carries it to. False, with the form kept, when none fits them.
bool RefitForm(const Mesh& mesh, SymmetryLayout& layout);

/// Every copy's places written from the source's. A source vertex on a seam is
/// first put back on it, and one past a side is stopped at it. Whether any was
/// held so.
bool PlaceCopies(Mesh& mesh, const SymmetryLayout& layout);

/// Every copy's normals, tangents and binormals, from the source's.
void ShadeCopies(Mesh& mesh, const SymmetryLayout& layout);

/// @p set's source elements together with every copy of them.
ElementSet WithCopies(const Mesh& mesh, const SymmetryLayout& layout, const ElementSet& set);
/// @p set without the elements of the copies. A seam's are the source's.
ElementSet SourceOnly(const Mesh& mesh, const SymmetryLayout& layout, const ElementSet& set);

/// @p plan's motions on the copies turned to mirror the source's: a tool that
/// aims every part the same way, or slides each ring from an end of its own,
/// then moves both halves alike.
void MirrorMotions(ModelPlan& plan, const SymmetryForm& form, f32 tolerance);

/// Where copy @p copy of @p form has the source's @p at.
Vector3f MirroredPlace(const SymmetryForm& form, u32 copy, const Vector3f& at);
/// A place taken back to the source of a form.
struct SourcePlace {
    Vector3f at{0.0f, 0.0f, 0.0f};
    u32 copy = 0;  ///< The copy whose part it was in; 0 when it was the source's own.
    u32 seams = 0; ///< The sides it is on, a bit each.
};
SourcePlace ToSource(const SymmetryForm& form, const Vector3f& at, f32 tolerance);
/// @p at held to the source of @p form: stopped at a side it is past, and put on
/// every side whose bit @p seams has.
Vector3f HeldPlace(const SymmetryForm& form, const Vector3f& at, u32 seams);

/// Mirror's plane: a point on it and its direction.
struct MirrorParams {
    Vector3f origin{0.0f, 0.0f, 0.0f};
    Vector3f normal{1.0f, 0.0f, 0.0f};
    /// The mesh stays, and its reflection is added to it, as a shell of its own.
    bool copy = false;
};

/**
 * @brief Mirror: every vertex of @p mesh reflected in a plane, in place or as
 * a copy.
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
