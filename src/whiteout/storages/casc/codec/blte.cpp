// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "../../common/byte_order.h"
#include "../../common/hex.h"
#include "../../common/inflate_fast.h"
#include "../../common/md5.h"
#include "../../common/zlib.h"
#include "blte.h"
#include "crypto.h"

#include <whiteout/interfaces.h>
#include <whiteout/utils/job_group.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

namespace whiteout::storages::casc {

using storages::common::readBE32;
using storages::common::writeBE32;

// ---- Constants local to BLTE codec ----

/// BLTE container magic: 'BLTE' as big-endian u32.
static constexpr u32 kBlteMagic = 0x424C5445;

/// Default BLTE frame size (64 KB).
static constexpr u32 kDefaultBlteFrameSize = 0x10000;

/// Minimum BLTE header size: magic(4) + headerSize(4).
static constexpr size_t kBlteMinHeaderSize = 8;

/// Size of one entry in the BLTE frame table:
/// compressedSize(4) + uncompressedSize(4) + MD5(16) = 24 bytes.
static constexpr size_t kBlteFrameTableEntrySize = 24;

/// Flags byte written at the start of a multi-frame BLTE header.
static constexpr u8 kBlteMultiFrameFlags = 0x0F;

/// BLTE frame encoding mode bytes.
namespace BlteFrameMode {
static constexpr u8 kRaw = 'N';       ///< Uncompressed.
static constexpr u8 kZlib = 'Z';      ///< zlib-compressed.
static constexpr u8 kEncrypted = 'E'; ///< Encrypted (Salsa20).
static constexpr u8 kRecursive = 'F'; ///< Recursive BLTE container.
} // namespace BlteFrameMode

/// Most decoded bytes one encoded byte of a frame may claim. Deflate cannot do
/// better than 1032:1 (zlib technical details, "Maximum Compression Factor":
/// https://zlib.net/zlib_tech.html); raw frames are below 1:1 and encrypted
/// frames wrap one of those. Nested BLTE frames are held to it as policy.
///
/// This bounds a claim by the input, not by memory: a forged ~4 MiB zlib frame
/// can still claim ~4 GiB. It cannot be much tighter, since real CDN frames
/// reach 771:1.
static constexpr u64 kBlteMaxFrameRatio = 1032;

/// Cipher byte inside an encrypted frame's header.
namespace BlteEncryption {
static constexpr u8 kSalsa20 = 'S';
[[maybe_unused]] static constexpr u8 kArc4 = 'A'; ///< Never seen in a shipped build.
} // namespace BlteEncryption

// ============================================================================
// Frame Decode (single frame payload)
// ============================================================================

struct FrameDecodeResult {
    std::vector<u8> data;
    bool success = false;
    std::string error;
};

/// @param frameIndex Position of this frame in its blob. Encrypted frames mix
///        it into the nonce, so decoding one out of context needs it; every
///        other mode ignores it.
static FrameDecodeResult decodeFramePayload(std::span<const u8> payload,
                                            u32 expectedUncompressedSize, const KeyRing* keys,
                                            size_t frameIndex) {
    FrameDecodeResult result;

    if (payload.empty()) {
        result.error = "empty frame payload";
        return result;
    }

    u8 const mode = payload[0];
    auto inner = payload.subspan(1);

    switch (mode) {
    case BlteFrameMode::kRaw: {
        result.data.assign(inner.begin(), inner.end());
        result.success = true;
        break;
    }
    case BlteFrameMode::kZlib: {
        // Use the fast inflater when the expected size is known (multi-frame);
        // fall back to the general-purpose codec when unknown (single-frame
        // with headerSize=0) to avoid buffer-overrun from the heuristic.
        if (expectedUncompressedSize > 0)
            result.data = storages::common::zlibInflateFast(inner, expectedUncompressedSize);
        else
            result.data = storages::common::zlibDecompress(inner);
        if (result.data.empty() && expectedUncompressedSize > 0) {
            result.error = "zlib decompression failed";
        } else {
            result.success = true;
        }
        break;
    }
    case BlteFrameMode::kEncrypted: {
        // Layout: keyNameSize(1) + keyName(keyNameSize, little-endian)
        //       + ivSize(1) + iv(ivSize) + encType(1) + ciphertext.
        //
        // The leading size byte is not optional. Reading the name from offset 0
        // shifts every field after it, and the symptom is not a parse error —
        // it is "missing encryption key" for a key the ring is holding, because
        // the name comes out one byte off.
        if (inner.empty()) {
            result.error = "encrypted frame has no key header";
            return result;
        }
        u8 const keyNameSize = inner[0];
        if (keyNameSize == 0 || keyNameSize > 8 || inner.size() < 2u + keyNameSize) {
            result.error = "encrypted frame truncated at key name";
            return result;
        }
        u64 keyName = 0;
        for (u8 i = 0; i < keyNameSize; ++i)
            keyName |= u64(inner[1 + i]) << (8 * i);

        u8 const ivSize = inner[1 + keyNameSize];
        size_t const encTypeOff = size_t{2} + keyNameSize + ivSize;
        if (ivSize > 8 || inner.size() <= encTypeOff) {
            result.error = "encrypted frame truncated at IV";
            return result;
        }
        u8 const encType = inner[encTypeOff];

        if (!keys) {
            result.error = "encrypted frame but no KeyRing provided";
            return result;
        }
        const auto* key = keys->findKey(keyName);
        if (!key) {
            // Zeros for this frame rather than nothing for the file — see
            // KeyRing::setZeroFillUnknown. Only possible when the frame table
            // said how long the frame is; a single-frame blob does not.
            if (keys->zeroFillUnknown() && expectedUncompressedSize > 0) {
                result.data.assign(expectedUncompressedSize, u8{0});
                result.success = true;
                return result;
            }
            std::array<u8, 8> nameBytes{};
            for (size_t i = 0; i < 8; ++i)
                nameBytes[i] = u8(keyName >> (8 * (7 - i)));
            result.error =
                "missing encryption key 0x" + storages::common::hexEncode(nameBytes.data(), 8);
            return result;
        }
        if (encType != BlteEncryption::kSalsa20) {
            result.error = "unsupported frame encryption '";
            result.error += char(encType);
            result.error += '\'';
            return result;
        }

        // The nonce is the IV zero-padded to eight bytes with the frame index
        // mixed into its low four, so one key and one IV still decrypt every
        // frame of a file differently. Without it only frame 0 comes out right.
        std::array<u8, 8> nonce{};
        std::memcpy(nonce.data(), inner.data() + 2 + keyNameSize, ivSize);
        auto index = static_cast<u32>(frameIndex);
        for (size_t i = 0; i < 4; ++i) {
            nonce[i] ^= u8(index & 0xFF);
            index >>= 8;
        }

        auto encStart = inner.subspan(encTypeOff + 1);
        std::vector<u8> decrypted(encStart.begin(), encStart.end());
        salsa20Decrypt(decrypted, *key, std::span<const u8, 8>(nonce));

        // What comes out is itself a frame payload, mode byte first.
        result = decodeFramePayload(decrypted, expectedUncompressedSize, keys, frameIndex);
        break;
    }
    case BlteFrameMode::kRecursive: {
        auto innerResult = blteDecode(inner, keys, nullptr);
        result.data = std::move(innerResult.data);
        result.success = innerResult.success;
        result.error = std::move(innerResult.error);
        break;
    }
    default:
        result.error = "unknown BLTE encoding mode: 0x";
        result.error += "0123456789ABCDEF"[(mode >> 4) & 0xF];
        result.error += "0123456789ABCDEF"[mode & 0xF];
        break;
    }

    return result;
}

struct FrameDecodeIntoResult {
    size_t written = 0;
    bool success = false;
    std::string error;
};

/// Decode one frame into @p dst rather than into a fresh buffer.
///
/// Only the two modes that make up a BLTE blob's bulk — raw and zlib — write
/// straight through; encrypted and recursive frames are rare enough that they
/// keep the allocating path and get copied in.
static FrameDecodeIntoResult decodeFrameInto(std::span<const u8> payload, std::span<u8> dst,
                                             u32 expectedUncompressedSize, const KeyRing* keys,
                                             size_t frameIndex) {
    FrameDecodeIntoResult out;

    if (!payload.empty() && expectedUncompressedSize > 0) {
        u8 const mode = payload[0];
        auto inner = payload.subspan(1);
        if (mode == BlteFrameMode::kRaw && inner.size() <= dst.size()) {
            std::memcpy(dst.data(), inner.data(), inner.size());
            out.written = inner.size();
            out.success = true;
            return out;
        }
        if (mode == BlteFrameMode::kZlib) {
            if (auto n = storages::common::zlibInflateFastInto(dst, inner)) {
                out.written = *n;
                out.success = true;
                return out;
            }
        }
    }

    auto fr = decodeFramePayload(payload, expectedUncompressedSize, keys, frameIndex);
    if (!fr.success) {
        out.error = std::move(fr.error);
        return out;
    }
    if (fr.data.size() > dst.size()) {
        out.error = "frame decodes past the size its frame table declares";
        return out;
    }
    std::memcpy(dst.data(), fr.data.data(), fr.data.size());
    out.written = fr.data.size();
    out.success = true;
    return out;
}

// ============================================================================
// Frame Table Validation
// ============================================================================

/// Public API: see blte.h.
bool blteFrameTableIsPlausible(std::span<const BlteFrameLayout::Frame> frames, u64 headerSize,
                               u64 encodedSize) {
    if (frames.empty() ||
        headerSize != kBlteMinHeaderSize + 4 + u64(frames.size()) * kBlteFrameTableEntrySize)
        return false;

    // At most 2^24 frames of under 2^32 bytes each, so none of this overflows.
    u64 total = headerSize;
    for (const auto& f : frames) {
        if (u64(f.uncompressedSize) > kBlteMaxFrameRatio * u64(f.compressedSize))
            return false;
        total += f.compressedSize;
    }
    return total == encodedSize;
}

// ============================================================================
// BLTE Decode
// ============================================================================

BlteDecodeResult blteDecode(std::span<const u8> blteData, const KeyRing* keys,
                            interfaces::WorkerPool* pool) {
    BlteDecodeResult result;

    if (blteData.size() < kBlteMinHeaderSize) {
        result.error = "data too small for BLTE header";
        return result;
    }

    // Verify magic
    u32 const magic = readBE32(blteData.data());
    if (magic != kBlteMagic) {
        result.error = "invalid BLTE magic";
        return result;
    }

    u32 const headerSize = readBE32(blteData.data() + 4);

    // MD5 hash (16 bytes) of each frame — not checked in decode, just skipped.
    using FrameInfo = BlteFrameLayout::Frame;

    std::vector<FrameInfo> frames;
    size_t dataOffset = 0;

    if (headerSize == 0) {
        // Single-frame: entire remainder after 8-byte header is one frame.
        FrameInfo fi;
        fi.compressedSize = u32(blteData.size() - kBlteMinHeaderSize);
        fi.uncompressedSize = 0; // Unknown
        frames.push_back(fi);
        dataOffset = kBlteMinHeaderSize;
    } else {
        // Multi-frame header.
        // Header starts at offset 8:
        //   flags (u8) + frameCount (u24 BE) = 4 bytes
        //   then frameCount * kBlteFrameTableEntrySize bytes each
        size_t const hdrStart = kBlteMinHeaderSize;
        if (blteData.size() < hdrStart + 4) {
            result.error = "truncated BLTE frame table header";
            return result;
        }

        // Flags (1 byte) + frame count (3 bytes, big-endian).
        u32 const frameCount = (u32(blteData[hdrStart + 1]) << 16) |
                               (u32(blteData[hdrStart + 2]) << 8) | u32(blteData[hdrStart + 3]);

        size_t const tableStart = hdrStart + 4;
        size_t const tableSize = frameCount * kBlteFrameTableEntrySize;

        if (blteData.size() < tableStart + tableSize) {
            result.error = "truncated BLTE frame table";
            return result;
        }

        frames.reserve(frameCount);
        for (u32 i = 0; i < frameCount; ++i) {
            const u8* entry = blteData.data() + tableStart + i * kBlteFrameTableEntrySize;
            FrameInfo fi;
            fi.compressedSize = readBE32(entry);
            fi.uncompressedSize = readBE32(entry + 4);
            // entry+8 .. entry+23 = MD5 hash, skip.
            frames.push_back(fi);
        }

        dataOffset = tableStart + tableSize;
    }

    // Pre-compute frame data offsets (shared by both paths).
    std::vector<size_t> offsets(frames.size());
    {
        size_t off = dataOffset;
        for (size_t i = 0; i < frames.size(); ++i) {
            offsets[i] = off;
            off += frames[i].compressedSize;
        }
        if (off > blteData.size()) {
            result.error = "frame data extends past end of BLTE blob";
            return result;
        }
    }

    // Both decode paths below size buffers from the table's uncompressed
    // sizes, a lone table-described frame included.
    if (headerSize != 0 && !blteFrameTableIsPlausible(frames, headerSize, blteData.size())) {
        result.error = "BLTE frame table does not describe the blob";
        return result;
    }

    // Decode frames
    if (pool && frames.size() > 1) {
        // Parallel decode
        utils::JobGroup jobGroup;
        std::vector<FrameDecodeResult> frameResults(frames.size());
        std::mutex errMutex;
        std::string firstError;

        jobGroup.add(frames.size());
        for (size_t i = 0; i < frames.size(); ++i) {
            interfaces::WorkerTask task;
            task.fn = [&, i]() {
                auto payload = blteData.subspan(offsets[i], frames[i].compressedSize);
                frameResults[i] = decodeFramePayload(payload, frames[i].uncompressedSize, keys, i);
                if (!frameResults[i].success) {
                    std::lock_guard<std::mutex> const lock(errMutex);
                    if (firstError.empty())
                        firstError = frameResults[i].error;
                }
                jobGroup.done();
            };
            pool->submit(task);
        }
        jobGroup.wait();

        if (!firstError.empty()) {
            result.error = std::move(firstError);
            return result;
        }

        // Concatenate
        size_t totalSize = 0;
        for (auto& fr : frameResults)
            totalSize += fr.data.size();
        result.data.reserve(totalSize);
        for (auto& fr : frameResults) {
            result.data.insert(result.data.end(), std::make_move_iterator(fr.data.begin()),
                               std::make_move_iterator(fr.data.end()));
            fr.data.clear();
            fr.data.shrink_to_fit();
        }

    } else {
        // Sequential decode.
        if (frames.size() == 1) {
            // Single-frame fast path: move directly instead of copying.
            auto payload = blteData.subspan(offsets[0], frames[0].compressedSize);
            auto fr = decodeFramePayload(payload, frames[0].uncompressedSize, keys, 0);
            if (!fr.success) {
                result.error = "frame 0: " + fr.error;
                return result;
            }
            result.data = std::move(fr.data);
        } else {
            // Multi-frame: size the output once from the frame table and decode
            // each frame straight into its slice. Decoding into a per-frame
            // vector and appending costs an allocation plus a full copy of every
            // byte, and a WoW open pushes ~470 MB through here.
            size_t totalUncompressed = 0;
            for (auto& f : frames)
                totalUncompressed += f.uncompressedSize;
            result.data.resize(totalUncompressed);

            size_t written = 0;
            for (size_t i = 0; i < frames.size(); ++i) {
                auto payload = blteData.subspan(offsets[i], frames[i].compressedSize);
                if (totalUncompressed == 0) {
                    // A frame table declaring no output cannot size the buffer,
                    // so take whatever the frames decode to instead of calling
                    // that an overrun.
                    auto fr = decodeFramePayload(payload, frames[i].uncompressedSize, keys, i);
                    if (!fr.success) {
                        result.error = "frame " + std::to_string(i) + ": " + fr.error;
                        return result;
                    }
                    result.data.insert(result.data.end(), fr.data.begin(), fr.data.end());
                    written = result.data.size();
                    continue;
                }
                auto fr = decodeFrameInto(payload, std::span<u8>(result.data).subspan(written),
                                          frames[i].uncompressedSize, keys, i);
                if (!fr.success) {
                    result.error = "frame " + std::to_string(i) + ": " + fr.error;
                    return result;
                }
                written += fr.written;
            }
            result.data.resize(written);
        }
    }

    result.success = true;
    return result;
}

// ============================================================================
// BLTE Header Parsing + Single-Frame Decode Helpers
// ============================================================================

/// Parse the header and frame table of a BLTE blob, computing frame offsets.
/// Public API: see blte.h.
BlteFrameLayout blteParseFrameLayout(std::span<const u8> blob) {
    BlteFrameLayout layout;

    if (blob.size() < kBlteMinHeaderSize) {
        layout.error = "data too small for BLTE header";
        return layout;
    }

    u32 const magic = readBE32(blob.data());
    if (magic != kBlteMagic) {
        layout.error = "invalid BLTE magic";
        return layout;
    }

    u32 const headerSize = readBE32(blob.data() + 4);

    if (headerSize == 0) {
        // Single frame: entire remainder after 8-byte header.
        BlteFrameLayout::Frame f;
        f.compressedSize = u32(blob.size() - kBlteMinHeaderSize);
        f.uncompressedSize = 0;
        layout.frames.push_back(f);
        layout.offsets.push_back(kBlteMinHeaderSize);
        layout.valid = true;
        return layout;
    }

    // Multi-frame header.
    size_t const hdrStart = kBlteMinHeaderSize;
    if (blob.size() < hdrStart + 4) {
        layout.error = "truncated BLTE frame table header";
        return layout;
    }

    u32 const frameCount =
        (u32(blob[hdrStart + 1]) << 16) | (u32(blob[hdrStart + 2]) << 8) | u32(blob[hdrStart + 3]);

    size_t const tableStart = hdrStart + 4;
    size_t const tableSize = frameCount * kBlteFrameTableEntrySize;

    if (blob.size() < tableStart + tableSize) {
        layout.error = "truncated BLTE frame table";
        return layout;
    }

    layout.frames.reserve(frameCount);
    layout.offsets.reserve(frameCount);
    size_t off = tableStart + tableSize;
    for (u32 j = 0; j < frameCount; ++j) {
        const u8* entry = blob.data() + tableStart + j * kBlteFrameTableEntrySize;
        BlteFrameLayout::Frame f;
        f.compressedSize = readBE32(entry);
        f.uncompressedSize = readBE32(entry + 4);
        layout.frames.push_back(f);
        layout.offsets.push_back(off);
        off += f.compressedSize;
    }

    if (off > blob.size()) {
        layout.error = "frame data extends past end of BLTE blob";
        return layout;
    }

    if (!blteFrameTableIsPlausible(layout.frames, headerSize, blob.size())) {
        layout.error = "BLTE frame table does not describe the blob";
        return layout;
    }

    layout.valid = true;
    return layout;
}

/// Decode a single-frame BLTE blob inline (no parallel overhead).
static BlteBatchResult decodeSingleFrameBlte(std::span<const u8> blob,
                                             const BlteFrameLayout& layout, const KeyRing* keys) {
    BlteBatchResult result;
    auto payload = blob.subspan(layout.offsets[0], layout.frames[0].compressedSize);
    auto fr = decodeFramePayload(payload, layout.frames[0].uncompressedSize, keys, 0);
    result.data = std::move(fr.data);
    result.success = fr.success;
    result.error = std::move(fr.error);
    return result;
}

// ============================================================================
// Public frame-level API
// ============================================================================

BlteBatchResult blteDecodeFrame(std::span<const u8> blteData, const BlteFrameLayout& layout,
                                size_t frameIdx, const KeyRing* keys) {
    BlteBatchResult result;
    if (!layout.valid || frameIdx >= layout.frames.size()) {
        result.error = "invalid frame index";
        return result;
    }
    auto& frame = layout.frames[frameIdx];
    size_t const off = layout.offsets[frameIdx];
    if (off + frame.compressedSize > blteData.size()) {
        result.error = "frame extends past blob end";
        return result;
    }
    auto payload = blteData.subspan(off, frame.compressedSize);
    auto fr = decodeFramePayload(payload, frame.uncompressedSize, keys, frameIdx);
    result.data = std::move(fr.data);
    result.success = fr.success;
    result.error = std::move(fr.error);
    return result;
}

// ============================================================================
// BLTE Batch Decode (DAG pipeline)
// ============================================================================

std::vector<BlteBatchResult> blteDecodeBatch(std::span<const BlteBatchEntry> entries,
                                             const KeyRing* keys, interfaces::WorkerPool* pool) {

    std::vector<BlteBatchResult> results(entries.size());

    if (entries.empty())
        return results;

    // Serial fallback: no pool or pool has no threads.
    if (!pool || pool->threadCount() == 0) {
        for (size_t i = 0; i < entries.size(); ++i) {
            auto decoded = blteDecode(entries[i].blteData, keys, nullptr);
            results[i].data = std::move(decoded.data);
            results[i].success = decoded.success;
            results[i].error = std::move(decoded.error);
        }
        return results;
    }

    // Check semaphore support.
    auto testSem = pool->createTimelineSemaphore();
    if (!testSem) {
        // Fallback: per-file blteDecode with intra-file frame parallelism.
        for (size_t i = 0; i < entries.size(); ++i) {
            auto decoded = blteDecode(entries[i].blteData, keys, pool);
            results[i].data = std::move(decoded.data);
            results[i].success = decoded.success;
            results[i].error = std::move(decoded.error);
        }
        return results;
    }
    testSem.reset(); // Release test semaphore.

    // ---- Full DAG path: per-file timeline semaphore ----

    std::vector<BlteFrameLayout> layouts(entries.size());
    // Per-file semaphores (only for multi-frame files).
    std::vector<std::unique_ptr<interfaces::TimelineSemaphore>> sems(entries.size());
    // Per-file frame results (only for multi-frame files).
    std::vector<std::vector<FrameDecodeResult>> perFileFrameResults(entries.size());
    // Per-file error flag.
    std::vector<std::atomic<bool>> fileFailed(entries.size());
    for (auto& f : fileFailed)
        f.store(false, std::memory_order_relaxed);
    // Per-file job groups (only for multi-frame files).
    std::vector<std::shared_ptr<utils::JobGroup>> decodeGroups(entries.size());

    // Phase 0: Parse headers and dispatch.
    for (size_t i = 0; i < entries.size(); ++i) {
        auto& blob = entries[i].blteData;
        auto& layout = layouts[i];

        layout = blteParseFrameLayout(blob);
        if (!layout.valid) {
            results[i].error = std::move(layout.error);
            continue;
        }

        // Single frame (or headerSize==0): decode inline, no DAG overhead.
        if (layout.frames.size() <= 1) {
            results[i] = decodeSingleFrameBlte(blob, layout, keys);
            continue;
        }

        // Multi-frame: set up DAG.
        u32 const frameCount = u32(layout.frames.size());
        sems[i] = pool->createTimelineSemaphore();
        perFileFrameResults[i].resize(frameCount);
        decodeGroups[i] = std::make_shared<utils::JobGroup>();
        decodeGroups[i]->add(frameCount);

        auto framesDone = sems[i]->next();
        auto assemblyDone = sems[i]->next();

        decodeGroups[i]->signalOnComplete(sems[i].get(), framesDone);

        // Submit frame decode tasks.
        for (u32 j = 0; j < frameCount; ++j) {
            interfaces::WorkerTask task;
            task.fn = [&entries, &perFileFrameResults, &fileFailed, &layouts,
                       group = decodeGroups[i], keys, i, j]() {
                if (fileFailed[i].load(std::memory_order_relaxed)) {
                    group->done();
                    return;
                }
                auto& blob = entries[i].blteData;
                auto& layout = layouts[i];
                auto payload = blob.subspan(layout.offsets[j], layout.frames[j].compressedSize);
                perFileFrameResults[i][j] =
                    decodeFramePayload(payload, layout.frames[j].uncompressedSize, keys, j);
                if (!perFileFrameResults[i][j].success)
                    fileFailed[i].store(true, std::memory_order_relaxed);
                group->done();
            };
            pool->submit(task);
        }

        // Submit assembly task — waits for all frames.
        interfaces::WorkerTask assemblyTask;
        assemblyTask.fn = [&results, &perFileFrameResults, &fileFailed, i]() {
            if (fileFailed[i].load(std::memory_order_relaxed)) {
                // Find first error.
                for (auto& fr : perFileFrameResults[i]) {
                    if (!fr.error.empty()) {
                        results[i].error = std::move(fr.error);
                        break;
                    }
                }
                if (results[i].error.empty())
                    results[i].error = "frame decode failed";
                return;
            }

            // Concatenate frame results.
            size_t totalSize = 0;
            for (auto& fr : perFileFrameResults[i])
                totalSize += fr.data.size();
            results[i].data.reserve(totalSize);
            for (auto& fr : perFileFrameResults[i]) {
                results[i].data.insert(results[i].data.end(),
                                       std::make_move_iterator(fr.data.begin()),
                                       std::make_move_iterator(fr.data.end()));
                fr.data.clear();
                fr.data.shrink_to_fit();
            }
            results[i].success = true;
        };
        assemblyTask.waitSemaphore = sems[i].get();
        assemblyTask.waitValue = framesDone;
        assemblyTask.signalSemaphore = sems[i].get();
        assemblyTask.signalValue = assemblyDone;
        pool->submit(assemblyTask);
    }

    // Join: wait for all multi-frame files.
    for (size_t i = 0; i < entries.size(); ++i) {
        if (sems[i]) {
            // assemblyDone is the second value allocated (next() was called twice).
            // Value 1 = framesDone, value 2 = assemblyDone.
            sems[i]->wait(2);
        }
    }

    return results;
}

// ============================================================================
// BLTE Encode
// ============================================================================

std::vector<u8> blteEncode(std::span<const u8> rawData, const BlteEncodeOptions& opts,
                           interfaces::WorkerPool* pool) {
    u32 frameSize = opts.frameSize;
    if (frameSize == 0)
        frameSize = kDefaultBlteFrameSize;

    // Split into frames
    size_t const frameCount = rawData.empty() ? 1 : (rawData.size() + frameSize - 1) / frameSize;

    struct EncodedFrame {
        std::vector<u8> data; // mode byte + compressed/raw payload
        u32 uncompressedSize;
        std::array<u8, 16> hash;
    };

    std::vector<EncodedFrame> encodedFrames(frameCount);

    auto encodeOneFrame = [&](size_t i) {
        size_t const start = i * frameSize;
        size_t const end = std::min(start + (size_t)frameSize, rawData.size());
        auto chunk = rawData.subspan(start, end - start);

        EncodedFrame& ef = encodedFrames[i];
        ef.uncompressedSize = u32(chunk.size());

        if (opts.compress && !chunk.empty()) {
            auto compressed = storages::common::zlibCompress(chunk);
            // Use compressed only if actually smaller (plus 1 for mode byte)
            if (!compressed.empty() && compressed.size() + 1 < chunk.size() + 1) {
                ef.data.resize(1 + compressed.size());
                ef.data[0] = BlteFrameMode::kZlib;
                std::memcpy(ef.data.data() + 1, compressed.data(), compressed.size());
            } else {
                // Compression didn't help — store raw
                ef.data.resize(1 + chunk.size());
                ef.data[0] = BlteFrameMode::kRaw;
                std::memcpy(ef.data.data() + 1, chunk.data(), chunk.size());
            }
        } else {
            ef.data.resize(1 + chunk.size());
            ef.data[0] = BlteFrameMode::kRaw;
            if (!chunk.empty())
                std::memcpy(ef.data.data() + 1, chunk.data(), chunk.size());
        }

        ef.hash = storages::common::md5Hash(ef.data);
    };

    if (rawData.empty()) {
        // Single empty frame
        encodedFrames[0].uncompressedSize = 0;
        encodedFrames[0].data = {BlteFrameMode::kRaw}; // mode byte, no payload
        encodedFrames[0].hash = storages::common::md5Hash(encodedFrames[0].data);
    } else if (pool && frameCount > 1) {
        // Parallel encode
        utils::JobGroup jobGroup;
        jobGroup.add(frameCount);
        for (size_t i = 0; i < frameCount; ++i) {
            interfaces::WorkerTask task;
            task.fn = [&, i]() {
                encodeOneFrame(i);
                jobGroup.done();
            };
            pool->submit(task);
        }
        jobGroup.wait();
    } else {
        // Sequential encode
        for (size_t i = 0; i < frameCount; ++i)
            encodeOneFrame(i);
    }

    // Build output
    std::vector<u8> output;

    if (frameCount <= 1) {
        // Single-frame format: magic(4) + headerSize=0(4) + frame data
        output.resize(kBlteMinHeaderSize + encodedFrames[0].data.size());
        writeBE32(output.data(), kBlteMagic);
        writeBE32(output.data() + 4, 0); // headerSize = 0
        std::memcpy(output.data() + kBlteMinHeaderSize, encodedFrames[0].data.data(),
                    encodedFrames[0].data.size());
    } else {
        // Multi-frame format:
        //   magic(4) + headerSize(4) +
        //   flags(1) + frameCount(3) +
        //   frameCount * kBlteFrameTableEntrySize
        //   + frame data
        //
        // CascLib's ParseBlteHeader expects:
        //   headerSize = 0x0C + frameCount * sizeof(BLTE_FRAME)
        // i.e. headerSize covers the entire range [byte 0 .. end of frame
        // table], including the magic and headerSize fields themselves.
        u32 const tableSize = u32(frameCount) * kBlteFrameTableEntrySize;
        u32 const headerSize = 0x0C + tableSize; // magic(4)+headerSize(4)+flags+count(4)+table

        size_t totalFrameData = 0;
        for (auto& ef : encodedFrames)
            totalFrameData += ef.data.size();

        output.resize(headerSize + totalFrameData);

        // Magic + header size
        writeBE32(output.data(), kBlteMagic);
        writeBE32(output.data() + 4, headerSize);

        // Flags + frame count (24-bit BE)
        u8* hdr = output.data() + kBlteMinHeaderSize;
        hdr[0] = kBlteMultiFrameFlags;
        hdr[1] = u8((frameCount >> 16) & 0xFF);
        hdr[2] = u8((frameCount >> 8) & 0xFF);
        hdr[3] = u8(frameCount & 0xFF);

        // Frame table
        u8* table = hdr + 4;
        for (size_t i = 0; i < frameCount; ++i) {
            u8* entry = table + i * kBlteFrameTableEntrySize;
            writeBE32(entry, u32(encodedFrames[i].data.size()));
            writeBE32(entry + 4, encodedFrames[i].uncompressedSize);
            std::memcpy(entry + 8, encodedFrames[i].hash.data(), 16);
        }

        // Frame data
        u8* dest = output.data() + headerSize;
        for (auto& ef : encodedFrames) {
            std::memcpy(dest, ef.data.data(), ef.data.size());
            dest += ef.data.size();
        }
    }

    return output;
}

std::array<u8, 16> blteEKey(std::span<const u8> blteData) {
    if (blteData.size() >= kBlteMinHeaderSize) {
        u32 const headerSize = readBE32(blteData.data() + 4);
        if (headerSize > 0 && headerSize <= blteData.size()) {
            blteData = blteData.first(headerSize);
        }
    }
    return storages::common::md5Hash(blteData);
}

} // namespace whiteout::storages::casc
