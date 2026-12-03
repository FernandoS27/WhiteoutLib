// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file writer.h
 * @brief `stl::Asset` → binary STL.
 *
 * An 80-byte header that never begins with `solid` (readers that sniff the
 * first word would take the file for ASCII), the count, and 50 bytes a
 * triangle, little-endian whatever the host.
 */

#include <vector>

#include "stl.h"

namespace whiteout {
namespace models {
namespace stl {

class Writer {
public:
    static std::vector<u8> ToBinary(const Asset& asset);
};

} // namespace stl
} // namespace models
} // namespace whiteout
