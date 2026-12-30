// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/zip.h"

#include <algorithm>
#include <cstring>

#include "../storages/common/codecs/bzip2.h"
#include "../storages/common/codecs/lzma.h"
#include "checksum.h"
#include "deflate.h"

namespace whiteout {
namespace zip {

namespace {

constexpr u32 kLocalSignature = 0x04034B50u;
constexpr u32 kCentralSignature = 0x02014B50u;
constexpr u32 kEndSignature = 0x06054B50u;
constexpr u16 kVersion = 20; // 2.0: Deflate, folders.
constexpr u16 kUtf8Names = 0x0800;
// 1980-01-01 00:00:00, the DOS epoch: no date makes two runs differ.
constexpr u16 kDosTime = 0;
constexpr u16 kDosDate = (1u << 5) | 1u;
constexpr u64 kLimit = 0xFFFFFFFFull;
// Before an LZMA entry's stream: the packer's version, the properties' size
// (both u16), then the properties.
constexpr std::size_t kLzmaHeaderSize = 4;
constexpr std::size_t kLzmaPropsSize = 5;

void Put16(std::vector<u8>& out, u16 v) {
    out.push_back(static_cast<u8>(v));
    out.push_back(static_cast<u8>(v >> 8));
}

void Put32(std::vector<u8>& out, u32 v) {
    Put16(out, static_cast<u16>(v));
    Put16(out, static_cast<u16>(v >> 16));
}

u16 Get16(std::span<const u8> b, std::size_t at) {
    return static_cast<u16>(b[at] | (b[at + 1] << 8));
}

u32 Get32(std::span<const u8> b, std::size_t at) {
    return static_cast<u32>(Get16(b, at)) | (static_cast<u32>(Get16(b, at + 2)) << 16);
}

bool NonAscii(std::string_view name) {
    return std::any_of(name.begin(), name.end(),
                       [](char c) { return static_cast<unsigned char>(c) >= 0x80; });
}

char Lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool SameName(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (Lower(a[i]) != Lower(b[i])) {
            return false;
        }
    }
    return true;
}

void SetError(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

/// An LZMA entry's @p size bytes; empty when @p stored is damaged.
std::vector<u8> UnpackLzma(std::span<const u8> stored, std::size_t size) {
    if (stored.size() < kLzmaHeaderSize + kLzmaPropsSize || Get16(stored, 2) != kLzmaPropsSize) {
        return {};
    }
    const std::span<const u8> packed = stored.subspan(kLzmaHeaderSize);
    return storages::common::lzmaDecompress(packed.first(kLzmaPropsSize),
                                            packed.subspan(kLzmaPropsSize), size);
}

} // namespace

// ============================================================================
// Writer
// ============================================================================

void Writer::add(std::string_view name, std::span<const u8> bytes, Method method) {
    Entry entry;
    entry.name = std::string(name);
    entry.offset = body_.size();
    if (bytes.size() > kLimit) {
        entry.tooLarge = true;
        entries_.push_back(std::move(entry));
        return;
    }
    entry.size = static_cast<u32>(bytes.size());
    entry.crc = crc32(bytes.data(), bytes.size());

    std::vector<u8> packed;
    if (method == Method::Deflate && !bytes.empty()) {
        // zlib's wrapper is a two-byte header and an Adler-32: ZIP stores the
        // raw stream between them.
        std::vector<u8> wrapped = zlib_compress(bytes);
        if (wrapped.size() > 6 && wrapped.size() - 6 < bytes.size()) {
            packed.assign(wrapped.begin() + 2, wrapped.end() - 4);
        }
    }
    const bool deflated = !packed.empty();
    entry.method = static_cast<u16>(deflated ? Method::Deflate : Method::Stored);
    const std::span<const u8> stored = deflated ? std::span<const u8>(packed) : bytes;
    entry.compressedSize = static_cast<u32>(stored.size());

    const u16 flags = NonAscii(entry.name) ? kUtf8Names : 0;
    Put32(body_, kLocalSignature);
    Put16(body_, kVersion);
    Put16(body_, flags);
    Put16(body_, entry.method);
    Put16(body_, kDosTime);
    Put16(body_, kDosDate);
    Put32(body_, entry.crc);
    Put32(body_, entry.compressedSize);
    Put32(body_, entry.size);
    Put16(body_, static_cast<u16>(entry.name.size()));
    Put16(body_, 0);
    body_.insert(body_.end(), entry.name.begin(), entry.name.end());
    body_.insert(body_.end(), stored.begin(), stored.end());
    entries_.push_back(std::move(entry));
}

void Writer::add(std::string_view name, std::string_view text, Method method) {
    add(name, std::span<const u8>(reinterpret_cast<const u8*>(text.data()), text.size()), method);
}

std::vector<u8> Writer::finish() {
    if (entries_.size() > 0xFFFF || body_.size() > kLimit) {
        return {};
    }
    for (const Entry& entry : entries_) {
        if (entry.tooLarge || entry.name.size() > 0xFFFF) {
            return {};
        }
    }
    std::vector<u8> out = std::move(body_);
    const u64 directory = out.size();
    for (const Entry& entry : entries_) {
        const u16 flags = NonAscii(entry.name) ? kUtf8Names : 0;
        Put32(out, kCentralSignature);
        Put16(out, kVersion); // Made by: MS-DOS attributes, version 2.0.
        Put16(out, kVersion);
        Put16(out, flags);
        Put16(out, entry.method);
        Put16(out, kDosTime);
        Put16(out, kDosDate);
        Put32(out, entry.crc);
        Put32(out, entry.compressedSize);
        Put32(out, entry.size);
        Put16(out, static_cast<u16>(entry.name.size()));
        Put16(out, 0); // extra
        Put16(out, 0); // comment
        Put16(out, 0); // disk
        Put16(out, 0); // internal attributes
        Put32(out, 0); // external attributes
        Put32(out, static_cast<u32>(entry.offset));
        out.insert(out.end(), entry.name.begin(), entry.name.end());
    }
    const u64 directorySize = out.size() - directory;
    if (out.size() > kLimit) {
        return {};
    }
    Put32(out, kEndSignature);
    Put16(out, 0);
    Put16(out, 0);
    Put16(out, static_cast<u16>(entries_.size()));
    Put16(out, static_cast<u16>(entries_.size()));
    Put32(out, static_cast<u32>(directorySize));
    Put32(out, static_cast<u32>(directory));
    Put16(out, 0);
    entries_.clear();
    body_.clear();
    return out;
}

// ============================================================================
// Reader
// ============================================================================

std::optional<Reader> Reader::Open(std::span<const u8> archive, std::string* error) {
    if (archive.size() < 22) {
        SetError(error, "too short to be a ZIP archive");
        return std::nullopt;
    }
    // The end record sits in the last 22 bytes plus a comment of up to 64 KiB.
    std::size_t end = archive.size();
    const std::size_t lowest = archive.size() > 22 + 0xFFFF ? archive.size() - 22 - 0xFFFF : 0;
    bool found = false;
    for (std::size_t at = archive.size() - 22 + 1; at-- > lowest;) {
        if (Get32(archive, at) == kEndSignature &&
            at + 22 + Get16(archive, at + 20) == archive.size()) {
            end = at;
            found = true;
            break;
        }
    }
    if (!found) {
        SetError(error, "no ZIP end-of-directory record");
        return std::nullopt;
    }
    const u16 count = Get16(archive, end + 10);
    const u32 directorySize = Get32(archive, end + 12);
    const u32 directory = Get32(archive, end + 16);
    if (count == 0xFFFF || directory == 0xFFFFFFFFu) {
        SetError(error, "a ZIP64 archive, which is not read");
        return std::nullopt;
    }
    if (u64{directory} + directorySize > end) {
        SetError(error, "the ZIP directory lies outside the archive");
        return std::nullopt;
    }

    Reader reader;
    reader.archive_ = archive;
    std::size_t at = directory;
    for (u16 i = 0; i < count; ++i) {
        if (at + 46 > end || Get32(archive, at) != kCentralSignature) {
            SetError(error, "a damaged ZIP directory entry");
            return std::nullopt;
        }
        const u16 flags = Get16(archive, at + 8);
        EntryInfo info;
        info.method = Get16(archive, at + 10);
        Located located;
        located.crc = Get32(archive, at + 16);
        info.compressedSize = Get32(archive, at + 20);
        info.size = Get32(archive, at + 24);
        const u16 nameLength = Get16(archive, at + 28);
        const u16 extraLength = Get16(archive, at + 30);
        const u16 commentLength = Get16(archive, at + 32);
        located.localOffset = Get32(archive, at + 42);
        if (at + 46 + nameLength > end) {
            SetError(error, "a damaged ZIP directory entry");
            return std::nullopt;
        }
        info.name.assign(reinterpret_cast<const char*>(archive.data() + at + 46), nameLength);
        if ((flags & 0x0001) != 0) {
            info.method = 0xFFFF; // Encrypted: listed, never read.
        }
        reader.entries_.push_back(std::move(info));
        reader.located_.push_back(located);
        at += 46u + nameLength + extraLength + commentLength;
    }
    return reader;
}

const EntryInfo* Reader::find(std::string_view name) const {
    if (!name.empty() && name.front() == '/') {
        name.remove_prefix(1);
    }
    for (const EntryInfo& entry : entries_) {
        std::string_view own = entry.name;
        if (!own.empty() && own.front() == '/') {
            own.remove_prefix(1);
        }
        if (SameName(own, name)) {
            return &entry;
        }
    }
    return nullptr;
}

std::optional<std::vector<u8>> Reader::read(const EntryInfo& entry, std::string* error,
                                            u64 maxSize) const {
    const std::size_t index = static_cast<std::size_t>(&entry - entries_.data());
    if (index >= entries_.size()) {
        SetError(error, "not an entry of this archive");
        return std::nullopt;
    }
    if (entry.size > maxSize) {
        SetError(error, entry.name + ": larger than an entry may be");
        return std::nullopt;
    }
    const Located& located = located_[index];
    const u64 at = located.localOffset;
    if (at + 30 > archive_.size() || Get32(archive_, static_cast<std::size_t>(at)) != kLocalSignature) {
        SetError(error, entry.name + ": its local header is missing");
        return std::nullopt;
    }
    const std::size_t local = static_cast<std::size_t>(at);
    const u64 data = at + 30 + Get16(archive_, local + 26) + Get16(archive_, local + 28);
    if (data + entry.compressedSize > archive_.size()) {
        SetError(error, entry.name + ": runs past the end of the archive");
        return std::nullopt;
    }
    const std::span<const u8> stored =
        archive_.subspan(static_cast<std::size_t>(data), entry.compressedSize);

    std::vector<u8> bytes;
    std::string reason;
    switch (static_cast<Method>(entry.method)) {
    case Method::Stored:
        if (entry.compressedSize != entry.size) {
            SetError(error, entry.name + ": a stored entry whose sizes differ");
            return std::nullopt;
        }
        bytes.assign(stored.begin(), stored.end());
        break;
    case Method::Deflate:
        bytes = deflate_raw_decompress(stored, entry.size, &reason);
        break;
    case Method::BZip2:
        bytes = storages::common::bzip2Decompress(stored, entry.size);
        break;
    case Method::Lzma:
        bytes = UnpackLzma(stored, entry.size);
        break;
    default:
        SetError(error, entry.name + ": compression method " + std::to_string(entry.method) +
                            " is not read");
        return std::nullopt;
    }
    if (bytes.empty() && entry.size != 0) {
        SetError(error, entry.name + ": " +
                            (reason.empty() ? std::string("does not decompress") : reason));
        return std::nullopt;
    }
    if (bytes.size() != entry.size) {
        SetError(error, entry.name + ": decompresses to another size than its header says");
        return std::nullopt;
    }
    if (crc32(bytes.data(), bytes.size()) != located.crc) {
        SetError(error, entry.name + ": CRC-32 mismatch");
        return std::nullopt;
    }
    return bytes;
}

} // namespace zip
} // namespace whiteout
