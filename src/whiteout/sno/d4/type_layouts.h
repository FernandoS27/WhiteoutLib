// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <whiteout/common_types.h>

#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace whiteout {
namespace sno {

class SnoTypeRegistry;
struct SnoLayoutReport;

namespace d4 {

/// A registry type as the running game lays it out.
struct GameTypeLayout {
    u32 size = 0;
    std::vector<i32> fieldOffsets; ///< One per registry field, in order; -1 = not read
};

/// The registry types whose layout differs from the game's, by type hash.
struct GameTypeLayouts {
    std::unordered_map<u32, GameTypeLayout> types;
};

/// The hash the game keeps in place of a registry field's name (the layout
/// file's field entries, tag-map keys): fieldNameHash() of the name, or the
/// hash d4data spelled a name it never recovered with ("unk_<hash>").
u32 registryFieldHash(const char* name);

/// Resolve the game's `base:complextypedescriptorsizes.dat` against the
/// compiled registry, filling `report`.  Returns nullopt for a file that is
/// not one of the known versions.
std::optional<GameTypeLayouts> resolveGameTypeLayouts(std::span<const u8> file,
                                                      const sno::SnoTypeRegistry& reg,
                                                      SnoLayoutReport& report);

} // namespace d4
} // namespace sno
} // namespace whiteout
