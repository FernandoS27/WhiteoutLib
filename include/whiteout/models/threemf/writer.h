// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file writer.h
 * @brief `threemf::Package` → 3MF package bytes.
 *
 * Deterministic and locale-free: no creation date, ZIP entries in one order
 * with one timestamp, numbers in the en-US form whatever the host's locale.
 * Coordinates are written in fixed point at `coordinateDecimals` places, with
 * trailing zeros trimmed, so a model already on that grid is written exactly.
 * The materials namespace is declared only when a material resource is
 * written, and never required: a reader without it still loads the geometry.
 */

#include <string>
#include <vector>

#include "threemf.h"

namespace whiteout {
namespace models {
namespace threemf {

struct WriteOptions {
    /// Places after the point for a coordinate: 4 is a tenth of a micron in
    /// millimetres.
    u32 coordinateDecimals = 4;
    /// Places for a texture coordinate.
    u32 uvDecimals = 6;
    /// Deflate the model part (textures are stored: PNG is already compressed).
    bool compress = true;
};

class Writer {
public:
    /// The package, or empty when it would need ZIP64.
    static std::vector<u8> ToBytes(const Package& package, const WriteOptions& options = {});
    /// One model part's XML.
    static std::string ModelToText(const ModelPart& model, const WriteOptions& options = {});
};

/// @p value rounded to @p decimals places and written with trailing zeros
/// trimmed, never in exponent form: "12.3456", "-0.5", "0". Exposed for tests.
void AppendFixed(std::string& out, f64 value, u32 decimals);

} // namespace threemf
} // namespace models
} // namespace whiteout
