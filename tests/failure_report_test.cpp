// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// A failed parse and a failed write are reported, not just logged: the model
// parsers say whether the last parse produced a model, and the writers say
// whether the file was written. Bindings raise from these.

#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/m3/parser.h>
#include <whiteout/models/m3/structures.h>
#include <whiteout/models/m3/writer.h>
#include <whiteout/models/mdx/parser.h>
#include <whiteout/models/mdx/structures.h>
#include <whiteout/models/mdx/writer.h>

#include <array>
#include <filesystem>
#include <span>
#include <string>

using namespace whiteout;

namespace {

constexpr std::array<u8, 16> kGarbage = {'n', 'o', 't', ' ', 'a', ' ', 'm', 'o',
                                         'd', 'e', 'l', ' ', 'f', 'i', 'l', 'e'};

// A directory that does not exist, so opening a file in it fails everywhere.
const std::string kNoDir = "whiteout-no-such-directory-0123456789/out";

} // namespace

TEST_CASE("an MDX parse of something that is not MDX fails", "[failure]") {
    mdx::Parser parser;
    parser.parse(std::span<const u8>(kGarbage), mdx::MDLXFormat::MDX);
    CHECK(parser.lastParseFailed());
    CHECK(parser.hasIssues());

    parser.parse(kNoDir + ".mdx");
    CHECK(parser.lastParseFailed());
}

TEST_CASE("an MDX parse with only warnings does not fail", "[failure]") {
    const std::vector<u8> bytes = mdx::Writer().write(mdx::Model{});
    mdx::Parser parser;
    parser.parse(std::span<const u8>(bytes), mdx::MDLXFormat::MDX);
    CHECK_FALSE(parser.lastParseFailed());
}

TEST_CASE("an M3 parse of something that is not M3 fails", "[failure]") {
    m3::Parser parser;
    parser.parse(std::span<const u8>(kGarbage));
    CHECK(parser.lastParseFailed());
    CHECK(parser.hasIssues());

    parser.parse(kNoDir + ".m3");
    CHECK(parser.lastParseFailed());
}

TEST_CASE("an M3 parse of a written model does not fail", "[failure]") {
    const std::vector<u8> bytes = m3::Writer().write(m3::Model{});
    m3::Parser parser;
    parser.parse(std::span<const u8>(bytes));
    CHECK_FALSE(parser.lastParseFailed());
}

TEST_CASE("a write to a path that cannot be opened returns false", "[failure]") {
    CHECK_FALSE(mdx::Writer().write(kNoDir + ".mdx", mdx::Model{}));
    CHECK_FALSE(mdx::Writer().write(kNoDir + ".mdl", mdx::Model{}));
    CHECK_FALSE(m3::Writer().write(kNoDir + ".m3", m3::Model{}));
}

TEST_CASE("a write to a path that can be opened returns true", "[failure]") {
    const std::string dir = std::filesystem::temp_directory_path().string() + "/";
    for (const char* name : {"whiteout-write-test.mdx", "whiteout-write-test.mdl"}) {
        CHECK(mdx::Writer().write(dir + name, mdx::Model{}));
        std::filesystem::remove(dir + name);
    }
    CHECK(m3::Writer().write(dir + "whiteout-write-test.m3", m3::Model{}));
    std::filesystem::remove(dir + "whiteout-write-test.m3");
}
