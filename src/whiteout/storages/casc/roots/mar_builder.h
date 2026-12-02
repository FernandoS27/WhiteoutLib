// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file mar_builder.h
/// @brief Builds a MAR (a one-level LOUDS trie with a text tail) from a set of names.
///
/// Internal header — not part of the public include path.
///
/// The output is a valid MAR for the game's readers, not a byte copy of Blizzard's: one level
/// (`num_tries` 1), fragments in a NUL-terminated text tail, no next trie, a cache of at least
/// 256 entries, label-ordered siblings. Spec, "Building a MAR":
/// https://github.com/sc2-arcade-watcher/sc2-file-format-docs/blob/d4a7aee002aa3c8d8d4e939659a28f8db1075836/mar-database.md#building-a-mar
#pragma once

#include "mar_stream.h"

#include <span>
#include <string>
#include <vector>

namespace whiteout::storages::casc {

/// Build the rank / select index of a bit vector in marisa's layout, as stored in a MAR:
/// words rounded up to 64-bit units, one base value per 512 bits plus a final one, and select
/// samples every 512th one / zero followed by the bit count. A zero-length vector is empty.
/// @param words     Bits, LSB first within each word; bits at or beyond @p bitCount are ignored.
MarSparseArray buildMarBitVector(std::span<const u32> words, u32 bitCount, bool withSelect0,
                                 bool withSelect1);

/// Build a one-level MAR over @p keys.
/// @param keys       Distinct, non-empty names without NUL bytes, in any order.
/// @param itemOfKey  If not null, receives each key's item id (`rank1(terminal, node)`), which is
///                   fixed by the trie shape: the container must number its records by it.
/// @return false if a key is empty, contains NUL, or is duplicated.
bool buildMar(std::span<const std::string> keys, MarDatabase& out, std::vector<u32>* itemOfKey);

} // namespace whiteout::storages::casc
