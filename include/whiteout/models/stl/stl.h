// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file stl.h
 * @brief STL, binary and ASCII, in memory (PRINT_EXPORT_DESIGN §13).
 *
 * A list of triangles, each with its three corners and a facet normal. The
 * format declares no unit and shares no vertex; welding and units are the
 * converter's business.
 */

#include <array>
#include <string>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace whiteout {
namespace models {
namespace stl {

struct Triangle {
    Vector3f normal{0.0f, 0.0f, 0.0f};
    std::array<Vector3f, 3> corners{};
    /// The binary record's attribute word; 0 for ASCII.
    u16 attribute = 0;
};

struct Asset {
    /// The ASCII `solid` name, or the binary header's text.
    std::string name;
    std::vector<Triangle> triangles;
    bool ascii = false;
};

} // namespace stl
} // namespace models
} // namespace whiteout
