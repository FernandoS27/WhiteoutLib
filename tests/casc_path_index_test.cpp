// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_path_index_test: how a root keeps its paths and finds an entry by one.

#include "../src/whiteout/storages/casc/roots/common/path_index.h"
#include "../src/whiteout/storages/casc/storage/container_slice.h"

#include <whiteout/utils/simple_thread_pool.h>

#include <catch2/catch_test_macros.hpp>

#include <random>
#include <string>
#include <unordered_map>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

namespace {

EntryTable tableOf(const std::vector<std::string>& paths) {
    EntryTable table;
    PathWriter writer(table.text);
    for (size_t i = 0; i < paths.size(); ++i) {
        RootEntry& e = table.entries.emplace_back();
        e.fileDataId = static_cast<u32>(i);
        e.path = writer.add(paths[i]);
    }
    return table;
}

/// Made-up paths that repeat, in mixed case and with both separators.
std::vector<std::string> randomPaths(size_t count, u32 seed) {
    std::mt19937 rng(seed);
    std::vector<std::string> out;
    for (size_t i = 0; i < count; ++i) {
        std::string path = rng() % 5 == 0 ? "War3.w3mod:" : "";
        for (u32 d = rng() % 4; d > 0; --d)
            path += "Folder" + std::to_string(rng() % 20) + (rng() % 2 ? "/" : "\\");
        path += "File" + std::to_string(rng() % (count / 4)) + ".blp";
        for (char& c : path)
            if (rng() % 7 == 0)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        out.push_back(rng() % 50 == 0 ? std::string() : path);
    }
    return out;
}

} // namespace

TEST_CASE("Entry paths read back as they were written", "[casc][path_index]") {
    std::vector<std::string> const paths = {
        "a.txt", "Base\\Actor\\One.acr", "Base\\Actor\\Two.acr", "Base/Actor/Two.acr",
        "war3.w3mod:units/human/x.mdx", "war3.w3mod:", "folder\\", "", "\\", "Base\\Actor\\One.acr",
        std::string(5000, 'x') + "/" + std::string(3000, 'y')};
    EntryTable table = tableOf(paths);

    auto const holds = [&](const EntryTable& t) {
        std::string whole = "left over";
        for (size_t i = 0; i < paths.size(); ++i) {
            INFO(paths[i].substr(0, 60));
            CHECK(t.entries[i].path.str() == paths[i]);
            CHECK(t.entries[i].path.into(whole) == paths[i]);
            CHECK(t.entries[i].path == std::string_view(paths[i]));
            CHECK(t.entries[i].path.empty() == paths[i].empty());
        }
    };
    holds(table);
    CHECK_FALSE(table.entries[1].path == std::string_view(paths[2]));
    CHECK_FALSE(table.entries[1].path == std::string_view("Base\\Actor\\One"));
    CHECK_FALSE(table.entries[0].path == std::string_view(""));
    // One folder, one text.
    CHECK(table.entries[1].path.folder().data() == table.entries[2].path.folder().data());

    EntryTable moved = std::move(table);
    holds(moved);
    TextPool all;
    all.add("something of its own");
    size_t const both = all.size() + moved.text.size();
    all.absorb(std::move(moved.text));
    CHECK(all.size() == both);
    holds(moved);
    CHECK(TextPool::at(all.add("after")) == "after");
    holds(moved);
}

TEST_CASE("The path index finds what a plain search does", "[casc][path_index]") {
    utils::SimpleThreadPool pool(4);
    // Past ten thousand entries the hashing goes over the pool.
    for (size_t const count : {size_t(0), size_t(300), size_t(24000)}) {
        auto const paths = randomPaths(count, static_cast<u32>(count) + 7);
        EntryTable const table = tableOf(paths);
        std::unordered_map<std::string, std::vector<const RootEntry*>> plain;
        for (size_t i = 0; i < paths.size(); ++i)
            if (!paths[i].empty())
                plain[storages::common::normalizeCascPath(paths[i])].push_back(&table.entries[i]);

        for (bool const pooled : {false, true}) {
            for (auto const ties : {PathIndex::Ties::FirstListed, PathIndex::Ties::LastListed}) {
                INFO(count << " entries, pooled " << pooled);
                PathIndex index;
                CHECK_FALSE(index.built());
                CHECK_FALSE(index.contains(table.entries, "a.txt"));
                index.build(table.entries, pooled ? &pool : nullptr, ties);
                CHECK(index.built());
                size_t different = 0;
                for (auto const& [path, expected] : plain) {
                    auto found = index.findAll(table.entries, path);
                    if (ties == PathIndex::Ties::LastListed)
                        std::reverse(found.begin(), found.end());
                    different += found != expected || !index.contains(table.entries, path);
                }
                CHECK(different == 0);
                CHECK(index.findAll(table.entries, "no\\such.file").empty());
                CHECK_FALSE(index.contains(table.entries, "no\\such.file"));
                CHECK(index.findAll(table.entries, "").empty());
            }
        }
    }
}

TEST_CASE("A slice is cut out of its container", "[casc][path_index]") {
    std::vector<u8> const container = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    RootEntry e;
    e.containerOffset = 3;
    e.containerSize = 4;
    CHECK(sliceContainer(container, e) == std::vector<u8>{3, 4, 5, 6});
    e.containerOffset = 6;
    CHECK(sliceContainer(container, e) == std::vector<u8>{6, 7, 8, 9});
    e.containerSize = 5;
    CHECK_FALSE(sliceContainer(container, e).has_value());
    e.containerOffset = 0xFFFFFFFF;
    e.containerSize = 0xFFFFFFFF;
    CHECK_FALSE(sliceContainer(container, e).has_value());

    e.containerOffset = 8;
    e.containerSize = 2;
    e.snoFormat = 0x11223344;
    auto const withHeader = sliceContainer(container, e);
    REQUIRE(withHeader.has_value());
    CHECK(*withHeader == std::vector<u8>{0xEF, 0xBE, 0xAD, 0xDE, 0x44, 0x33, 0x22, 0x11, 0, 0, 0, 0,
                                         0, 0, 0, 0, 8, 9});
    e.containerSize = 0;
    CHECK(sliceContainer(container, e)->size() == 16);
}
