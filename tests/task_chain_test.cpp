// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// The worker pool's scheduling and the stages laid out on it.

#include <algorithm>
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
#include "whiteout/utils/simple_thread_pool.h"
#include "whiteout/utils/task_chain.h"
#include "whiteout/utils/timeline_semaphore.h"

using namespace whiteout;
using utils::JobGroup;
using utils::SimpleThreadPool;
using utils::TaskChain;

namespace {

/// Closed until opened; every wait gives up after ten seconds, so a scheduling fault fails a
/// test and does not hang it.
class Gate {
public:
    void open() {
        std::lock_guard<std::mutex> const lock(m_mutex);
        m_open = true;
        m_cv.notify_all();
    }
    bool wait() {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_cv.wait_for(lock, std::chrono::seconds(10), [this] { return m_open; });
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_open = false;
};

/// A semaphore that cannot hand over a waiting task, like one from outside the library.
class PlainSemaphore final : public interfaces::TimelineSemaphore {
public:
    Value value() const noexcept override {
        ++m_looks;
        return m_inner.value();
    }
    void signal(Value v) noexcept override {
        m_inner.signal(v);
    }
    void wait(Value v) override {
        m_inner.wait(v);
    }
    Value next() noexcept override {
        return m_inner.next();
    }
    mutable std::atomic<int> m_looks{0};

private:
    utils::TimelineSemaphore m_inner;
};

/// A pool that knows nothing of semaphores.
class PlainPool final : public interfaces::WorkerPool {
public:
    void submit(const interfaces::WorkerTask& task) override {
        REQUIRE(task.waitSemaphore == nullptr);
        m_pool.submit(task);
    }
    void waitIdle() override {
        m_pool.waitIdle();
    }
    size_t threadCount() const noexcept override {
        return m_pool.threadCount();
    }

private:
    SimpleThreadPool m_pool{4};
};

} // namespace

TEST_CASE("notifyAt runs what is due, in order, once", "[timeline]") {
    utils::TimelineSemaphore sem;
    std::vector<int> ran;
    sem.notifyAt(2, [&] { ran.push_back(2); });
    sem.notifyAt(1, [&] { ran.push_back(1); });
    sem.notifyAt(2, [&] { ran.push_back(22); });
    sem.notifyAt(5, [&] { ran.push_back(5); });
    CHECK(ran.empty());
    sem.signal(1);
    CHECK(ran == std::vector<int>{1});
    sem.signal(3);
    CHECK(ran == std::vector<int>{1, 2, 22});
    sem.signal(3);
    sem.signal(2);
    CHECK(ran.size() == 3);
    sem.notifyAt(3, [&] { ran.push_back(3); }); // already reached
    CHECK(ran.back() == 3);
}

TEST_CASE("a waiting task takes no worker", "[pool]") {
    SimpleThreadPool pool(1);
    auto sem = pool.createTimelineSemaphore();
    std::atomic<bool> second{false};
    pool.submit({[&] { second = true; }, sem.get(), 1});
    Gate first;
    pool.submit({[&] { first.open(); }}); // on the only worker, though queued later
    REQUIRE(first.wait());
    CHECK_FALSE(second);
    sem->signal(1);
    pool.waitIdle();
    CHECK(second);
}

TEST_CASE("a semaphore that cannot notify is looked at again", "[pool]") {
    PlainSemaphore sem;
    SimpleThreadPool pool(2);
    std::atomic<bool> ran{false};
    pool.submit({[&] { ran = true; }, &sem, 1});
    pool.submit({[] {}});
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK_FALSE(ran);
    sem.signal(1);
    pool.waitIdle();
    CHECK(ran);
    CHECK(sem.m_looks > 1);
}

TEST_CASE("tasks that split their work and wait for it finish", "[pool]") {
    // More of them than workers: queued, the pieces would wait for a free worker forever.
    std::atomic<int> pieces{0};
    std::atomic<int> elsewhere{0};
    Gate done;
    std::thread run([&] {
        SimpleThreadPool pool(4);
        JobGroup outer;
        outer.add(40);
        for (int i = 0; i < 40; ++i)
            pool.submit({[&] {
                const auto here = std::this_thread::get_id();
                JobGroup inner;
                inner.add(4);
                for (int k = 0; k < 4; ++k)
                    pool.submit({[&] {
                        ++pieces;
                        elsewhere += std::this_thread::get_id() != here;
                        inner.done();
                    }});
                inner.wait();
                outer.done();
            }});
        outer.wait();
        pool.waitIdle();
        done.open();
    });
    const bool finished = done.wait();
    if (!finished)
        run.detach(); // the test has failed; do not wait for a hung pool as well
    REQUIRE(finished);
    run.join();
    CHECK(pieces == 160);
    CHECK(elsewhere == 0);
}

TEST_CASE("background tasks leave half of the workers free", "[pool]") {
    SimpleThreadPool pool(4);
    Gate release;
    std::atomic<int> running{0};
    std::atomic<int> most{0};
    for (int i = 0; i < 12; ++i) {
        interfaces::WorkerTask task;
        task.background = true;
        task.fn = [&] {
            const int now = ++running;
            for (int seen = most; seen < now && !most.compare_exchange_weak(seen, now);) {
            }
            release.wait();
            --running;
        };
        pool.submit(task);
    }
    // Two at once can only be there if both free workers took one.
    Gate both;
    std::atomic<int> in{0};
    for (int i = 0; i < 2; ++i)
        pool.submit({[&] {
            if (++in == 2)
                both.open();
            both.wait();
        }});
    CHECK(both.wait());
    release.open();
    pool.waitIdle();
    CHECK(most <= 2);

    // With one worker there is no other half: it still runs them.
    SimpleThreadPool one(1);
    std::atomic<bool> ran{false};
    interfaces::WorkerTask task;
    task.background = true;
    task.fn = [&] { ran = true; };
    one.submit(task);
    one.waitIdle();
    CHECK(ran);
}

TEST_CASE("a pool finishes parked tasks before it goes", "[pool]") {
    utils::TimelineSemaphore sem;
    std::atomic<int> ran{0};
    std::thread signaller;
    {
        SimpleThreadPool pool(2);
        for (int i = 0; i < 8; ++i)
            pool.submit({[&] { ++ran; }, &sem, 1});
        signaller = std::thread([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            sem.signal(1);
        });
    }
    CHECK(ran == 8);
    signaller.join();
}

TEST_CASE("a chain's stages run in order, with sizes known only then", "[chain]") {
    PlainPool plain;
    SimpleThreadPool pool(4);
    for (interfaces::WorkerPool* use : {static_cast<interfaces::WorkerPool*>(nullptr),
                                        static_cast<interfaces::WorkerPool*>(&pool),
                                        static_cast<interfaces::WorkerPool*>(&plain)}) {
        std::vector<int> items;
        std::atomic<int> asked{0};
        TaskChain chain(use);
        chain.then([&] { items.assign(1000, 1); });
        chain.thenEach(
            [&] {
                ++asked;
                return items.size();
            },
            [&](size_t i) { items[i] += static_cast<int>(i); });
        chain.thenRanges(1000, 64, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i)
                items[i] *= 2;
        });
        chain.thenEach(size_t{0}, [&](size_t) { items.clear(); });
        chain.thenRanges(10, 64,
                         [&](size_t begin, size_t end) { items.push_back(int(end - begin)); });
        chain.wait();
        CHECK(chain.done());
        CHECK(asked == 1);
        CHECK(chain.deferred() == (use == &pool));
        REQUIRE(items.size() == 1001);
        for (int i = 0; i < 1000; ++i)
            REQUIRE(items[size_t(i)] == (1 + i) * 2);
        CHECK(items.back() == 10);
    }
}

TEST_CASE("a chain waits for another's timeline", "[chain]") {
    SimpleThreadPool pool(4);
    auto gate = pool.createTimelineSemaphore();
    std::atomic<int> step{0};
    TaskChain chain(&pool);
    chain.then([&] { step = 1; });
    chain.after(*gate, 3);
    chain.then([&] { step = 2; });
    gate->signal(2);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(step < 2);
    CHECK_FALSE(chain.done());
    gate->signal(3);
    chain.wait();
    CHECK(step == 2);
}

TEST_CASE("a chain may go before its stages", "[chain]") {
    SimpleThreadPool pool(4);
    auto sum = std::make_shared<std::atomic<int>>(0);
    for (int i = 0; i < 200; ++i) {
        TaskChain chain(&pool);
        chain.then([sum] { ++*sum; });
        chain.thenEach(size_t{8}, [sum](size_t) { ++*sum; });
    }
    pool.waitIdle();
    CHECK(*sum == 200 * 9);
}

TEST_CASE("a chain continues a timeline it was given", "[chain]") {
    SimpleThreadPool pool(4);
    auto sem = pool.createTimelineSemaphore();
    const auto start = sem->next();
    std::atomic<bool> ran{false};
    TaskChain chain(&pool, sem.get(), start);
    chain.then([&] { ran = true; });
    CHECK(chain.lastValue() > start);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK_FALSE(ran);
    sem->signal(start);
    sem->wait(chain.lastValue());
    CHECK(ran);
}

TEST_CASE("a chain laid out by a task is complete when it is", "[chain]") {
    SimpleThreadPool pool(2);
    std::atomic<int> sum{0};
    TaskChain outer(&pool);
    outer.thenEach(size_t{16}, [&](size_t) {
        TaskChain inner(&pool);
        inner.then([&] { ++sum; });
        inner.thenEach(size_t{10}, [&](size_t) { ++sum; });
        inner.wait();
        utils::parallelFor(&pool, 10, [&](size_t) { ++sum; });
    });
    outer.wait();
    CHECK(sum == 16 * 21);
}

TEST_CASE("parallelFor visits every item once", "[chain]") {
    SimpleThreadPool pool(4);
    for (interfaces::WorkerPool* use : {static_cast<interfaces::WorkerPool*>(nullptr),
                                        static_cast<interfaces::WorkerPool*>(&pool)})
        for (size_t count : {size_t{0}, size_t{1}, size_t{2}, size_t{1000}}) {
            std::vector<int> each(count, 0);
            std::vector<int> range(count, 0);
            utils::parallelFor(use, count, [&](size_t i) { ++each[i]; });
            utils::parallelForRanges(use, count, 100, [&](size_t begin, size_t end) {
                for (size_t i = begin; i < end; ++i)
                    ++range[i];
            });
            CHECK(std::count(each.begin(), each.end(), 1) == std::ptrdiff_t(count));
            CHECK(std::count(range.begin(), range.end(), 1) == std::ptrdiff_t(count));
        }
}

TEST_CASE("parallelFor finishes when every worker is busy", "[chain]") {
    SimpleThreadPool pool(2);
    Gate release;
    for (int i = 0; i < 2; ++i)
        pool.submit({[&] { release.wait(); }});
    std::atomic<int> sum{0};
    utils::parallelFor(&pool, 50, [&](size_t) { ++sum; });
    CHECK(sum == 50);
    release.open();
}

TEST_CASE("many chains at once keep their order", "[chain]") {
    long outOfOrder = 0;
    for (size_t round = 0; round < 20; ++round) {
        SimpleThreadPool pool(8);
        auto gate = pool.createTimelineSemaphore();
        std::atomic<long> bad{0};
        std::vector<std::vector<int>> values(40);
        std::vector<TaskChain> chains;
        for (size_t c = 0; c < values.size(); ++c) {
            auto& mine = values[c];
            TaskChain& chain = chains.emplace_back(&pool, c % 2 == 1);
            if (c % 5 == 0)
                chain.after(*gate, 1);
            for (int s = 0; s < 6; ++s) {
                chain.then([&mine, &bad, c, s, round] {
                    for (int x : mine)
                        bad += x != s;
                    mine.assign(1 + (c * 7 + size_t(s) * 13 + round) % 50, s);
                });
                chain.thenEach([&mine] { return mine.size(); },
                               [&mine, &bad, s](size_t i) { bad += mine[i]++ != s; });
            }
        }
        gate->signal(1); // from outside the pool
        for (auto& chain : chains)
            chain.wait();
        for (auto& v : values)
            bad += std::count_if(v.begin(), v.end(), [](int x) { return x != 6; });
        outOfOrder += bad;
    }
    CHECK(outOfOrder == 0);
}
