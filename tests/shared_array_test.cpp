// The array whose copies share their elements until one is written.

#include <atomic>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <whiteout/utils/shared_array.h>

using whiteout::utils::ArrayWriter;
using whiteout::utils::SharedArray;

namespace {
using Values = std::vector<int>;
}

TEST_CASE("shared array: copies share until one is written", "[shared_array]") {
    SharedArray<int> a{1, 2, 3};
    SharedArray<int> b = a;
    CHECK(a.shares(b));
    CHECK(a.identity() == b.identity());

    a.write()[1] = 20;
    CHECK_FALSE(a.shares(b));
    CHECK(a.vector() == Values{1, 20, 3});
    CHECK(b.vector() == Values{1, 2, 3});

    // Alone again, it writes in place.
    const void* mine = a.identity();
    a.write()->push_back(4);
    a.set(0, 10);
    CHECK(a.identity() == mine);
    CHECK(a.vector() == Values{10, 20, 3, 4});

    SharedArray<int> c = a;
    c.set(0, 7);
    CHECK(a[0] == 10);
    CHECK(c[0] == 7);
}

TEST_CASE("shared array: a copy taken while it is written is a real copy", "[shared_array]") {
    SharedArray<int> a{1, 2, 3};
    SharedArray<int> before = a;
    auto out = a.write();
    out[0] = 5;
    SharedArray<int> during = a;
    out[1] = 6;
    CHECK(before.vector() == Values{1, 2, 3});
    CHECK(during.vector() == Values{5, 2, 3});
    CHECK(a.vector() == Values{5, 6, 3});

    // A second writer inside the first is the same elements.
    a.write()[2] = 7;
    CHECK(out[2] == 7);
    out = {};
    SharedArray<int> after = a;
    CHECK(after.shares(a));
}

TEST_CASE("shared array: a writer outlives what it writes", "[shared_array]") {
    SharedArray<int> a{1, 2, 3};
    auto out = a.write();
    a = SharedArray<int>{9};
    out[0] = 4;
    CHECK(out.size() == 3);
    CHECK(a.vector() == Values{9});

    SharedArray<int> b{1, 2};
    auto moving = b.write();
    SharedArray<int> c = std::move(b);
    moving[0] = 8;
    CHECK(c.vector() == Values{8, 2});
    CHECK(b.empty());
}

TEST_CASE("shared array: a view of the old elements lasts as long as the writer", "[shared_array]") {
    SharedArray<int> a{1, 2, 3};
    SharedArray<int> other = a;
    const std::span<const int> old = a;
    auto out = a.write();
    other.clear();
    for (std::size_t i = 0; i < old.size(); ++i) {
        out[i] = old[i] * 2;
    }
    CHECK(a.vector() == Values{2, 4, 6});
}

TEST_CASE("shared array: empty ones", "[shared_array]") {
    SharedArray<int> a;
    SharedArray<int> b{Values{}};
    CHECK(a.empty());
    CHECK(a.shares(b));
    CHECK(a == b);
    CHECK(a.identity() == nullptr);
    CHECK(a.vector().empty());
    CHECK(a.begin() == a.end());
    a.write()->assign(2, 5);
    CHECK(a.vector() == Values{5, 5});
    CHECK_FALSE(a == b);
    a.clear();
    CHECK(a == b);
    CHECK(SharedArray<int>{1, 2} == SharedArray<int>{1, 2});
    ArrayWriter<int> none;
    CHECK(none.empty());
}

TEST_CASE("shared array: readers on other threads let go while the owner writes", "[shared_array]") {
    SharedArray<int> a{std::vector<int>(4096, 0)};
    std::atomic<int> wrong{0};
    for (int round = 1; round <= 400; ++round) {
        std::vector<std::thread> readers;
        for (int t = 0; t < 3; ++t) {
            readers.emplace_back([copy = a, round, &wrong]() mutable {
                for (const int v : copy) {
                    wrong += v != round - 1;
                }
                copy.clear();
            });
        }
        for (int& v : a.write()) {
            v = round;
        }
        for (std::thread& t : readers) {
            t.join();
        }
    }
    CHECK(wrong == 0);
}
