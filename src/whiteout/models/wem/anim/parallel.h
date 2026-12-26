// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file parallel.h
 * @brief Independent items over every thread, for the passes that take a
 *        document clip by clip. Internal.
 */

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <thread>
#include <vector>

#include <whiteout/common_types.h>

namespace whiteout {
namespace models {
namespace wem {
namespace keys {

/// The threads @p asked for: 0 is as many as the hardware runs.
inline u32 HandsFor(u32 asked) {
    return asked != 0 ? asked : std::max(1u, std::thread::hardware_concurrency());
}

template <class F>
void Parallel(std::size_t count, u32 threads, F&& work) {
    const u32 used = static_cast<u32>(std::min<std::size_t>(HandsFor(threads), count));
    std::atomic<std::size_t> nextItem{0};
    const auto run = [&] {
        for (std::size_t i = nextItem++; i < count; i = nextItem++) {
            work(i);
        }
    };
    if (used <= 1) {
        run();
        return;
    }
    std::vector<std::thread> pool;
    for (u32 t = 0; t < used; ++t) {
        pool.emplace_back(run);
    }
    for (std::thread& thread : pool) {
        thread.join();
    }
}

} // namespace keys
} // namespace wem
} // namespace models
} // namespace whiteout
