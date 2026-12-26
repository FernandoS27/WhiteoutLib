// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "chunk_file.h"

#include <cmath>
#include <limits>

#include "bytes.h"

namespace whiteout::models::ow::detail {

namespace {

constexpr u32 kFileMagic = 0xF123456F;
constexpr u16 kChunkMarker = 0xC65C;
constexpr u64 kHeaderSize = 16;

std::string tagName(u32 tag) {
    return {char(tag >> 24), char(tag >> 16), char(tag >> 8), char(tag)};
}

/// The chunks from @p at to the end; false at the first broken one.
bool readChunks(const Bytes& in, u64 at, std::vector<ChunkFile::Chunk>& chunks,
                std::string* why) {
    while (at < in.size()) {
        const u64 size = in.at<u32>(at + 4), own = in.at<u32>(at + 8);
        if (!in.has(at, kHeaderSize) || in.at<u16>(at + 12) != kChunkMarker ||
            !in.has(at + kHeaderSize, size)) {
            *why = "broken chunk at byte " + std::to_string(at);
            return false;
        }
        const std::span<const u8> data = in.sub(at + kHeaderSize, size);
        chunks.push_back({in.at<u32>(at), in.at<u16>(at + 14), data,
                          own < size ? data.subspan(own) : std::span<const u8>{}});
        at += kHeaderSize + size;
    }
    return true;
}

} // namespace

f32 halfToFloat(u16 half, u32 extra, u32 extraBits) {
    const u32 exponent = (half >> 10) & 0x1F;
    const u32 mantissa = ((half & 0x3FFu) << extraBits) | extra;
    const i32 bits = 10 + static_cast<i32>(extraBits);
    f32 value;
    if (exponent == 31) {
        value = mantissa != 0 ? std::numeric_limits<f32>::quiet_NaN()
                              : std::numeric_limits<f32>::infinity();
    } else if (exponent == 0) {
        value = std::ldexp(static_cast<f32>(mantissa), -14 - bits);
    } else {
        value = std::ldexp(static_cast<f32>(mantissa | (1u << bits)),
                           static_cast<i32>(exponent) - 15 - bits);
    }
    return (half >> 15) != 0 ? -value : value;
}

std::optional<ChunkFile> ChunkFile::read(std::span<const u8> bytes, std::string* why) {
    const Bytes in(bytes);
    if (!in.has(0, kHeaderSize) || in.at<u32>(0) != kFileMagic) {
        *why = "not an Overwatch chunk file";
        return std::nullopt;
    }
    ChunkFile file;
    if (!readChunks(in, kHeaderSize, file.chunks_, why)) {
        return std::nullopt;
    }
    return file;
}

bool ChunkFile::find(u32 tag, u16 version, std::span<const u8>& data, std::string* why) const {
    data = {};
    for (const Chunk& chunk : chunks_) {
        if (chunk.tag != tag) {
            continue;
        }
        if (chunk.version != version) {
            *why = tagName(tag) + " chunk is version " + std::to_string(chunk.version) + ", not " +
                   std::to_string(version);
            return false;
        }
        data = chunk.data;
        return true;
    }
    return true;
}

std::vector<ChunkFile::Chunk> ChunkFile::inside(const Chunk& chunk) {
    std::vector<Chunk> found;
    std::string why;
    readChunks(Bytes(chunk.inner), 0, found, &why);
    return found;
}

bool ChunkFile::has(u32 tag) const {
    for (const Chunk& chunk : chunks_) {
        if (chunk.tag == tag) {
            return true;
        }
    }
    return false;
}

} // namespace whiteout::models::ow::detail
