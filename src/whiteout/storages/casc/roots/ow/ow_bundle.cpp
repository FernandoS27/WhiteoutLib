// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file ow_bundle.cpp
/// @brief Reading the table of contents of an Overwatch asset bundle.

#include "ow_bundle.h"

#include "../../../common/byte_order.h"

namespace whiteout::storages::casc::ow {

std::optional<std::vector<BundleEntry>> parseBundle(std::span<const u8> data) {
    using storages::common::readLE32;
    using storages::common::readLE64;

    // Entry count, then how many bytes each entry spends on its offset.
    constexpr size_t kHeaderSize = 5;
    if (data.size() < kHeaderSize)
        return std::nullopt;
    size_t const count = readLE32(data.data());
    size_t const offsetSize = data[4];
    if (offsetSize != 1 && offsetSize != 2 && offsetSize != 4)
        return std::nullopt;

    size_t const entrySize = sizeof(u64) + offsetSize;
    if (count > (data.size() - kHeaderSize) / entrySize)
        return std::nullopt;
    size_t const tableEnd = kHeaderSize + count * entrySize;

    std::vector<BundleEntry> entries(count);
    for (size_t i = 0; i < count; ++i) {
        const u8* p = data.data() + kHeaderSize + i * entrySize;
        entries[i].guid = readLE64(p);
        for (size_t b = 0; b < offsetSize; ++b)
            entries[i].offset |= u32(p[sizeof(u64) + b]) << (8 * b);
        if (entries[i].offset < tableEnd || entries[i].offset > data.size())
            return std::nullopt;
    }
    return entries;
}

} // namespace whiteout::storages::casc::ow
