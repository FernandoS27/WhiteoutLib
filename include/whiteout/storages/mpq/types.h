// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/**
 * @file types.h
 * @brief Public types for the MPQ storage module
 *
 * This file defines:
 * - FormatVersion and Compression enumerations
 * - Locale constants (Windows locale IDs)
 * - FileFlags constants (public subset of block-entry flags)
 * - FileInfo and ArchiveInfo query structs
 * - WriteOptions and CreateOptions for write and create operations
 */

#pragma once

#include <whiteout/common_types.h>

#include <cstdint>
#include <string>

namespace whiteout::storages::mpq {

// ============================================================================
// Enumerations
// ============================================================================

/// @bind
/// MPQ format version.
enum class FormatVersion : u16 {
    V1 = 0, ///< Original format (up to 4 GB archives).
    V2 = 1, ///< Extended format (>4 GB archives, hi-block table).
};

/// @bind flags
/// Compression algorithm for writing files.
enum class Compression : u8 {
    None = 0x00,        ///< No compression; data stored verbatim.
    Huffman = 0x01,     ///< Huffman coding (used for audio in older Blizzard games).
    Zlib = 0x02,        ///< zlib / DEFLATE compression (most common MPQ codec).
    PKware = 0x08,      ///< PKware DCL (implode) compression.
    BZip2 = 0x10,       ///< bzip2 compression.
    Sparse = 0x20,      ///< Sparse / RLE compression.
    AdpcmMono = 0x40,   ///< IMA ADPCM mono, lossy (a wave's first sector is stored with PKware).
    AdpcmStereo = 0x80, ///< IMA ADPCM stereo, lossy (a wave's first sector is stored with PKware).
};

// ============================================================================
// Locale Constants
// ============================================================================

namespace Locale {
static constexpr u16 Neutral = 0x0000;
static constexpr u16 Chinese = 0x0404;
static constexpr u16 Czech = 0x0405;
static constexpr u16 German = 0x0407;
static constexpr u16 English = 0x0409;
static constexpr u16 Spanish = 0x040A;
static constexpr u16 French = 0x040C;
static constexpr u16 Italian = 0x0410;
static constexpr u16 Japanese = 0x0411;
static constexpr u16 Korean = 0x0412;
static constexpr u16 Polish = 0x0415;
static constexpr u16 Portuguese = 0x0416;
static constexpr u16 Russian = 0x0419;
static constexpr u16 EnglishUK = 0x0809;
} // namespace Locale

// ============================================================================
// File Flags (public subset)
// ============================================================================

/// @bind flags
enum class FileFlags : u32 {
    None = 0,
    Compressed = 0x00000200, ///< File uses sector compression.
    Encrypted = 0x00010000,  ///< File data is encrypted.
    SingleUnit = 0x01000000, ///< File stored as a single unit (no sector splitting).
    Exists = 0x80000000,     ///< Slot is occupied by a real file.
};

inline FileFlags operator|(FileFlags a, FileFlags b) noexcept {
    return static_cast<FileFlags>(static_cast<u32>(a) | static_cast<u32>(b));
}
inline FileFlags operator&(FileFlags a, FileFlags b) noexcept {
    return static_cast<FileFlags>(static_cast<u32>(a) & static_cast<u32>(b));
}
inline bool hasFlag(FileFlags flags, FileFlags flag) noexcept {
    return (flags & flag) != FileFlags::None;
}

// ============================================================================
// Info Structs
// ============================================================================

/// @bind value_object
/// Information about a single file in the archive.
struct FileInfo {
    std::string name;                  ///< Filename (from listfile or hash table lookup).
    u32 compressedSize = 0;            ///< Compressed storage size in bytes.
    u32 uncompressedSize = 0;          ///< Uncompressed (original) file size in bytes.
    FileFlags flags = FileFlags::None; ///< Block entry flags (see FileFlags enum).
    u16 locale = 0;                    ///< Locale ID (typically Locale::Neutral).
};

/// @bind value_object
/// Summary information about the archive.
struct ArchiveInfo {
    u16 formatVersion = 0;     ///< 0 = V1, 1 = V2.
    u32 hashTableEntries = 0;  ///< Hash table capacity (always a power of 2).
    u32 blockTableEntries = 0; ///< Block table entries, as the header counts them.
    u32 sectorSize = 0;        ///< Sector size in bytes (512 << sectorSizeShift).
    u64 archiveSize = 0;       ///< Total archive size in bytes.
};

// ============================================================================
// Write / Create Options
// ============================================================================

/// @bind value_object
/// Options for writing a file into the archive.
struct WriteOptions {
    Compression compression = Compression::Zlib; ///< Compression algorithm to apply.
    u16 locale = Locale::Neutral;                ///< Locale ID for the hash table slot.
    bool encrypt = false;                        ///< Encrypt file data with a derived key.
    bool singleUnit = false;                     ///< Store the file as a single unpartitioned unit.
};

/// @bind value_object
/// Options for creating a new archive.
struct CreateOptions {
    FormatVersion version = FormatVersion::V1; ///< Archive format version (V1 or V2).
    u32 hashTableSize = 1024; ///< Initial hash table capacity; rounded up to the next power of 2.
    /// Sector size = 512 << shift (default 3 → 4096 bytes). 0 is taken as 1:
    /// some StormLib builds, HiveWE's among them, open no archive of 512-byte
    /// sectors.
    u16 sectorSizeShift = 3;
    /// Record an MD5 of every file in (attributes), beside its CRC-32 and
    /// its time. Blizzard's Warcraft III archives and World Editor maps
    /// carry none; StarCraft II's do. An archive that is opened keeps the
    /// arrays it came with, whatever this says.
    bool fileHashes = false;
};

} // namespace whiteout::storages::mpq
