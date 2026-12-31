// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/**
 * @file blte_decoder.h
 * @brief Decode a BLTE blob, or say why it cannot be decoded.
 *
 * For a tool that fetches blobs itself, such as an installer: it needs the decoded ENCODING file,
 * root and manifests before there is a store to open. The result is the whole content or nothing,
 * never a part of it.
 *
 * BLTE layout:
 * https://github.com/sc2-arcade-watcher/sc2-file-format-docs/blob/c030f307ca4c150f56909f2a7dd5de9da1b9718b/blte.md
 *
 * Checked:
 * - the frame table: its format, its size, and that its frames fill the blob exactly;
 * - the MD5 the table holds for each frame;
 * - that each frame decodes to the size the table gives, and the Adler-32 of zlib frames.
 *
 * Not checked:
 * - the blob's EKey, which the caller has to compare. It covers the frame table, and in a blob
 *   without a table it is the only check of a stored frame, which may otherwise be cut short
 *   without notice;
 * - the CKey, the MD5 of the decoded content.
 *
 * Frames may be stored (`N`) or zlib (`Z`). Encrypted frames (`E`) are refused.
 *
 * @code
 *   BlteRefusal refusal;
 *   auto content = decodeBlte(blob, &refusal);
 *   if (!content && refusal.reason == BlteRefusal::Reason::Encrypted)
 *       ... // needs a key, fetching it again does not help
 * @endcode
 */
#pragma once

#if !defined(WHITEOUT_HAS_CASC)
#error                                                                                             \
    "<whiteout/storages/casc/blte_decoder.h> requires CASC support. Configure with -DWHITEOUT_ENABLE_CASC=ON and link against the whiteout_casc target."
#endif

#include <whiteout/common_types.h>
#include <whiteout/interfaces.h>

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace whiteout::storages::casc {

/// Why decodeBlte() returned nothing.
struct BlteRefusal {
    enum class Reason {
        NotBlte,       ///< Too short, or does not start with `BLTE`.
        BadFrameTable, ///< The table is cut short, of another format, or does not fit the blob.
        FrameMd5,      ///< A frame does not have the MD5 the table gives.
        Encrypted,     ///< A frame is encrypted.
        Unsupported,   ///< A frame has another mode than `N`, `Z` or `E`.
        BadFrame,      ///< A frame is empty, does not decompress or has the wrong size.
    };
    Reason reason = Reason::NotBlte;
    size_t frame = 0; ///< The first frame refused. 0 for NotBlte and BadFrameTable.
};

/**
 * @brief Decode a BLTE blob.
 * @param blte    The whole blob, starting with `BLTE`.
 * @param refusal If not null, set when the call returns std::nullopt.
 * @param pool    Optional worker pool to decode frames in parallel; the result is the same. Do not
 *                call from one of the pool's own tasks.
 * @return The decoded content, which may be empty, or std::nullopt if the blob was refused.
 */
std::optional<std::vector<u8>> decodeBlte(std::span<const u8> blte, BlteRefusal* refusal = nullptr,
                                          interfaces::WorkerPool* pool = nullptr);

} // namespace whiteout::storages::casc
