// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// The container of models, skeletons and effects: a 16-byte header, then chunks
/// of `{tag, size, own size, 0xC65C, version}` and data, in which other chunks
/// may follow its own. Every offset in a chunk is from the start of its data.
/// Internal header.

#include <optional>
#include <span>
#include <string>
#include <vector>

#include <whiteout/common_types.h>

namespace whiteout::models::ow::detail {

/// A tag as a reader sees it, `MDLC`; it is stored in the opposite byte order.
constexpr u32 chunkTag(const char (&name)[5]) {
    return (u32(u8(name[0])) << 24) | (u32(u8(name[1])) << 16) | (u32(u8(name[2])) << 8) |
           u32(u8(name[3]));
}

inline constexpr u32 kModelChunk = chunkTag("MDLC");
inline constexpr u32 kMeshChunk = chunkTag("MRNM");
inline constexpr u32 kSkeletonChunk = chunkTag("mskl");
inline constexpr u32 kStructuredChunk = chunkTag("MSTU");
inline constexpr u32 kClothChunk = chunkTag("CLTH");
inline constexpr u32 kChildCommandChunk = chunkTag("ECEC");
inline constexpr u32 kRagdollCommandChunk = chunkTag("ECRM");
inline constexpr u32 kEffectModelChunk = chunkTag("ECMD");

class ChunkFile {
public:
    static std::optional<ChunkFile> read(std::span<const u8> bytes, std::string* why);

    /// The first chunk of @p tag. A version other than @p version is an error,
    /// reported in @p why; a chunk that is not there is not.
    bool find(u32 tag, u16 version, std::span<const u8>& data, std::string* why) const;
    bool has(u32 tag) const;
    struct Chunk {
        u32 tag;
        u16 version;
        std::span<const u8> data;  ///< With the chunks inside it.
        std::span<const u8> inner; ///< Those.
    };
    const std::vector<Chunk>& chunks() const {
        return chunks_;
    }
    /// The chunks inside another one; those before the first broken one, if any is.
    static std::vector<Chunk> inside(const Chunk& chunk);

private:
    std::vector<Chunk> chunks_;
};

} // namespace whiteout::models::ow::detail
