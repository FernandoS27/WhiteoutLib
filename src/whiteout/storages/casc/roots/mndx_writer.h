// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file mndx_writer.h
/// @brief Assembles a complete MNDX root (header, MAR table, records, three MARs).
///
/// Internal header — not part of the public include path. Meant for fixtures and rebuilt roots,
/// not a general CASC root writer. The MARs come from buildMar() (one level, text tail).
#pragma once

#include <whiteout/common_types.h>

#include <array>
#include <string>
#include <vector>

namespace whiteout::storages::casc {

/// One file (MAR1 item) and the packages it exists in.
struct MndxBuildFile {
    struct Record {
        u32 package = 0; ///< Index into MndxBuildInput::packages.
        u32 tier = 0;    ///< 0..63.
        u32 size = 0;    ///< Decoded size, never 0 in real data.
        std::array<u8, 16> cKey{};
    };
    std::string path;            ///< Package-relative; equals MndxRoot::normalizeGamePath(path).
    std::vector<Record> records; ///< At least one; at most one per package.
};

struct MndxBuildInput {
    u32 headerVersion = 2;
    u32 formatVersion = 2;
    u32 buildId = 0;                    ///< Written for header version 2 only.
    u32 buildId2 = 0;                   ///< Written for header version 2 only.
    std::vector<std::string> packages;  ///< MAR0 names: distinct, normalizeGamePath-stable.
    std::vector<MndxBuildFile> files;   ///< MAR1 names: distinct paths.
    std::vector<std::string> fullNames; ///< MAR2 names: distinct, "<package>/<path>" original case.
};

/// Build the root bytes. Item ids are fixed by the tries, so packages are renumbered to their
/// MAR0 item ids and the record groups are reordered into MAR1 item order.
/// @return false if the input violates a rule (empty / duplicate / NUL-containing names, a
///         package name or file path that normalizeGamePath would change (uppercase, '\\', a
///         trailing '/', over 260 bytes), a file without records, a record whose package index
///         is out of range or repeated within the file or whose tier exceeds 63, header
///         version above 2).
bool buildMndxRoot(const MndxBuildInput& in, std::vector<u8>& out);

} // namespace whiteout::storages::casc
