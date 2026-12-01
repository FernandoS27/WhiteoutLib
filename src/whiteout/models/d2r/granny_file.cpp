// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "granny_file.h"

#include <algorithm>
#include <array>

#include "../../common/checksum.h"
#include "bitknit.h"

namespace whiteout::models::d2r::detail {
namespace {

// The 64-bit little-endian format-7 magic.
constexpr std::array<u8, 16> kMagic = {0xe5, 0x9b, 0x49, 0x5e, 0x6f, 0x63, 0x1f, 0x14,
                                       0x1e, 0x13, 0xeb, 0xa9, 0x90, 0xbe, 0xed, 0xc4};
constexpr u64 kInfoAt = 32; // after the magic block
constexpr u32 kInfoSize = 0x48;
constexpr u32 kSectionEntrySize = 44;
constexpr u32 kFixupSize = 12;
constexpr u32 kMarshallingSize = 16;
constexpr u32 kFormatStored = 0;
constexpr u32 kFormatBitknit = 4;
constexpr u32 kTypeMemberSize = 44;
constexpr u32 kMaxTypeDepth = 32;
constexpr u32 kMaxMembers = 4096;

u32 readU32(std::span<const u8> b, u64 at) {
    u32 v = 0;
    if (at + 4 <= b.size()) {
        std::memcpy(&v, b.data() + at, 4);
    }
    return v;
}

bool fail(std::string* error, std::string why) {
    if (error) {
        *error = std::move(why);
    }
    return false;
}

/// A table stored after a section: raw for a stored section, else `u32 size`
/// followed by one BitKnit stream.
bool readTable(std::span<const u8> file, u32 format, u32 at, u64 bytes, std::vector<u8>& out,
               std::string* error) {
    out.assign(bytes, 0);
    if (format == kFormatStored) {
        if (at + bytes > file.size()) {
            return fail(error, "a table runs past the file");
        }
        std::memcpy(out.data(), file.data() + at, bytes);
        return true;
    }
    if (u64{at} + 4 > file.size()) {
        return fail(error, "a table runs past the file");
    }
    const u32 packed = readU32(file, at);
    if (u64{at} + 4 + packed > file.size()) {
        return fail(error, "a table runs past the file");
    }
    std::string why;
    if (!bitknitDecode(file.subspan(at + 4, packed), out, &why)) {
        return fail(error, "a table does not decode: " + why);
    }
    return true;
}

u32 kindSize(MemberKind kind) {
    switch (kind) {
    case MemberKind::Reference:
    case MemberKind::String:
    case MemberKind::EmptyReference:
        return 8;
    case MemberKind::ReferenceToArray:
    case MemberKind::ArrayOfReferences:
        return 12;
    case MemberKind::VariantReference:
        return 16;
    case MemberKind::ReferenceToVariantArray:
        return 20;
    case MemberKind::Transform:
        return 68;
    case MemberKind::Real32:
    case MemberKind::Int32:
    case MemberKind::UInt32:
        return 4;
    case MemberKind::Int16:
    case MemberKind::UInt16:
    case MemberKind::BinormalInt16:
    case MemberKind::NormalUInt16:
    case MemberKind::Real16:
        return 2;
    case MemberKind::Int8:
    case MemberKind::UInt8:
    case MemberKind::BinormalInt8:
    case MemberKind::NormalUInt8:
        return 1;
    default:
        return 0;
    }
}

} // namespace

bool GrannyFile::read(std::span<const u8> file, std::string* error, bool keepTables) {
    arena_.clear();
    sections_.clear();
    fixups_.clear();
    fixupTables_.clear();
    marshallingTables_.clear();
    damaged_ = false;

    if (file.size() < kInfoAt + kInfoSize || !std::equal(kMagic.begin(), kMagic.end(), file.begin())) {
        return fail(error, "not a D2R file: no 64-bit Granny magic");
    }
    const u32 version = readU32(file, kInfoAt);
    const u32 total = readU32(file, kInfoAt + 4);
    const u32 crc = readU32(file, kInfoAt + 8);
    const u32 tableAt = readU32(file, kInfoAt + 12);
    const u32 count = readU32(file, kInfoAt + 16);
    const u32 tag = readU32(file, kInfoAt + 0x24);
    if (version != 7) {
        return fail(error, "not a D2R file: format version " + std::to_string(version));
    }
    if (tag != kTypeTag) {
        return fail(error, "not a D2R file: type tag " + std::to_string(tag));
    }
    if (tableAt != kInfoSize || count != kSectionCount) {
        return fail(error, "not a D2R file: section table");
    }
    if (total != file.size()) {
        return fail(error, "the file is cut short");
    }
    const u64 crcFrom = kInfoAt + tableAt;
    if (crcFrom + u64{count} * kSectionEntrySize > file.size() ||
        crc32(file.data() + crcFrom, file.size() - crcFrom) != crc) {
        return fail(error, "the file's CRC does not match");
    }

    struct Entry {
        u32 format, at, packed, size, fixupAt, fixupCount, marshallingAt, marshallingCount;
    };
    std::vector<Entry> entries(count);
    u64 arenaSize = 0;
    for (u32 i = 0; i < count; ++i) {
        const u64 e = crcFrom + u64{i} * kSectionEntrySize;
        entries[i] = {readU32(file, e),      readU32(file, e + 4),  readU32(file, e + 8),
                      readU32(file, e + 12), readU32(file, e + 28), readU32(file, e + 32),
                      readU32(file, e + 36), readU32(file, e + 40)};
        const Entry& s = entries[i];
        if (s.format != kFormatStored && s.format != kFormatBitknit) {
            return fail(error, "not a D2R file: section " + std::to_string(i) + " uses compression " +
                                   std::to_string(s.format));
        }
        const u64 onDisk = s.format == kFormatStored ? s.size : s.packed;
        if (s.size && u64{s.at} + onDisk > file.size()) {
            return fail(error, "section " + std::to_string(i) + " runs past the file");
        }
        Section section;
        section.format = s.format;
        section.base = (arenaSize + 31) & ~u64{31};
        section.size = s.size;
        section.fixupCount = s.fixupCount;
        section.marshallingCount = s.marshallingCount;
        sections_.push_back(section);
        arenaSize = section.base + s.size;
    }
    arena_.assign(arenaSize, 0);

    std::string why;
    std::vector<u8> table;
    for (u32 i = 0; i < count; ++i) {
        const Entry& s = entries[i];
        std::span<u8> out(arena_.data() + sections_[i].base, s.size);
        if (s.size) {
            if (s.format == kFormatStored) {
                std::memcpy(out.data(), file.data() + s.at, s.size);
            } else if (!bitknitDecode(file.subspan(s.at, s.packed), out, &why)) {
                return fail(error, "section " + std::to_string(i) + " does not decode: " + why);
            }
        }
        if (s.fixupCount) {
            if (!readTable(file, s.format, s.fixupAt, u64{s.fixupCount} * kFixupSize, table, error)) {
                return false;
            }
            for (u32 k = 0; k < s.fixupCount; ++k) {
                const u32 from = readU32(table, u64{k} * kFixupSize);
                const u32 toSection = readU32(table, u64{k} * kFixupSize + 4);
                const u32 to = readU32(table, u64{k} * kFixupSize + 8);
                if (u64{from} + 8 > s.size || toSection >= count || to > entries[toSection].size) {
                    return fail(error, "section " + std::to_string(i) + " has a fixup out of range");
                }
                fixups_.emplace_back(sections_[i].base + from, sections_[toSection].base + to);
            }
            if (keepTables) {
                fixupTables_.push_back(table);
            }
        } else if (keepTables) {
            fixupTables_.emplace_back();
        }
        // Marshalling only matters for a big-endian file; it is decoded on request.
        if (keepTables) {
            table.clear();
            if (s.marshallingCount &&
                !readTable(file, s.format, s.marshallingAt, u64{s.marshallingCount} * kMarshallingSize,
                           table, error)) {
                return false;
            }
            marshallingTables_.push_back(table);
        }
    }
    std::sort(fixups_.begin(), fixups_.end());

    const u32 typeSection = readU32(file, kInfoAt + 20);
    const u32 typeAt = readU32(file, kInfoAt + 24);
    const u32 objectSection = readU32(file, kInfoAt + 28);
    const u32 objectAt = readU32(file, kInfoAt + 32);
    if (typeSection >= count || objectSection >= count || typeAt >= sections_[typeSection].size ||
        objectAt >= sections_[objectSection].size) {
        return fail(error, "the root reference is out of range");
    }
    rootType_ = sections_[typeSection].base + typeAt;
    rootObject_ = sections_[objectSection].base + objectAt;
    return true;
}

std::span<const u8> GrannyFile::bytes(u64 at, u64 n) const {
    if (!within(at, n)) {
        damaged_ = damaged_ || n != 0;
        return {};
    }
    return std::span<const u8>(arena_.data() + at, n);
}

u64 GrannyFile::ref(u64 slot) const {
    if (slot == kNull) {
        return kNull;
    }
    auto it = std::lower_bound(fixups_.begin(), fixups_.end(), std::pair<u64, u64>{slot, 0});
    return it != fixups_.end() && it->first == slot ? it->second : kNull;
}

std::string_view GrannyFile::str(u64 slot) const {
    const u64 at = ref(slot);
    if (at == kNull || at >= arena_.size()) {
        return {};
    }
    const u8* begin = arena_.data() + at;
    const u8* end = static_cast<const u8*>(std::memchr(begin, 0, arena_.size() - at));
    if (!end) {
        damaged_ = true;
        return {};
    }
    return std::string_view(reinterpret_cast<const char*>(begin), static_cast<std::size_t>(end - begin));
}

GrannyFile::Array GrannyFile::array(u64 slot) const {
    const i32 count = get<i32>(slot);
    Array a;
    a.data = ref(slot + 4);
    a.count = count > 0 && a.data != kNull ? static_cast<u32>(count) : 0;
    return a;
}

GrannyFile::Variant GrannyFile::variant(u64 slot) const {
    return {ref(slot), ref(slot + 8)};
}

GrannyFile::VariantArray GrannyFile::variantArray(u64 slot) const {
    VariantArray a;
    a.type = ref(slot);
    const i32 count = get<i32>(slot + 8);
    a.data = ref(slot + 12);
    a.count = count > 0 && a.data != kNull && a.type != kNull ? static_cast<u32>(count) : 0;
    return a;
}

std::vector<Member> GrannyFile::members(u64 type) const {
    return members(type, 0);
}

std::vector<Member> GrannyFile::members(u64 type, u32 depth) const {
    std::vector<Member> out;
    if (type == kNull || depth > kMaxTypeDepth) {
        damaged_ = damaged_ || depth > kMaxTypeDepth;
        return out;
    }
    u32 offset = 0;
    for (u32 i = 0; i < kMaxMembers; ++i) {
        const u64 at = type + u64{i} * kTypeMemberSize;
        if (!within(at, kTypeMemberSize)) {
            damaged_ = true;
            break;
        }
        Member m;
        m.kind = static_cast<MemberKind>(get<i32>(at));
        if (m.kind == MemberKind::End) {
            break;
        }
        m.name = str(at + 4);
        m.type = ref(at + 12);
        const i32 width = get<i32>(at + 20);
        m.width = width > 0 ? static_cast<u32>(width) : 0;
        const u32 one = m.kind == MemberKind::Inline ? sizeOf(m.type, depth + 1) : kindSize(m.kind);
        if (one == 0 && m.kind != MemberKind::Inline) {
            damaged_ = true;
            break;
        }
        m.offset = offset;
        m.size = one * std::max<u32>(1, m.width);
        offset += m.size;
        out.push_back(m);
    }
    return out;
}

std::optional<Member> GrannyFile::member(u64 type, std::string_view name) const {
    for (const Member& m : members(type)) {
        if (m.name == name) {
            return m;
        }
    }
    return std::nullopt;
}

u32 GrannyFile::sizeOf(u64 type) const {
    return sizeOf(type, 0);
}

u32 GrannyFile::sizeOf(u64 type, u32 depth) const {
    u32 total = 0;
    for (const Member& m : members(type, depth)) {
        total += m.size;
    }
    return total;
}

} // namespace whiteout::models::d2r::detail
