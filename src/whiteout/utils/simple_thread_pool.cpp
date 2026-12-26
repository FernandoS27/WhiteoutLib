// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/utils/simple_thread_pool.h"
#include "whiteout/utils/timeline_semaphore.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace whiteout::utils {

struct SimpleThreadPool::Impl {
    std::vector<std::thread> workers;
    std::deque<interfaces::WorkerTask> jobs;
    std::deque<interfaces::WorkerTask> backgroundJobs;
    std::mutex mutex;
    std::condition_variable cv;
    std::condition_variable doneCv;
    size_t pendingCount = 0;      ///< Submitted and not finished, parked ones included.
    size_t backgroundRunning = 0; ///< Workers on a background task now.
    size_t const backgroundLimit;
    bool stop = false;

    /// The pool whose worker this thread is.
    static inline thread_local const Impl* t_pool = nullptr;

    explicit Impl(size_t nThreads) : backgroundLimit(std::max<size_t>(nThreads / 2, 1)) {
        workers.reserve(nThreads);
        for (size_t i = 0; i < nThreads; ++i)
            workers.emplace_back([this] { work(); });
    }

    ~Impl() {
        {
            std::lock_guard<std::mutex> const lock(mutex);
            stop = true;
        }
        cv.notify_all();
        for (auto& w : workers)
            w.join();
    }

    static bool isReady(const interfaces::WorkerTask& task) {
        return !task.waitSemaphore || task.waitSemaphore->value() >= task.waitValue;
    }

    static void run(const interfaces::WorkerTask& task) {
        task.fn();
        if (task.signalSemaphore)
            task.signalSemaphore->signal(task.signalValue);
    }

    /// Queues a task already counted in pendingCount.
    void queue(interfaces::WorkerTask task) {
        std::lock_guard<std::mutex> const lock(mutex);
        (task.background ? backgroundJobs : jobs).push_back(std::move(task));
        // Under the lock: once it is released the task may run, and the pool may
        // be gone before a later notify.
        cv.notify_one();
    }

    bool hasWork() const {
        return !jobs.empty() || (!backgroundJobs.empty() && backgroundRunning < backgroundLimit);
    }

    void work() {
        t_pool = this;
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            cv.wait(lock, [this] { return hasWork() || (stop && pendingCount == 0); });
            if (!hasWork())
                return;
            const bool background = jobs.empty();
            auto& from = background ? backgroundJobs : jobs;
            interfaces::WorkerTask task = std::move(from.front());
            from.pop_front();

            // Only a semaphore without notifyAt() gets here before its value: look again later.
            if (!isReady(task)) {
                from.push_back(std::move(task));
                lock.unlock();
                std::this_thread::yield();
                lock.lock();
                continue;
            }

            backgroundRunning += background ? 1 : 0;
            lock.unlock();
            run(task);
            task = {}; // What the task owns goes before it counts as finished.
            lock.lock();
            backgroundRunning -= background ? 1 : 0;
            if (--pendingCount == 0) {
                doneCv.notify_all();
                if (stop)
                    cv.notify_all();
            }
        }
    }
};

SimpleThreadPool::SimpleThreadPool(size_t nThreads) : m_impl(std::make_unique<Impl>(nThreads)) {}

SimpleThreadPool::~SimpleThreadPool() = default;

void SimpleThreadPool::submit(const interfaces::WorkerTask& task) {
    if (onWorkerThread() && Impl::isReady(task)) {
        Impl::run(task);
        return;
    }
    {
        std::lock_guard<std::mutex> const lock(m_impl->mutex);
        ++m_impl->pendingCount;
    }
    if (!Impl::isReady(task)) {
        interfaces::WorkerTask ready = task;
        ready.waitSemaphore = nullptr;
        if (task.waitSemaphore->notifyAt(task.waitValue,
                                         [impl = m_impl.get(), ready] { impl->queue(ready); }))
            return;
    }
    m_impl->queue(task);
}

void SimpleThreadPool::waitIdle() {
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    m_impl->doneCv.wait(lock, [this] { return m_impl->pendingCount == 0; });
}

size_t SimpleThreadPool::threadCount() const noexcept {
    return m_impl->workers.size();
}

bool SimpleThreadPool::onWorkerThread() const noexcept {
    return Impl::t_pool == m_impl.get();
}

std::unique_ptr<interfaces::TimelineSemaphore> SimpleThreadPool::createTimelineSemaphore() {
    return std::make_unique<TimelineSemaphore>();
}

} // namespace whiteout::utils
