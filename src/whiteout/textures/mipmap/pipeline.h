// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file pipeline.h
/// @brief Mipmap generation pipeline: pre-process → downsample → post-process.
///
/// A MipmapPipeline chains a configurable sequence of in-place processing
/// stages around a central downsample filter.  Calling `execute()` produces
/// a target-sized mip level from a source image.
///
/// With a utils::TaskChain the pipeline is laid out as the chain's stages, each
/// one a loop over rows: no task waits for tasks it submitted, so any pool will do.

#pragma once

#include "mip_image.h"

#include <whiteout/interfaces.h>
#include <whiteout/utils/task_chain.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <vector>

namespace whiteout::textures::mipmap {

// ── Type aliases ───────────────────────────────────────────────────────

/// An in-place image transform (e.g. linearize, renormalize).
using Stage = std::function<void(MipImage&)>;

/// An in-place image transform that adds its loops to a chain of tasks.
/// ctx may be nullptr, in which case the stage runs single-threaded.
using PoolStage = std::function<void(MipImage&, utils::TaskChain*)>;

/// A downsample operation: writes the result into a pre-allocated destination.
using Filter = std::function<void(const MipImage&, MipImage&)>;

/// A downsample operation that adds its loops to a chain of tasks.
using PoolFilter = std::function<void(const MipImage&, MipImage&, utils::TaskChain*)>;

// ── Utilities ──────────────────────────────────────────────────────────

/// Run @p fn as the chain's next stage, or at once without a chain.
inline void submitSingleTask(utils::TaskChain* ctx, std::function<void()> fn) {
    if (ctx)
        ctx->then(std::move(fn));
    else
        fn();
}

/// Images with fewer rows than this are not split.
constexpr u32 kMinRowsToSplit = 33;

/// Execute @p fn(startRow, endRow) over all rows as the chain's next stage, or at once
/// without a chain.
template <typename RowFn>
void parallelForRows(u32 totalRows, utils::TaskChain* ctx, RowFn&& fn) {
    if (!ctx) {
        fn(0u, totalRows);
        return;
    }
    ctx->thenRanges(totalRows, kMinRowsToSplit,
                    [fn = std::forward<RowFn>(fn)](size_t startRow, size_t endRow) {
                        fn(static_cast<u32>(startRow), static_cast<u32>(endRow));
                    });
}

// ── Pipeline ───────────────────────────────────────────────────────────

/// Configurable pipeline that generates one mip level.
///
/// Pre-process stages are applied to a copy of the source before filtering.
/// The downsample filter then reduces from source resolution to the given
/// target dimensions.  Post-process stages finalize the result.
///
/// Usage:
/// @code
///     MipmapPipeline pipe;
///     pipe.preProcess  = { linearize };
///     pipe.downsample  = lanczos3Filter;
///     pipe.postProcess = { delinearize };
///
///     MipImage mip1 = pipe.execute(mip0, mip0.width / 2, mip0.height / 2);
/// @endcode
struct MipmapPipeline {
    std::vector<PoolStage>
        preProcess;        ///< Stages applied to a **copy** of the source before filtering.
    PoolFilter downsample; ///< The core downsample filter.
    std::vector<PoolStage> postProcess; ///< Stages applied to the filtered result.

    /// Synchronous execution.  @p ctx may be nullptr for single-threaded.
    MipImage execute(const MipImage& src, u32 targetWidth, u32 targetHeight,
                     utils::TaskChain* ctx = nullptr) const {
        MipImage input = src;
        for (const auto& stage : preProcess)
            stage(input, ctx);

        MipImage result(targetWidth, targetHeight, input.channels);
        downsample(input, result, ctx);

        for (const auto& stage : postProcess)
            stage(result, ctx);

        return result;
    }

    /// Adds the whole pipeline to @p chain and returns. @p output is written by the last stage
    /// added; @p src may go as soon as this returns.
    void executeAsync(const MipImage& src, u32 targetWidth, u32 targetHeight,
                      utils::TaskChain& chain, MipImage* output) const {
        // The last stage owns the images, so they outlive every row loop before it. The loops
        // hold plain pointers into them: nothing here resizes an image.
        struct State {
            MipImage input;
            MipImage result;
        };
        auto state = std::make_shared<State>();
        state->input = src;
        state->result = MipImage(targetWidth, targetHeight, src.channels);

        for (const auto& stage : preProcess)
            stage(state->input, &chain);

        downsample(state->input, state->result, &chain);

        for (const auto& stage : postProcess)
            stage(state->result, &chain);

        chain.then([state, output] { *output = std::move(state->result); });
    }
};

} // namespace whiteout::textures::mipmap
