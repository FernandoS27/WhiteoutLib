// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file path_index.h
/// @brief A root's entries by path, in any case and with either separator.
///
/// Internal header — not part of the public include path.
#pragma once

#include "../../../common/string_utils.h"
#include "../../tables/flat_hash_map.h"
#include "../root.h"

#include <whiteout/interfaces.h>
#include <whiteout/utils/job_group.h>

#include <algorithm>
#include <bit>
#include <string>
#include <vector>

namespace whiteout::storages::casc {

/// The entries of one bucket are chained, and a path is told from another by its
/// text: the index is two numbers an entry, where a table that keeps the hashes
/// is six or more.
class PathIndex {
public:
    /// Which of the entries with one path is found first.
    enum class Ties : u8 { FirstListed, LastListed };

    /// Index @p entries, hashing over @p pool when there is one. Without one it
    /// is safe on a worker of that pool too.
    void build(const std::vector<RootEntry>& entries, interfaces::WorkerPool* pool,
               Ties ties = Ties::FirstListed) {
        size_t const n = entries.size();
        // Zero is an entry without a path: a path's hash never is.
        std::vector<u64> hashes(n, 0);
        auto const hashRange = [&](size_t begin, size_t end) {
            std::string whole;
            for (size_t i = begin; i < end; ++i) {
                if (!entries[i].path.empty())
                    hashes[i] = common::normalizedCascPathHash64(entries[i].path.into(whole));
            }
        };
        size_t const threads = pool ? std::max<size_t>(pool->threadCount(), 1) : 1;
        if (threads > 1 && n > 10000) {
            size_t const chunk = (n + threads - 1) / threads;
            size_t const chunks = (n + chunk - 1) / chunk;
            utils::JobGroup jobGroup;
            jobGroup.add(chunks);
            for (size_t c = 0; c < chunks; ++c) {
                interfaces::WorkerTask task;
                task.fn = [&, c]() {
                    hashRange(c * chunk, std::min((c + 1) * chunk, n));
                    jobGroup.done();
                };
                pool->submit(task);
            }
            jobGroup.wait();
        } else {
            hashRange(0, n);
        }

        m_first.assign(std::bit_ceil(std::max<size_t>(n, 1)), kNone);
        m_next.assign(n, kNone);
        auto const link = [&](size_t i) {
            if (hashes[i] == 0)
                return;
            u32& first = m_first[bucketOf(hashes[i])];
            m_next[i] = first;
            first = static_cast<u32>(i);
        };
        // A chain begins with what was linked last. Every hash is known, so the
        // miss for a bucket a few entries on can be taken now.
        constexpr size_t kAhead = 8;
        if (ties == Ties::FirstListed) {
            for (size_t i = n; i-- > 0;) {
                if (i >= kAhead)
                    prefetchAddress(&m_first[bucketOf(hashes[i - kAhead])]);
                link(i);
            }
        } else {
            for (size_t i = 0; i < n; ++i) {
                if (i + kAhead < n)
                    prefetchAddress(&m_first[bucketOf(hashes[i + kAhead])]);
                link(i);
            }
        }
    }

    /// Every entry whose path is @p normalized (normalizeCascPath's form).
    std::vector<const RootEntry*> findAll(const std::vector<RootEntry>& entries,
                                          const std::string& normalized) const {
        std::vector<const RootEntry*> results;
        each(entries, normalized, [&](const RootEntry& e) {
            results.push_back(&e);
            return true;
        });
        return results;
    }

    bool contains(const std::vector<RootEntry>& entries, const std::string& normalized) const {
        bool found = false;
        each(entries, normalized, [&](const RootEntry&) {
            found = true;
            return false;
        });
        return found;
    }

    bool built() const {
        return !m_first.empty();
    }

private:
    static constexpr u32 kNone = 0xFFFFFFFFu;

    size_t bucketOf(u64 hash) const {
        return static_cast<size_t>(hash) & (m_first.size() - 1);
    }

    template <typename Fn>
    void each(const std::vector<RootEntry>& entries, const std::string& normalized, Fn&& fn) const {
        if (m_first.empty())
            return;
        std::string whole;
        for (u32 i = m_first[bucketOf(common::cascPathHash64(normalized))]; i != kNone;
             i = m_next[i]) {
            if (common::normalizedCascPathEquals(entries[i].path.into(whole), normalized) &&
                !fn(entries[i]))
                return;
        }
    }

    std::vector<u32> m_first; ///< Per bucket, a power of two of them.
    std::vector<u32> m_next;  ///< Per entry.
};

} // namespace whiteout::storages::casc
