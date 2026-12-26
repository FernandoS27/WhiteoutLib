// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// @file surface_edges.h
/// A print surface's edges by the triangles that use them, and the vector
/// helpers its steps share.

#include <array>
#include <cmath>
#include <unordered_map>
#include <vector>

#include "whiteout/models/wem/geometry/print/surface.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {
namespace print {

inline Vector3f Cross(const Vector3f& a, const Vector3f& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline f32 Dot(const Vector3f& a, const Vector3f& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline f32 Length(const Vector3f& v) {
    return std::sqrt(Dot(v, v));
}

inline Vector3f Unit(const Vector3f& v) {
    const f32 length = Length(v);
    return length > 0.0f ? v * (1.0f / length) : Vector3f{0.0f, 0.0f, 0.0f};
}

inline u64 EdgeKey(u32 a, u32 b) {
    return a < b ? (static_cast<u64>(a) << 32) | b : (static_cast<u64>(b) << 32) | a;
}

/// One side of a triangle: triangle `t`'s edge from corner `k` to corner `k + 1`.
struct Use {
    u32 t;
    u32 k;
};

/// Every edge's uses, by its points.
inline std::unordered_map<u64, std::vector<Use>> EdgeUses(const Surface& surface) {
    std::unordered_map<u64, std::vector<Use>> uses;
    uses.reserve(surface.triangles.size() * 2);
    for (u32 t = 0; t < surface.triangleCount(); ++t) {
        const std::array<u32, 3>& v = surface.triangles[t];
        for (u32 k = 0; k < 3; ++k) {
            uses[EdgeKey(v[k], v[(k + 1) % 3])].push_back({t, k});
        }
    }
    return uses;
}

inline u32 From(const Surface& surface, const Use& use) {
    return surface.triangles[use.t][use.k];
}

} // namespace print
} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
