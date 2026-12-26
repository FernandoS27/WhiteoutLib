// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <utility>

#include "../interfaces.h"

namespace whiteout::utils {

/// Work in stages on a worker pool: each stage starts when the one before it
/// is complete. The stages are laid out up front, on one timeline semaphore,
/// so no task submits another or waits for one.
///
/// @code
///     TaskChain chain(pool);
///     chain.then([&] { items = find(); });
///     chain.thenEach([&] { return items.size(); }, [&](size_t i) { work(items[i]); });
///     chain.then([&] { join(items); });
///     chain.wait();
/// @endcode
///
/// One thread lays a chain out. Destroying a chain does not wait: what its
/// functions use must outlive them, or belong to them.
///
/// Without a pool every stage runs at once on the calling thread. With a pool
/// that has no timeline semaphores a stage is complete when its call returns.
class TaskChain {
public:
    using Value = interfaces::TimelineSemaphore::Value;

    /// A chain with a timeline of its own.
    ///
    /// @param pool Where the stages run; may be null.
    /// @param background Whether the stages are background tasks (see interfaces::WorkerTask).
    explicit TaskChain(interfaces::WorkerPool* pool, bool background = false);

    /// A chain that continues @p timeline from the value @p after. The timeline must outlive
    /// every stage, and only this chain may take values from it meanwhile.
    TaskChain(interfaces::WorkerPool* pool, interfaces::TimelineSemaphore* timeline, Value after,
              bool background = false);

    /// Adds a stage that runs @p fn once.
    void then(std::function<void()> fn);

    /// Adds a stage that runs @p fn(i) for every i below @p count, in any order and on several
    /// workers. The workers take the numbers one at a time, so one i should be worth a task.
    void thenEach(size_t count, std::function<void(size_t)> fn);

    /// The same for a count that is only known when the stage starts; it is asked for once then.
    void thenEach(std::function<size_t()> count, std::function<void(size_t)> fn);

    /// Adds a stage that runs @p fn(begin, end) over pieces of [0, count): one piece for fewer
    /// than @p splitFrom items, about two for each worker otherwise.
    void thenRanges(size_t count, size_t splitFrom, std::function<void(size_t, size_t)> fn);

    /// The stages added from here on also wait until @p other has reached @p value. @p other must
    /// outlive that moment.
    void after(interfaces::TimelineSemaphore& other, Value value);

    /// Whether every stage added so far is complete.
    bool done() const;

    /// Blocks until every stage added so far is complete. Never from a task of the same pool.
    void wait();

    /// The value the timeline reaches with the last stage added so far.
    Value lastValue() const noexcept {
        return m_last;
    }

    /// Whether a stage can still be running when the call that added it has returned.
    bool deferred() const noexcept {
        return m_timeline != nullptr;
    }

    interfaces::WorkerPool* pool() const noexcept {
        return m_pool;
    }

private:
    struct Stage;

    /// How many tasks a stage of @p count items is worth.
    size_t tasksFor(size_t count) const;
    void submit(std::function<void()> fn, bool signals, interfaces::TimelineSemaphore* waitFor,
                Value waitValue, Value signalValue);
    void submitStage(std::shared_ptr<Stage> stage, size_t tasks);

    interfaces::WorkerPool* m_pool = nullptr;
    std::shared_ptr<interfaces::TimelineSemaphore> m_timeline;
    Value m_last = 0;
    bool m_background = false;
};

/// Runs @p fn(i) for every i below @p count and returns when all are done. The calling thread
/// takes numbers too, so this finishes even when every worker is busy, and may be called from
/// anywhere. Without a pool the caller does them all.
void parallelFor(interfaces::WorkerPool* pool, size_t count, const std::function<void(size_t)>& fn,
                 bool background = false);

/// The same over pieces of [0, count), cut as TaskChain::thenRanges() cuts them.
void parallelForRanges(interfaces::WorkerPool* pool, size_t count, size_t splitFrom,
                       const std::function<void(size_t, size_t)>& fn, bool background = false);

} // namespace whiteout::utils
