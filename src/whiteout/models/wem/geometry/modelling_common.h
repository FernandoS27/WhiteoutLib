// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// What the modelling sources share: the weld (`prepare.cpp`) and the tools.

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>

#include <whiteout/models/wem/geometry/attributes.h>
#include <whiteout/models/wem/geometry/mesh.h>

namespace whiteout {
namespace models {
namespace wem {
namespace geom {
namespace modellingdetail {

inline Vector3d toDouble(const Vector3f& v) {
    return Vector3d{static_cast<f64>(v.x), static_cast<f64>(v.y), static_cast<f64>(v.z)};
}

/// Written out rather than `Vector3::dot`, whose sum starts from zero: that
/// turns a -0 into +0, and `atan2` reads the sign of a zero.
inline f64 dotOf(const Vector3d& a, const Vector3d& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline f64 lengthOf(const Vector3d& v) {
    return std::sqrt(dotOf(v, v));
}

/// Each component divided: `Vector3::operator/` multiplies by the reciprocal,
/// which rounds differently.
inline Vector3d dividedBy(const Vector3d& v, f64 by) {
    return Vector3d{v.x / by, v.y / by, v.z / by};
}

/// @p v's length, measured in f64.
inline f64 lengthOf(const Vector3f& v) {
    return lengthOf(toDouble(v));
}

inline f64 angleBetween(const Vector3d& a, const Vector3d& b) {
    return std::atan2(lengthOf(cross(a, b)), dotOf(a, b));
}

inline std::span<const Vector3f> positionsOf(const Mesh& mesh) {
    return mesh.attributes.get<const Vector3f>(names::kPosition, Domain::Vertex);
}

inline std::vector<u32> sortedUnique(std::vector<u32> list) {
    std::sort(list.begin(), list.end());
    list.erase(std::unique(list.begin(), list.end()), list.end());
    return list;
}

} // namespace modellingdetail
} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
