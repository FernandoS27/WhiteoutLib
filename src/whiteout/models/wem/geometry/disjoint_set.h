// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <cstddef>
#include <numeric>
#include <vector>

#include <whiteout/common_types.h>

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// Union-find over dense ids, with path halving. It picks no root by a rule of
/// its own, because callers read the root: `unite` keeps the smaller one and
/// `attach` the one its caller names.
class DisjointSet {
public:
    DisjointSet() = default;
    explicit DisjointSet(std::size_t count) : parent_(count) {
        std::iota(parent_.begin(), parent_.end(), 0u);
    }

    /// A new set of one; returns its id.
    u32 add() {
        parent_.push_back(static_cast<u32>(parent_.size()));
        return parent_.back();
    }

    u32 size() const {
        return static_cast<u32>(parent_.size());
    }

    u32 find(u32 x) {
        while (parent_[x] != x) {
            parent_[x] = parent_[parent_[x]];
            x = parent_[x];
        }
        return x;
    }

    /// Joins @p a's and @p b's sets under the smaller root. False when they
    /// were one already.
    bool unite(u32 a, u32 b) {
        a = find(a);
        b = find(b);
        if (a == b) {
            return false;
        }
        if (a < b) {
            parent_[b] = a;
        } else {
            parent_[a] = b;
        }
        return true;
    }

    /// Joins @p other's set to @p keep's, whose root stays the root. False when
    /// they were one already.
    bool attach(u32 keep, u32 other) {
        keep = find(keep);
        other = find(other);
        if (keep == other) {
            return false;
        }
        parent_[other] = keep;
        return true;
    }

private:
    std::vector<u32> parent_;
};

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
