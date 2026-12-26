// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file symmetry_form.h
 * @brief How a mesh is symmetric, as plain data: what Symmetrize takes
 *        (modelling/symmetry.h) and what a mesh kept symmetric saves
 *        (`Mesh::symmetry`).
 */

#include <optional>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// One plane a symmetric mesh is mirrored in: a point on it, and the direction
/// of the side that is the source.
struct SymmetryPlane {
    Vector3f origin{0.0f, 0.0f, 0.0f};
    Vector3f normal{0.0f, 1.0f, 0.0f};

    template <class V>
    void reflect(V& v) {
        v.field("origin", origin);
        v.field("normal", normal);
    }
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

    template <class V>
    void reflect(V& v) {
        v.field("origin", origin);
        v.field("axis", axis);
        v.field("start", start);
        v.field("count", count);
        v.field("mirrored", mirrored);
    }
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

    template <class V>
    void reflect(V& v) {
        v.inlineList("planes", planes);
        v.optional("turns", turns);
        v.field("uvs", uvs);
    }
};

/// What Symmetrize makes a mesh of, and what one kept symmetric while it is
/// edited is made again by.
struct SymmetrySetting {
    SymmetryForm form;
    /// Per plane, the model axis whose bone map its copies' skin goes through
    /// (`skinning::MirrorAxis`). None for wedges, which keep their bones.
    std::vector<u32> axes;
    /// Whether the copies' skin crosses to the other side's bones.
    bool bones = true;
    /// The seam's weld, as `SymmetrizeParams::weld`.
    f32 weld = 0.005f;

    template <class V>
    void reflect(V& v) {
        v.field("form", form);
        v.inlineList("axes", axes);
        v.field("bones", bones);
        v.field("weld", weld);
    }
};

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
