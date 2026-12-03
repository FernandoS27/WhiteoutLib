// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file parser.h
 * @brief STL bytes → `stl::Asset`, binary or ASCII.
 *
 * Binary is told by its size (84 bytes and 50 a triangle), since many binary
 * files begin with `solid` as ASCII ones do. Exception-free and bounded: a
 * count the size cannot hold is refused, a malformed ASCII facet is skipped
 * with a warning.
 */

#include <optional>
#include <span>
#include <string>
#include <vector>

#include "stl.h"

namespace whiteout {
namespace models {
namespace stl {

struct ParseOutcome {
    std::optional<Asset> asset;
    std::string error;
    std::vector<std::string> warnings;

    bool ok() const {
        return asset.has_value();
    }
};

class Parser {
public:
    static ParseOutcome FromBytes(std::span<const u8> bytes);
};

} // namespace stl
} // namespace models
} // namespace whiteout
