// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "placement_reader.h"

namespace whiteout::models::ow::detail {

namespace {

constexpr u64 kFileHeader = 16;
constexpr u64 kRecordHeader = 24; ///< An id, a type and the record's size with this.
constexpr u64 kPlacedModel = 96;  ///< Where one of a group stands.

constexpr u32 kBlockMagic = 0x53545544; ///< STUD
constexpr u64 kBlockHeader = 0x28;
constexpr u32 kLookBlock = 0x02DEEEA0;

/// The looks that the instance data at @p at and after gives, one a block: 0 for a
/// block of something else. The blocks do not say how long they are.
std::vector<Guid> blockLooks(const Bytes& in, u64 at) {
    std::vector<Guid> looks;
    for (at = (at + 7) & ~u64{7}; in.has(at, kBlockHeader); at += 8) {
        if (in.at<u32>(at) == kBlockMagic) {
            looks.push_back(in.at<u32>(at + 0x20) == kLookBlock ? in.at<u64>(at + 0x30) : 0);
        }
    }
    return looks;
}

bool readGroup(const Bytes& in, u64 at, u64 end, std::vector<Placement>& out) {
    const Guid model = in.at<u64>(at);
    const u32 groups = in.at<u32>(at + 8);
    at += 32;
    for (u32 g = 0; g < groups; ++g) {
        const u32 count = in.at<u32>(at + 12);
        if (at + 16 > end || count > (end - at - 16) / kPlacedModel) {
            return false;
        }
        out.push_back({model, in.at<u64>(at), count});
        at += 16 + count * kPlacedModel;
    }
    return true;
}

} // namespace

bool readPlacements(const Bytes& in, PlacementKind kind, std::vector<Placement>& out) {
    const u32 count = in.at<u32>(0);
    u64 at = in.at<u32>(8) != 0 ? in.at<u32>(8) : kFileHeader;
    if (!in.has(0, kFileHeader) || !in.has(at, count, kRecordHeader)) {
        return false;
    }
    std::vector<Guid> looks;
    std::vector<u32> blocks; // Of each record: how many are its own.
    for (u32 i = 0; i < count; ++i) {
        const u64 size = in.at<u32>(at + 20), body = at + kRecordHeader;
        if (size < kRecordHeader || !in.has(at, size)) {
            return false;
        }
        switch (kind) {
        case PlacementKind::ModelGroups:
            if (!readGroup(in, body, at + size, out)) {
                return false;
            }
            break;
        case PlacementKind::Models:
            out.push_back({in.at<u64>(body), in.at<u64>(body + 8), 1});
            break;
        case PlacementKind::Entities:
            out.push_back({in.at<u64>(body), 0, 1});
            blocks.push_back(in.at<u32>(at + 0x50));
            break;
        }
        at += size;
    }
    if (kind == PlacementKind::Entities) {
        const std::vector<Guid> given = blockLooks(in, in.at<u32>(4));
        u64 total = 0;
        for (const u32 own : blocks) {
            total += own;
        }
        if (total != given.size()) {
            return false;
        }
        size_t next = 0;
        for (size_t i = 0; i < blocks.size(); ++i) {
            for (u32 b = 0; b < blocks[i]; ++b, ++next) {
                if (given[next] != 0) {
                    out[out.size() - blocks.size() + i].look = given[next];
                }
            }
        }
    }
    return true;
}

void readEffectModels(const ChunkFile& file, std::vector<Placement>& out) {
    const auto visit = [&out](const auto& self, const ChunkFile::Chunk& chunk) -> void {
        if (chunk.tag == kEffectModelChunk) {
            const Bytes in(chunk.data);
            if (const Guid model = in.at<u64>(0); model != 0) {
                out.push_back({model, in.at<u64>(8), 1});
            }
        }
        for (const ChunkFile::Chunk& inner : ChunkFile::inside(chunk)) {
            self(self, inner);
        }
    };
    for (const ChunkFile::Chunk& chunk : file.chunks()) {
        visit(visit, chunk);
    }
}

} // namespace whiteout::models::ow::detail
