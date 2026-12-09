// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <whiteout/common_types.h>
#include <whiteout/compatibility.h>
#include <whiteout/sno/sno_types.h>
#include <whiteout/sno/sno_value.h>

#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace whiteout {
namespace sno {

class SnoTypeRegistry;
namespace d4 {
struct GameTypeLayouts;
}

/// Result of parsing an SNO file.
struct SnoFile {
    u32 dwSignature;      ///< Always 0xDEADBEEF
    u32 formatHash;       ///< Format hash (identifies the root type)
    i32 snoId;            ///< SNO identifier
    std::string typeName; ///< Root type name (e.g. "TextureDefinition")
    SnoValue root;        ///< Deserialized data tree
};

/// What the game's own layout file changed; see SnoReader::setTypeLayouts().
struct SnoLayoutReport {
    u32 version = 0;       ///< 0 = none loaded, 1 = type sizes only, 2 = sizes and field offsets
    u32 types = 0;         ///< Types the file lists
    u32 unknownTypes = 0;  ///< ...that the compiled registry does not know; never read
    u32 movedFields = 0;   ///< Registry fields read at the game's offset instead of their own
    u32 droppedFields = 0; ///< Registry fields the game no longer has, or whose type no longer fits
    u32 unnamedFields = 0; ///< Fields the game lists that the registry cannot name; never read
    std::vector<std::string> changedTypes; ///< Registry types read with the game's layout
};

/// Opt-in counters for sweeps over a Diablo IV install: pass one to parse()
/// and every file read adds to it. On a read that kept to its layout, every
/// count but the totals stays zero. Diablo III files are not counted.
struct SnoReadDiagnostics {
    u64 polyElements = 0; ///< Polymorphic elements read
    /// ...with `dwType` 0, read as the base type; by base type name
    std::map<std::string, u64> baseTypeFallbacks;
    /// ...whose `dwType` the registry does not know (it ends the array); by `dwType`
    std::map<u32, u64> unknownSubtypes;
    /// Every element read, by "Base/Subtype" name: the subtype census
    std::map<std::string, u64> subtypes;
    u64 polyTables = 0;        ///< Polymorphic tables read
    u64 polyTablesNonzero = 0; ///< ...whose `dataCount` × 8 runtime slots are not all zero
    u64 tagMaps = 0;           ///< Tag maps read
    u64 tagMapsUnclosed = 0;   ///< ...whose walk stops early or ends outside the padding before their stored end
    /// Descriptors read: arrays, tag maps, polymorphic arrays
    u64 arrayDescriptors = 0, mapDescriptors = 0, polyDescriptors = 0;
    /// ...whose 8 pointer bytes are not zero: the read has drifted off the layout
    u64 arrayDrift = 0, mapDrift = 0, polyDrift = 0;
    u64 outOfBounds = 0;            ///< Data blocks that run past the end of their buffer
    u64 externalWithoutPayload = 0; ///< Payload arrays read with no payload buffer given

    /// Add another set of counts (one per thread, merged at the end).
    void merge(const SnoReadDiagnostics& other);
    /// No fallback, unknown subtype, unclosed map, drift or overrun.
    bool clean() const;
};

/// Deserialiser for Diablo III / IV SNO files.
///
/// Given the raw bytes of a `.tex`, `.acr`, `.mat`, etc. file (read from CASC
/// or disk), this reader validates the header, resolves the root type from the
/// compiled type registry, and recursively deserialises into a generic
/// `SnoValue` tree.  D3 files are told apart by their header word: D3 writes a
/// small struct version there, D4 a format hash or (3.2 and later) zero.
///
/// Usage:
/// @code
///   SnoReader reader;
///   auto file = reader.parse(rawBytes);
///   if (file) {
///       auto* width = file->root.field("dwWidth");
///   }
/// @endcode
class SnoReader {
public:
    SnoReader();

    /// Provide per-group format hashes from the CoreTOC (used when a file's
    /// own format hash is zero).
    void setFormatHashes(const std::unordered_map<i32, u32>& hashes);

    /// Return the per-group format hash table.
    const std::unordered_map<i32, u32>& groupFormatHashes() const {
        return m_groupFormatHashes;
    }

    /// Read Diablo IV types with the layouts the game ships in
    /// `base:complextypedescriptorsizes.dat`.  Type sizes and field offsets
    /// then come from the game, so fields a patch moved are still read where
    /// they are, and fields it removed or retyped are left out instead of
    /// misread; names and field types still come from the compiled registry.
    /// Diablo III files are unaffected.
    /// @returns false, and reads with the compiled layouts, if the file is not
    ///          a version this reader knows.
    bool setTypeLayouts(std::span<const u8> data);

    /// What setTypeLayouts() changed (version 0 when no file is loaded).
    const SnoLayoutReport& typeLayoutReport() const {
        return m_layoutReport;
    }

    /// Parse an SNO file from raw bytes.
    /// @returns The parsed file, or std::nullopt on error.
    std::optional<SnoFile> parse(std::span<const u8> data) const;

    /// Parse with an explicit SnoGroup hint (used to resolve format hash == 0).
    std::optional<SnoFile> parse(std::span<const u8> data, SnoGroup group) const;

    /// Parse with an explicit SnoGroup hint and external payload data.
    /// Some D4 SNO groups store variable-array data in a separate payload file
    /// (`Base\payloads\...`). When provided, external data fields are resolved
    /// from this buffer instead of being emitted as `__external__` markers.
    /// A non-null @p diagnostics counts how the read went (Diablo IV only).
    std::optional<SnoFile> parse(std::span<const u8> data, SnoGroup group,
                                 std::span<const u8> payloadData,
                                 SnoReadDiagnostics* diagnostics = nullptr) const;

private:
    /// Internal: parse a Diablo IV SNO file with resolved root type.
    std::optional<SnoFile> parseD4(std::span<const u8> data, u32 magic, u32 formatHash,
                                   u32 rootTypeHash, std::span<const u8> payloadData,
                                   SnoReadDiagnostics* diagnostics) const;
    /// Internal: parse a Diablo III SNO file (called by parse() when the header
    /// word is a D3 struct version).
    std::optional<SnoFile> parseD3(std::span<const u8> data, SnoGroup group) const;
    const SnoTypeRegistry& m_registry;
    const SnoTypeRegistry& m_d3Registry;
    std::unordered_map<i32, u32> m_groupFormatHashes;
    std::shared_ptr<const d4::GameTypeLayouts> m_typeLayouts;
    SnoLayoutReport m_layoutReport;
};

} // namespace sno
} // namespace whiteout
