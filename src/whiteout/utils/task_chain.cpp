// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/utils/task_chain.h"

#include <atomic>
#include <cassert>
#include <condition_variable>
#include <mutex>

#include "whiteout/utils/job_group.h"

namespace whiteout::utils {

namespace {

/// [0, count) in equal pieces, the last one shorter.
struct Ranges {
    size_t count;
    size_t size;

    Ranges(size_t items, size_t splitFrom, const interfaces::WorkerPool* pool) : count(items) {
        const size_t threads = pool ? pool->threadCount() : 1;
        const bool split = threads > 1 && items >= splitFrom;
        size = split ? std::max<size_t>(items / std::min(threads * 2, items), 1) : items;
    }
    size_t pieces() const {
        return size == 0 ? 0 : (count + size - 1) / size;
    }
    void run(size_t piece, const std::function<void(size_t, size_t)>& fn) const {
        fn(piece * size, std::min((piece + 1) * size, count));
    }
};

/// The numbers a parallelFor() still has to hand out. Shared with its helpers: one that starts
/// after the caller has returned finds nothing left and touches nothing else.
struct Board {
    std::atomic<size_t> next{0};
    std::atomic<size_t> finished{0};
    size_t count = 0;
    const std::function<void(size_t)>* fn = nullptr; ///< Used only for a number below count.
    std::mutex mutex;
    std::condition_variable allFinished;

    void drain() {
        for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < count;) {
            (*fn)(i);
            if (finished.fetch_add(1, std::memory_order_acq_rel) + 1 == count) {
                std::lock_guard<std::mutex> const lock(mutex);
                allFinished.notify_all();
            }
        }
    }
};

} // namespace

/// What the tasks of a thenEach() share.
struct TaskChain::Stage {
    std::function<size_t()> count;
    std::function<void(size_t)> fn;
    std::once_flag counted;
    size_t total = 0;
    std::atomic<size_t> next{0};
    JobGroup group;

    void run() {
        std::call_once(counted, [this] { total = count(); });
        for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < total;)
            fn(i);
        group.done();
    }
};

TaskChain::TaskChain(interfaces::WorkerPool* pool, bool background)
    : m_pool(pool && pool->threadCount() > 0 ? pool : nullptr), m_background(background) {
    if (m_pool)
        m_timeline = m_pool->createTimelineSemaphore();
    if (m_timeline)
        m_last = m_timeline->value();
}

TaskChain::TaskChain(interfaces::WorkerPool* pool, interfaces::TimelineSemaphore* timeline,
                     Value after, bool background)
    : m_pool(pool), m_timeline(std::shared_ptr<void>(), timeline), m_last(after),
      m_background(background) {}

size_t TaskChain::tasksFor(size_t count) const {
    const size_t threads = m_pool ? m_pool->threadCount() : 1;
    // A pool gives background tasks half of its workers.
    return std::max<size_t>(std::min(m_background ? threads / 2 : threads, count), 1);
}

void TaskChain::submit(std::function<void()> fn, bool signals,
                       interfaces::TimelineSemaphore* waitFor, Value waitValue, Value signalValue) {
    interfaces::WorkerTask task;
    // The task keeps the timeline: a chain may be gone when its last stage signals.
    task.fn = [fn = std::move(fn), keep = m_timeline] { fn(); };
    task.waitSemaphore = waitFor;
    task.waitValue = waitValue;
    if (signals) {
        task.signalSemaphore = m_timeline.get();
        task.signalValue = signalValue;
    }
    task.background = m_background;
    m_pool->submit(task);
}

void TaskChain::then(std::function<void()> fn) {
    if (!m_timeline) {
        fn();
        return;
    }
    const Value before = std::exchange(m_last, m_timeline->next());
    submit(std::move(fn), true, m_timeline.get(), before, m_last);
}

void TaskChain::submitStage(std::shared_ptr<Stage> stage, size_t tasks) {
    stage->group.add(tasks);
    const Value before = m_last;
    if (m_timeline) {
        m_last = m_timeline->next();
        stage->group.signalOnComplete(m_timeline.get(), m_last);
    }
    for (size_t t = 0; t < tasks; ++t)
        submit([stage] { stage->run(); }, false, m_timeline.get(), before, 0);
    if (!m_timeline)
        stage->group.wait();
}

void TaskChain::thenEach(size_t count, std::function<void(size_t)> fn) {
    if (count == 0)
        return;
    if (!m_pool) {
        for (size_t i = 0; i < count; ++i)
            fn(i);
        return;
    }
    auto stage = std::make_shared<Stage>();
    stage->count = [count] { return count; };
    stage->fn = std::move(fn);
    submitStage(std::move(stage), tasksFor(count));
}

void TaskChain::thenEach(std::function<size_t()> count, std::function<void(size_t)> fn) {
    if (!m_timeline) { // Every stage before is complete: the count is known.
        thenEach(count(), std::move(fn));
        return;
    }
    auto stage = std::make_shared<Stage>();
    stage->count = std::move(count);
    stage->fn = std::move(fn);
    submitStage(std::move(stage), tasksFor(m_pool->threadCount()));
}

void TaskChain::thenRanges(size_t count, size_t splitFrom, std::function<void(size_t, size_t)> fn) {
    const Ranges ranges(count, splitFrom, m_pool);
    if (ranges.pieces() == 1) {
        then([count, fn = std::move(fn)] { fn(0, count); });
        return;
    }
    thenEach(ranges.pieces(),
             [ranges, fn = std::move(fn)](size_t piece) { ranges.run(piece, fn); });
}

void TaskChain::after(interfaces::TimelineSemaphore& other, Value value) {
    if (!m_timeline) {
        other.wait(value);
        return;
    }
    // A task waits for one semaphore, so two empty ones join the timelines.
    auto both = std::make_shared<JobGroup>();
    both->add(2);
    const Value before = std::exchange(m_last, m_timeline->next());
    both->signalOnComplete(m_timeline.get(), m_last);
    submit([both] { both->done(); }, false, m_timeline.get(), before, 0);
    submit([both] { both->done(); }, false, &other, value, 0);
}

bool TaskChain::done() const {
    return !m_timeline || m_timeline->value() >= m_last;
}

void TaskChain::wait() {
    if (!m_timeline)
        return;
    assert((done() || !m_pool->onWorkerThread()) && "a task must not wait for tasks of its pool");
    m_timeline->wait(m_last);
}

void parallelFor(interfaces::WorkerPool* pool, size_t count, const std::function<void(size_t)>& fn,
                 bool background) {
    size_t const threads = pool ? pool->threadCount() : 0;
    if (threads == 0 || count < 2 || pool->onWorkerThread()) {
        for (size_t i = 0; i < count; ++i)
            fn(i);
        return;
    }

    auto board = std::make_shared<Board>();
    board->count = count;
    board->fn = &fn;
    size_t const helpers = std::min(threads, count - 1);
    for (size_t helper = 0; helper < helpers; ++helper) {
        interfaces::WorkerTask task;
        task.fn = [board] { board->drain(); };
        task.background = background;
        pool->submit(task);
    }
    board->drain();

    std::unique_lock<std::mutex> lock(board->mutex);
    board->allFinished.wait(
        lock, [&] { return board->finished.load(std::memory_order_acquire) == count; });
}

void parallelForRanges(interfaces::WorkerPool* pool, size_t count, size_t splitFrom,
                       const std::function<void(size_t, size_t)>& fn, bool background) {
    const Ranges ranges(count, splitFrom, pool);
    parallelFor(pool, ranges.pieces(), [&](size_t piece) { ranges.run(piece, fn); }, background);
}

} // namespace whiteout::utils
