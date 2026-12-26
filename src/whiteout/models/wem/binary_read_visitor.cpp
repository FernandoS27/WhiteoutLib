// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "binary_read_visitor.h"

#include <algorithm>

namespace whiteout {
namespace models {
namespace wem {

void BinaryReadVisitor::damage(std::string why) {
    if (!damaged_) {
        issues_.add(std::move(why));
    }
    damaged_ = true;
}

void BinaryReadVisitor::spend(u64 bytes) {
    if (bytes > budget_) {
        damage("the same parts of the file are named over and over");
    }
    budget_ -= std::min(bytes, budget_);
}

bool BinaryReadVisitor::enter(const Reference& ref, u32 tag, const char* name, Place& back) {
    if (ref.entries == 0 || stopped()) {
        return false;
    }
    if (ref.index >= index_.size()) {
        damage(std::string(name) + " names chunk " + std::to_string(ref.index) + " of " +
               std::to_string(index_.size()));
        return false;
    }
    const IndexEntry& entry = index_[ref.index];
    if (entry.tag != tag) {
        issues_.add("Tag mismatch for " + std::string(name) + ": expected " + std::to_string(tag) +
                    ", got " + std::to_string(entry.tag) + "; left empty");
        return false;
    }
    if (ref.entries > entry.count || entry.offset >= fileSize_) {
        damage(std::string(name) + " names " + std::to_string(ref.entries) + " elements of the " +
               std::to_string(entry.count) + " at byte " + std::to_string(entry.offset));
        return false;
    }
    back = Place{reader_.getPosition(), currentVersion_, entry.offset};
    currentVersion_ = entry.version;
    reader_.setPosition(entry.offset);
    return true;
}

void BinaryReadVisitor::leave(const Place& back) {
    if (reader_.isValid()) {
        spend(reader_.getPosition() - back.start);
    }
    currentVersion_ = back.version;
    reader_.setPosition(back.position);
}

/**
 * @brief Captures every index entry this build cannot account for (§11.4).
 *
 * A chunk's length is not in its index entry -- `count` is elements, and the
 * element type is exactly what an unknown tag does not tell us -- so extent comes
 * from the layout instead: a chunk runs to the next chunk offset, and the last
 * one runs to the index table. That is sound because the writer lays chunks out
 * contiguously and 16-byte aligned, and it captures the alignment fill along with
 * the data, which is what makes re-emission byte-exact.
 */
void BinaryReadVisitor::collectUnknownChunks(u32 indexOffset) {
    unknown_.clear();

    std::vector<u32> boundaries;
    boundaries.reserve(index_.size() + 1);
    for (const IndexEntry& entry : index_) {
        if (entry.offset != 0) {
            boundaries.push_back(entry.offset);
        }
    }
    boundaries.push_back(indexOffset);
    std::sort(boundaries.begin(), boundaries.end());
    boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());

    for (std::size_t slot = 1; slot < index_.size(); ++slot) {
        const IndexEntry& entry = index_[slot];
        if (entry.tag == kHoleTag || entry.offset == 0) {
            continue;
        }
        if (IsKnownChunkTag(entry.tag) && !isSkipped(entry.tag)) {
            continue;
        }

        const auto next = std::upper_bound(boundaries.begin(), boundaries.end(), entry.offset);
        const u32 end = std::min(next == boundaries.end() ? indexOffset : *next, fileSize_);
        if (end <= entry.offset) {
            issues_.add("Unknown chunk at slot " + std::to_string(slot) +
                        " has no extent; not preserved");
            continue;
        }
        spend(end - entry.offset);
        if (stopped()) {
            return;
        }

        UnknownChunk chunk;
        chunk.tag = entry.tag;
        chunk.version = entry.version;
        chunk.count = entry.count;
        chunk.index = static_cast<u32>(slot);
        chunk.data.resize(end - entry.offset);
        reader_.setPosition(entry.offset);
        reader_.readBytes(reinterpret_cast<char*>(chunk.data.data()),
                          static_cast<u32>(chunk.data.size()));
        unknown_.push_back(std::move(chunk));
    }
}

void BinaryReadVisitor::readString(std::string& text) {
    const Reference ref = reader_.read<Reference>();
    text.clear();
    Place back;
    if (enter(ref, ChunkTagTraits<char>::value, "text", back)) {
        text = reader_.readString(ref.entries, false);
        leave(back);
    }
}

} // namespace wem
} // namespace models
} // namespace whiteout
