// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file blte_espec.h
/// @brief ESpec string parser behind encodeBlte().
///
/// Internal header — not part of the public include path.
#pragma once

#include <whiteout/storages/casc/blte_encoder.h>

#include <optional>
#include <string_view>
#include <vector>

namespace whiteout::storages::casc {

/// One entry of a `b` list.
struct ESpecBlock {
    u64 size = 0;  ///< Block size in bytes; 0 takes all the data left (`*=`).
    u32 count = 1; ///< Number of blocks; 0 repeats until the data ends (`size*=`).
    bool compress = false;
};

/// A supported ESpec string.
struct ParsedESpec {
    std::vector<ESpecBlock> blocks; ///< Empty without `b`.
    bool compress = false;          ///< The single chunk's mode without `b`.
};

/// @return The parsed string, or std::nullopt with @p reason set to BadSyntax, Unsupported or
///         TooLarge, in that order of precedence.
std::optional<ParsedESpec> parseESpec(std::string_view eSpec, ESpecRefusal::Reason& reason);

} // namespace whiteout::storages::casc
