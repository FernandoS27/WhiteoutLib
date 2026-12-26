// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file container_slice.h
/// @brief Reading a file that is kept inside another.
///
/// Internal header — not part of the public include path.
#pragma once

#include "../roots/root.h"
#include "key_utils.h"

#include <whiteout/sno/sno_types.h>

#include <array>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

namespace whiteout::storages::casc {

/// The key an entry's decoded container is cached under.
inline const std::array<u8, 16>& containerKey(const RootEntry& entry) {
    return isZeroKey(entry.eKey) ? entry.cKey : entry.eKey;
}

/// @p entry's own bytes out of its decoded @p container, behind the SNO header
/// Diablo IV leaves out of the files it combines. Nothing when the container
/// ends before the entry does.
inline std::optional<std::vector<u8>> sliceContainer(std::span<const u8> container,
                                                     const RootEntry& entry) {
    size_t const offset = entry.containerOffset;
    size_t const size = entry.containerSize;
    if (offset + size > container.size())
        return std::nullopt;

    std::array<u32, 4> const header{sno::kSnoMagic, entry.snoFormat, 0, 0};
    size_t const headerSize = entry.snoFormat == RootEntry::kNoSnoHeader ? 0 : sizeof(header);
    std::vector<u8> out(headerSize + size);
    std::memcpy(out.data(), header.data(), headerSize);
    if (size != 0)
        std::memcpy(out.data() + headerSize, container.data() + offset, size);
    return out;
}

} // namespace whiteout::storages::casc
