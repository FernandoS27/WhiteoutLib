// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// ESpec grammar and BLTE layout:
// https://github.com/sc2-arcade-watcher/sc2-file-format-docs/blob/c030f307ca4c150f56909f2a7dd5de9da1b9718b/blte.md

#include "../../common/deflate.h"
#include "../common/byte_order.h"
#include "../common/md5.h"
#include "blte_espec.h"
#include "codec/blte.h"

#include <whiteout/utils/job_group.h>

#include <algorithm>

namespace whiteout::storages::casc {

using storages::common::writeBE32;

namespace {

using Reason = ESpecRefusal::Reason;

constexpr u64 kMaxSize = 0xFFFFFFFF; ///< A table's size fields have 32 bits.
constexpr u64 kMaxBlocks = 0xFFFFFF; ///< Its block count has 24.
constexpr size_t kEntrySize = 24;    ///< Encoded size, decoded size, MD5.
constexpr u8 kTableFormat = 0x0F;
constexpr int kMaxDepth = 8; ///< Of specs inside specs, so that the parser's stack is bounded.

/// Recursive descent over the whole string. A syntax error stops it; what is valid but cannot be
/// encoded is only noted, so that the rest is still checked.
class Parser {
public:
    explicit Parser(std::string_view text) : m_text(text) {}

    std::optional<ParsedESpec> parse(Reason& reason) {
        ParsedESpec out;
        bool const valid = spec(out, 0) && m_pos == m_text.size();
        // Past kMaxDepth the rest is not read.
        if (!m_tooDeep && !valid) {
            reason = Reason::BadSyntax;
        } else if (m_tooDeep || m_unsupported) {
            reason = Reason::Unsupported;
        } else if (m_tooLarge) {
            reason = Reason::TooLarge;
        } else {
            return out;
        }
        return std::nullopt;
    }

private:
    bool take(char c) {
        if (m_pos >= m_text.size() || m_text[m_pos] != c) {
            return false;
        }
        ++m_pos;
        return true;
    }

    bool atDigit() const {
        return m_pos < m_text.size() && m_text[m_pos] >= '0' && m_text[m_pos] <= '9';
    }

    /// Text up to the next brace or comma.
    std::string_view word() {
        size_t const start = m_pos;
        while (m_pos < m_text.size() && m_text[m_pos] != ',' && m_text[m_pos] != '{' &&
               m_text[m_pos] != '}') {
            ++m_pos;
        }
        return m_text.substr(start, m_pos - start);
    }

    /// Digits. A value above @p limit is noted as too large and returned as @p limit.
    std::optional<u64> number(u64 limit) {
        if (!atDigit()) {
            return std::nullopt;
        }
        u64 value = 0;
        while (atDigit()) {
            u64 const digit = static_cast<u64>(m_text[m_pos++] - '0');
            if (value > (limit - digit) / 10) {
                m_tooLarge = true;
                value = limit;
            } else {
                value = value * 10 + digit;
            }
        }
        return value;
    }

    bool spec(ParsedESpec& out, int depth) {
        if (depth >= kMaxDepth) {
            m_tooDeep = true;
            return false;
        }
        if (take('n')) {
            return true;
        }
        if (take('z')) {
            out.compress = true;
            return !take(':') || zlibArguments();
        }
        if (take('e')) {
            return encrypted(depth);
        }
        if (take('b')) {
            return take(':') && table(out, depth);
        }
        return false;
    }

    /// `level` or `{level[,algorithm]}`.
    bool zlibArguments() {
        bool const braced = take('{');
        // Not number(): a level out of range is bad syntax, not too large.
        if (!atDigit()) {
            return false;
        }
        int level = 0;
        while (atDigit()) {
            level = std::min(level * 10 + (m_text[m_pos++] - '0'), 10);
        }
        if (level > 9) {
            return false;
        }
        if (!braced) {
            return true;
        }
        if (take(',')) {
            std::string_view const algorithm = word();
            if (algorithm == "mpq" || algorithm == "lz4hc" || algorithm == "lz4") {
                m_unsupported = true;
            } else if (algorithm != "zlib") {
                return false;
            }
        }
        return take('}');
    }

    /// `:{key name,IV,spec[,algorithm]}`; the spec may not have a table of its own.
    bool encrypted(int depth) {
        m_unsupported = true;
        if (!take(':') || !take('{') || word().empty() || !take(',') || word().empty() ||
            !take(',')) {
            return false;
        }
        if (m_pos < m_text.size() && m_text[m_pos] == 'b') {
            return false;
        }
        ParsedESpec inner;
        if (!spec(inner, depth + 1)) {
            return false;
        }
        if (take(',') && word().empty()) {
            return false;
        }
        return take('}');
    }

    /// One entry, or a braced list of them.
    bool table(ParsedESpec& out, int depth) {
        if (depth > 0) {
            m_unsupported = true;
        }
        if (!take('{')) {
            return entry(out, depth);
        }
        do {
            if (!entry(out, depth)) {
                return false;
            }
        } while (take(','));
        return take('}');
    }

    /// `size=spec`, `size*count=spec`, `size*=spec` or `*=spec`.
    bool entry(ParsedESpec& out, int depth) {
        ESpecBlock block;
        if (!take('*')) {
            std::optional<u64> const size = number(kMaxSize);
            if (!size) {
                return false;
            }
            u64 const unit = take('K') ? 1024 : take('M') ? 1024 * 1024 : 1;
            block.size = *size * unit; // Below 2^52.
            if (block.size == 0) {
                return false;
            }
            if (block.size > kMaxSize) {
                m_tooLarge = true;
            }
            if (take('*')) {
                block.count = 0;
                if (atDigit()) {
                    u64 const count = *number(kMaxBlocks);
                    if (count == 0) {
                        return false;
                    }
                    block.count = static_cast<u32>(count);
                }
            }
        }
        ParsedESpec inner;
        if (!take('=') || !spec(inner, depth + 1)) {
            return false;
        }
        block.compress = inner.compress;
        out.blocks.push_back(block);
        return true;
    }

    std::string_view m_text;
    size_t m_pos = 0;
    bool m_unsupported = false;
    bool m_tooLarge = false;
    bool m_tooDeep = false;
};

struct Slice {
    std::span<const u8> data;
    bool compress;
};

/// Cut @p data as the table's entries say. Counts the blocks before storing any.
std::optional<std::vector<Slice>> cut(std::span<const u8> data,
                                      const std::vector<ESpecBlock>& blocks, Reason& reason) {
    std::vector<u64> counts;
    counts.reserve(blocks.size());
    u64 left = data.size();
    u64 total = 0;
    for (const ESpecBlock& block : blocks) {
        u64 count = block.count;
        if (block.size == 0) {
            if (left == 0) {
                reason = Reason::SizeMismatch;
                return std::nullopt;
            }
            left = 0;
        } else if (count == 0) {
            count = left / block.size + (left % block.size != 0);
            left = 0;
        } else if (count > left / block.size) {
            reason = Reason::SizeMismatch;
            return std::nullopt;
        } else {
            left -= count * block.size;
        }
        if (count > kMaxBlocks - total) {
            reason = Reason::TooLarge;
            return std::nullopt;
        }
        total += count;
        counts.push_back(count);
    }
    if (left != 0 || total == 0) {
        reason = Reason::SizeMismatch;
        return std::nullopt;
    }

    std::vector<Slice> slices;
    slices.reserve(static_cast<size_t>(total));
    size_t offset = 0;
    for (size_t i = 0; i < blocks.size(); ++i) {
        for (u64 n = 0; n < counts[i]; ++n) {
            size_t size = data.size() - offset;
            if (blocks[i].size != 0) {
                size = static_cast<size_t>(std::min<u64>(size, blocks[i].size));
            }
            slices.push_back({data.subspan(offset, size), blocks[i].compress});
            offset += size;
        }
    }
    return slices;
}

/// Mode byte and payload. Empty on failure.
std::vector<u8> encodeChunk(const Slice& slice) {
    std::vector<u8> chunk;
    if (slice.compress) {
        chunk.push_back('Z');
        if (!zlib_compress_append(chunk, slice.data)) {
            chunk.clear();
        }
    } else {
        chunk.reserve(slice.data.size() + 1);
        chunk.push_back('N');
        chunk.insert(chunk.end(), slice.data.begin(), slice.data.end());
    }
    return chunk;
}

std::vector<std::vector<u8>> encodeChunks(const std::vector<Slice>& slices,
                                          interfaces::WorkerPool* pool) {
    std::vector<std::vector<u8>> chunks(slices.size());
    if (pool && pool->threadCount() > 0 && slices.size() > 1) {
        utils::JobGroup jobs;
        jobs.add(slices.size());
        for (size_t i = 0; i < slices.size(); ++i) {
            interfaces::WorkerTask task;
            task.fn = [&, i]() {
                chunks[i] = encodeChunk(slices[i]);
                jobs.done();
            };
            pool->submit(task);
        }
        jobs.wait();
    } else {
        for (size_t i = 0; i < slices.size(); ++i) {
            chunks[i] = encodeChunk(slices[i]);
        }
    }
    return chunks;
}

std::optional<EncodedBlob> encode(std::span<const u8> data, std::string_view eSpec,
                                  interfaces::WorkerPool* pool, Reason& reason) {
    std::optional<ParsedESpec> const parsed = parseESpec(eSpec, reason);
    if (!parsed) {
        return std::nullopt;
    }

    bool const hasTable = !parsed->blocks.empty();
    std::vector<Slice> slices;
    if (hasTable) {
        auto cutSlices = cut(data, parsed->blocks, reason);
        if (!cutSlices) {
            return std::nullopt;
        }
        slices = std::move(*cutSlices);
    } else {
        slices.push_back({data, parsed->compress});
    }

    // A stored chunk is one byte longer than its data.
    for (const Slice& slice : slices) {
        if (slice.data.size() > kMaxSize || (!slice.compress && slice.data.size() == kMaxSize)) {
            reason = Reason::TooLarge;
            return std::nullopt;
        }
    }

    std::vector<std::vector<u8>> const chunks = encodeChunks(slices, pool);

    // 'BLTE', header size, then for a table: format, block count, entries.
    size_t const headerSize = hasTable ? 12 + kEntrySize * chunks.size() : 0;
    size_t total = hasTable ? headerSize : 8;
    for (const auto& chunk : chunks) {
        if (chunk.empty()) {
            reason = Reason::CompressionFailed;
            return std::nullopt;
        }
        if (chunk.size() > kMaxSize) {
            reason = Reason::TooLarge;
            return std::nullopt;
        }
        total += chunk.size();
    }

    EncodedBlob blob;
    blob.data = {'B', 'L', 'T', 'E', 0, 0, 0, 0};
    if (hasTable) {
        blob.data.resize(headerSize);
        writeBE32(blob.data.data() + 4, static_cast<u32>(headerSize));
        writeBE32(blob.data.data() + 8, u32{kTableFormat} << 24 | static_cast<u32>(chunks.size()));
        u8* entry = blob.data.data() + 12;
        for (size_t i = 0; i < chunks.size(); ++i, entry += kEntrySize) {
            writeBE32(entry, static_cast<u32>(chunks[i].size()));
            writeBE32(entry + 4, static_cast<u32>(slices[i].data.size()));
            auto const digest = storages::common::md5Hash(std::span<const u8>(chunks[i]));
            std::copy(digest.begin(), digest.end(), entry + 8);
        }
    }
    blob.data.reserve(total);
    for (const auto& chunk : chunks) {
        blob.data.insert(blob.data.end(), chunk.begin(), chunk.end());
    }
    blob.eKey = blteEKey(blob.data);
    return blob;
}

} // namespace

std::optional<ParsedESpec> parseESpec(std::string_view eSpec, ESpecRefusal::Reason& reason) {
    return Parser(eSpec).parse(reason);
}

std::optional<EncodedBlob> encodeBlte(std::span<const u8> data, const std::string& eSpec,
                                      ESpecRefusal* refusal, interfaces::WorkerPool* pool) {
    Reason reason = Reason::BadSyntax;
    std::optional<EncodedBlob> blob = encode(data, eSpec, pool, reason);
    if (!blob && refusal) {
        refusal->reason = reason;
    }
    return blob;
}

} // namespace whiteout::storages::casc
