// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/utils/timeline_semaphore.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <utility>
#include <vector>

namespace whiteout::utils {

struct TimelineSemaphore::Impl {
    std::atomic<Value> value; ///< Current completed value
    std::atomic<Value> next;  ///< Next value to hand out via next()
    std::mutex mutex;         ///< Guards cv waits
    std::condition_variable cv;
    std::vector<std::pair<Value, std::function<void()>>> parked; ///< notifyAt() calls not yet due

    explicit Impl(Value initialValue) noexcept : value(initialValue), next(initialValue + 1) {}
};

TimelineSemaphore::TimelineSemaphore(Value initialValue)
    : m_impl(std::make_unique<Impl>(initialValue)) {}

TimelineSemaphore::~TimelineSemaphore() = default;

TimelineSemaphore::Value TimelineSemaphore::value() const noexcept {
    return m_impl->value.load(std::memory_order_acquire);
}

void TimelineSemaphore::signal(Value v) noexcept {
    std::vector<std::function<void()>> due;
    {
        // Advance and notify under the SAME mutex acquisition.
        std::lock_guard<std::mutex> const lock(m_impl->mutex);
        if (m_impl->value.load(std::memory_order_relaxed) >= v)
            return;
        m_impl->value.store(v, std::memory_order_release);
        auto& parked = m_impl->parked;
        // Those due leave in the order they came: a pool queues them that way.
        size_t kept = 0;
        for (auto& [at, fn] : parked) {
            if (at <= v)
                due.push_back(std::move(fn));
            else
                parked[kept++] = {at, std::move(fn)};
        }
        parked.resize(kept);
        m_impl->cv.notify_all();
    }
    // Outside the lock, and without touching the semaphore again: a waiter may
    // have destroyed it by now.
    for (auto& fn : due)
        fn();
}

void TimelineSemaphore::wait(Value v) {
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    m_impl->cv.wait(lock, [this, v] { return m_impl->value.load(std::memory_order_acquire) >= v; });
}

TimelineSemaphore::Value TimelineSemaphore::next() noexcept {
    return m_impl->next.fetch_add(1, std::memory_order_relaxed);
}

bool TimelineSemaphore::notifyAt(Value v, std::function<void()> fn) {
    {
        std::lock_guard<std::mutex> const lock(m_impl->mutex);
        if (m_impl->value.load(std::memory_order_relaxed) < v) {
            m_impl->parked.emplace_back(v, std::move(fn));
            return true;
        }
    }
    fn();
    return true;
}

} // namespace whiteout::utils
