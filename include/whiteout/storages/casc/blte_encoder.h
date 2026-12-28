// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/**
 * @file blte_encoder.h
 * @brief Encode bytes into a BLTE blob exactly as an ESpec string describes.
 *
 * For a tool that adds its own files to a CASC store: each new blob gets an ENCODING entry whose
 * ESpec string says how the blob was made, so the encoder follows the string or refuses it. It
 * never falls back to another form.
 *
 * ESpec and BLTE layout:
 * https://github.com/sc2-arcade-watcher/sc2-file-format-docs/blob/c030f307ca4c150f56909f2a7dd5de9da1b9718b/blte.md
 *
 * Supported:
 * - `n`: stored.
 * - `z`, `z:L`, `z:{L}`, `z:{L,zlib}`: zlib, level L from 0 to 9. The library has one DEFLATE
 *   level, so L does not change the result; the blob is equally valid for any L. A `z` chunk is
 *   always compressed, also when that makes it larger than its input.
 * - `b:entry` or `b:{entry,entry,...}`: a block table over `n` and `z`. An entry is `size=spec`
 *   (one block), `size*count=spec`, `size*=spec` (repeated until the data ends, the last block
 *   being shorter; no block if no data is left) or `*=spec` (the rest as one block, not empty).
 *   A size may end in K or M.
 *
 * Without `b` the blob is one chunk and has no table. With `b` it always has a table, also for one
 * block.
 *
 * @code
 *   auto blob = encodeBlte(bytes, "b:256K*=z");
 *   if (blob) // blob->data goes in an archive, blob->eKey in the ENCODING entry
 * @endcode
 */
#pragma once

#if !defined(WHITEOUT_HAS_CASC)
#error                                                                                             \
    "<whiteout/storages/casc/blte_encoder.h> requires CASC support. Configure with -DWHITEOUT_ENABLE_CASC=ON and link against the whiteout_casc target."
#endif

#include <whiteout/common_types.h>
#include <whiteout/interfaces.h>

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace whiteout::storages::casc {

/// A BLTE blob and the key it is stored under.
struct EncodedBlob {
    std::vector<u8> data;
    std::array<u8, 16> eKey{}; ///< MD5 of the BLTE header, or of the whole blob if it has none.
};

/// Why encodeBlte() returned nothing.
struct ESpecRefusal {
    enum class Reason {
        BadSyntax,         ///< Not an ESpec string.
        Unsupported,       ///< `e`, `mpq`, `lz4hc`, `lz4`, or `b` inside `b`.
        SizeMismatch,      ///< The blocks leave data over, need more than there is, or `b` with no
                           ///< data.
        TooLarge,          ///< A size over 32 bits, or over 2^24 - 1 blocks.
        CompressionFailed, ///< The compressor failed.
    };
    Reason reason = Reason::BadSyntax;
};

/**
 * @brief Encode @p data as @p eSpec says.
 * @param data    The decoded file content. May be empty unless @p eSpec has a `b`.
 * @param eSpec   The ESpec string, as it goes in ENCODING.
 * @param refusal If not null, set when the call returns std::nullopt.
 * @param pool    Optional worker pool to encode blocks in parallel; the result is the same. Do
 *                not call from one of the pool's own tasks.
 * @return The blob, or std::nullopt if it was refused.
 */
std::optional<EncodedBlob> encodeBlte(std::span<const u8> data, const std::string& eSpec,
                                      ESpecRefusal* refusal = nullptr,
                                      interfaces::WorkerPool* pool = nullptr);

} // namespace whiteout::storages::casc
