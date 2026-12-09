// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/sno/sno_reader.h>
#include "d3/sno_defs.h"
#include "d4/binary_types.h"
#include "d4/sno_defs.h"
#include "d4/type_layouts.h"

#include "../common/binary_reader.h"
#include "../common/streams.h"

#include <algorithm>
#include <cstring>
#include <istream>

namespace whiteout {
namespace sno {

// ============================================================================
// Helpers
// ============================================================================

using common::BinaryReader;
using common::span_streambuf;

/// Read a trivially-copyable value at an absolute offset.
template <common::BinaryBlob T>
static T readAt(BinaryReader& r, size_t offset) {
    r.setPosition(static_cast<u32>(offset));
    return r.read<T>();
}

// Well-known basic type hashes (from definitions.json)
namespace TypeHash {
constexpr u32 DT_NULL = 1028442418;
constexpr u32 DT_BYTE = 1028015787;
constexpr u32 DT_WORD = 1028759507;
constexpr u32 DT_ENUM = 1028111660;
constexpr u32 DT_INT = 2764320258;
constexpr u32 DT_UINT = 1028680983;
constexpr u32 DT_FLOAT = 3864020909;
constexpr u32 DT_INT64 = 3867655596;
constexpr u32 DT_LONGENUM = 2586312668; // D4 3.3.0+: an 8-byte enum
constexpr u32 DT_ACD_NETWORK_NAME = 2866333320;
constexpr u32 DT_SHARED_SERVER_DATA_ID = 3045283369;
constexpr u32 DT_SNO = 2764331143;
constexpr u32 DT_SNO_NAME = 3339108615;
constexpr u32 DT_GBID = 1028170061;
constexpr u32 DT_STARTLOC_NAME = 2193642883;
constexpr u32 DT_CSTRING = 3846829457;
constexpr u32 DT_CHARARRAY = 2175310548;
constexpr u32 DT_STRING_FORMULA = 2450313795;
constexpr u32 DT_RGBACOLOR = 2384880434;
constexpr u32 DT_RGBACOLORVALUE = 3212271855;
constexpr u32 DT_BCVEC2I = 1931092405;
constexpr u32 DT_VECTOR2D = 3124492544;
constexpr u32 DT_VECTOR3D = 3124492577;
constexpr u32 DT_VECTOR4D = 3124492610;
constexpr u32 DT_OPTIONAL = 3121633597;
constexpr u32 DT_RANGE = 3877855748;
constexpr u32 DT_FIXEDARRAY = 2388214534;
constexpr u32 DT_TAGMAP = 3493213809;
constexpr u32 DT_VARIABLEARRAY = 3244749660;
constexpr u32 DT_POLYMORPHIC_VARIABLEARRAY = 1683664497;
constexpr u32 DT_BINDABLEPROPERTY = 322094989;
} // namespace TypeHash

// ============================================================================
// Forward declaration of the recursive reader
// ============================================================================

enum class SnoFormat { D3, D4 };

struct ReadCtx {
    BinaryReader& reader;            // Reader over the payload (from offset 16)
    BinaryReader* payloadDataReader; // Reader over external payload data (nullptr if none)
    const SnoTypeRegistry& reg;
    SnoFormat format = SnoFormat::D4;
    size_t payloadSize = 0;     // Total payload buffer size
    size_t payloadDataSize = 0; // Total external payload buffer size
    size_t readLength = 0;      // Tracks bytes consumed
    /// D4: the game's own type layouts, when the caller loaded them.
    const d4::GameTypeLayouts* layouts = nullptr;
    /// D4: the caller's counters, or nullptr.
    SnoReadDiagnostics* diag = nullptr;

    /// Create a child context with readLength reset to 0.
    ReadCtx sub() const {
        return {reader, payloadDataReader, reg, format, payloadSize, payloadDataSize, 0, layouts, diag};
    }
    /// Create a child context that reads from the external payload buffer.
    ReadCtx forExternalPayload() const {
        return {*payloadDataReader, payloadDataReader, reg, format, payloadDataSize,
                payloadDataSize,    0,                 layouts, diag};
    }
};

/// Count a D4 descriptor and whether its 8 pointer bytes drifted off zero.
static void countDescriptor(const ReadCtx& ctx, size_t offset, u64 SnoReadDiagnostics::*seen,
                            u64 SnoReadDiagnostics::*drift) {
    if (!ctx.diag || ctx.format != SnoFormat::D4 || offset + 8 > ctx.payloadSize)
        return;
    ++(ctx.diag->*seen);
    if (readAt<u64>(ctx.reader, offset) != 0)
        ++(ctx.diag->*drift);
}

/// Count a polymorphic table and whether its `count` × 8 runtime slots are all zero.
static void countPolyTable(const ReadCtx& ctx, size_t offset, i32 count) {
    if (!ctx.diag)
        return;
    ++ctx.diag->polyTables;
    for (i32 k = 0; k < count; ++k) {
        size_t const at = offset + static_cast<size_t>(k) * 8;
        if (at + 8 > ctx.payloadSize || readAt<u64>(ctx.reader, at) != 0) {
            ++ctx.diag->polyTablesNonzero;
            return;
        }
    }
}

static SnoValue readStructure(ReadCtx& ctx, const u32 typeHashes[3], size_t offset,
                              const SnoFieldDef* field);

// ============================================================================
// Alignment of a tag-map value
// ============================================================================

static size_t getTypeAlignment(const SnoTypeRegistry& reg, const u32 typeHashes[3],
                               SnoFormat format, bool inStruct);

/// Build the sub-type triple {typeHashes[1], typeHashes[2], DT_NULL}.
static void subTypeHashes(const u32 typeHashes[3], u32 out[3]) {
    out[0] = typeHashes[1];
    out[1] = typeHashes[2];
    out[2] = TypeHash::DT_NULL;
}

/// Does this header word look like a D4 format hash rather than a D3 version?
///
/// D3 and D4 put different things in the same header slot: D3 stores a small
/// struct version that increments per layout change (`data/d3_group_versions.json`
/// records the full shipped range, 15..2456), while D4 stores a hash.  The smallest D4 format hash
/// across both the compiled registry and the tables recovered from the client is 419536, so 0xFFFF
/// sits well clear of D3 (at most 2456) and six times below the D4 floor.  parse() sends a nonzero
/// word at or below it to the D3 reader.
static bool isD4FormatHash(u32 formatHash) {
    return formatHash > 0xFFFFu;
}

/// Check whether a field carries external payload data.  D4 only -- see below.
///
/// D3: these bits do NOT mean "payload".  In the D3 engine (2.6.2 Switch,
/// sub_7100612560) the upper field flags are conditional-serialization
/// gate/polarity *pairs*: bit 20 gates a runtime condition whose expected value
/// is bit 21, bit 22 gates a second condition whose expected value is bit 23,
/// bit 24 gates a third.  A field is included only when the conditions hold.
/// That is why 0x700000 appears on 300 D3 fields across 81 types, including
/// plain GBID fields such as ItemType+0.  Applying the D4 test to D3 made 76
/// variable-array fields -- among them Appearance+136, a SubObject array --
/// report an external marker instead of their contents.
///
/// D3 also has no external payload file: its payload bytes live in the same
/// buffer immediately after the struct image, and the engine reads them with the
/// same Read(stream, offset, size, dst) it uses for the struct itself.  So the D3
/// path must fall through to the normal in-buffer read.
///
/// D4: both 0x200000 and 0x400000 put an array's bytes in the payload file.
/// They differ only in who reads them: the generic loader for 0x200000, the
/// owning subsystem in one bulk read for 0x400000 (`ptChunkVertices`,
/// `pdwChunkIndices`, `pShaderData`).  0x400000 also marks the runtime-only
/// `DT_INT64` pointers, but only the two array cases below ask.
/// See docs/D4 Specs/APP_ANI_PAYLOAD_NOTES.md section 3.
static bool isExternalField(const SnoFieldDef* field, SnoFormat format) {
    if (format != SnoFormat::D4)
        return false;
    return field && (field->flags & 0x600000);
}

/// Read a serialized size word.  D4 keeps a "borrowed buffer" flag in bit 31
/// (`dwSizeAndFlags`); D3 never sets it.
static i32 readSizeWord(BinaryReader& reader) {
    return static_cast<i32>(reader.read<u32>() & 0x7FFFFFFFu);
}

/// Does [offset, offset + size) fit in a buffer of `total` bytes?
static bool fitsIn(i32 offset, i32 size, size_t total) {
    return offset >= 0 && size >= 0 &&
           static_cast<size_t>(offset) + static_cast<size_t>(size) <= total;
}

/// Read a trivially-copyable value, advance readLength, return SnoValue.
template <typename T>
static SnoValue readSimple(ReadCtx& ctx, size_t offset) {
    ctx.readLength += sizeof(T);
    return SnoValue(readAt<T>(ctx.reader, offset));
}

/// Read an integer value with optional bool promotion, advance readLength.
template <typename T>
static SnoValue readInt(ReadCtx& ctx, size_t offset, const SnoFieldDef* field) {
    ctx.readLength += sizeof(T);
    return readIntValue<T>(ctx.reader, offset, field);
}

/// The alignment a tag-map value is padded to.  A bare pointer holder (array,
/// string, map) is written as four u32 words and aligns to 4.  A struct is
/// written as its memory image, so in D4 one holding a pointer aligns to 8,
/// as C++ lays it out (InterpolationPathHeader is 40 bytes).  d4data's
/// parse.js used 4 inside structs too, which misplaced every value after the
/// first path in 3.3.0 Weather files.  D3 keeps that rule.
static size_t getBasicTypeAlignment(const SnoTypeDef* typeDef, const u32 typeHashes[3],
                                    const SnoTypeRegistry& reg, SnoFormat format, bool inStruct) {
    bool const d4 = format == SnoFormat::D4;
    switch (typeDef->hash) {
    case TypeHash::DT_POLYMORPHIC_VARIABLEARRAY:
    case TypeHash::DT_STRING_FORMULA:
    case TypeHash::DT_VARIABLEARRAY:
    case TypeHash::DT_TAGMAP:
    case TypeHash::DT_CSTRING:
        return d4 && inStruct ? 8 : 4;
    case TypeHash::DT_CHARARRAY:
        return 1;
    case TypeHash::DT_FIXEDARRAY:
    case TypeHash::DT_OPTIONAL:
    case TypeHash::DT_RANGE: {
        u32 sub[3];
        subTypeHashes(typeHashes, sub);
        return getTypeAlignment(reg, sub, format, inStruct);
    }
    case TypeHash::DT_SNO_NAME:
        return 4;
    case TypeHash::DT_BINDABLEPROPERTY:
        return 8;
    case TypeHash::DT_VECTOR2D:
    case TypeHash::DT_VECTOR3D:
    case TypeHash::DT_VECTOR4D:
    case TypeHash::DT_BCVEC2I:
    case TypeHash::DT_RGBACOLORVALUE:
        if (d4)
            return 4;
        [[fallthrough]];
    default:
        return typeDef->size > 0 ? typeDef->size : 4;
    }
}

static size_t getTypeAlignment(const SnoTypeRegistry& reg, const u32 typeHashes[3],
                               SnoFormat format, bool inStruct) {
    auto* typeDef = reg.findType(typeHashes[0]);
    if (!typeDef)
        return 4;

    if (typeDef->isBasic) {
        return getBasicTypeAlignment(typeDef, typeHashes, reg, format, inStruct);
    }

    // Complex type: max alignment of all fields
    auto fields = reg.fields(*typeDef);
    if (fields.empty())
        return 4;

    size_t maxAlign = 1;
    for (auto& f : fields) {
        maxAlign = std::max(maxAlign, getTypeAlignment(reg, f.typeHashes, format, true));
    }
    return maxAlign;
}

// ============================================================================
// Typed-array helpers — bulk-read homogeneous basic-type arrays
// ============================================================================

/// Returns the fixed byte size for a basic type eligible for SnoArray,
/// or 0 if the type is not eligible (complex type, has sentinel null values,
/// or the field might promote elements to bool).
static size_t typedArrayElemSize(u32 elemTypeHash, const SnoFieldDef* field) {
    const bool maybeBool = field && field->serializedBitCount == 1;
    switch (elemTypeHash) {
    case TypeHash::DT_BYTE:
        return maybeBool ? 0 : 1;
    case TypeHash::DT_WORD:
        return maybeBool ? 0 : 2;
    case TypeHash::DT_INT:
        return maybeBool ? 0 : 4;
    case TypeHash::DT_ENUM:
        return 4;
    case TypeHash::DT_UINT:
        return maybeBool ? 0 : 4;
    case TypeHash::DT_FLOAT:
        return 4;
    case TypeHash::DT_VECTOR2D:
        return 8;
    case TypeHash::DT_VECTOR3D:
        return 12;
    case TypeHash::DT_VECTOR4D:
        return 16;
    case TypeHash::DT_BCVEC2I:
        return 8;
    case TypeHash::DT_RGBACOLOR:
        return 4;
    case TypeHash::DT_RGBACOLORVALUE:
        return 16;
    default:
        return 0;
    }
}

/// Bulk-read `count` elements of a homogeneous basic type into a SnoArray.
static SnoArray readTypedArrayFromBuf(BinaryReader& reader, size_t off, size_t count,
                                      u32 elemTypeHash) {
    reader.setPosition(static_cast<u32>(off));
    switch (elemTypeHash) {
    case TypeHash::DT_BYTE:
        return SnoArray(reader.read<std::vector<u8>>(count));
    case TypeHash::DT_WORD:
        return SnoArray(reader.read<std::vector<u16>>(count));
    case TypeHash::DT_INT:
    case TypeHash::DT_ENUM:
        return SnoArray(reader.read<std::vector<i32>>(count));
    case TypeHash::DT_UINT:
        return SnoArray(reader.read<std::vector<u32>>(count));
    case TypeHash::DT_FLOAT:
        return SnoArray(reader.read<std::vector<f32>>(count));
    case TypeHash::DT_VECTOR2D:
        return SnoArray(reader.read<std::vector<SnoVec2>>(count));
    case TypeHash::DT_VECTOR3D:
        return SnoArray(reader.read<std::vector<SnoVec3>>(count));
    case TypeHash::DT_VECTOR4D:
        return SnoArray(reader.read<std::vector<SnoVec4>>(count));
    case TypeHash::DT_BCVEC2I:
        return SnoArray(reader.read<std::vector<SnoIVec2>>(count));
    case TypeHash::DT_RGBACOLOR:
        return SnoArray(reader.read<std::vector<SnoColor>>(count));
    case TypeHash::DT_RGBACOLORVALUE:
        return SnoArray(reader.read<std::vector<SnoColorF>>(count));
    default:
        return SnoArray();
    }
}

// ============================================================================
// Helpers for common reader patterns
// ============================================================================

static SnoValue emptyArray() {
    return SnoValue(SnoArray(std::vector<SnoValue>{}));
}

/// Translate a `SnoGroup` (whose values are Diablo IV's, per sno_types.h) into
/// the Diablo III group id used to key the D3 registry.
///
/// The two games agree on almost every id, which is why casting has worked so
/// far, but they do diverge.  PhysMesh is group 30 in D4 and group 61 in D3
/// (confirmed against the D3 2.6.2 group-handler registry, where the descriptor
/// registered as "PhysMesh" carries groupId 61; nothing is registered at 30).
/// Casting straight through therefore looked up a group D3 does not have, so
/// every .phm file failed to resolve a root type and parsed as nullopt.
///
/// Applied on the D3 path only -- D4 lookups keep using the raw enum value.
static u32 toD3GroupId(SnoGroup group) {
    switch (group) {
    case SnoGroup::PhysMesh:
        return 61; // D4 = 30, D3 = 61
    default:
        return static_cast<u32>(group);
    }
}

static SnoValue makeExternalMarker(i32 dataOffset, i32 dataSize, i32 dataCount = -1) {
    SnoObject ext;
    ext["__external__"] = SnoValue(true);
    ext["dataOffset"] = SnoValue(dataOffset);
    ext["dataSize"] = SnoValue(dataSize);
    if (dataCount >= 0)
        ext["dataCount"] = SnoValue(dataCount);
    return SnoValue(std::move(ext));
}

template <typename T>
static SnoValue readIntValue(BinaryReader& reader, size_t offset, const SnoFieldDef* field) {
    T v = readAt<T>(reader, offset);
    if (field && field->serializedBitCount == 1)
        return SnoValue(static_cast<bool>(v));
    return SnoValue(v);
}

static SnoArray readElementLoop(const ReadCtx& parentCtx, const u32 sub[3], size_t off,
                                i32 remaining, const SnoFieldDef* field) {
    std::vector<SnoValue> arr;
    while (remaining > 0) {
        ReadCtx subCtx = parentCtx.sub();
        arr.push_back(readStructure(subCtx, sub, off, field));
        if (subCtx.readLength < 1)
            break;
        off += subCtx.readLength;
        remaining -= static_cast<i32>(subCtx.readLength);
    }
    return SnoArray(std::move(arr));
}

/// Offset of `PolymorphicBase.dwType` within an element, or -1 when the
/// registry has no polymorphic base (D3).  D4 puts a vtable slot first, so
/// it is +8 in 3.3.0; the game's layouts win when loaded.
static i32 polyTypeOffset(const ReadCtx& ctx) {
    constexpr u32 kPolyBaseHash = 0x5d4bac71;
    auto* base = ctx.reg.findType(kPolyBaseHash);
    if (!base)
        return -1;
    auto fields = ctx.reg.fields(*base);
    for (size_t i = 0; i < fields.size(); ++i) {
        if (std::strcmp(ctx.reg.fieldName(fields[i]), "dwType") != 0)
            continue;
        if (ctx.layouts) {
            auto it = ctx.layouts->types.find(kPolyBaseHash);
            if (it != ctx.layouts->types.end() && i < it->second.fieldOffsets.size())
                return it->second.fieldOffsets[i];
        }
        return fields[i].offset;
    }
    return -1;
}

/// Each element is its own subtype, back to back at that subtype's size.
static SnoArray readPolyElements(const ReadCtx& parentCtx, u32 baseTypeHash, size_t off,
                                 i32 remaining, i32 count, const SnoFieldDef* field) {
    i32 const typeAt = polyTypeOffset(parentCtx);
    SnoReadDiagnostics* const diag = parentCtx.diag;
    std::vector<SnoValue> arr(static_cast<size_t>(count));
    for (i32 i = 0; i < count && remaining > 0; ++i) {
        u32 polyTypeHash = baseTypeHash;
        bool known = true;
        u32 dwType = 0;
        if (typeAt >= 0 && off + static_cast<size_t>(typeAt) + 4 <= parentCtx.payloadSize) {
            dwType = readAt<u32>(parentCtx.reader, off + static_cast<size_t>(typeAt));
            if (dwType != 0 && parentCtx.reg.findType(dwType))
                polyTypeHash = dwType;
            else if (dwType != 0)
                known = false;
        } else if (diag && typeAt >= 0) {
            ++diag->outOfBounds;
        }
        if (diag) {
            ++diag->polyElements;
            auto* baseDef = parentCtx.reg.findType(baseTypeHash);
            std::string const baseName = baseDef ? parentCtx.reg.typeName(*baseDef) : "?";
            if (!known) {
                ++diag->unknownSubtypes[dwType];
            } else if (dwType == 0) {
                ++diag->baseTypeFallbacks[baseName];
            } else {
                auto* subDef = parentCtx.reg.findType(polyTypeHash);
                ++diag->subtypes[baseName + "/" + parentCtx.reg.typeName(*subDef)];
            }
        }
        u32 polySub[3] = {polyTypeHash, baseTypeHash, TypeHash::DT_NULL};
        ReadCtx subCtx = parentCtx.sub();
        arr[i] = readStructure(subCtx, polySub, off, field);
        // An unknown subtype's size is unknown too: the elements after it cannot be found.
        if (subCtx.readLength < 1 || !known)
            break;
        off += subCtx.readLength;
        remaining -= static_cast<i32>(subCtx.readLength);
    }
    return SnoArray(std::move(arr));
}

/// Read variable array elements, trying a bulk typed read first.
static SnoValue readVarArray(const ReadCtx& arrCtx, const u32 sub[3], size_t off, i32 dataSize,
                             const SnoFieldDef* field) {
    size_t const elemSz = typedArrayElemSize(sub[0], field);
    if (elemSz > 0) {
        size_t const count = static_cast<size_t>(dataSize) / elemSz;
        return SnoValue(readTypedArrayFromBuf(arrCtx.reader, off, count, sub[0]));
    }
    return SnoValue(readElementLoop(arrCtx, sub, off, dataSize, field));
}

// ============================================================================
// Basic type readers
// ============================================================================

static SnoValue readBasicType(ReadCtx& ctx, u32 typeHash, const u32 typeHashes[3], size_t offset,
                              const SnoFieldDef* field) {
    auto& reader = ctx.reader;

    switch (typeHash) {

    // -- Scalar integers (with optional bool promotion) --
    case TypeHash::DT_BYTE:
        return readInt<u8>(ctx, offset, field);
    case TypeHash::DT_WORD:
        return readInt<u16>(ctx, offset, field);
    case TypeHash::DT_INT:
        return readInt<i32>(ctx, offset, field);
    case TypeHash::DT_UINT:
        return readInt<u32>(ctx, offset, field);
    case TypeHash::DT_INT64:
        return readInt<i64>(ctx, offset, field);
    case TypeHash::DT_LONGENUM:
        return readSimple<i64>(ctx, offset);

    // -- Simple fixed-size scalars --
    case TypeHash::DT_ENUM:
        return readSimple<i32>(ctx, offset);
    case TypeHash::DT_FLOAT:
        return readSimple<f32>(ctx, offset);
    case TypeHash::DT_STARTLOC_NAME:
        return readSimple<u32>(ctx, offset);
    case TypeHash::DT_ACD_NETWORK_NAME:
    case TypeHash::DT_SHARED_SERVER_DATA_ID:
        return readSimple<u64>(ctx, offset);

    // -- DT_SNO --
    case TypeHash::DT_SNO: {
        ctx.readLength += 4;
        i32 const raw = readAt<i32>(reader, offset);
        if (raw == -1 || raw == 0 || raw == static_cast<i32>(0xFFFFFFFF))
            return SnoValue();
        return SnoValue(SnoRef{field ? field->group : -1, raw});
    }

    // -- DT_SNO_NAME --
    case TypeHash::DT_SNO_NAME: {
        ctx.readLength += 8;
        reader.setPosition(static_cast<u32>(offset));
        i32 group = reader.read<i32>();
        i32 const raw = reader.read<i32>();
        if (raw == -1 || raw == 0 || raw == static_cast<i32>(0xFFFFFFFF))
            return SnoValue();
        if (group == 0 && field)
            group = field->group;
        return SnoValue(SnoRef{group, raw});
    }

    // -- DT_GBID --
    case TypeHash::DT_GBID: {
        ctx.readLength += 4;
        u32 const raw = readAt<u32>(reader, offset);
        if (raw == 0xFFFFFFFF)
            return SnoValue();
        return SnoValue(SnoGbid{field ? field->group : -1, raw});
    }

    // -- DT_CSTRING --
    case TypeHash::DT_CSTRING: {
        ctx.readLength += 16;
        reader.setPosition(static_cast<u32>(offset + 8));
        i32 const stringOffset = reader.read<i32>();
        i32 const stringSize = readSizeWord(reader);
        if (stringSize < 1 || stringOffset < 1 ||
            !fitsIn(stringOffset, stringSize, ctx.payloadSize))
            return SnoValue(std::string{});
        reader.setPosition(static_cast<u32>(stringOffset));
        return SnoValue(reader.readString(static_cast<size_t>(stringSize), true));
    }

    // -- DT_CHARARRAY --
    case TypeHash::DT_CHARARRAY: {
        i32 const arrLen = field ? field->arrayLength : 0;
        if (arrLen <= 0)
            return SnoValue(std::string{});
        ctx.readLength += static_cast<size_t>(arrLen);
        reader.setPosition(static_cast<u32>(offset));
        return SnoValue(reader.readString(static_cast<size_t>(arrLen), true));
    }

    // -- DT_STRING_FORMULA --
    case TypeHash::DT_STRING_FORMULA: {
        ctx.readLength += 32;
        reader.setPosition(static_cast<u32>(offset + 8));
        i32 const formulaOffset = reader.read<i32>();
        i32 const formulaSize = readSizeWord(reader);
        if (formulaSize <= 0 || formulaOffset <= 0 ||
            !fitsIn(formulaOffset, formulaSize, ctx.payloadSize))
            return SnoValue(std::string{});
        reader.setPosition(static_cast<u32>(formulaOffset));
        return SnoValue(reader.readString(static_cast<size_t>(formulaSize), true));
    }

    // -- Geometric / color types --
    case TypeHash::DT_RGBACOLOR:
        return readSimple<SnoColor>(ctx, offset);
    case TypeHash::DT_RGBACOLORVALUE:
        return readSimple<SnoColorF>(ctx, offset);
    case TypeHash::DT_BCVEC2I:
        return readSimple<SnoIVec2>(ctx, offset);
    case TypeHash::DT_VECTOR2D:
        return readSimple<SnoVec2>(ctx, offset);
    case TypeHash::DT_VECTOR3D:
        return readSimple<SnoVec3>(ctx, offset);
    case TypeHash::DT_VECTOR4D:
        return readSimple<SnoVec4>(ctx, offset);

    // -- DT_OPTIONAL --
    case TypeHash::DT_OPTIONAL: {
        u32 sub[3];
        subTypeHashes(typeHashes, sub);
        ReadCtx subCtx = ctx.sub();
        SnoValue value = readStructure(subCtx, sub, offset, field);
        i32 const present = readAt<i32>(reader, offset);
        ctx.readLength += 4;
        return present ? std::move(value) : SnoValue();
    }

    // -- DT_RANGE --
    case TypeHash::DT_RANGE: {
        u32 sub[3];
        subTypeHashes(typeHashes, sub);
        ReadCtx subCtx = ctx.sub();
        SnoValue v1 = readStructure(subCtx, sub, offset, field);
        SnoValue v2 = readStructure(subCtx, sub, offset + subCtx.readLength, field);
        ctx.readLength += subCtx.readLength;
        SnoObject range;
        range["rangeValue1"] = std::move(v1);
        range["rangeValue2"] = std::move(v2);
        return SnoValue(std::move(range));
    }

    // -- DT_FIXEDARRAY --
    case TypeHash::DT_FIXEDARRAY: {
        i32 const arrLen = field ? field->arrayLength : 0;
        if (arrLen <= 0)
            return emptyArray();
        u32 sub[3];
        subTypeHashes(typeHashes, sub);

        // D3: fixed byte arrays are null-terminated strings
        if (ctx.format == SnoFormat::D3 && sub[0] == TypeHash::DT_BYTE) {
            size_t const len = static_cast<size_t>(arrLen);
            ctx.readLength += len;
            reader.setPosition(static_cast<u32>(offset));
            return SnoValue(reader.readString(len, true));
        }

        // Try typed array for homogeneous basic types
        size_t const elemSz = typedArrayElemSize(sub[0], field);
        if (elemSz > 0) {
            size_t const n = static_cast<size_t>(arrLen);
            if (offset + n * elemSz <= ctx.payloadSize) {
                ctx.readLength += n * elemSz;
                return SnoValue(readTypedArrayFromBuf(reader, offset, n, sub[0]));
            }
        }

        std::vector<SnoValue> arr;
        arr.reserve(static_cast<size_t>(arrLen));
        ReadCtx subCtx = ctx.sub();
        for (i32 i = 0; i < arrLen; ++i) {
            arr.push_back(readStructure(subCtx, sub, offset + subCtx.readLength, field));
        }
        ctx.readLength += subCtx.readLength;
        return SnoValue(SnoArray(std::move(arr)));
    }

    // -- DT_VARIABLEARRAY --
    case TypeHash::DT_VARIABLEARRAY: {
        ctx.readLength += 16;
        // D3 layout: {dataOffset(4), dataSize(4), 0(4), 0(4)}
        // D4 layout: {0(4), 0(4), dataOffset(4), dataSize(4)}
        size_t const descOff = (ctx.format == SnoFormat::D3) ? offset : offset + 8;
        countDescriptor(ctx, offset, &SnoReadDiagnostics::arrayDescriptors,
                        &SnoReadDiagnostics::arrayDrift);
        reader.setPosition(static_cast<u32>(descOff));
        i32 const dataOffset = reader.read<i32>();
        i32 const dataSize = readSizeWord(reader);

        u32 sub[3];
        subTypeHashes(typeHashes, sub);

        if (isExternalField(field, ctx.format)) {
            if (ctx.payloadDataReader && dataSize > 0 &&
                fitsIn(dataOffset, dataSize, ctx.payloadDataSize))
                return readVarArray(ctx.forExternalPayload(), sub, static_cast<size_t>(dataOffset),
                                    dataSize, field);
            if (ctx.diag && dataSize > 0)
                ++(ctx.payloadDataReader ? ctx.diag->outOfBounds : ctx.diag->externalWithoutPayload);
            return makeExternalMarker(dataOffset, dataSize);
        }

        if (dataSize < 1 || dataOffset < 1 || !fitsIn(dataOffset, dataSize, ctx.payloadSize)) {
            if (ctx.diag && dataSize > 0 && dataOffset > 0)
                ++ctx.diag->outOfBounds;
            return emptyArray();
        }

        return readVarArray(ctx, sub, static_cast<size_t>(dataOffset), dataSize, field);
    }

    // -- DT_POLYMORPHIC_VARIABLEARRAY --
    case TypeHash::DT_POLYMORPHIC_VARIABLEARRAY: {
        ctx.readLength += 24;
        countDescriptor(ctx, offset, &SnoReadDiagnostics::polyDescriptors,
                        &SnoReadDiagnostics::polyDrift);
        reader.setPosition(static_cast<u32>(offset + 8));
        i32 const dataOffset = reader.read<i32>();
        i32 const dataSize = readSizeWord(reader);
        i32 const dataCount = reader.read<i32>();
        // The block starts with an 8-byte table entry per element, so the
        // count is bounded by the block before it sizes anything.
        bool const tableFits = dataCount > 0 && static_cast<i64>(dataCount) * 8 <= dataSize;

        if (isExternalField(field, ctx.format)) {
            if (ctx.payloadDataReader && tableFits &&
                fitsIn(dataOffset, dataSize, ctx.payloadDataSize)) {
                ReadCtx ext = ctx.forExternalPayload();
                countPolyTable(ext, static_cast<size_t>(dataOffset), dataCount);
                size_t const off =
                    static_cast<size_t>(dataOffset) + static_cast<size_t>(dataCount) * 8;
                i32 const remaining = dataSize - dataCount * 8;
                return SnoValue(
                    readPolyElements(ext, typeHashes[1], off, remaining, dataCount, field));
            }
            if (ctx.diag && dataSize > 0)
                ++(ctx.payloadDataReader ? ctx.diag->outOfBounds : ctx.diag->externalWithoutPayload);
            return makeExternalMarker(dataOffset, dataSize, dataCount);
        }

        if (dataSize < 1 || dataCount < 1 || dataOffset < 1 || !tableFits ||
            !fitsIn(dataOffset, dataSize, ctx.payloadSize)) {
            if (ctx.diag && dataSize > 0 && dataOffset > 0)
                ++ctx.diag->outOfBounds;
            return emptyArray();
        }

        countPolyTable(ctx, static_cast<size_t>(dataOffset), dataCount);
        size_t const off = static_cast<size_t>(dataOffset) + static_cast<size_t>(dataCount) * 8;
        i32 const remaining = dataSize - dataCount * 8;
        return SnoValue(readPolyElements(ctx, typeHashes[1], off, remaining, dataCount, field));
    }

    // -- DT_TAGMAP --
    case TypeHash::DT_TAGMAP: {
        ctx.readLength += 16;
        // D3 layout: {dataOffset(4), dataSize(4), 0(4), 0(4)}
        // D4 layout: {0(4), 0(4), dataOffset(4), dataSize(4)}
        size_t const tmDescOff = (ctx.format == SnoFormat::D3) ? offset : offset + 8;
        countDescriptor(ctx, offset, &SnoReadDiagnostics::mapDescriptors,
                        &SnoReadDiagnostics::mapDrift);
        reader.setPosition(static_cast<u32>(tmDescOff));
        i32 const dataOffset = reader.read<i32>();
        i32 const dataSize = readSizeWord(reader);

        if (dataSize < 1 || dataOffset < 1)
            return SnoValue(SnoObject{});
        if (!fitsIn(dataOffset, dataSize, ctx.payloadSize)) {
            if (ctx.diag)
                ++ctx.diag->outOfBounds;
            return SnoValue(SnoObject{});
        }

        size_t doff = static_cast<size_t>(dataOffset);
        size_t const dataEnd = doff + static_cast<size_t>(dataSize);
        if (ctx.diag)
            ++ctx.diag->tagMaps;

        i32 const dataCount = readAt<i32>(reader, doff);
        doff += 4;
        if (dataCount < 0 || static_cast<i64>(dataCount) * 8 > dataSize - 4) {
            if (ctx.diag)
                ++ctx.diag->tagMapsUnclosed;
            return SnoValue(SnoObject{});
        }

        // D4: the map's subtype (`...OptionalFieldMapDefaults`) is a struct of
        // every key the map may hold.  An entry takes its name, SNO group,
        // array length and bool flag from the field its key hashes to.
        std::span<const SnoFieldDef> keyFields;
        if (ctx.format == SnoFormat::D4) {
            auto* keysType = ctx.reg.findType(typeHashes[1]);
            if (keysType && !keysType->isBasic)
                keyFields = ctx.reg.fields(*keysType);
        }

        // Step 1: read field info (names and types)
        struct TagField {
            u32 nameHash;
            u32 typeHashes[3];
            const SnoFieldDef* def = nullptr;
            std::string name;
        };
        std::vector<TagField> tagFields(static_cast<size_t>(dataCount));
        for (i32 i = 0; i < dataCount; ++i) {
            reader.setPosition(static_cast<u32>(doff));
            tagFields[i].nameHash = reader.read<u32>();
            tagFields[i].typeHashes[0] = reader.read<u32>();
            tagFields[i].typeHashes[1] = TypeHash::DT_NULL;
            tagFields[i].typeHashes[2] = TypeHash::DT_NULL;
            doff += 8;

            // Read additional type hashes if flagged
            for (int ti = 0; ti < 2; ++ti) {
                auto* ft = ctx.reg.findType(tagFields[i].typeHashes[ti]);
                if (!ft || !(ft->flags & 0x8000))
                    break;
                if (ti >= 1 && tagFields[i].typeHashes[0] == TypeHash::DT_BINDABLEPROPERTY &&
                    tagFields[i].typeHashes[1] == TypeHash::DT_CSTRING)
                    break;
                tagFields[i].typeHashes[ti + 1] = reader.read<u32>();
                doff += 4;
            }

            for (const SnoFieldDef& kf : keyFields) {
                if (d4::registryFieldHash(ctx.reg.fieldName(kf)) == tagFields[i].nameHash) {
                    tagFields[i].def = &kf;
                    break;
                }
            }
            if (tagFields[i].def) {
                tagFields[i].name = ctx.reg.fieldName(*tagFields[i].def);
            } else {
                char nameBuf[32];
                std::snprintf(nameBuf, sizeof(nameBuf), "field_%08x", tagFields[i].nameHash);
                tagFields[i].name = nameBuf;
            }
        }

        // Step 2: read values, each at its type's alignment
        SnoObject obj;
        i32 i = 0;
        for (; i < dataCount; ++i) {
            size_t const reqAlign =
                getTypeAlignment(ctx.reg, tagFields[i].typeHashes, ctx.format, false);
            size_t const curAlign = doff % reqAlign;
            if (curAlign)
                doff += reqAlign - curAlign;
            if (doff >= dataEnd)
                break;

            SnoFieldDef tmField{};
            if (tagFields[i].def)
                tmField = *tagFields[i].def;
            else {
                tmField.arrayLength = -1;
                tmField.group = -1;
            }
            // The entry's own types rule: it is self-describing.
            std::memcpy(tmField.typeHashes, tagFields[i].typeHashes, sizeof(tmField.typeHashes));
            tmField.flags = 0;
            tmField.offset = 0;

            ReadCtx subCtx = ctx.sub();
            SnoValue val = readStructure(subCtx, tagFields[i].typeHashes, doff, &tmField);
            if (subCtx.readLength < 1)
                break;
            obj[tagFields[i].name] = std::move(val);
            doff += subCtx.readLength;
        }
        // The block is padded to 16 bytes: a walk that kept to the layout ends in that padding.
        if (ctx.diag && (i < dataCount || doff > dataEnd || dataEnd - doff >= 16))
            ++ctx.diag->tagMapsUnclosed;
        return SnoValue(std::move(obj));
    }

    // -- DT_BINDABLEPROPERTY --
    case TypeHash::DT_BINDABLEPROPERTY: {
        // DT_CSTRING DataStore @0, DT_CSTRING DataPath @16, DT_UINT FormatterId @32...
        SnoObject obj;

        u32 cstringHash[3] = {TypeHash::DT_CSTRING, TypeHash::DT_NULL, TypeHash::DT_NULL};
        ReadCtx sub1 = ctx.sub();
        obj["DataStore"] = readStructure(sub1, cstringHash, offset, field);

        ReadCtx sub2 = ctx.sub();
        obj["DataPath"] = readStructure(sub2, cstringHash, offset + 16, field);

        obj["FormatterId"] = SnoValue(readAt<u32>(reader, offset + 32));

        // padding + PropertyFlags + padding2 = 12 bytes
        // Then the sub-value
        size_t const subOffset = offset + 48;
        u32 sub[3] = {typeHashes[1], typeHashes[2], TypeHash::DT_NULL};
        ReadCtx sub3 = ctx.sub();
        obj["value"] = readStructure(sub3, sub, subOffset, field);

        ctx.readLength += 48 + sub3.readLength;
        if ((subOffset + sub3.readLength) % 8) {
            ctx.readLength += 4; // padding
        }
        return SnoValue(std::move(obj));
    }

    // -- DT_NULL --
    case TypeHash::DT_NULL:
    default:
        return SnoValue();
    }
}

// ============================================================================
// readStructure — the recursive dispatcher
// ============================================================================

static SnoValue readStructure(ReadCtx& ctx, const u32 typeHashes[3], size_t offset,
                              const SnoFieldDef* field) {
    if (typeHashes[0] == TypeHash::DT_NULL)
        return SnoValue();

    auto* typeDef = ctx.reg.findType(typeHashes[0]);

    // If the registry doesn't know this type (e.g. basic types in D3 registry),
    // try dispatching as a basic type directly by hash.
    if (!typeDef)
        return readBasicType(ctx, typeHashes[0], typeHashes, offset, field);

    // Basic type
    if (typeDef->isBasic) {
        return readBasicType(ctx, typeDef->hash, typeHashes, offset, field);
    }

    // Complex type — read as an object with named fields.  With the game's
    // layouts loaded, a type they disagree on takes its size and field
    // offsets from them (-1: the game no longer has the field).
    const d4::GameTypeLayout* game = nullptr;
    if (ctx.layouts) {
        auto it = ctx.layouts->types.find(typeDef->hash);
        if (it != ctx.layouts->types.end())
            game = &it->second;
    }
    SnoObject obj;
    auto fields = ctx.reg.fields(*typeDef);
    for (size_t i = 0; i < fields.size(); ++i) {
        const SnoFieldDef& f = fields[i];
        i32 const at = game ? game->fieldOffsets[i] : f.offset;
        if (at < 0)
            continue;
        size_t fieldOff = offset + static_cast<size_t>(at);

        // D3: pointer-to-struct indirection (flags & 1)
        if (ctx.format == SnoFormat::D3 && (f.flags & 1)) {
            // Bit 0 selects pointer indirection only for a *struct* field: the
            // slot then holds an i32 offset to the struct body.  It cannot mean
            // that for a basic type -- PhysicsDefinition is a flat 68-byte POD
            // whose DT_FLOAT at +20 carries bit 0 and is plainly stored inline.
            //
            // This used to `continue` for basic (and unknown) types, which did
            // not merely skip the indirection, it dropped the field outright.
            // That silently deleted every scalar of Physics (14 of 14 fields, so
            // .phy parsed to an empty object) and most of Material/AnimSet/
            // ShaderMap.  Basic and unresolved types now fall through and are
            // read inline; struct indirection is unchanged.
            auto* subType = ctx.reg.findType(f.typeHashes[0]);
            if (subType && !subType->isBasic && subType->size != 0) {
                if (fieldOff + 4 > ctx.payloadSize)
                    continue;
                i32 const ptrOff = readAt<i32>(ctx.reader, fieldOff);
                if (ptrOff <= 0 || static_cast<size_t>(ptrOff) + subType->size > ctx.payloadSize)
                    continue;
                fieldOff = static_cast<size_t>(ptrOff);
            }
        }

        ReadCtx subCtx = ctx.sub();
        SnoValue val = readStructure(subCtx, f.typeHashes, fieldOff, &f);
        const char* name = ctx.reg.fieldName(f);
        obj[name] = std::move(val);
    }
    ctx.readLength += game ? game->size : typeDef->size;
    return SnoValue(std::move(obj));
}

// ============================================================================
// SnoReadDiagnostics
// ============================================================================

void SnoReadDiagnostics::merge(const SnoReadDiagnostics& other) {
    polyElements += other.polyElements;
    for (const auto& [k, n] : other.baseTypeFallbacks)
        baseTypeFallbacks[k] += n;
    for (const auto& [k, n] : other.unknownSubtypes)
        unknownSubtypes[k] += n;
    for (const auto& [k, n] : other.subtypes)
        subtypes[k] += n;
    polyTables += other.polyTables;
    polyTablesNonzero += other.polyTablesNonzero;
    tagMaps += other.tagMaps;
    tagMapsUnclosed += other.tagMapsUnclosed;
    arrayDescriptors += other.arrayDescriptors;
    mapDescriptors += other.mapDescriptors;
    polyDescriptors += other.polyDescriptors;
    arrayDrift += other.arrayDrift;
    mapDrift += other.mapDrift;
    polyDrift += other.polyDrift;
    outOfBounds += other.outOfBounds;
    externalWithoutPayload += other.externalWithoutPayload;
}

bool SnoReadDiagnostics::clean() const {
    return baseTypeFallbacks.empty() && unknownSubtypes.empty() && polyTablesNonzero == 0 &&
           tagMapsUnclosed == 0 && arrayDrift == 0 && mapDrift == 0 && polyDrift == 0 &&
           outOfBounds == 0;
}

// ============================================================================
// SnoReader
// ============================================================================

SnoReader::SnoReader()
    : m_registry(d4::SnoTypeRegistry::instance()), m_d3Registry(d3::SnoTypeRegistry::instance()) {}

void SnoReader::setFormatHashes(const std::unordered_map<i32, u32>& hashes) {
    m_groupFormatHashes = hashes;
}

bool SnoReader::setTypeLayouts(std::span<const u8> data) {
    auto layouts = d4::resolveGameTypeLayouts(data, m_registry, m_layoutReport);
    if (!layouts) {
        m_typeLayouts.reset();
        m_layoutReport = {};
        return false;
    }
    m_typeLayouts = std::make_shared<const d4::GameTypeLayouts>(std::move(*layouts));
    return true;
}

std::optional<SnoFile> SnoReader::parse(std::span<const u8> data) const {
    return parse(data, SnoGroup::None);
}

std::optional<SnoFile> SnoReader::parse(std::span<const u8> data, SnoGroup group) const {
    return parse(data, group, {});
}

std::optional<SnoFile> SnoReader::parse(std::span<const u8> data, SnoGroup group,
                                        std::span<const u8> payloadData,
                                        SnoReadDiagnostics* diagnostics) const {
    if (data.size() < 20)
        return std::nullopt;

    span_streambuf dataBuf(data);
    std::istream dataStream(&dataBuf);
    BinaryReader dataReader(dataStream);

    u32 const magic = dataReader.read<u32>();
    if (magic != kSnoMagic)
        return std::nullopt;

    u32 formatHash = dataReader.read<u32>();

    // The header word alone says which game wrote the file.  D3 writes its
    // per-group struct version there (15..2456 across every shipped group,
    // data/d3_group_versions.json); D4 writes a format hash, or 0 from 3.2 on,
    // where most groups keep the hash only in CoreTOC.  Deciding this first
    // matters: an unresolved D4 hash used to fall into parseD3 whenever D3 had
    // the same group id, and came back as a D3 tree of garbage, not a failure.
    if (formatHash != 0 && !isD4FormatHash(formatHash)) {
        if (group == SnoGroup::None)
            return std::nullopt;
        return parseD3(data, group);
    }

    if (formatHash == 0 && group != SnoGroup::None) {
        auto it = m_groupFormatHashes.find(static_cast<i32>(group));
        if (it != m_groupFormatHashes.end())
            formatHash = it->second;
    }

    // Look up the root type via D4 registry
    u32 rootTypeHash = 0;
    if (formatHash != 0)
        rootTypeHash = m_registry.typeHashFromKey(formatHash);

    // The compiled registry comes from d4data and lags behind live builds:
    // Blizzard rehashes a root type's format hash on every layout change.
    // d4::rootTypeHashForFormatHash() carries the extra hashes read straight
    // out of the shipped client's SNO group containers, so a file stamped with
    // a revision d4data has not caught up to still finds its root type.
    if (rootTypeHash == 0 && formatHash != 0)
        rootTypeHash = d4::rootTypeHashForFormatHash(formatHash);

    // Format hash still unresolved (or absent): fall back to the group's root
    // type as the shipped client itself binds it (one SnoContainer per group,
    // each built with its root type).  This is exact where the name-based
    // guess below is not — the guess cannot reach nine of the 135 groups,
    // either because the type is spelled differently (NPCComponentSet,
    // Subzone, Storyboard, ABTest) or named outright differently (UI ->
    // UIDialogDefinition, Modal -> UIModalDefinition), or because
    // snoGroupName() has no case for the group at all (CrowdTemplates,
    // CrowdPlacements, Pip).
    if (rootTypeHash == 0 && group != SnoGroup::None)
        rootTypeHash = d4::rootTypeHashForGroup(static_cast<i32>(group));

    // Last D4 resort: construct the expected type name from the SNO group
    // name.  Only reachable for a group with no container in the client.
    if (rootTypeHash == 0 && group != SnoGroup::None) {
        const char* gn = snoGroupName(group);
        if (gn) {
            std::string const typeName = std::string(gn) + "Definition";
            rootTypeHash = m_registry.typeHashFromName(typeName.c_str());
        }
    }

    if (rootTypeHash == 0)
        return std::nullopt;

    return parseD4(data, magic, formatHash, rootTypeHash, payloadData, diagnostics);
}

/// Skip the 16-byte `{0xDEADBEEF, formatHash, 0, 0}` header if a payload
/// buffer still carries one.  Offsets in a record are relative to the payload
/// data, and the retail CASC payloads have no header (3.3.0), but extractors
/// differ.  The zero words and the hash gate keep a buffer whose data merely
/// begins with 0xDEADBEEF from being cut.
static std::span<const u8> stripPayloadHeader(std::span<const u8> payload) {
    if (payload.size() < 16)
        return payload;
    u32 w[4];
    std::memcpy(w, payload.data(), sizeof(w));
    if (w[0] != kSnoMagic || w[2] != 0 || w[3] != 0)
        return payload;
    if (w[1] != 0 && !isD4FormatHash(w[1]))
        return payload;
    return payload.subspan(16);
}

std::optional<SnoFile> SnoReader::parseD4(std::span<const u8> data, u32 magic, u32 formatHash,
                                          u32 rootTypeHash, std::span<const u8> payloadData,
                                          SnoReadDiagnostics* diagnostics) const {
    auto* rootType = m_registry.findType(rootTypeHash);
    if (!rootType)
        return std::nullopt;

    auto payload = data.subspan(16);
    span_streambuf payloadBuf(payload);
    std::istream payloadStream(&payloadBuf);
    BinaryReader reader(payloadStream);

    i32 const snoId = reader.read<i32>();

    // Set up external payload data reader if provided
    payloadData = stripPayloadHeader(payloadData);
    span_streambuf pdBuf(payloadData);
    std::istream pdStream(&pdBuf);
    BinaryReader pdReader(pdStream);
    BinaryReader* pdPtr = payloadData.empty() ? nullptr : &pdReader;

    ReadCtx ctx{reader, pdPtr, m_registry, SnoFormat::D4, payload.size(), payloadData.size(), 0};
    ctx.layouts = m_typeLayouts.get();
    ctx.diag = diagnostics;
    SnoValue root = readStructure(ctx, &rootTypeHash, 0, nullptr);

    SnoFile result;
    result.dwSignature = magic;
    result.formatHash = formatHash;
    result.snoId = snoId;
    result.typeName = m_registry.typeName(*rootType);
    result.root = std::move(root);
    return result;
}

// ============================================================================
// D3 SNO parsing
// ============================================================================

std::optional<SnoFile> SnoReader::parseD3(std::span<const u8> data, SnoGroup group) const {
    if (data.size() < 32)
        return std::nullopt;

    span_streambuf dataBuf(data);
    std::istream dataStream(&dataBuf);
    BinaryReader dataReader(dataStream);

    u32 const magic = dataReader.read<u32>();
    if (magic != kSnoMagic)
        return std::nullopt;

    u32 const version = dataReader.read<u32>();

    u32 const groupId = toD3GroupId(group);
    u32 const rootTypeHash = m_d3Registry.typeHashFromKey(groupId);
    if (rootTypeHash == 0)
        return std::nullopt;

    auto* rootType = m_d3Registry.findType(rootTypeHash);
    if (!rootType)
        return std::nullopt;

    auto payload = data.subspan(16);
    span_streambuf payloadBuf(payload);
    std::istream payloadStream(&payloadBuf);
    BinaryReader reader(payloadStream);

    i32 const snoId = reader.read<i32>();

    ReadCtx ctx{reader, nullptr, m_d3Registry, SnoFormat::D3, payload.size(), 0, 0};
    SnoValue root = readStructure(ctx, &rootTypeHash, 0, nullptr);

    SnoFile result;
    result.dwSignature = magic;
    result.formatHash = version;
    result.snoId = snoId;
    result.typeName = m_d3Registry.typeName(*rootType);
    result.root = std::move(root);
    return result;
}

} // namespace sno
} // namespace whiteout
