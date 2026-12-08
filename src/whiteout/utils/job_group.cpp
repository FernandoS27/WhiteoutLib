// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/utils/job_group.h"

#include <atomic>
#include <condition_variable>
#include <mutex>

namespace whiteout::utils {

struct JobGroup::Impl {
    std::atomic<size_t> remaining{0};
    std::mutex mutex;
    std::condition_variable cv;
    interfaces::TimelineSemaphore* signalSemaphore = nullptr;
    interfaces::TimelineSemaphore::Value signalValue = 0;
};

JobGroup::JobGroup() : m_impl(std::make_unique<Impl>()) {}

JobGroup::~JobGroup() = default;

void JobGroup::add(size_t n) {
    m_impl->remaining.fetch_add(n, std::memory_order_relaxed);
}

void JobGroup::done() {
    interfaces::TimelineSemaphore* sem = nullptr;
    interfaces::TimelineSemaphore::Value value = 0;
    {
        // The count drops under the lock wait() checks it under: otherwise a
        // waiter can see zero, return and destroy the group before this call
        // has taken the mutex.
        std::lock_guard<std::mutex> const lock(m_impl->mutex);
        if (m_impl->remaining.fetch_sub(1, std::memory_order_acq_rel) != 1)
            return;
        sem = m_impl->signalSemaphore;
        value = m_impl->signalValue;
        m_impl->cv.notify_all();
    }
    // Last statement and outside the lock: a waiter may destroy the group as
    // soon as it observes the signal.
    if (sem)
        sem->signal(value);
}

void JobGroup::wait() {
    interfaces::TimelineSemaphore* sem = nullptr;
    interfaces::TimelineSemaphore::Value value = 0;
    {
        std::unique_lock<std::mutex> lock(m_impl->mutex);
        m_impl->cv.wait(lock, [this] { return m_impl->remaining.load() == 0; });
        sem = m_impl->signalSemaphore;
        value = m_impl->signalValue;
    }
    // done() signals after it releases the lock, so also wait for that signal:
    // a caller may destroy the semaphore once wait() returns.
    if (sem)
        sem->wait(value);
}

bool JobGroup::isReady() const {
    // Read under the lock done() decrements under: a caller that sees zero may destroy the
    // group, which must not overlap done()'s last access to it.
    std::lock_guard<std::mutex> const lock(m_impl->mutex);
    return m_impl->remaining.load(std::memory_order_acquire) == 0;
}

void JobGroup::signalOnComplete(interfaces::TimelineSemaphore* sem,
                                interfaces::TimelineSemaphore::Value value) {
    bool complete = false;
    {
        std::lock_guard<std::mutex> const lock(m_impl->mutex);
        m_impl->signalSemaphore = sem;
        m_impl->signalValue = value;
        complete = m_impl->remaining.load(std::memory_order_acquire) == 0;
    }
    // Outside the lock, as in done(): the signal may let a waiter destroy the group.
    if (complete)
        sem->signal(value);
}

} // namespace whiteout::utils
