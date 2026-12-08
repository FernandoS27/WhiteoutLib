// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "whiteout/interfaces.h"
#include "whiteout/utils/job_group.h"

using whiteout::utils::JobGroup;

namespace {

// Records signals and optionally drops the last reference to a group from
// inside signal(), the way a waiter that observes the signal would.
class TestSemaphore final : public whiteout::interfaces::TimelineSemaphore {
public:
    Value value() const noexcept override {
        return m_value.load();
    }
    void signal(Value v) noexcept override {
        m_signalCount.fetch_add(1);
        m_lastValue.store(v);
        if (m_victim)
            m_victim.reset();
        m_value.store(v);
    }
    void wait(Value) override {}
    Value next() noexcept override {
        return ++m_next;
    }

    std::shared_ptr<JobGroup> m_victim;
    std::atomic<int> m_signalCount{0};
    std::atomic<Value> m_lastValue{0};

private:
    std::atomic<Value> m_value{0};
    Value m_next = 0;
};

// Holds every signal() until release() is called, so a test can observe
// what happens between a group reaching zero and its semaphore being signalled.
class GatedSemaphore final : public whiteout::interfaces::TimelineSemaphore {
public:
    Value value() const noexcept override {
        std::lock_guard<std::mutex> const lock(m_mutex);
        return m_value;
    }
    void signal(Value v) noexcept override {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_cv.wait(lock, [this] { return m_released; });
        if (v > m_value)
            m_value = v;
        m_cv.notify_all();
    }
    void wait(Value v) override {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_cv.wait(lock, [this, v] { return m_value >= v; });
    }
    Value next() noexcept override {
        std::lock_guard<std::mutex> const lock(m_mutex);
        return ++m_next;
    }
    void release() {
        std::lock_guard<std::mutex> const lock(m_mutex);
        m_released = true;
        m_cv.notify_all();
    }

private:
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_released = false;
    Value m_value = 0;
    Value m_next = 0;
};

} // namespace

TEST_CASE("JobGroup done() does not touch the group after signalling", "[job_group]") {
    TestSemaphore sem;
    sem.m_victim = std::make_shared<JobGroup>();
    JobGroup* raw = sem.m_victim.get();
    raw->add(1);
    raw->signalOnComplete(&sem, 1);
    raw->done(); // signal() frees the group; done() must not use it afterwards.
    CHECK(sem.m_signalCount.load() == 1);
    CHECK(sem.m_lastValue.load() == 1);
    CHECK_FALSE(sem.m_victim);
}

TEST_CASE("JobGroup signalOnComplete signals immediately when already complete", "[job_group]") {
    TestSemaphore sem;
    JobGroup group;
    group.signalOnComplete(&sem, 7);
    CHECK(sem.m_signalCount.load() == 1);
    CHECK(sem.m_lastValue.load() == 7);
}

TEST_CASE("JobGroup signalOnComplete does not touch a complete group after signalling",
          "[job_group]") {
    TestSemaphore sem;
    sem.m_victim = std::make_shared<JobGroup>();
    JobGroup* raw = sem.m_victim.get();
    raw->signalOnComplete(&sem, 3); // signal() frees the group before this call returns.
    CHECK(sem.m_signalCount.load() == 1);
    CHECK(sem.m_lastValue.load() == 3);
    CHECK_FALSE(sem.m_victim);
}

TEST_CASE("JobGroup wait() returns after done() from several threads", "[job_group]") {
    constexpr size_t kThreads = 8;
    JobGroup group;
    group.add(kThreads);
    std::vector<std::thread> threads;
    for (size_t i = 0; i < kThreads; ++i)
        threads.emplace_back([&group] { group.done(); });
    group.wait();
    CHECK(group.isReady());
    for (auto& t : threads)
        t.join();
}

TEST_CASE("JobGroup stress: semaphore signal destroys the group", "[job_group]") {
    constexpr size_t kGroups = 64;
    constexpr size_t kTasks = 4;
    std::vector<std::unique_ptr<TestSemaphore>> sems;
    std::vector<std::thread> threads;
    for (size_t g = 0; g < kGroups; ++g) {
        auto sem = std::make_unique<TestSemaphore>();
        sem->m_victim = std::make_shared<JobGroup>();
        JobGroup* raw = sem->m_victim.get();
        raw->add(kTasks);
        raw->signalOnComplete(sem.get(), 1);
        for (size_t t = 0; t < kTasks; ++t)
            threads.emplace_back([raw] { raw->done(); });
        sems.push_back(std::move(sem));
    }
    for (auto& t : threads)
        t.join();
    for (auto& s : sems) {
        CHECK(s->m_signalCount.load() == 1);
        CHECK_FALSE(s->m_victim);
    }
}

TEST_CASE("JobGroup wait() returns only after the registered semaphore is signalled",
          "[job_group]") {
    GatedSemaphore sem;
    JobGroup group;
    group.add(1);
    group.signalOnComplete(&sem, 1);
    std::thread worker([&group] { group.done(); }); // blocks inside signal() until release()
    std::thread releaser([&sem] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        sem.release();
    });
    group.wait();
    CHECK(sem.value() == 1); // the caller may now destroy sem and group
    worker.join();
    releaser.join();
}

TEST_CASE("JobGroup isReady() true lets the caller destroy the group", "[job_group]") {
    // Before isReady() took the lock, done() could still be inside its lock section when a
    // poller saw zero and destroyed the group (caught by AddressSanitizer most runs).
    for (int it = 0; it < 20000; ++it) {
        auto group = std::make_unique<JobGroup>();
        group->add(1);
        std::thread worker([raw = group.get()] { raw->done(); });
        while (!group->isReady()) {
        }
        group.reset();
        worker.join();
    }
    SUCCEED();
}
