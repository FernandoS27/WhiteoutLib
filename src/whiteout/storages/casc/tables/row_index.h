// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file row_index.h
/// @brief Finds a table's rows by a key each row holds.
///
/// Internal header — not part of the public include path.
#pragma once

#include <whiteout/common_types.h>

#include "flat_hash_map.h"

#include <algorithm>
#include <vector>

namespace whiteout::storages::casc {

/// Rows by the 64-bit key @p KeyOf reads out of one. A slot is a row's number,
/// four bytes, where a FlatHashMap keeps the key and the value beside it. The
/// rows stay with their owner, in a vector that every call is given.
///
/// Keys are the first bytes of an MD5 (keyHash64), so they spread evenly. The
/// slots follow them in byte order: the tables on disk are sorted that way, and
/// filling an index from one then walks through memory instead of leaping.
template <typename Row, u64 (*KeyOf)(const Row&)>
class RowIndex {
public:
    /// Make room for @p count rows, so that adding them moves no slot.
    void reserve(const std::vector<Row>& rows, size_t count) {
        if (count * kSlotsPerRow > m_slots.size())
            resize(rows, count * kSlotsPerRow);
    }

    /// Add row number @p row, unless a row with its key is in here already.
    /// @return The number of the row that is in here.
    u32 add(const std::vector<Row>& rows, u32 row) {
        if ((m_used + 1) * kSlotsPerRow > m_slots.size())
            resize(rows, std::max<size_t>((m_used + 1) * kSlotsPerRow * 2, 16));
        u64 const key = KeyOf(rows[row]);
        size_t slot = slotOf(key);
        for (; m_slots[slot] != kNone; slot = after(slot)) {
            if (KeyOf(rows[m_slots[slot]]) == key)
                return m_slots[slot];
        }
        m_slots[slot] = row;
        ++m_used;
        return row;
    }

    /// The row with @p key, or nullptr.
    const Row* find(const std::vector<Row>& rows, u64 key) const {
        if (m_slots.empty())
            return nullptr;
        for (size_t slot = slotOf(key); m_slots[slot] != kNone; slot = after(slot)) {
            const Row& row = rows[m_slots[slot]];
            if (KeyOf(row) == key)
                return &row;
        }
        return nullptr;
    }

    /// Warm the slot a later @ref find of @p key begins at.
    void prefetch(u64 key) const {
        if (!m_slots.empty())
            prefetchAddress(&m_slots[slotOf(key)]);
    }

    /// Then, with the slot warm, the row it names.
    void prefetchRow(const std::vector<Row>& rows, u64 key) const {
        if (m_slots.empty())
            return;
        if (u32 const row = m_slots[slotOf(key)]; row != kNone)
            prefetchAddress(&rows[row]);
    }

private:
    static constexpr u32 kNone = 0xFFFFFFFFu;
    /// Half of the slots stay empty. A fuller index would look at more rows
    /// that are not the one, and each may be a cache miss.
    static constexpr size_t kSlotsPerRow = 2;

    /// The key's first four bytes, as a share of the slots.
    size_t slotOf(u64 key) const {
        u32 const k = static_cast<u32>(key);
        u32 const lead = (k >> 24) | ((k >> 8) & 0xFF00u) | ((k << 8) & 0xFF0000u) | (k << 24);
        return static_cast<size_t>((static_cast<u64>(lead) * m_slots.size()) >> 32);
    }

    size_t after(size_t slot) const {
        return slot + 1 == m_slots.size() ? 0 : slot + 1;
    }

    void resize(const std::vector<Row>& rows, size_t slots) {
        std::vector<u32> old(slots, kNone);
        old.swap(m_slots);
        for (u32 const row : old) {
            if (row == kNone)
                continue;
            size_t slot = slotOf(KeyOf(rows[row]));
            while (m_slots[slot] != kNone)
                slot = after(slot);
            m_slots[slot] = row;
        }
    }

    std::vector<u32> m_slots;
    size_t m_used = 0;
};

} // namespace whiteout::storages::casc
