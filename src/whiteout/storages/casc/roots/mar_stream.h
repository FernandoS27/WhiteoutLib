// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file mar_stream.h
/// @brief On-disk stream model of a MAR database (the trie inside an MNDX root).
///
/// Internal header — not part of the public include path.
///
/// This is the *container* grammar only: every block, sparse array and the recursive child
/// database as plain data, with a parser and a writer (byte-exact for zero padding; see
/// serializeMar). It does not interpret the trie (that is what FileNameDatabase in
/// mndx_root.cpp does). Grammar and invariants:
/// https://github.com/sc2-arcade-watcher/sc2-file-format-docs/blob/d4a7aee002aa3c8d8d4e939659a28f8db1075836/mar-database.md#grammar
#pragma once

#include <whiteout/common_types.h>

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace whiteout::storages::casc {

/// 12-byte base value of a sparse array (split into base + packed deltas is not interpreted).
struct MarBaseValue {
    u32 base = 0;
    u32 packed[2] = {0, 0};
};

/// Rank / select structure over a bit set (one per sparse_array in the grammar).
struct MarSparseArray {
    std::vector<u32> itemBits;
    u32 totalItemCount = 0;
    u32 validItemCount = 0;
    std::vector<MarBaseValue> baseValues;
    std::vector<u32> selectIndex0;
    std::vector<u32> selectIndex1;
};

/// 12-byte hash table entry.
struct MarHashEntry {
    u32 nodeIndex = 0;
    u32 childTableIndex = 0;
    u32 fragmentOffset = 0; ///< 0xFFFFFFxx = single character xx.
};

struct MarDatabase {
    MarDatabase() = default;
    MarDatabase(MarDatabase&&) = default;
    MarDatabase& operator=(MarDatabase&&) = default;
    /// Tears the child chain down iteratively, so a deeply nested database cannot overflow
    /// the stack on destruction.
    ~MarDatabase() {
        std::unique_ptr<MarDatabase> c = std::move(child);
        while (c) {
            std::unique_ptr<MarDatabase> next = std::move(c->child);
            c.reset();
            c = std::move(next);
        }
    }

    MarSparseArray collisionTable;
    MarSparseArray fileNameIndexes;
    MarSparseArray collisionHibitsIndexes;
    std::vector<u8> lobitsTable;
    std::vector<u32> hibitsData;
    u32 hibitsBitsPerEntry = 0; ///< <= 32.
    u32 hibitsMask = 0;
    u64 hibitsEntryCount = 0;
    std::vector<u8> pathFragments;
    MarSparseArray pathMarks;
    /// Present iff collisionHibitsIndexes.validItemCount != 0 and pathFragments is empty.
    std::unique_ptr<MarDatabase> child;
    std::vector<MarHashEntry> hashTable;
    u32 field214 = 0; ///< Opaque (meaning unmapped).
    u32 configWord = 0;
};

/// Parse a MAR ("MAR\0" + database) from @p data. The whole span must be consumed.
/// @return false on any grammar violation (the game's error codes 5/7/9/10 conditions).
bool parseMar(std::span<const u8> data, MarDatabase& out);

/// Serialize @p mar as "MAR\0" + database. Writing a parsed MAR reproduces its bytes exactly
/// when the padding bytes are zero, as in every real root. The parser requires the padding but
/// ignores its values (like the game client); the writer always writes zeros.
/// @return false (and leaves @p out empty) if the database violates the grammar, e.g. a child
///         that the child rule does not allow, or a config word the game rejects.
bool serializeMar(const MarDatabase& mar, std::vector<u8>& out);

/// Check the invariants observed in every real database, root and child (98745, 3 MARs, 8
/// databases): lobits bytes == collisionHibitsIndexes.total, and == fileNameIndexes.total - 1
/// where there is a file-name index (child databases have none), collisionHibitsIndexes.valid ==
/// hibits entries, hash table size a power of two (mask == entries - 1). On failure @p why names
/// the first one.
bool checkMarInvariants(const MarDatabase& mar, std::string* why = nullptr);

} // namespace whiteout::storages::casc
