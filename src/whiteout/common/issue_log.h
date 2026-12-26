// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <string>
#include <utility>
#include <vector>

#include <whiteout/common_types.h>

namespace whiteout {
namespace common {

/// What one parse has to say about its file. A damaged file says the same thing
/// a million times over, so past `kListed` lines they are counted.
class IssueLog {
public:
    static constexpr std::size_t kListed = 200;

    void add(std::string issue) {
        if (lines_.size() < kListed) {
            lines_.push_back(std::move(issue));
        } else {
            ++unlisted_;
        }
    }

    /// Ends the parse: says how many lines were not listed.
    void close() {
        if (unlisted_ != 0) {
            lines_.push_back("and " + std::to_string(unlisted_) + " more");
            unlisted_ = 0;
        }
    }

    void clear() {
        lines_.clear();
        unlisted_ = 0;
    }

    const std::vector<std::string>& lines() const {
        return lines_;
    }

private:
    std::vector<std::string> lines_;
    u64 unlisted_ = 0;
};

} // namespace common
} // namespace whiteout
