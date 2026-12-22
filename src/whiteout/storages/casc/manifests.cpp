// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "manifest_layout.h"

#include <algorithm>
#include <cstring>

namespace whiteout::storages::casc {

namespace {

constexpr size_t kInstallHeaderSize = 10;
/// Header size per download manifest version, indexed by version - 1.
constexpr size_t kDownloadHeaderSizes[] = {11, 12, 16};

u64 readBE(const u8* p, int bytes) {
    u64 value = 0;
    for (int i = 0; i < bytes; ++i) {
        value = value << 8 | p[i];
    }
    return value;
}

/// Read a NUL-terminated string at @p pos and advance past the terminator.
std::optional<std::string_view> readCString(std::span<const u8> data, size_t& pos) {
    if (pos >= data.size()) {
        return std::nullopt;
    }
    const u8* start = data.data() + pos;
    const u8* end = static_cast<const u8*>(std::memchr(start, 0, data.size() - pos));
    if (!end) {
        return std::nullopt;
    }
    size_t const length = static_cast<size_t>(end - start);
    pos += length + 1;
    return std::string_view(reinterpret_cast<const char*>(start), length);
}

/// Read @p count tags of {name, type, mask} at @p pos. The caller has checked that @p count
/// tags with empty names fit in the remaining bytes.
bool readTags(std::span<const u8> data, size_t& pos, u16 count, size_t maskBytes,
              ManifestTags& out) {
    out.tags.reserve(count);
    out.maskOffsets.reserve(count);
    for (u16 t = 0; t < count; ++t) {
        auto name = readCString(data, pos);
        if (!name || data.size() - pos < 2 + maskBytes) {
            return false;
        }
        u16 const type = static_cast<u16>(readBE(data.data() + pos, 2));
        pos += 2;
        out.tags.push_back({std::string(*name), type});
        out.maskOffsets.push_back(pos);
        pos += maskBytes;
    }
    return true;
}

size_t maskSize(u32 entryCount) {
    return static_cast<size_t>((u64(entryCount) + 7) / 8);
}

} // anonymous namespace

// ── Install manifest ────────────────────────────────────────────────────────

std::optional<InstallLayout> parseInstallLayout(std::span<const u8> data) {
    if (data.size() < kInstallHeaderSize || data[0] != 'I' || data[1] != 'N') {
        return std::nullopt;
    }

    InstallLayout out;
    out.hashSize = data[3];
    if (out.hashSize != 16 && out.hashSize != 32) {
        return std::nullopt;
    }
    u16 const tagCount = static_cast<u16>(readBE(data.data() + 4, 2));
    u32 const fileCount = static_cast<u32>(readBE(data.data() + 6, 4));

    // Both counts must fit in the bytes that are left, even with empty names.
    size_t const maskBytes = maskSize(fileCount);
    u64 const minBytes = u64(tagCount) * (3 + maskBytes) + u64(fileCount) * (5 + out.hashSize);
    if (minBytes > data.size() - kInstallHeaderSize) {
        return std::nullopt;
    }

    size_t pos = kInstallHeaderSize;
    if (!readTags(data, pos, tagCount, maskBytes, out.tags)) {
        return std::nullopt;
    }

    out.files.reserve(fileCount);
    for (u32 i = 0; i < fileCount; ++i) {
        auto name = readCString(data, pos);
        if (!name || data.size() - pos < size_t(out.hashSize) + 4) {
            return std::nullopt;
        }
        const u8* hash = data.data() + pos;
        pos += out.hashSize;
        out.files.push_back({*name, hash, static_cast<u32>(readBE(data.data() + pos, 4))});
        pos += 4;
    }
    out.end = pos;
    return out;
}

struct InstallManifest::Impl {
    std::vector<u8> data;
    ManifestTags tags;
    std::vector<InstallEntry> entries;
};

InstallManifest::InstallManifest(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
InstallManifest::~InstallManifest() = default;
InstallManifest::InstallManifest(InstallManifest&&) noexcept = default;
InstallManifest& InstallManifest::operator=(InstallManifest&&) noexcept = default;

std::optional<InstallManifest> InstallManifest::open(std::span<const u8> data) {
    auto layout = parseInstallLayout(data);
    if (!layout || data[2] != 1 || layout->end != data.size()) {
        return std::nullopt;
    }

    auto impl = std::make_unique<Impl>();
    impl->data.assign(data.begin(), data.end());
    impl->tags = std::move(layout->tags);
    impl->entries.reserve(layout->files.size());
    for (const auto& file : layout->files) {
        InstallEntry entry;
        entry.name = std::string(file.name);
        std::memcpy(entry.cKey.data(), file.hash, entry.cKey.size());
        entry.size = file.size;
        impl->entries.push_back(std::move(entry));
    }
    return InstallManifest(std::move(impl));
}

u8 InstallManifest::version() const {
    return m_impl ? m_impl->data[2] : 0;
}

std::vector<ManifestTag> InstallManifest::tags() const {
    return m_impl ? m_impl->tags.tags : std::vector<ManifestTag>{};
}

u32 InstallManifest::entryCount() const {
    return m_impl ? static_cast<u32>(m_impl->entries.size()) : 0;
}

std::optional<InstallEntry> InstallManifest::entry(u32 index) const {
    if (index >= entryCount()) {
        return std::nullopt;
    }
    return m_impl->entries[index];
}

bool InstallManifest::hasTag(u32 entry, u32 tag) const {
    return m_impl && m_impl->tags.covers(m_impl->data, entry, entryCount(), tag);
}

// ── Download manifest ───────────────────────────────────────────────────────

struct DownloadManifest::Impl {
    std::vector<u8> data;
    ManifestTags tags;
    u32 entryCount = 0;
    size_t headerSize = 0;
    size_t stride = 0; ///< Bytes per entry.
    bool hasChecksum = false;
};

DownloadManifest::DownloadManifest(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
DownloadManifest::~DownloadManifest() = default;
DownloadManifest::DownloadManifest(DownloadManifest&&) noexcept = default;
DownloadManifest& DownloadManifest::operator=(DownloadManifest&&) noexcept = default;

std::optional<DownloadManifest> DownloadManifest::open(std::span<const u8> data) {
    if (data.size() < kDownloadHeaderSizes[0] || data[0] != 'D' || data[1] != 'L') {
        return std::nullopt;
    }
    u8 const version = data[2];
    if (version < 1 || version > 3 || data[3] != 16) {
        return std::nullopt;
    }

    auto impl = std::make_unique<Impl>();
    impl->headerSize = kDownloadHeaderSizes[version - 1];
    if (data.size() < impl->headerSize) {
        return std::nullopt;
    }
    impl->hasChecksum = data[4] != 0;
    impl->entryCount = static_cast<u32>(readBE(data.data() + 5, 4));
    u16 const tagCount = static_cast<u16>(readBE(data.data() + 9, 2));
    u8 const flagBytes = version >= 2 ? data[11] : 0;
    // EKey, 40-bit size, priority, optional checksum, flags.
    impl->stride = 16 + 5 + 1 + (impl->hasChecksum ? 4 : 0) + flagBytes;

    // Entries, then tags: both counts must fit in the bytes that are left.
    size_t const maskBytes = maskSize(impl->entryCount);
    u64 const entryBytes = u64(impl->entryCount) * impl->stride;
    if (entryBytes + u64(tagCount) * (3 + maskBytes) > data.size() - impl->headerSize) {
        return std::nullopt;
    }

    size_t pos = impl->headerSize + static_cast<size_t>(entryBytes);
    if (!readTags(data, pos, tagCount, maskBytes, impl->tags) || pos != data.size()) {
        return std::nullopt;
    }

    impl->data.assign(data.begin(), data.end());
    return DownloadManifest(std::move(impl));
}

u8 DownloadManifest::version() const {
    return m_impl ? m_impl->data[2] : 0;
}

u8 DownloadManifest::basePriority() const {
    return version() >= 3 ? m_impl->data[12] : 0;
}

std::vector<ManifestTag> DownloadManifest::tags() const {
    return m_impl ? m_impl->tags.tags : std::vector<ManifestTag>{};
}

u32 DownloadManifest::entryCount() const {
    return m_impl ? m_impl->entryCount : 0;
}

std::optional<DownloadEntry> DownloadManifest::entry(u32 index) const {
    if (index >= entryCount()) {
        return std::nullopt;
    }
    const u8* p = m_impl->data.data() + m_impl->headerSize + size_t(index) * m_impl->stride;
    const u8* const end = p + m_impl->stride;

    DownloadEntry out;
    std::copy_n(p, out.eKey.size(), out.eKey.begin());
    p += out.eKey.size();
    out.encodedSize = readBE(p, 5);
    p += 5;
    out.priority = *p++;
    if (m_impl->hasChecksum) {
        out.checksum = static_cast<u32>(readBE(p, 4));
        p += 4;
    }
    out.flags = {p, end};
    return out;
}

bool DownloadManifest::hasTag(u32 entry, u32 tag) const {
    return m_impl && m_impl->tags.covers(m_impl->data, entry, entryCount(), tag);
}

} // namespace whiteout::storages::casc
