// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file blte_decoder.cpp
/// @brief decodeBlte(): the strict counterpart of the store reader's blteDecode().
///
/// blteDecode() leaves frame MD5s and short frames to its callers, who read from a store they
/// trust. Here nothing is known about the blob, so every frame is checked before it is returned.

#include "../common/inflate_fast.h"
#include "../common/md5.h"
#include "../common/zlib.h"
#include "codec/blte.h"

#include <whiteout/storages/casc/blte_decoder.h>
#include <whiteout/utils/job_group.h>

#include <algorithm>
#include <cstring>
#include <iterator>

namespace whiteout::storages::casc {

namespace {

using Reason = BlteRefusal::Reason;
using Outcome = std::optional<Reason>; ///< Empty if the frame is good.

constexpr size_t kTableStart = 12;
constexpr size_t kEntrySize = 24;
constexpr size_t kEntryMd5 = 8;
constexpr u8 kTableFormat = 0x0F;

/// Refuse a frame by its mode byte.
Outcome checkMode(std::span<const u8> payload) {
    if (payload.empty()) {
        return Reason::BadFrame;
    }
    switch (payload[0]) {
    case 'N':
    case 'Z':
        return std::nullopt;
    case 'E':
        return Reason::Encrypted;
    default:
        return Reason::Unsupported;
    }
}

/// Decode a frame that has to fill @p out exactly.
Outcome decodeFrame(std::span<const u8> payload, const u8* md5, std::span<u8> out) {
    auto const digest = storages::common::md5Hash(payload);
    if (!std::equal(digest.begin(), digest.end(), md5)) {
        return Reason::FrameMd5;
    }
    if (Outcome refused = checkMode(payload)) {
        return refused;
    }

    auto const body = payload.subspan(1);
    if (payload[0] == 'N') {
        if (body.size() != out.size()) {
            return Reason::BadFrame;
        }
        if (!body.empty()) {
            std::memcpy(out.data(), body.data(), body.size());
        }
        return std::nullopt;
    }
    // The inflater needs somewhere to write, also for a stream that decodes to nothing.
    u8 spare = 0;
    auto const target = out.empty() ? std::span<u8>(&spare, 1) : out;
    if (storages::common::zlibInflateCheckedInto(target, body) != out.size()) {
        return Reason::BadFrame;
    }
    return std::nullopt;
}

/// Decode the only frame of a blob without a table, whose decoded size is not known.
std::optional<std::vector<u8>> decodeLoneFrame(std::span<const u8> payload, Reason& reason) {
    if (Outcome refused = checkMode(payload)) {
        reason = *refused;
        return std::nullopt;
    }
    auto const body = payload.subspan(1);
    if (payload[0] == 'N') {
        return std::vector<u8>(body.begin(), body.end());
    }

    std::vector<u8> content = storages::common::zlibDecompress(body);
    // Empty stands for a failure and for a stream of nothing. Only the latter inflates.
    u8 spare = 0;
    if (content.empty() &&
        storages::common::zlibInflateCheckedInto(std::span<u8>(&spare, 1), body) != size_t{0}) {
        reason = Reason::BadFrame;
        return std::nullopt;
    }
    return content;
}

std::optional<std::vector<u8>> decode(std::span<const u8> blte, interfaces::WorkerPool* pool,
                                      BlteRefusal& refusal) {
    static constexpr u8 kMagic[] = {'B', 'L', 'T', 'E'};
    static constexpr u8 kNoTable[] = {0, 0, 0, 0};
    if (blte.size() < 8 || !std::equal(std::begin(kMagic), std::end(kMagic), blte.begin())) {
        refusal = {Reason::NotBlte, 0};
        return std::nullopt;
    }
    if (std::equal(std::begin(kNoTable), std::end(kNoTable), blte.begin() + 4)) {
        refusal.frame = 0;
        return decodeLoneFrame(blte.subspan(8), refusal.reason);
    }

    // Checks that the table spans the blob exactly and that zlib can reach the decoded sizes.
    BlteFrameLayout const layout = blteParseFrameLayout(blte);
    if (!layout.valid || blte[8] != kTableFormat) {
        refusal = {Reason::BadFrameTable, 0};
        return std::nullopt;
    }

    size_t const count = layout.frames.size();
    u64 total = 0;
    for (const auto& frame : layout.frames) {
        total += frame.uncompressedSize;
    }
    std::vector<u8> content;
    if (total > content.max_size()) {
        refusal = {Reason::BadFrameTable, 0};
        return std::nullopt;
    }
    content.resize(static_cast<size_t>(total));

    std::vector<Outcome> outcomes(count);
    auto const run = [&](size_t i, size_t outOffset) {
        outcomes[i] = decodeFrame(
            blte.subspan(layout.offsets[i], layout.frames[i].compressedSize),
            blte.data() + kTableStart + i * kEntrySize + kEntryMd5,
            std::span<u8>(content).subspan(outOffset, layout.frames[i].uncompressedSize));
    };

    size_t outOffset = 0;
    if (pool && pool->threadCount() > 0 && count > 1) {
        utils::JobGroup jobs;
        jobs.add(count);
        for (size_t i = 0; i < count; ++i) {
            interfaces::WorkerTask task;
            task.fn = [&run, &jobs, i, outOffset]() {
                run(i, outOffset);
                jobs.done();
            };
            pool->submit(task);
            outOffset += layout.frames[i].uncompressedSize;
        }
        jobs.wait();
    } else {
        for (size_t i = 0; i < count; ++i) {
            run(i, outOffset);
            if (outcomes[i]) {
                break;
            }
            outOffset += layout.frames[i].uncompressedSize;
        }
    }

    for (size_t i = 0; i < count; ++i) {
        if (outcomes[i]) {
            refusal = {*outcomes[i], i};
            return std::nullopt;
        }
    }
    return content;
}

} // namespace

std::optional<std::vector<u8>> decodeBlte(std::span<const u8> blte, BlteRefusal* refusal,
                                          interfaces::WorkerPool* pool) {
    BlteRefusal why;
    std::optional<std::vector<u8>> content = decode(blte, pool, why);
    if (!content && refusal) {
        *refusal = why;
    }
    return content;
}

} // namespace whiteout::storages::casc
