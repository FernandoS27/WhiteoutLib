// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file binary_read_visitor.h
 * @brief The one generic reader — §11.2.
 *
 * The mirror of `BinaryWriteVisitor`, driven by the same `reflect()`. Reading is
 * the half where `since()` earns its keep: the writer always emits and stamps
 * the chunk version, so it is the *reader* that has to decide, per chunk, which
 * trailing fields are actually in the stream. `currentVersion_` is that decision,
 * and it is per chunk rather than per file because a v3.1 writer stamps each
 * chunk with its own `max_version` — an old chunk inside a new file stays old.
 *
 * Nothing the file says is trusted with memory or time: a reference has to name a
 * chunk that holds that many elements, a list grows only as its elements are
 * read, and every chunk visited is charged to one budget (`spend`), so references
 * that lead to each other end too. What breaks those rules makes the file
 * `damaged()`, and nothing more is read.
 */

#include <whiteout/models/wem/document.h>
#include <whiteout/models/wem/reflect.h>
#include "../../common/binary_reader.h"
#include "../../common/issue_log.h"
#include "chunk_tags.h"

#include <algorithm>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

namespace whiteout {
namespace models {
namespace wem {

class BinaryReadVisitor {
public:
    explicit BinaryReadVisitor(common::BinaryReader& reader) : reader_(reader) {}
    /// True on the one visitor that fills the object rather than describing it.
    /// Almost nothing needs it; the exception is a struct with derived state,
    /// which has to rebuild or drop that state after its stored half arrives.
    static constexpr bool kReading = true;

    /// Reads the root chunk into @p root. @p maxVersion is the highest file
    /// version this build understands; a newer file is reported, not rejected.
    template <class Root>
    void read(Root& root, u32 maxVersion);

    const std::vector<std::string>& issues() const {
        return issues_.lines();
    }

    /// Something in the file points outside it, or names more than it holds. What
    /// was read is not the document that was written, and is not to be used.
    bool damaged() const {
        return damaged_;
    }

    /// Chunks this build did not recognise, plus any whose tag the caller asked
    /// to skip. Both are the same thing to the writer, and that is the point:
    /// §11.3's "a wasm build without D3 can still read the geometry" and §11.4's
    /// "a v3.0 tool opening a v3.2 file" are one mechanism, not two.
    const std::vector<UnknownChunk>& unknownChunks() const {
        return unknown_;
    }

    /// The oldest version a chunk tagged @p tag was written at, or `~0u` when
    /// the file holds none: for a fix-up a reading changed under.
    u32 oldestVersion(u32 tag) const {
        u32 oldest = ~0u;
        for (const IndexEntry& entry : index_) {
            if (entry.tag == tag) {
                oldest = std::min(oldest, entry.version);
            }
        }
        return oldest;
    }

    /// Skip every chunk carrying @p tag, as a build compiled without that format
    /// would. The chunk is preserved rather than parsed, and the record that
    /// pointed at it keeps its default value.
    void skipTag(u32 tag) {
        skipped_.push_back(tag);
    }

    bool isSkipped(u32 tag) const {
        for (const u32 entry : skipped_) {
            if (entry == tag) {
                return true;
            }
        }
        return false;
    }

    // ---- the visitor surface (§11.2) ----

    template <class T>
    void field(const char*, T& value) {
        constexpr FieldKind kind = ClassifyField<T>();
        if constexpr (kind == FieldKind::Enum) {
            value = static_cast<T>(reader_.read<std::underlying_type_t<T>>());
        } else if constexpr (kind == FieldKind::Bool) {
            value = reader_.read<u8>() != 0;
        } else if constexpr (kind == FieldKind::String) {
            readString(value);
        } else if constexpr (kind == FieldKind::Vector) {
            readVector(value);
        } else if constexpr (kind == FieldKind::Reflected) {
            value.reflect(*this);
        } else {
            value = reader_.read<T>();
        }
    }

    template <class T>
    void optional(const char* name, std::optional<T>& value) {
        if (reader_.read<u8>() == 0) {
            value.reset();
            return;
        }
        value.emplace();
        field(name, *value);
    }

    template <class T>
    void inlineList(const char* name, std::vector<T>& value) {
        const u32 count = reader_.read<u32>();
        value.clear();
        for (u32 i = 0; i < count && !stopped(); ++i) {
            field(name, value.emplace_back());
        }
    }

    /// The mirror of the writer's `chunk`. A tag mismatch is reported and the
    /// record left at its default rather than parsed as the wrong type.
    template <class T>
    void chunk(const char* name, T& value) {
        u32 slot = 0;
        Place back;
        if (openChunk<T>(name, slot, back)) {
            value.reflect(*this);
            leave(back);
        }
    }

    /// One alternative of a variant, read as a chunk.
    ///
    /// The alternative is constructed **after** the decision to read it, never
    /// before. Constructing it first -- which is what a plain
    /// `chunk(name, VariantAs<Alt>(value))` does, since the argument is
    /// evaluated at the call -- turns a skipped block into a default-constructed
    /// one. That is not an absent block; it is a wrong block, and the next write
    /// puts it where the real one was.
    template <class Alt, class Variant>
    void chunkAlternative(const char* name, Variant& value, u32& slot) {
        Place back;
        if (!openChunk<Alt>(name, slot, back)) {
            return;
        }
        VariantAs<Alt>(value).reflect(*this);
        leave(back);
    }

    /// Reads an inline element count and sizes @p container to it, ready for the
    /// caller's loop over the elements. The mirror of the writer's `count`.
    template <class C>
    void count(const char*, C& container) {
        const u32 size = reader_.read<u32>();
        container.clear();
        // Sized before its elements are read, so by the least each takes.
        if (size > reader_.getRemainingBytes() / kLeastCounted) {
            damage("a list of " + std::to_string(size) + " runs past the end of the file");
            return;
        }
        container.resize(size);
    }

    /// Gates the fields that follow on the chunk version being read. A field the
    /// chunk predates is left at its default and, crucially, not read — it is
    /// not in the stream to read.
    class Gate {
    public:
        Gate(BinaryReadVisitor& visitor, bool present) : visitor_(visitor), present_(present) {}

        template <class T>
        void field(const char* name, T& value) {
            if (present_) {
                visitor_.field(name, value);
            }
        }

        template <class T>
        void optional(const char* name, std::optional<T>& value) {
            if (present_) {
                visitor_.optional(name, value);
            }
        }

        template <class T>
        void inlineList(const char* name, std::vector<T>& value) {
            if (present_) {
                visitor_.inlineList(name, value);
            }
        }

        /// `field`, or @p absent() when the chunk predates it: for a field
        /// whose old-file value is derived from what was read before it.
        template <class T, class F>
        void fieldOr(const char* name, T& value, F&& absent) {
            if (present_) {
                visitor_.field(name, value);
            } else {
                absent();
            }
        }

    private:
        BinaryReadVisitor& visitor_;
        bool present_;
    };

    Gate since(u32 version) {
        return Gate(*this, currentVersion_ >= version);
    }

private:
    /// The least bytes one element of a `count()` list takes: a slot and a
    /// texture input.
    static constexpr u32 kLeastCounted = 8;
    /// How far a list is reserved ahead of being read; a longer one grows.
    static constexpr u32 kReserved = 4096;

    /// Where the record that holds a reference goes on, and its version.
    struct Place {
        u32 position = 0;
        u32 version = 0;
        u32 start = 0; ///< Where the chunk entered begins.
    };

    /// Moves to the chunk @p ref names, to be left with `leave(back)`. False,
    /// with nothing moved, for a null reference and for one that names no chunk
    /// of @p tag.
    bool enter(const Reference& ref, u32 tag, const char* name, Place& back);
    void leave(const Place& back);

    /// Resolves a chunk reference as `enter` does, and always leaves @p slot as
    /// the referenced index so a caller that declines can still put the
    /// reference back.
    template <class T>
    bool openChunk(const char* name, u32& slot, Place& back) {
        const Reference ref = reader_.read<Reference>();
        slot = ref.index;
        // Not an error and not a loss: the chunk is already in `unknown_`, and
        // the reference to it is re-emitted pointing at the same slot.
        if (ref.index < index_.size() && index_[ref.index].tag == ChunkTagTraits<T>::value &&
            isSkipped(ChunkTagTraits<T>::value)) {
            return false;
        }
        return enter(ref, ChunkTagTraits<T>::value, name, back);
    }

    /// Ends the reading: @p why is the one line that says so.
    void damage(std::string why);
    /// Charges @p bytes of the file to the budget.
    void spend(u64 bytes);
    bool stopped() const {
        return damaged_ || !reader_.isValid();
    }

    template <class T>
    void readVector(std::vector<T>& container);
    template <class T>
    void readVector(utils::SharedArray<T>& container) {
        std::vector<T> values;
        readVector(values);
        container = std::move(values);
    }
    void readString(std::string& text);

    void collectUnknownChunks(u32 indexOffset);

    std::vector<IndexEntry> index_;
    common::BinaryReader& reader_;
    common::IssueLog issues_;
    std::vector<UnknownChunk> unknown_;
    std::vector<u32> skipped_;
    u32 currentVersion_ = 0;
    u32 fileSize_ = 0;
    /// Bytes of the file still to be read, several times over: the writer gives
    /// every list a chunk of its own, so a sound file is read once.
    u64 budget_ = 0;
    bool damaged_ = false;
};

template <class Root>
void BinaryReadVisitor::read(Root& root, u32 maxVersion) {
    issues_.clear();
    damaged_ = false;
    fileSize_ = reader_.getRemainingBytes();
    budget_ = 4 * static_cast<u64>(fileSize_);

    const WEMHeader header = reader_.read<WEMHeader>();
    if (header.magic != kWoemMagic) {
        damage("Invalid WEM file: expected magic 'WOEM'");
        return;
    }
    if (header.version > maxVersion) {
        issues_.add("WEM version " + std::to_string(header.version) +
                    " is newer than supported version " + std::to_string(maxVersion));
    }
    if (header.indexOffset + static_cast<u64>(header.indexCount) * sizeof(IndexEntry) > fileSize_) {
        damage("the index runs past the end of the file");
        return;
    }

    reader_.setPosition(header.indexOffset);
    index_ = reader_.read<std::vector<IndexEntry>>(header.indexCount);

    // Before any record is parsed, because a record that fails to parse must not
    // take the chunks around it down with it.
    collectUnknownChunks(header.indexOffset);

    Place back;
    if (enter(header.documentRef, ChunkTagTraits<Root>::value, "document", back)) {
        root.reflect(*this);
        leave(back);
    } else {
        damage("WEM file has no model data");
    }
    if (!reader_.isValid()) {
        damage("the file ends inside a record");
    }
    issues_.close();
}

template <class T>
void BinaryReadVisitor::readVector(std::vector<T>& container) {
    const Reference ref = reader_.read<Reference>();
    container.clear();
    Place back;
    if (!enter(ref, ChunkTagTraits<T>::value, "list", back)) {
        return;
    }

    if constexpr (ChunkTagTraits<T>::is_trivial) {
        container = reader_.read<std::vector<T>>(ref.entries);
    } else {
        container.reserve(std::min(ref.entries, kReserved));
        for (u32 i = 0; i < ref.entries && !stopped(); ++i) {
            container.emplace_back().reflect(*this);
        }
    }

    leave(back);
}

} // namespace wem
} // namespace models
} // namespace whiteout
