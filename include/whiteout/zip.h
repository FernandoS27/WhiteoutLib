// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file zip.h
 * @brief A small ZIP archive writer and reader: the container of a 3MF package
 *        and of a zipped OBJ (PRINT_EXPORT_DESIGN §13).
 *
 * Plain ZIP only: no ZIP64, no encryption. The writer stores or Deflates, with
 * the sizes in the local headers and no data descriptors; the reader also takes
 * BZip2 and LZMA entries. The writer is deterministic (one
 * fixed timestamp, entries in the order added), so two writes of one archive
 * are the same bytes. The reader is bounded and never trusts a size it has
 * not checked against the archive; an entry it cannot read is refused by name.
 */

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>

namespace whiteout {
namespace zip {

/// How an entry is packed, by its number in the ZIP format.
enum class Method : u16 {
    Stored = 0,
    Deflate = 8,
    BZip2 = 12, ///< Read only.
    Lzma = 14,  ///< Read only.
};

class Writer {
public:
    /// Adds an entry named @p name (forward slashes, no leading slash).
    /// `Deflate` falls back to `Stored` when compression does not pay; a
    /// method that is only read is `Stored` too.
    void add(std::string_view name, std::span<const u8> bytes, Method method = Method::Deflate);
    void add(std::string_view name, std::string_view text, Method method = Method::Deflate);

    /// The archive; empty when it would need ZIP64 (an entry or the whole
    /// over 4 GiB, or more than 65535 entries).
    std::vector<u8> finish();

    std::size_t entryCount() const {
        return entries_.size();
    }

private:
    struct Entry {
        std::string name;
        u32 crc = 0;
        u32 compressedSize = 0;
        u32 size = 0;
        u16 method = 0;
        u64 offset = 0;
        bool tooLarge = false;
    };
    std::vector<Entry> entries_;
    std::vector<u8> body_;
};

/// One entry of an archive, as its central directory names it.
struct EntryInfo {
    std::string name;
    u32 size = 0;
    u32 compressedSize = 0;
    u16 method = 0;
};

class Reader {
public:
    /// Reads the central directory of @p archive, which must outlive the
    /// reader. Nullopt, with @p error set, when it is not a ZIP this reads.
    static std::optional<Reader> Open(std::span<const u8> archive, std::string* error = nullptr);

    const std::vector<EntryInfo>& entries() const {
        return entries_;
    }
    /// The entry named @p name, case-insensitively for ASCII (OPC part names
    /// compare that way); nullptr when absent.
    const EntryInfo* find(std::string_view name) const;

    /// The entry's bytes, decompressed and checked against its CRC-32.
    /// Nullopt, with @p error set, on any failure. @p maxSize bounds what one
    /// entry may claim to inflate to.
    std::optional<std::vector<u8>> read(const EntryInfo& entry, std::string* error = nullptr,
                                        u64 maxSize = u64{1} << 31) const;

private:
    struct Located {
        u64 localOffset = 0;
        u32 crc = 0;
    };
    std::span<const u8> archive_;
    std::vector<EntryInfo> entries_;
    std::vector<Located> located_;
};

} // namespace zip
} // namespace whiteout
