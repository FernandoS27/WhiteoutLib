// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file test_data.h
/// @brief Where the tests' optional game data is.

#pragma once

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>

namespace whiteout::test {

/// The path the environment variable @p name holds, or null when it is unset or empty. A path that
/// does not exist fails the running test: skipping it, or reading other data, would hide a typo.
inline const char* pathFromEnv(const char* name) {
    const char* path = std::getenv(name);
    if (path == nullptr || *path == '\0') {
        return nullptr;
    }
    if (!std::filesystem::exists(path)) {
        FAIL(name << " names a path that does not exist: " << path);
    }
    return path;
}

} // namespace whiteout::test
