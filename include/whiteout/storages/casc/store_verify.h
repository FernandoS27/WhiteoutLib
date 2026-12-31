// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/**
 * @file store_verify.h
 * @brief Checks a StarCraft II client's local store, without changing it.
 *
 * @code
 *   auto const report = verifyStore("C:/Games/StarCraft II");
 *   for (auto const& problem : report.problems)
 *       std::printf("%s: %s\n", problem.file.c_str(), problem.text.c_str());
 * @endcode
 */
#pragma once

#if !defined(WHITEOUT_HAS_CASC)
#error                                                                                             \
    "<whiteout/storages/casc/store_verify.h> requires CASC support. Configure with -DWHITEOUT_ENABLE_CASC=ON and link against the whiteout_casc target."
#endif

#include <whiteout/common_types.h>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace whiteout::storages::casc {

/// What is wrong with a store.
enum class StoreProblemKind : u8 {
    Unreadable,     ///< A folder or file cannot be read.
    BuildInfo,      ///< .build.info is missing, or a row lacks a valid Build Key or CDN Key.
    ConfigMissing,  ///< A build or CDN config .build.info names is not there.
    ConfigDamaged,  ///< A config does not have the MD5 it is named after.
    IndexMissing,   ///< A CDN index a CDN config names is not there.
    IndexDamaged,   ///< A file in indices/ is not the index it is named after.
    BucketMissing,  ///< One of the 16 buckets has no .idx file.
    UnfinishedIdx,  ///< A temporary ._idx file that keeps the client from opening the store.
    IdxDamaged,     ///< An .idx header or its entries fail their hash or are not the client's.
    IdxLayout,      ///< An .idx file has the wrong size, journal room, padding or order.
    WrongBucket,    ///< A record is filed in another bucket than its key's.
    Journal,        ///< A journal slot fails its hash.
    OutOfSegment,   ///< A record or journal slot points past the end of its data file, or into a
                    ///< missing one.
    SegmentMissing, ///< A data file below the last one is missing, or too short for its headers.
    RepairMarker,   ///< The client marked the store as damaged.
    LocalHeader,    ///< The header in front of a blob fails a checksum.
    RecordMismatch, ///< A record and the header it points at differ in key or size.
    Overlap,        ///< A record points into the blob of another key.
    DamagedBlob,    ///< A blob does not match its EKey, a chunk not its MD5, or it is no BLTE.
};

struct StoreProblem {
    StoreProblemKind kind;
    std::string file; ///< Relative to the install folder, with forward slashes.
    std::string text;
};

struct StoreVerifyOptions {
    /// Name of the store's folder below the root.
    std::string dataFolder = "SC2Data";
    /// Largest number of problems to list. The others are only counted.
    size_t maxProblems = 1000;
    /// Called while blobs are checked, with the bytes done and to do. Return false to stop.
    std::function<bool(u64 done, u64 total)> progress;
};

struct StoreVerifyReport {
    u64 configs = 0;      ///< Configs that match their MD5.
    u64 indices = 0;      ///< Valid files in indices/.
    u64 idxFiles = 0;     ///< .idx files read, the newest of each bucket.
    u64 records = 0;      ///< Records in them.
    u64 journalSlots = 0; ///< Valid journal slots.
    u64 blobs = 0;        ///< BLTE blobs whose EKey and every chunk match.
    u64 rawBlobs = 0;     ///< Patch manifests. Not BLTE, so their content cannot be checked.
    u64 partialBlobs = 0; ///< Blobs the store holds in part; only what it holds is checked.

    std::vector<StoreProblem> problems;
    u64 omittedProblems = 0; ///< Found but not listed, see StoreVerifyOptions::maxProblems.
    bool cancelled = false;  ///< The progress callback stopped the check.

    /// Whether the whole store was checked and nothing is wrong with it.
    bool ok() const {
        return !cancelled && problems.empty() && omittedProblems == 0;
    }
};

/**
 * @brief Check the local store below an install folder. Nothing is written.
 *
 * Checks .build.info and the configs it names, the CDN indices, the newest .idx file of every
 * bucket with its journal, and every blob they say is there: the journal is applied to the
 * records as the client does it. The two group indices may be absent, as the client rebuilds them.
 *
 * Also reported: what an interrupted change can leave behind that keeps the client from opening
 * the store (a temporary ._idx file, a gap in the data files), and the client's own repair marker.
 *
 * Do not run it while the client is changing the store.
 * @param root Install folder (UTF-8).
 */
StoreVerifyReport verifyStore(const std::string& root, const StoreVerifyOptions& opts = {});

} // namespace whiteout::storages::casc
