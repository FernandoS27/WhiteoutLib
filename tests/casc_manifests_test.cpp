// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_manifests_test: offline install and download manifest readers.
///
/// Synthetic cases always run. The real-data cases are gated: set WHITEOUT_INSTALL_MANIFEST and
/// WHITEOUT_DOWNLOAD_MANIFEST to decoded manifests.

#include <whiteout/storages/casc/manifests.h>

#include "whiteout/storages/casc/roots/install_root.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
#include <utility>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

// Largest single allocation seen, to show that a hostile count is refused before it is used.
static size_t g_largestAlloc = 0;

void* operator new(size_t size) {
    g_largestAlloc = std::max(g_largestAlloc, size);
    if (void* p = std::malloc(size ? size : 1))
        return p;
    std::abort();
}
void operator delete(void* p) noexcept {
    std::free(p);
}
void operator delete(void* p, size_t) noexcept {
    std::free(p);
}

namespace {

// Not a multiple of 8, so the last mask byte is partial.
constexpr u32 kEntries = 11;

void putBE(std::vector<u8>& out, u64 value, int bytes) {
    for (int i = bytes - 1; i >= 0; --i)
        out.push_back(static_cast<u8>(value >> (8 * i)));
}

void putString(std::vector<u8>& out, const std::string& s) {
    out.insert(out.end(), s.begin(), s.end());
    out.push_back(0);
}

/// Byte @p i of entry @p entry's key.
u8 keyByte(u32 entry, u32 i) {
    return static_cast<u8>(entry * 16 + i);
}

struct TagSpec {
    std::string name;
    u16 type;
    std::vector<u32> covers;
};

/// The first tag covers the first and last entry; the second needs all 16 type bits.
std::vector<TagSpec> tagSpecs(u32 entries) {
    std::vector<TagSpec> out{{"Windows", 1, {}}, {"enUS", 0x8003, {}}};
    if (entries) {
        out[0].covers = {0, entries - 1};
        for (u32 i = 1; i < entries; i += 3)
            out[1].covers.push_back(i);
    }
    return out;
}

bool covers(const TagSpec& tag, u32 entry) {
    return std::find(tag.covers.begin(), tag.covers.end(), entry) != tag.covers.end();
}

void putTags(std::vector<u8>& out, u32 entries) {
    for (const TagSpec& tag : tagSpecs(entries)) {
        putString(out, tag.name);
        putBE(out, tag.type, 2);
        std::vector<u8> mask((entries + 7) / 8, 0);
        for (u32 i : tag.covers)
            mask[i / 8] |= static_cast<u8>(0x80 >> (i % 8));
        out.insert(out.end(), mask.begin(), mask.end());
    }
}

std::vector<u8> makeInstall(u32 entries = kEntries, u8 hashSize = 16, u8 version = 1) {
    std::vector<u8> out{'I', 'N', version, hashSize};
    putBE(out, tagSpecs(entries).size(), 2);
    putBE(out, entries, 4);
    putTags(out, entries);
    for (u32 e = 0; e < entries; ++e) {
        putString(out, "dir\\file" + std::to_string(e));
        for (u32 i = 0; i < hashSize; ++i)
            out.push_back(keyByte(e, i));
        putBE(out, 0x01020300u + e, 4);
    }
    return out;
}

struct DownloadShape {
    u8 version = 1;
    bool checksum = false;
    u8 flagBytes = 0; ///< v2 and later.
    u32 entries = kEntries;
};

std::vector<u8> makeDownload(const DownloadShape& shape) {
    std::vector<u8> out{'D', 'L', shape.version, 16, static_cast<u8>(shape.checksum ? 1 : 0)};
    putBE(out, shape.entries, 4);
    putBE(out, tagSpecs(shape.entries).size(), 2);
    if (shape.version >= 2)
        out.push_back(shape.flagBytes);
    if (shape.version >= 3) {
        out.push_back(0xFE); // base priority
        putBE(out, 0, 3);
    }
    for (u32 e = 0; e < shape.entries; ++e) {
        for (u32 i = 0; i < 16; ++i)
            out.push_back(keyByte(e, i));
        putBE(out, 0xA000000000ULL + e, 5);
        out.push_back(static_cast<u8>(0xFF - e));
        if (shape.checksum)
            putBE(out, 0xC0000000u + e, 4);
        for (u32 i = 0; i < shape.flagBytes; ++i)
            out.push_back(static_cast<u8>(e + i));
    }
    putTags(out, shape.entries);
    return out;
}

const std::vector<DownloadShape> kDownloadShapes{
    {1, false, 0}, {1, true, 0}, {2, false, 1}, {2, true, 2}, {3, false, 0}, {3, true, 5},
};

template <class Manifest>
void checkTags(const Manifest& m, u32 entries) {
    const auto specs = tagSpecs(entries);
    const auto tags = m.tags();
    REQUIRE(tags.size() == specs.size());
    for (u32 t = 0; t < tags.size(); ++t) {
        CHECK(tags[t].name == specs[t].name);
        CHECK(tags[t].type == specs[t].type);
        for (u32 e = 0; e < entries; ++e)
            CHECK(m.hasTag(e, t) == covers(specs[t], e));
        CHECK_FALSE(m.hasTag(entries, t));
    }
    CHECK_FALSE(m.hasTag(0, static_cast<u32>(tags.size())));
}

/// Every proper prefix, and one byte too many, must be refused.
template <class Manifest>
void checkExactLength(std::vector<u8> bytes) {
    for (size_t n = 0; n < bytes.size(); ++n) {
        // A copy of exactly n bytes, so that reading past it is visible to a memory checker.
        const std::vector<u8> cut(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(n));
        INFO("length " << n);
        CHECK_FALSE(Manifest::open(cut).has_value());
    }
    bytes.push_back(0);
    CHECK_FALSE(Manifest::open(bytes).has_value());
}

/// @return True if @p bytes is refused without any allocation above 64 KiB.
template <class Manifest>
bool refusedCheaply(const std::vector<u8>& bytes) {
    g_largestAlloc = 0;
    const bool opened = Manifest::open(bytes).has_value();
    return !opened && g_largestAlloc <= 0x10000;
}

void setBE(std::vector<u8>& bytes, size_t offset, u32 value, int count) {
    for (int i = 0; i < count; ++i)
        bytes[offset + i] = static_cast<u8>(value >> (8 * (count - 1 - i)));
}

std::vector<u8> readFile(const char* path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<u8>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

} // namespace

TEST_CASE("Install manifest: entries and tags", "[casc][manifest]") {
    for (u8 hashSize : {u8(16), u8(32)}) {
        auto m = InstallManifest::open(makeInstall(kEntries, hashSize));
        REQUIRE(m.has_value());
        CHECK(m->version() == 1);
        REQUIRE(m->entryCount() == kEntries);
        for (u32 e = 0; e < kEntries; ++e) {
            auto entry = m->entry(e);
            REQUIRE(entry.has_value());
            CHECK(entry->name == "dir\\file" + std::to_string(e));
            CHECK(entry->size == 0x01020300u + e);
            for (u32 i = 0; i < 16; ++i)
                CHECK(entry->cKey[i] == keyByte(e, i));
        }
        CHECK_FALSE(m->entry(kEntries).has_value());
        checkTags(*m, kEntries);
    }
}

TEST_CASE("Download manifest: versions 1 to 3", "[casc][manifest]") {
    for (const DownloadShape& shape : kDownloadShapes) {
        INFO("version " << int(shape.version) << " checksum " << shape.checksum);
        const auto bytes = makeDownload(shape);
        auto m = DownloadManifest::open(bytes);
        REQUIRE(m.has_value());
        CHECK(m->version() == shape.version);
        CHECK(m->basePriority() == (shape.version >= 3 ? 0xFE : 0));
        REQUIRE(m->entryCount() == kEntries);
        for (u32 e = 0; e < kEntries; ++e) {
            auto entry = m->entry(e);
            REQUIRE(entry.has_value());
            for (u32 i = 0; i < 16; ++i)
                CHECK(entry->eKey[i] == keyByte(e, i));
            CHECK(entry->encodedSize == 0xA000000000ULL + e);
            CHECK(entry->priority == 0xFF - e);
            CHECK(entry->checksum.has_value() == shape.checksum);
            if (entry->checksum)
                CHECK(*entry->checksum == 0xC0000000u + e);
            REQUIRE(entry->flags.size() == shape.flagBytes);
            for (u32 i = 0; i < shape.flagBytes; ++i)
                CHECK(entry->flags[i] == static_cast<u8>(e + i));
        }
        CHECK_FALSE(m->entry(kEntries).has_value());
        checkTags(*m, kEntries);
    }
}

TEST_CASE("Manifests without entries", "[casc][manifest]") {
    auto install = InstallManifest::open(makeInstall(0));
    REQUIRE(install.has_value());
    CHECK(install->entryCount() == 0);
    checkTags(*install, 0);

    auto download = DownloadManifest::open(makeDownload({3, true, 1, 0}));
    REQUIRE(download.has_value());
    CHECK(download->entryCount() == 0);
    checkTags(*download, 0);
}

TEST_CASE("Manifests: truncated and trailing bytes are refused", "[casc][manifest]") {
    checkExactLength<InstallManifest>(makeInstall());
    checkExactLength<InstallManifest>(makeInstall(kEntries, 32));
    for (const DownloadShape& shape : kDownloadShapes) {
        INFO("version " << int(shape.version) << " checksum " << shape.checksum);
        checkExactLength<DownloadManifest>(makeDownload(shape));
    }
}

TEST_CASE("Manifests: bad headers are refused", "[casc][manifest]") {
    auto patched = [](std::vector<u8> bytes, size_t offset, u8 value) {
        bytes[offset] = value;
        return bytes;
    };
    const auto install = makeInstall();
    CHECK_FALSE(InstallManifest::open(patched(install, 0, 'X')));
    CHECK_FALSE(InstallManifest::open(patched(install, 2, 0)));
    CHECK_FALSE(InstallManifest::open(patched(install, 2, 2)));
    CHECK_FALSE(InstallManifest::open(makeInstall(kEntries, 20)));

    const auto download = makeDownload({1, false, 0});
    CHECK_FALSE(DownloadManifest::open(patched(download, 0, 'X')));
    CHECK_FALSE(DownloadManifest::open(patched(download, 2, 0)));
    CHECK_FALSE(DownloadManifest::open(patched(download, 2, 4)));
    CHECK_FALSE(DownloadManifest::open(patched(download, 3, 9)));
    CHECK_FALSE(DownloadManifest::open(patched(download, 3, 32)));
}

TEST_CASE("Manifests: huge counts are refused without large allocations", "[casc][manifest]") {
    for (u32 count : {0xFFFFFFFFu, 0xFFFFFFF9u, 10'000'000u, kEntries + 1}) {
        INFO("entry count " << count);
        auto install = makeInstall();
        setBE(install, 6, count, 4);
        CHECK(refusedCheaply<InstallManifest>(install));
        auto download = makeDownload({3, true, 2});
        setBE(download, 5, count, 4);
        CHECK(refusedCheaply<DownloadManifest>(download));

        // Without tags, no oversized mask gives the count away.
        std::vector<u8> tagless = {'I', 'N', 1, 16, 0, 0, 0, 0, 0, 0};
        setBE(tagless, 6, count, 4);
        CHECK(refusedCheaply<InstallManifest>(tagless));
        tagless = {'D', 'L', 1, 16, 0, 0, 0, 0, 0, 0, 0};
        setBE(tagless, 5, count, 4);
        CHECK(refusedCheaply<DownloadManifest>(tagless));
    }
    auto install = makeInstall();
    setBE(install, 4, 0xFFFF, 2);
    CHECK(refusedCheaply<InstallManifest>(install));
    auto download = makeDownload({1, false, 0});
    setBE(download, 9, 0xFFFF, 2);
    CHECK(refusedCheaply<DownloadManifest>(download));
}

TEST_CASE("Manifests: move", "[casc][manifest]") {
    auto install = InstallManifest::open(makeInstall());
    REQUIRE(install.has_value());
    InstallManifest movedInstall = std::move(*install);
    checkTags(movedInstall, kEntries);
    CHECK(install->version() == 0);
    CHECK(install->entryCount() == 0);
    CHECK(install->tags().empty());
    CHECK_FALSE(install->entry(0));
    CHECK_FALSE(install->hasTag(0, 0));
    *install = std::move(movedInstall);
    checkTags(*install, kEntries);

    // The flags view stays valid across a move.
    auto download = DownloadManifest::open(makeDownload({3, true, 2}));
    REQUIRE(download.has_value());
    const auto flags = download->entry(1)->flags;
    DownloadManifest movedDownload = std::move(*download);
    CHECK(flags.data() == movedDownload.entry(1)->flags.data());
    checkTags(movedDownload, kEntries);
    CHECK(download->version() == 0);
    CHECK(download->basePriority() == 0);
    CHECK(download->entryCount() == 0);
    CHECK(download->tags().empty());
    CHECK_FALSE(download->entry(0));
    CHECK_FALSE(download->hasTag(0, 0));
    *download = std::move(movedDownload);
    checkTags(*download, kEntries);
}

TEST_CASE("Install root: reads an install manifest", "[casc][manifest]") {
    // More lenient than InstallManifest: any version, and trailing bytes are ignored.
    auto bytes = makeInstall(kEntries, 32, 7);
    bytes.push_back(0);
    auto root = InstallRoot::parse(bytes);
    REQUIRE(root != nullptr);
    REQUIRE(root->tags().size() == 2);
    CHECK(root->tags()[0].name == "Windows");
    CHECK(static_cast<u16>(root->tags()[1].type) == 0x8003);
    const auto found = root->findByPath("dir\\file3");
    REQUIRE(found.size() == 1);
    CHECK(found[0]->fileSize == 0x01020303u);
    for (u32 i = 0; i < 16; ++i)
        CHECK(found[0]->cKey[i] == keyByte(3, i));

    CHECK(InstallRoot::parse(makeInstall(0)) == nullptr);
    CHECK(InstallRoot::parse(makeInstall(kEntries, 20)) == nullptr);
    bytes = makeInstall();
    bytes.pop_back();
    CHECK(InstallRoot::parse(bytes) == nullptr);
}

TEST_CASE("Install manifest: real file", "[casc][manifest]") {
    const char* path = std::getenv("WHITEOUT_INSTALL_MANIFEST");
    if (!path)
        SKIP("WHITEOUT_INSTALL_MANIFEST is not set");
    const auto bytes = readFile(path);
    REQUIRE_FALSE(bytes.empty());
    auto m = InstallManifest::open(bytes);
    REQUIRE(m.has_value());

    // Rebuild the length from what was parsed: nothing may be left over.
    size_t size = 10;
    for (const auto& tag : m->tags()) {
        CHECK_FALSE(tag.name.empty());
        size += tag.name.size() + 3 + (m->entryCount() + 7) / 8;
    }
    REQUIRE(bytes.size() > 3);
    for (u32 i = 0; i < m->entryCount(); ++i) {
        const auto entry = m->entry(i);
        REQUIRE(entry.has_value());
        size += entry->name.size() + 1 + bytes[3] + 4;
    }
    CHECK(size == bytes.size());
}

TEST_CASE("Download manifest: real file", "[casc][manifest]") {
    const char* path = std::getenv("WHITEOUT_DOWNLOAD_MANIFEST");
    if (!path)
        SKIP("WHITEOUT_DOWNLOAD_MANIFEST is not set");
    const auto bytes = readFile(path);
    REQUIRE_FALSE(bytes.empty());
    auto m = DownloadManifest::open(bytes);
    REQUIRE(m.has_value());

    size_t size = m->version() == 1 ? 11 : m->version() == 2 ? 12 : 16;
    for (u32 i = 0; i < m->entryCount(); ++i) {
        const auto entry = m->entry(i);
        REQUIRE(entry.has_value());
        size += 16 + 5 + 1 + (entry->checksum ? 4 : 0) + entry->flags.size();
    }
    for (const auto& tag : m->tags()) {
        CHECK_FALSE(tag.name.empty());
        size += tag.name.size() + 3 + (m->entryCount() + 7) / 8;
    }
    CHECK(size == bytes.size());
}
