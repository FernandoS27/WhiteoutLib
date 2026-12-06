// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "../sno_defs.h"
#include "binary_types.h"
#include "type_layouts.h"

#include <whiteout/sno/sno_reader.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace whiteout {
namespace sno {
namespace d4 {

namespace {

// v1 (seen in 3.2.3): {typeHash, size} per type.
// v2 (3.3.0): {typeHash, 0, size}, then {typeHash, fieldNameHash, offset} per field.
constexpr u32 kMagicV1 = 0xAABBCCDDu;
constexpr u32 kMagicV2 = 0xAABBCCDEu;

constexpr u32 kDtFixedArray = 2388214534u;
constexpr u32 kDtCharArray = 2175310548u;

struct FileType {
    u32 size = 0;
    std::vector<std::pair<u32, u32>> fields; ///< {name hash, offset}, sorted by hash
};

using FileTypes = std::unordered_map<u32, FileType>;

u32 readU32(std::span<const u8> data, size_t offset) {
    u32 v;
    std::memcpy(&v, data.data() + offset, sizeof(v));
    return v;
}

/// The hash the game keeps in place of a field name.  d4data spells the names
/// it never recovered "unk_<hash>".
u32 nameHashOf(const char* name) {
    if (std::strncmp(name, "unk_", 4) == 0) {
        char* end = nullptr;
        unsigned long const h = std::strtoul(name + 4, &end, 16);
        if (end != name + 4 && *end == '\0')
            return static_cast<u32>(h);
    }
    return fieldNameHash(name);
}

u32 typeSize(u32 typeHash, const sno::SnoTypeRegistry& reg, const FileTypes& file) {
    auto it = file.find(typeHash);
    if (it != file.end() && it->second.size != 0)
        return it->second.size;
    const SnoTypeDef* def = reg.findType(typeHash);
    return def ? def->size : 0;
}

/// Bytes the registry's idea of a field takes, or 0 when it cannot say
/// (variable-size basics).
u32 fieldSize(const SnoFieldDef& f, const sno::SnoTypeRegistry& reg, const FileTypes& file) {
    switch (f.typeHashes[0]) {
    case kDtFixedArray:
        return f.arrayLength > 0 ? typeSize(f.typeHashes[1], reg, file) * f.arrayLength : 0;
    case kDtCharArray:
        return f.arrayLength > 0 ? static_cast<u32>(f.arrayLength) : 0;
    default:
        return typeSize(f.typeHashes[0], reg, file);
    }
}

} // namespace

std::optional<GameTypeLayouts> resolveGameTypeLayouts(std::span<const u8> data,
                                                      const sno::SnoTypeRegistry& reg,
                                                      SnoLayoutReport& report) {
    report = {};
    if (data.size() < 4)
        return std::nullopt;
    u32 const magic = readU32(data, 0);
    if (magic != kMagicV1 && magic != kMagicV2)
        return std::nullopt;
    bool const v2 = magic == kMagicV2;
    size_t const stride = v2 ? 12 : 8;
    report.version = v2 ? 2 : 1;

    FileTypes file;
    for (size_t o = 4; o + stride <= data.size(); o += stride) {
        FileType& t = file[readU32(data, o)];
        u32 const nameHash = v2 ? readU32(data, o + 4) : 0;
        u32 const value = readU32(data, o + stride - 4);
        if (nameHash == 0)
            t.size = value;
        else
            t.fields.emplace_back(nameHash, value);
    }

    GameTypeLayouts out;
    std::vector<u32> offsets;
    for (auto& [hash, ft] : file) {
        ++report.types;
        const SnoTypeDef* def = reg.findType(hash);
        if (!def || def->isBasic) {
            ++report.unknownTypes;
            continue;
        }
        if (ft.size == 0)
            continue;
        std::sort(ft.fields.begin(), ft.fields.end());
        offsets.clear();
        for (auto& [nameHash, offset] : ft.fields)
            offsets.push_back(offset);
        std::sort(offsets.begin(), offsets.end());

        auto fields = reg.fields(*def);
        GameTypeLayout layout{ft.size, {}};
        layout.fieldOffsets.reserve(fields.size());
        bool differs = ft.size != def->size;
        u32 named = 0;
        for (const SnoFieldDef& f : fields) {
            i32 offset = f.offset;
            if (v2) {
                u32 const h = nameHashOf(reg.fieldName(f));
                auto it =
                    std::lower_bound(ft.fields.begin(), ft.fields.end(), std::pair<u32, u32>{h, 0});
                if (it != ft.fields.end() && it->first == h) {
                    offset = static_cast<i32>(it->second);
                    ++named;
                } else {
                    offset = -1; // the game no longer has it
                }
            }
            if (offset >= 0) {
                // A field whose registry type overruns the game's next field
                // (or the struct) has changed type: reading it would misparse.
                auto next = std::upper_bound(offsets.begin(), offsets.end(), u32(offset));
                u32 const end = next != offsets.end() ? *next : ft.size;
                u32 const need = fieldSize(f, reg, file);
                if (need != 0 && u32(offset) + need > end)
                    offset = -1;
            }
            if (offset < 0)
                ++report.droppedFields;
            else if (offset != f.offset)
                ++report.movedFields;
            differs |= offset != f.offset;
            layout.fieldOffsets.push_back(offset);
        }
        report.unnamedFields += static_cast<u32>(ft.fields.size()) - named;
        if (differs) {
            report.changedTypes.emplace_back(reg.typeName(*def));
            out.types.emplace(hash, std::move(layout));
        }
    }
    std::sort(report.changedTypes.begin(), report.changedTypes.end());
    return out;
}

} // namespace d4
} // namespace sno
} // namespace whiteout
