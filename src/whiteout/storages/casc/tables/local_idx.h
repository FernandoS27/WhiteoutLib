// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file local_idx.h
/// @brief The .idx files of a client's local store, strictly: records, journal, and file names.
///
/// IndexTable reads these files leniently and for lookup only. This is for code that checks or
/// extends a store.
///
/// Internal header — not part of the public include path.
#pragma once

#include <whiteout/common_types.h>
#include <whiteout/storages/casc/store_verify.h>
#include <whiteout/storages/casc/types.h>

#include <array>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace whiteout::storages::casc {

inline constexpr u32 kLocalIdxBuckets = 16;
inline constexpr size_t kLocalIdxKeySize = 9;

/// Part of a key and where data.NNN holds it, sizes with the local header.
struct LocalIdxRecord {
    std::array<u8, kLocalIdxKeySize> key{};
    u32 archive = 0;
    u32 offset = 0;
    u32 size = 0;

    /// Position over all segments, as the file stores it.
    u64 position() const {
        return u64{archive} << 30 | offset;
    }
    u64 end() const {
        return u64{offset} + size;
    }
};

/// What a journal slot says about its key. Slots apply in order on top of the records.
enum class LocalIdxSlotType : u8 {
    Complete = 1,  ///< New, and all there.
    Allocated = 2, ///< New, with room for all of it and nothing there yet.
    Removed = 3,   ///< Has no span.
    Present = 6,   ///< This span is there.
    Absent = 7,    ///< This span is no longer there.
};

struct LocalIdxSlot : LocalIdxRecord {
    u8 type = 0; ///< A LocalIdxSlotType, or a value nobody knows.
};

struct LocalIdx {
    std::vector<LocalIdxRecord> records;
    std::vector<LocalIdxSlot> slots; ///< Without damaged ones.
    /// The pages of the journal that have a slot in use, as they are in the file.
    std::vector<u8> journal;
    std::vector<std::pair<StoreProblemKind, std::string>> problems;
};

/// Read an .idx file of @p bucket. After a problem of the kind IdxDamaged there are no records,
/// and after one with the size of the file no slots.
LocalIdx parseLocalIdx(std::span<const u8> file, u32 bucket);

/// How much of a blob a client's store holds.
enum class LocalHolding : u8 { Whole, Part, Removed };

/// What the records and the journal say about one key.
class LocalKeyState {
public:
    /// Positions over all segments, see LocalIdxRecord::position().
    struct Span {
        u64 start;
        u64 end;
    };

    /// The records of a key in the order of the file: the first is the room for all of the blob,
    /// any others are the parts that are there.
    explicit LocalKeyState(std::span<const LocalIdxRecord> records = {});

    /// Slots of a type nobody knows change nothing.
    void apply(const LocalIdxSlot& slot);

    LocalHolding holding() const;

    /// Where all of the blob goes, unless no record or slot says so.
    const std::optional<Span>& whole() const {
        return m_whole;
    }
    /// The parts that are there, in order. Those that touch are one.
    std::vector<Span> present() const;

private:
    void takeAway(const Span& gone);

    std::optional<Span> m_whole;
    std::vector<Span> m_present;
    bool m_removed = false;
};

/// The state of every key in the records of a bucket or its journal. Records of a key have to be
/// next to each other.
std::map<std::array<u8, kLocalIdxKeySize>, LocalKeyState> replayLocalIdx(
    std::span<const LocalIdxRecord> records, std::span<const LocalIdxSlot> slots);

/// Write an .idx file. @p records are sorted by key here; @p journal is LocalIdx::journal of the
/// MNDX file this one replaces, or empty. Other formats use a footer instead of a journal.
std::vector<u8> makeLocalIdx(RootFormat format, u32 bucket, std::vector<LocalIdxRecord> records,
                             std::span<const u8> journal = {});

/// "<bucket><generation>.idx" in hex.
std::string localIdxName(u32 bucket, u32 generation);

/// The generation in the name of an .idx or ._idx file.
u32 localIdxGeneration(const std::string& name);

/// "data.NNN"
std::string localSegmentName(u32 number);

/// The files of a store's data folder by what they are. Names are empty for files that are not
/// there.
struct LocalDataFiles {
    std::array<std::string, kLocalIdxBuckets> newest;    ///< The .idx file the client reads.
    std::array<std::string, kLocalIdxBuckets> temporary; ///< Newest ._idx file.
    std::map<u32, std::string> segments;                 ///< By number.
    std::string repairMarker;

    /// Whether the ._idx file of a bucket keeps the client from opening the store. It deletes one
    /// that is older than the .idx file.
    bool blocksClient(u32 bucket) const;
};

LocalDataFiles sortLocalDataFiles(std::vector<std::string> names);

} // namespace whiteout::storages::casc
