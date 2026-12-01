// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// The Granny container as Diablo II Resurrected ships it, and nothing wider:
/// 64-bit little-endian file format 7, type tag 0x80000039, eight sections each
/// stored (0) or BitKnit (4). Every section decodes into one arena; a reference
/// is a bounds-checked arena offset found through the fixup tables, never a
/// pointer written into the data.

#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>

namespace whiteout::models::d2r::detail {

inline constexpr u32 kTypeTag = 0x80000039;
inline constexpr u32 kSectionCount = 8;

/// Granny's member kinds, as its type definitions store them.
enum class MemberKind : i32 {
    End = 0,
    Inline = 1,
    Reference = 2,
    ReferenceToArray = 3,
    ArrayOfReferences = 4,
    VariantReference = 5,
    ReferenceToVariantArray = 7,
    String = 8,
    Transform = 9,
    Real32 = 10,
    Int8 = 11,
    UInt8 = 12,
    BinormalInt8 = 13,
    NormalUInt8 = 14,
    Int16 = 15,
    UInt16 = 16,
    BinormalInt16 = 17,
    NormalUInt16 = 18,
    Int32 = 19,
    UInt32 = 20,
    Real16 = 21,
    EmptyReference = 22,
};

/// One member of a type definition, with its place in the struct.
struct Member {
    MemberKind kind = MemberKind::End;
    std::string_view name;
    u64 type = ~u64{0}; ///< The referenced type, or none.
    u32 width = 0;      ///< Array width; 0 for a single value.
    u32 offset = 0;
    u32 size = 0; ///< Bytes, width included.
};

class GrannyFile {
public:
    static constexpr u64 kNull = ~u64{0};

    struct Array {
        u32 count = 0;
        u64 data = kNull;
    };
    struct Variant {
        u64 type = kNull;
        u64 object = kNull;
    };
    struct VariantArray {
        u64 type = kNull;
        u32 count = 0;
        u64 data = kNull;
    };
    /// What a section held on disk, and where it landed.
    struct Section {
        u32 format = 0;
        u64 base = 0;
        u32 size = 0;
        u32 fixupCount = 0;
        u32 marshallingCount = 0;
    };

    /// Reads and decodes `bytes`. With `keepTables`, each section's decoded fixup
    /// and marshalling tables are kept as read (the BitKnit gate compares them).
    bool read(std::span<const u8> bytes, std::string* error, bool keepTables = false);

    u64 rootType() const {
        return rootType_;
    }
    u64 rootObject() const {
        return rootObject_;
    }
    std::span<const u8> arena() const {
        return arena_;
    }
    const std::vector<Section>& sections() const {
        return sections_;
    }
    const std::vector<std::vector<u8>>& fixupTables() const {
        return fixupTables_;
    }
    const std::vector<std::vector<u8>>& marshallingTables() const {
        return marshallingTables_;
    }

    bool within(u64 at, u64 bytes) const {
        return at != kNull && at <= arena_.size() && bytes <= arena_.size() - at;
    }

    /// A value at `at`; zero, with the file marked damaged, when out of range.
    template <class T>
    T get(u64 at) const {
        T value{};
        if (within(at, sizeof(T))) {
            std::memcpy(&value, arena_.data() + at, sizeof(T));
        } else {
            damaged_ = true;
        }
        return value;
    }

    std::span<const u8> bytes(u64 at, u64 n) const;
    u64 ref(u64 slot) const;
    std::string_view str(u64 slot) const;
    Array array(u64 slot) const;
    Variant variant(u64 slot) const;
    VariantArray variantArray(u64 slot) const;

    /// The members of a type definition, with offsets and sizes.
    std::vector<Member> members(u64 type) const;
    std::optional<Member> member(u64 type, std::string_view name) const;
    u32 sizeOf(u64 type) const;

    /// Set when any read went out of range or a type definition was malformed.
    bool damaged() const {
        return damaged_;
    }

private:
    u32 sizeOf(u64 type, u32 depth) const;
    std::vector<Member> members(u64 type, u32 depth) const;

    std::vector<u8> arena_;
    std::vector<Section> sections_;
    std::vector<std::pair<u64, u64>> fixups_; ///< slot -> target, sorted by slot
    std::vector<std::vector<u8>> fixupTables_;
    std::vector<std::vector<u8>> marshallingTables_;
    u64 rootType_ = kNull;
    u64 rootObject_ = kNull;
    mutable bool damaged_ = false;
};

} // namespace whiteout::models::d2r::detail
