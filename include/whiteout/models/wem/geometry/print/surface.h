// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file surface.h
 * @brief The print surface: the posed model as one indexed triangle list, its
 *        values per corner (PRINT_EXPORT_DESIGN §4, §9).
 *
 * Making a game model printable rewrites its connectivity many times over
 * (welds, split fans, caps, thickened sheets, a union), and every step must
 * carry the colour inputs with it: the source UVs, the vertex colour, the part
 * each face came from. A triangle list with corner arrays carries them for
 * free, so the solid is made on this and handed to the kernel's `Mesh` only
 * where a kernel tool does the work (thickening, the union).
 */

#include <array>
#include <span>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "../mesh.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {
namespace print {

inline constexpr u32 kUvSets = 2;
inline constexpr u32 kNoPart = 0xFFFFFFFFu;

/// How a triangle came to be: what colour rule §7 gives it.
enum class Made : u8 {
    Source, ///< The model's own surface.
    Back,   ///< The inner copy of a thickened sheet: the front's colours.
    Rim,    ///< A strip closing a thickened sheet's border.
    Cap,    ///< A socket's cap: the mean of its loop.
    Base,   ///< The base the model stands on.
};

struct Surface {
    std::vector<Vector3f> points;
    std::vector<std::array<u32, 3>> triangles;
    /// Per triangle: the part it came from, `kNoPart` for none.
    std::vector<u32> part;
    std::vector<Made> made;
    /// Per corner, three a triangle; an empty array is a value the surface
    /// does not have.
    std::array<std::vector<Vector2f>, kUvSets> uv;
    std::vector<std::array<u8, 4>> colour;
    /// Per corner, the posed shading normal; empty when not carried.
    std::vector<Vector3f> normal;

    u32 triangleCount() const {
        return static_cast<u32>(triangles.size());
    }
    bool hasUv(u32 set) const {
        return set < kUvSets && !uv[set].empty();
    }

    /// Appends a triangle on existing points, its corner values copied from
    /// triangle @p from's corners @p corners of @p source (which may be
    /// `*this`), or defaulted when @p source is null.
    u32 add(const std::array<u32, 3>& v, u32 part, Made made, const Surface* source = nullptr,
            u32 from = 0, std::array<u32, 3> corners = {0, 1, 2});
    /// Sets corner @p k of triangle @p t to the blend of @p a and @p b's
    /// corner values (each a triangle and corner of `*this`), at @p w toward b.
    void blendCorner(u32 t, u32 k, u32 ta, u32 ka, u32 tb, u32 kb, f32 w);
    /// Sets every corner of triangle @p t to the mean of the corners listed.
    void meanCorners(u32 t, std::span<const std::pair<u32, u32>> corners);

    /// Removes the triangles whose @p keep entry is 0, compacting every array.
    void keepTriangles(std::span<const u8> keep);
    /// Removes points no triangle names.
    void dropUnusedPoints();
    /// Appends @p other's triangles and points.
    void append(const Surface& other);

    /// Signed area-weighted normal of triangle @p t (length = twice the area).
    Vector3f areaNormal(u32 t) const;
};

/// The point-to-point distance under which two points are one, for a surface
/// whose box is @p extent long: a millionth of it, and never under 1e-6.
f32 WeldTolerance(const Surface& surface);

/// @p surface as a kernel mesh: one section, the corner values as layers
/// (`uv(0)`, `uv(1)`, `color(0)`, the normal), the part and `Made` as Face
/// layers `print.part`, `print.made`. Every point is a vertex.
Mesh ToMesh(const Surface& surface);
/// A kernel mesh back as a surface, polygons cut into the triangles it draws.
Surface FromMesh(const Mesh& mesh, bool withNormals = false);

} // namespace print
} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
