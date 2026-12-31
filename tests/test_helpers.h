// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// Shared test utilities for WhiteoutLib tests (Catch2-based).

#pragma once

#include <whiteout/common_types.h>

#include <cstring>
#include <filesystem>
#include <random>
#include <span>
#include <string>
#include <system_error>

namespace whiteout::test {

/// Read a typed value from a byte buffer at the given offset.
template <typename T>
inline T readAt(const u8* data, size_t offset) {
    T val;
    std::memcpy(&val, data + offset, sizeof(T));
    return val;
}

/// Compare two byte spans for equality.
inline bool spanEqual(std::span<const u8> a, std::span<const u8> b) {
    if (a.size() != b.size())
        return false;
    return std::memcmp(a.data(), b.data(), a.size()) == 0;
}

/// Search common candidate paths for a corpus directory.
inline std::string findCorpusBase(const char* subdir = "Corpus") {
    namespace fs = std::filesystem;
    for (const std::string& candidate :
         {std::string(subdir), std::string("../") + subdir, std::string("../../") + subdir,
          std::string("C:/Projects/WhiteoutLib/") + subdir}) {
        if (fs::exists(candidate))
            return candidate;
    }
    return {};
}

/// This process's own directory for what tests write, under the system temp directory rather
/// than the working directory, which is the source tree under CTest. Removed on normal exit.
/// Its name is random because CTest runs every test case as a process of its own, in parallel.
inline const std::filesystem::path& tempRoot() {
    struct Root {
        std::filesystem::path path;
        Root() {
            std::random_device random;
            path = std::filesystem::temp_directory_path() /
                   ("whiteout_test_" + std::to_string(random()) + "_" + std::to_string(random()));
            std::filesystem::create_directories(path);
        }
        ~Root() {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    };
    static const Root root;
    return root.path;
}

/// The path of @p name in tempRoot().
inline std::string tempPath(const std::string& name) {
    return (tempRoot() / name).string();
}

} // namespace whiteout::test
