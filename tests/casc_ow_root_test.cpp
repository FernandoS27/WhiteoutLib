// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_ow_root_test: Validates Overwatch (Tank) root manifest parsing using
/// synthetic data.

#include "../src/whiteout/storages/casc/roots/ow_root.h"
#include "../src/whiteout/storages/casc/roots/root.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

// ============================================================================
// Binary builder helpers
// ============================================================================

static void writeLE32(std::vector<u8>& buf, u32 v) {
    buf.push_back(u8(v));
    buf.push_back(u8(v >> 8));
    buf.push_back(u8(v >> 16));
    buf.push_back(u8(v >> 24));
}

static void writeLE64(std::vector<u8>& buf, u64 v) {
    writeLE32(buf, u32(v));
    writeLE32(buf, u32(v >> 32));
}

static void writeBytes(std::vector<u8>& buf, const void* data, size_t len) {
    auto p = static_cast<const u8*>(data);
    buf.insert(buf.end(), p, p + len);
}

/// Create a synthetic CKey: [seed, seed+1, ... seed+15].
static std::array<u8, 16> makeCKey(u8 seed) {
    std::array<u8, 16> key;
    for (int i = 0; i < 16; ++i) key[i] = u8(seed + i);
    return key;
}

/// Convert a 16-byte key to a 32-character hex string.
static std::string hexStr(const std::array<u8, 16>& key) {
    static const char hex[] = "0123456789abcdef";
    std::string s;
    s.reserve(32);
    for (auto b : key) {
        s.push_back(hex[b >> 4]);
        s.push_back(hex[b & 0xF]);
    }
    return s;
}

// ============================================================================
// Text root builder
// ============================================================================

/// Build a synthetic Overwatch text root file.
static std::vector<u8> buildTextRoot(
    const std::vector<OwRootFileEntry>& entries,
    bool includeFileId = true,
    bool includeInstallPath = true) {

    std::string text;

    // Header line
    text += "#";
    if (includeFileId) text += "FILEID|";
    text += "MD5|CHUNK_ID|PRIORITY|MPRIORITY|FILENAME";
    if (includeInstallPath) text += "|INSTALLPATH";
    text += "\n";

    // Data rows
    for (auto& e : entries) {
        if (includeFileId) {
            text += e.fileId;
            text += "|";
        }
        text += hexStr(e.md5);
        text += "|";
        text += std::to_string(e.chunkId);
        text += "|";
        text += std::to_string(e.priority);
        text += "|";
        text += std::to_string(e.mPriority);
        text += "|";
        text += e.fileName;
        if (includeInstallPath) {
            text += "|";
            text += e.installPath;
        }
        text += "\n";
    }

    return std::vector<u8>(text.begin(), text.end());
}

// ============================================================================
// CMF builder
// ============================================================================

/// Build a minimal unencrypted CMF v25 blob.
/// @param hashEntries GUID + CKey pairs.
/// @param buildVersion Build version to encode in header.
static std::vector<u8> buildCmfV25(
    const std::vector<std::pair<u64, std::array<u8, 16>>>& hashEntries,
    u32 buildVersion = 60000) {

    i32 dataCount = i32(hashEntries.size());
    i32 entryCount = dataCount; // entries match data for simplicity

    std::vector<u8> buf;

    // V25 header (40 bytes):
    // buildVersion(4) + unk04(4) + unk08(4) + unk0C(4) + unk10(4) + unk14(4)
    // + dataCount(4) + unk1C(4) + entryCount(4) + magic(4)
    writeLE32(buf, buildVersion);   // buildVersion
    writeLE32(buf, 0);              // unk04
    writeLE32(buf, 0);              // unk08
    writeLE32(buf, 0);              // unk0C
    writeLE32(buf, 0);              // unk10
    writeLE32(buf, 0);              // unk14
    writeLE32(buf, u32(dataCount)); // dataCount
    writeLE32(buf, 0);              // unk1C
    writeLE32(buf, u32(entryCount));// entryCount
    // Magic: version 25, non-encrypted = (25 << 24) | lower 3 bytes
    writeLE32(buf, 0x19000000u);    // magic: version 25, non-encrypted

    // CMF entries (20 bytes each): index(4) + hashA(8) + hashB(8)
    for (i32 i = 0; i < entryCount; ++i) {
        writeLE32(buf, u32(i + 1));              // index
        writeLE64(buf, hashEntries[size_t(i)].first); // hashA = GUID
        writeLE64(buf, 0);                       // hashB
    }

    // Hash data v25 (29 bytes each): GUID(8) + Size(4) + Unknown(1) + CKey(16)
    for (auto& [guid, ckey] : hashEntries) {
        writeLE64(buf, guid);
        writeLE32(buf, 1024); // size = 1024 (arbitrary)
        buf.push_back(0);     // unknown
        writeBytes(buf, ckey.data(), 16);
    }

    return buf;
}

/// Build a minimal unencrypted CMF v24 blob (no Unknown byte in hash data).
static std::vector<u8> buildCmfV24(
    const std::vector<std::pair<u64, std::array<u8, 16>>>& hashEntries,
    u32 buildVersion = 55000) {

    i32 dataCount = i32(hashEntries.size());
    i32 entryCount = dataCount;

    std::vector<u8> buf;

    // V25 header layout but with version 24 magic.
    writeLE32(buf, buildVersion);
    writeLE32(buf, 0);
    writeLE32(buf, 0);
    writeLE32(buf, 0);
    writeLE32(buf, 0);
    writeLE32(buf, 0);
    writeLE32(buf, u32(dataCount));
    writeLE32(buf, 0);
    writeLE32(buf, u32(entryCount));
    writeLE32(buf, 0x18000000u);    // magic: version 24, non-encrypted

    // CMF entries.
    for (i32 i = 0; i < entryCount; ++i) {
        writeLE32(buf, u32(i + 1));
        writeLE64(buf, hashEntries[size_t(i)].first);
        writeLE64(buf, 0);
    }

    // Hash data v24 (28 bytes each): GUID(8) + Size(4) + CKey(16) — no Unknown byte.
    for (auto& [guid, ckey] : hashEntries) {
        writeLE64(buf, guid);
        writeLE32(buf, 512);
        writeBytes(buf, ckey.data(), 16);
    }

    return buf;
}

/// Build a minimal unencrypted pre-1.22 CMF blob: a 36-byte header (one fewer
/// unknown than the 1.22 layout) and 28-byte hash records.
static std::vector<u8> buildCmfV100(
    const std::vector<std::pair<u64, std::array<u8, 16>>>& hashEntries,
    u32 buildVersion = 30000) {

    i32 dataCount = i32(hashEntries.size());
    i32 entryCount = dataCount;

    std::vector<u8> buf;

    // buildVersion(4) + unk04(4) + unk08(4) + unk10(4) + unk14(4)
    // + dataCount(4) + unk1C(4) + entryCount(4) + magic(4)
    writeLE32(buf, buildVersion);
    writeLE32(buf, 0);
    writeLE32(buf, 0);
    writeLE32(buf, 0);
    writeLE32(buf, 0);
    writeLE32(buf, u32(dataCount));
    writeLE32(buf, 0);
    writeLE32(buf, u32(entryCount));
    writeLE32(buf, 0x18000000u);    // magic: version 24, non-encrypted

    for (i32 i = 0; i < entryCount; ++i) {
        writeLE32(buf, u32(i + 1));
        writeLE64(buf, hashEntries[size_t(i)].first);
        writeLE64(buf, 0);
    }

    for (auto& [guid, ckey] : hashEntries) {
        writeLE64(buf, guid);
        writeLE32(buf, 256);
        writeBytes(buf, ckey.data(), 16);
    }

    return buf;
}

/// Build a minimal unencrypted CMF v26 blob (1.48+).
static std::vector<u8> buildCmfV26(
    const std::vector<std::pair<u64, std::array<u8, 16>>>& hashEntries,
    u32 buildVersion = 70000) {

    i32 dataCount = i32(hashEntries.size());
    i32 entryCount = dataCount;

    std::vector<u8> buf;

    // V26 header (48 bytes):
    // buildVersion(4) + unk04(4) + unk08(4) + unk0C(4) + unk10(4) + unk14(4)
    // + unk18(4) + dataPatchRecordCount(4) + dataCount(4) + entryPatchRecordCount(4)
    // + entryCount(4) + magic(4)
    writeLE32(buf, buildVersion);
    writeLE32(buf, 0);              // unk04
    writeLE32(buf, 0);              // unk08
    writeLE32(buf, 0);              // unk0C
    writeLE32(buf, 0);              // unk10
    writeLE32(buf, 0);              // unk14
    writeLE32(buf, 0);              // unk18
    writeLE32(buf, 0);              // dataPatchRecordCount
    writeLE32(buf, u32(dataCount)); // dataCount
    writeLE32(buf, 0);              // entryPatchRecordCount
    writeLE32(buf, u32(entryCount));// entryCount
    writeLE32(buf, 0x1A000000u);    // magic: version 26, non-encrypted

    // CMF entries.
    for (i32 i = 0; i < entryCount; ++i) {
        writeLE32(buf, u32(i + 1));
        writeLE64(buf, hashEntries[size_t(i)].first);
        writeLE64(buf, 0);
    }

    // Hash data v25+ (29 bytes each).
    for (auto& [guid, ckey] : hashEntries) {
        writeLE64(buf, guid);
        writeLE32(buf, 2048);
        buf.push_back(0);
        writeBytes(buf, ckey.data(), 16);
    }

    return buf;
}

// ============================================================================
// Tests — Text root parsing
// ============================================================================

TEST_CASE("OW text root parse basic", "[casc][ow_root]") {
    std::vector<OwRootFileEntry> entries = {
        {"1", makeCKey(0x10), 0, 1, 0, "Win_SPWin_RCN_LenUS_TenUS.cmf", ""},
        {"2", makeCKey(0x20), 0, 1, 0, "Win_SPWin_RCN_LenUS_TenUS.apm", ""},
        {"3", makeCKey(0x30), 0, 1, 0, "Win_SPWin_RCN_LenUS_TenUS.trg", ""},
    };

    auto blob = buildTextRoot(entries);
    auto root = OwRoot::parse(blob);
    REQUIRE(root != nullptr);
    CHECK(root->format() == RootFormat::Overwatch);

    // Should have 3 manifest entries.
    CHECK(root->manifestEntries().size() == 3);
    CHECK(root->manifestEntries()[0].fileName == "Win_SPWin_RCN_LenUS_TenUS.cmf");
    CHECK(root->manifestEntries()[1].fileName == "Win_SPWin_RCN_LenUS_TenUS.apm");
    CHECK(root->manifestEntries()[2].fileName == "Win_SPWin_RCN_LenUS_TenUS.trg");

    // Should have 3 root entries for the manifest files themselves.
    CHECK(root->entryCount() == 3);
}

TEST_CASE("OW text root with multiple manifest files", "[casc][ow_root]") {
    std::vector<OwRootFileEntry> entries = {
        {"1", makeCKey(0x10), 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
        {"2", makeCKey(0x20), 0, 1, 0, "Win_SPWin_RCN.apm", ""},
        {"3", makeCKey(0x30), 0, 1, 0, "Win_SPWin_RCN.trg", ""},
        {"4", makeCKey(0x40), 0, 1, 0, "Win_SPWin_RCN_LenUS.cmf", ""},
        {"5", makeCKey(0x50), 0, 1, 0, "Win_SPWin_RCN_LenUS.apm", ""},
        {"6", makeCKey(0x60), 0, 1, 0, "Win_SPWin_RCN_LenUS.trg", ""},
        {"7", makeCKey(0x70), 0, 1, 0, "Win_SPWin_RCN_speech_LenUS.cmf", ""},
    };

    auto blob = buildTextRoot(entries);
    auto root = OwRoot::parse(blob);
    REQUIRE(root != nullptr);

    CHECK(root->manifestEntries().size() == 7);
    CHECK(root->entryCount() == 7);
}

TEST_CASE("OW text root with CR+LF line endings", "[casc][ow_root]") {
    // Build a root with \r\n line endings.
    std::string text =
        "#MD5|FILENAME\r\n"
        + hexStr(makeCKey(0x10)) + "|test.cmf\r\n"
        + hexStr(makeCKey(0x20)) + "|test.apm\r\n";

    std::vector<u8> blob(text.begin(), text.end());
    auto root = OwRoot::parse(blob);
    REQUIRE(root != nullptr);

    CHECK(root->manifestEntries().size() == 2);
    CHECK(root->manifestEntries()[0].fileName == "test.cmf");
    CHECK(root->manifestEntries()[1].fileName == "test.apm");
}

TEST_CASE("OW text root minimal columns", "[casc][ow_root]") {
    // Only MD5 and FILENAME columns.
    std::string text =
        "#MD5|FILENAME\n"
        + hexStr(makeCKey(0xAA)) + "|minimal.cmf\n";

    std::vector<u8> blob(text.begin(), text.end());
    auto root = OwRoot::parse(blob);
    REQUIRE(root != nullptr);
    CHECK(root->manifestEntries().size() == 1);
    CHECK(root->manifestEntries()[0].md5 == makeCKey(0xAA));
}

TEST_CASE("OW text root rejects non-text data", "[casc][ow_root]") {
    // Binary data that doesn't start with '#'.
    std::vector<u8> binary = {0x00, 0x01, 0x02, 0x03};
    CHECK(OwRoot::parse(binary) == nullptr);

    // Empty data.
    std::vector<u8> empty;
    CHECK(OwRoot::parse(empty) == nullptr);
}

TEST_CASE("OW text root rejects header without required columns", "[casc][ow_root]") {
    // Header missing FILENAME.
    std::string text = "#MD5|PRIORITY\n" + hexStr(makeCKey(0x10)) + "|1\n";
    std::vector<u8> blob(text.begin(), text.end());
    CHECK(OwRoot::parse(blob) == nullptr);

    // Header missing MD5.
    std::string text2 = "#FILENAME|PRIORITY\ntest.cmf|1\n";
    std::vector<u8> blob2(text2.begin(), text2.end());
    CHECK(OwRoot::parse(blob2) == nullptr);
}

TEST_CASE("OW text root skips entries with invalid MD5", "[casc][ow_root]") {
    std::string text =
        "#MD5|FILENAME\n"
        "not_a_valid_hex|bad.cmf\n"
        + hexStr(makeCKey(0x50)) + "|good.cmf\n";

    std::vector<u8> blob(text.begin(), text.end());
    auto root = OwRoot::parse(blob);
    REQUIRE(root != nullptr);

    // Only the valid entry should be present.
    CHECK(root->manifestEntries().size() == 1);
    CHECK(root->manifestEntries()[0].fileName == "good.cmf");
}

// ============================================================================
// Tests — CMF resolution
// ============================================================================

TEST_CASE("OW root resolves CMF v25 entries", "[casc][ow_root]") {
    auto cmfCKey = makeCKey(0xA0);

    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {0x0000000100000001ULL, makeCKey(0xB0)},
        {0x0000000100000002ULL, makeCKey(0xB1)},
        {0x0000000100000003ULL, makeCKey(0xB2)},
    };

    auto cmfBlob = buildCmfV25(cmfHashEntries);

    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return cmfBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // 1 manifest entry + 3 CMF hash entries = 4 total.
    CHECK(root->entryCount() == 4);

    // Look up by GUID.
    auto found = root->findByGuid(0x0000000100000001ULL);
    REQUIRE_FALSE(found.empty());
    CHECK(found[0]->cKey == makeCKey(0xB0));
    CHECK(found[0]->fileSize == 1024);

    auto found2 = root->findByGuid(0x0000000100000003ULL);
    REQUIRE_FALSE(found2.empty());
    CHECK(found2[0]->cKey == makeCKey(0xB2));

    // GUID not in CMF.
    auto missing = root->findByGuid(0xDEADDEADDEADDEADULL);
    CHECK(missing.empty());
}

TEST_CASE("OW root resolves CMF v24 entries", "[casc][ow_root]") {
    auto cmfCKey = makeCKey(0xC0);

    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {0x0000000200000001ULL, makeCKey(0xD0)},
        {0x0000000200000002ULL, makeCKey(0xD1)},
    };

    auto cmfBlob = buildCmfV24(cmfHashEntries);

    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return cmfBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // 1 manifest + 2 CMF = 3 entries.
    CHECK(root->entryCount() == 3);

    auto found = root->findByGuid(0x0000000200000001ULL);
    REQUIRE_FALSE(found.empty());
    CHECK(found[0]->cKey == makeCKey(0xD0));
    CHECK(found[0]->fileSize == 512);
}

TEST_CASE("OW root resolves CMF v26 entries", "[casc][ow_root]") {
    auto cmfCKey = makeCKey(0xE0);

    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {0x0000000300000001ULL, makeCKey(0xF0)},
        {0x0000000300000002ULL, makeCKey(0xF1)},
        {0x0000000300000003ULL, makeCKey(0xF2)},
        {0x0000000300000004ULL, makeCKey(0xF3)},
    };

    auto cmfBlob = buildCmfV26(cmfHashEntries);

    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return cmfBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // 1 manifest + 4 CMF = 5 entries.
    CHECK(root->entryCount() == 5);

    auto found = root->findByGuid(0x0000000300000004ULL);
    REQUIRE_FALSE(found.empty());
    CHECK(found[0]->cKey == makeCKey(0xF3));
    CHECK(found[0]->fileSize == 2048);
}

TEST_CASE("OW root resolves multiple CMF files", "[casc][ow_root]") {
    auto cmfCKey1 = makeCKey(0x10);
    auto cmfCKey2 = makeCKey(0x20);
    auto apmCKey = makeCKey(0x30); // Should not be resolved as CMF.

    std::vector<std::pair<u64, std::array<u8, 16>>> cmf1Entries = {
        {0x0001000000000001ULL, makeCKey(0x41)},
        {0x0001000000000002ULL, makeCKey(0x42)},
    };
    std::vector<std::pair<u64, std::array<u8, 16>>> cmf2Entries = {
        {0x0002000000000001ULL, makeCKey(0x51)},
    };

    auto cmfBlob1 = buildCmfV25(cmf1Entries);
    auto cmfBlob2 = buildCmfV25(cmf2Entries);

    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey1.data(), 16) == 0) return cmfBlob1;
        if (std::memcmp(cKey.data(), cmfCKey2.data(), 16) == 0) return cmfBlob2;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey1, 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
        {"2", cmfCKey2, 0, 1, 0, "Win_SPWin_RCN_speech_LenUS.cmf", ""},
        {"3", apmCKey, 0, 1, 0, "Win_SPWin_RCN.apm", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // 3 manifest + 2 cmf1 + 1 cmf2 = 6 entries.
    CHECK(root->entryCount() == 6);

    // Entries from CMF 1.
    auto found1 = root->findByGuid(0x0001000000000001ULL);
    REQUIRE_FALSE(found1.empty());
    CHECK(found1[0]->cKey == makeCKey(0x41));

    // Entries from CMF 2.
    auto found2 = root->findByGuid(0x0002000000000001ULL);
    REQUIRE_FALSE(found2.empty());
    CHECK(found2[0]->cKey == makeCKey(0x51));
}

TEST_CASE("OW root without resolver only parses manifests", "[casc][ow_root]") {
    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", makeCKey(0x10), 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
        {"2", makeCKey(0x20), 0, 1, 0, "Win_SPWin_RCN.apm", ""},
    };

    auto blob = buildTextRoot(manifestEntries);
    auto root = OwRoot::parse(blob, nullptr); // No resolver.
    REQUIRE(root != nullptr);

    // Only manifest entries, no CMF data.
    CHECK(root->entryCount() == 2);
}

TEST_CASE("OW root with failing resolver is lenient", "[casc][ow_root]") {
    CKeyResolver resolver = [](std::span<const u8, 16>) -> std::vector<u8> {
        return {}; // Always fails.
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", makeCKey(0x10), 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // Only the manifest entry itself (CMF resolution failed gracefully).
    CHECK(root->entryCount() == 1);
}

// ============================================================================
// Tests — Path lookup
// ============================================================================

TEST_CASE("OW root findByPath for manifest entries", "[casc][ow_root]") {
    std::vector<OwRootFileEntry> entries = {
        {"1", makeCKey(0x10), 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
        {"2", makeCKey(0x20), 0, 1, 0, "Win_SPWin_RCN.apm", ""},
    };

    auto blob = buildTextRoot(entries);
    auto root = OwRoot::parse(blob);
    REQUIRE(root != nullptr);

    // Path lookup should match (case-insensitive).
    auto found = root->findByPath("Win_SPWin_RCN.cmf");
    REQUIRE_FALSE(found.empty());
    CHECK(found[0]->cKey == makeCKey(0x10));

    // Case-insensitive.
    auto foundUpper = root->findByPath("WIN_SPWIN_RCN.CMF");
    REQUIRE_FALSE(foundUpper.empty());
    CHECK(foundUpper[0]->cKey == makeCKey(0x10));

    // Non-existent.
    auto missing = root->findByPath("nonexistent.cmf");
    CHECK(missing.empty());
}

TEST_CASE("OW root findByPath for CMF content entries", "[casc][ow_root]") {
    auto cmfCKey = makeCKey(0x10);
    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {12345ULL, makeCKey(0xB0)},
    };

    auto cmfBlob = buildCmfV25(cmfHashEntries);
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return cmfBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // Assets are named the way CascLib names them: the manifest's platform,
    // locale and asset fields become folders, the GUID a 16-digit hex leaf.
    auto found = root->findByPath("ContentManifestFiles\\Windows-RCN\\0000000000003039");
    REQUIRE_FALSE(found.empty());
    CHECK(found[0]->cKey == makeCKey(0xB0));
}

TEST_CASE("OW root asset paths carry platform, locale and asset", "[casc][ow_root]") {
    auto cmfCKey = makeCKey(0x10);
    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {0x05D0000000000086ULL, makeCKey(0xB0)},
    };

    auto cmfBlob = buildCmfV25(cmfHashEntries);
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return cmfBlob;
        return {};
    };

    // Overwatch shipped these names title-cased and later lowercased them; both
    // spellings have to land on the same asset path.
    for (auto* spelling : {"TactManifest/Win_SPWin_RCN_LesES_Speech_EExt.cmf",
                           "tactmanifest/win_spwin_rcn_leses_speech_eext.cmf"}) {
        INFO(spelling);
        std::vector<OwRootFileEntry> manifestEntries = {
            {"1", cmfCKey, 0, 1, 0, spelling, ""},
        };

        auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
        REQUIRE(root != nullptr);

        auto found =
            root->findByPath("ContentManifestFiles\\Windows-RCN\\esES\\Speech\\05d0000000000086");
        REQUIRE_FALSE(found.empty());
        CHECK(found[0]->cKey == makeCKey(0xB0));
    }
}

// ============================================================================
// Tests — FileDataId (should return empty for OW)
// ============================================================================

TEST_CASE("OW root findByFileDataId always empty", "[casc][ow_root]") {
    std::vector<OwRootFileEntry> entries = {
        {"1", makeCKey(0x10), 0, 1, 0, "test.cmf", ""},
    };

    auto blob = buildTextRoot(entries);
    auto root = OwRoot::parse(blob);
    REQUIRE(root != nullptr);

    CHECK(root->findByFileDataId(1).empty());
    CHECK(root->findByFileDataId(0).empty());
    CHECK(root->findByFileDataId(999999).empty());
}

// ============================================================================
// Tests — Enumerate
// ============================================================================

TEST_CASE("OW root enumerate all entries", "[casc][ow_root]") {
    auto cmfCKey = makeCKey(0x10);
    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {100ULL, makeCKey(0xA0)},
        {200ULL, makeCKey(0xA1)},
        {300ULL, makeCKey(0xA2)},
    };

    auto cmfBlob = buildCmfV25(cmfHashEntries);
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0) return cmfBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "root.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // 1 manifest + 3 CMF = 4.
    size_t count = 0;
    root->enumerate([&](const RootEntry&, std::string_view) { ++count; return true; });
    CHECK(count == 4);

    // Early termination.
    size_t partial = 0;
    root->enumerate([&](const RootEntry&, std::string_view) { ++partial; return partial < 2; });
    CHECK(partial == 2);
}

// ============================================================================
// Tests — Auto-detection via RootManifest::parse
// ============================================================================

TEST_CASE("Auto-detection routes OW text root to OwRoot", "[casc][ow_root]") {
    std::vector<OwRootFileEntry> entries = {
        {"1", makeCKey(0x10), 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
    };

    auto blob = buildTextRoot(entries);
    auto root = RootManifest::parse(blob);
    REQUIRE(root != nullptr);
    CHECK(root->format() == RootFormat::Overwatch);
    CHECK(root->entryCount() == 1);
}

TEST_CASE("Auto-detection does not misidentify binary roots as OW", "[casc][ow_root]") {
    // WoW MFST root (starts with 'M', not '#').
    std::vector<u8> mfstBlob = {0x4D, 0x46, 0x53, 0x54, 0x01, 0x00, 0x00, 0x00};
    // RootManifest::parse should NOT return an OwRoot here.
    // (It will likely fail or return a WoW root attempt.)
    auto root = RootManifest::parse(mfstBlob);
    if (root) {
        CHECK(root->format() != RootFormat::Overwatch);
    }
}

// ============================================================================
// Tests — Edge cases
// ============================================================================

TEST_CASE("OW root edge cases", "[casc][ow_root]") {
    // Empty data.
    std::vector<u8> empty;
    CHECK(OwRoot::parse(empty) == nullptr);

    // Single byte '#' only.
    std::vector<u8> justHash = {'#'};
    CHECK(OwRoot::parse(justHash) == nullptr);

    // Header only, no data rows.
    std::string headerOnly = "#MD5|FILENAME\n";
    std::vector<u8> blob(headerOnly.begin(), headerOnly.end());
    CHECK(OwRoot::parse(blob) == nullptr);
}

TEST_CASE("OW root handles CMF with zero entries", "[casc][ow_root]") {
    auto cmfCKey = makeCKey(0x10);

    // Build a CMF with 0 entries.
    std::vector<std::pair<u64, std::array<u8, 16>>> noEntries;
    auto cmfBlob = buildCmfV25(noEntries);

    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0) return cmfBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "empty.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // Only the manifest entry.
    CHECK(root->entryCount() == 1);
}

TEST_CASE("OW root ignores non-CMF files during resolution", "[casc][ow_root]") {
    bool resolverCalled = false;

    CKeyResolver resolver = [&](std::span<const u8, 16>) -> std::vector<u8> {
        resolverCalled = true;
        return {};
    };

    // Only .apm and .trg files, no .cmf.
    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", makeCKey(0x10), 0, 1, 0, "Win_SPWin_RCN.apm", ""},
        {"2", makeCKey(0x20), 0, 1, 0, "Win_SPWin_RCN.trg", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // Resolver should not be called for non-CMF files.
    CHECK_FALSE(resolverCalled);
    CHECK(root->entryCount() == 2);
}

TEST_CASE("OW root separates one GUID across manifests", "[casc][ow_root]") {
    // The same asset appears in every manifest that ships it, so a path lookup
    // has to pick the right one out of the GUID's candidates.
    std::vector<std::pair<u64, std::array<u8, 16>>> rcnEntries = {{0x99ULL, makeCKey(0x70)}};
    std::vector<std::pair<u64, std::array<u8, 16>>> devEntries = {{0x99ULL, makeCKey(0x80)}};

    auto rcnBlob = buildCmfV26(rcnEntries);
    auto devBlob = buildCmfV26(devEntries);
    auto rcnCKey = makeCKey(0x10);
    auto devCKey = makeCKey(0x20);

    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), rcnCKey.data(), 16) == 0)
            return rcnBlob;
        if (std::memcmp(cKey.data(), devCKey.data(), 16) == 0)
            return devBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", rcnCKey, 0, 1, 0, "TactManifest/WinPrism_SPWin_RCN_EExt.cmf", ""},
        {"2", devCKey, 0, 1, 0, "TactManifest/WinPrism_SPWin_RDev_EExt.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);
    CHECK(root->entryCount() == 4);

    // The GUID reaches both; each path reaches exactly one.
    CHECK(root->findByGuid(0x99ULL).size() == 2);

    auto rcn = root->findByPath("ContentManifestFiles\\Windows-RCN\\0000000000000099");
    REQUIRE(rcn.size() == 1);
    CHECK(rcn[0]->cKey == makeCKey(0x70));

    auto dev = root->findByPath("ContentManifestFiles\\Windows-RDev\\0000000000000099");
    REQUIRE(dev.size() == 1);
    CHECK(dev[0]->cKey == makeCKey(0x80));

    // A well-formed but absent asset path, and a manifest row, both still work.
    CHECK(root->findByPath("ContentManifestFiles\\Windows-RCN\\0000000000000098").empty());
    CHECK_FALSE(root->findByPath("TactManifest/WinPrism_SPWin_RCN_EExt.cmf").empty());
}

TEST_CASE("OW root resolves pre-1.22 CMF entries", "[casc][ow_root]") {
    auto cmfCKey = makeCKey(0x10);
    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {0x1111ULL, makeCKey(0xC0)},
        {0x2222ULL, makeCKey(0xC1)},
    };

    auto cmfBlob = buildCmfV100(cmfHashEntries);
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return cmfBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);
    CHECK(root->entryCount() == 3);

    auto found = root->findByGuid(0x2222ULL);
    REQUIRE_FALSE(found.empty());
    CHECK(found[0]->cKey == makeCKey(0xC1));
    CHECK(found[0]->fileSize == 256);
}

TEST_CASE("OW root header layout follows the build version, not the magic",
          "[casc][ow_root]") {
    // A 1.22-layout CMF whose magic byte says version 26. Selecting the layout
    // from the magic would read the counts 8 bytes too far in and lose the
    // entries; selecting it from the build version reads them correctly.
    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {0x4242ULL, makeCKey(0xD0)},
    };
    auto cmfBlob = buildCmfV25(cmfHashEntries, 60000);
    cmfBlob[36] = 0x00;
    cmfBlob[37] = 0x00;
    cmfBlob[38] = 0x00;
    cmfBlob[39] = 0x1A; // magic: version 26, non-encrypted

    auto cmfCKey = makeCKey(0x10);
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return cmfBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);
    CHECK(root->entryCount() == 2);
    CHECK_FALSE(root->findByGuid(0x4242ULL).empty());
}

TEST_CASE("OW root skips CMFs it cannot decrypt", "[casc][ow_root]") {
    // This one is flagged encrypted but its body is not, so no key schedule can
    // make sense of it -- the entry-index check rejects it. Dropping one
    // manifest must not cost the others.
    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {0x5555ULL, makeCKey(0xE0)},
    };

    auto plainBlob = buildCmfV26(cmfHashEntries);
    auto encryptedBlob = buildCmfV26(cmfHashEntries);
    encryptedBlob[44] = 0x1B;
    encryptedBlob[45] = 0x66;
    encryptedBlob[46] = 0x6D;
    encryptedBlob[47] = 0x63; // magic: 0x636D661B — "cmf" in the upper 3 bytes

    auto plainCKey = makeCKey(0x10);
    auto encryptedCKey = makeCKey(0x20);
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), plainCKey.data(), 16) == 0)
            return plainBlob;
        if (std::memcmp(cKey.data(), encryptedCKey.data(), 16) == 0)
            return encryptedBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", encryptedCKey, 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
        {"2", plainCKey, 0, 1, 0, "WinPrism_SPWin_RDev.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // Two manifest entries, plus the one asset the readable CMF contributed.
    CHECK(root->entryCount() == 3);
    CHECK_FALSE(root->findByPath("ContentManifestFiles\\Windows-RDev\\0000000000005555").empty());
}

TEST_CASE("OW root handles truncated CMF data gracefully", "[casc][ow_root]") {
    auto cmfCKey = makeCKey(0x10);

    // Return only 10 bytes — too small for a CMF header.
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return std::vector<u8>(10, 0);
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "truncated.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // Only the manifest entry (CMF parsing failed gracefully).
    CHECK(root->entryCount() == 1);
}

// A real encrypted manifest, produced out of band by tools/ow_make_test_cmf.py
// so the encryptor is not our own decryptor run backwards. Build 152736, keyed
// on the manifest name below.
// 160 bytes: 48-byte header + 112 encrypted (98 meaningful, 14 of padding)
// build 152736, name 'Win_SPWin_RDEV_LesMX_EXWin_RCN.cmf'
// key 7dcb7dcb7dcb7dcb7dcb7dcb7dcb7dcb7dcb7dcb7dcb7dcb7dcb7dcb7dcb7dcb
// iv  f0d671e9f0d671e9f0d671e9f0d671e9
// clang-format off
static const u8 kEncryptedCmf[] = {
    0xA0, 0x54, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x1A, 0x66, 0x6D, 0x63,
    0xCD, 0x20, 0xEA, 0x25, 0x2D, 0xF3, 0x92, 0x32, 0x15, 0x8B, 0x68, 0xA6,
    0xCD, 0xFF, 0x37, 0x8D, 0x5A, 0x08, 0xFE, 0xBA, 0xB0, 0xF5, 0x78, 0x24,
    0x5C, 0xCF, 0xE4, 0xFA, 0x74, 0x84, 0x87, 0x48, 0x39, 0x84, 0x16, 0xCE,
    0xB9, 0xBC, 0xEC, 0x48, 0xBF, 0x58, 0xCE, 0x72, 0xAC, 0xCC, 0x69, 0x17,
    0x63, 0x17, 0x11, 0xBE, 0xC6, 0x8C, 0xEF, 0x4B, 0x2E, 0x06, 0xAF, 0x58,
    0x3D, 0x23, 0x6F, 0x66, 0x8F, 0x61, 0xDD, 0xF0, 0x99, 0x61, 0x73, 0x98,
    0xA9, 0x01, 0xC9, 0x9A, 0x67, 0xD3, 0x1C, 0xDA, 0x4E, 0xDF, 0xDE, 0x79,
    0xC4, 0x33, 0xCA, 0x72, 0xD7, 0xAB, 0xA1, 0x8A, 0x6B, 0x7F, 0x6F, 0x5B,
    0xE3, 0xDD, 0xC7, 0x35, 0x80, 0x91, 0x2A, 0x5C, 0x9C, 0x29, 0x40, 0xAA,
    0x7D, 0xB9, 0xE7, 0x05,
};
// clang-format on

TEST_CASE("OW root decrypts an encrypted CMF", "[casc][ow_root][crypto]") {
    auto cmfCKey = makeCKey(0x30);
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return std::vector<u8>(std::begin(kEncryptedCmf), std::end(kEncryptedCmf));
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "Win_SPWin_RDEV_LesMX_EXWin_RCN.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // One manifest row plus the two assets the decrypted CMF carries.
    CHECK(root->entryCount() == 3);

    auto found = root->findByGuid(0x1111ULL);
    REQUIRE(found.size() == 1);
    CHECK(found[0]->fileSize == 2048);
    CHECK(found[0]->cKey[0] == 0xA0);

    auto second = root->findByGuid(0x2222ULL);
    REQUIRE(second.size() == 1);
    CHECK(second[0]->cKey[0] == 0xB0);
}

// The IV is keyed on the manifest name, so the wrong name yields a wrong first
// block -- and the entry-index check is what stops that reaching the index.
TEST_CASE("OW root rejects an encrypted CMF under the wrong name", "[casc][ow_root][crypto]") {
    auto cmfCKey = makeCKey(0x30);
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return std::vector<u8>(std::begin(kEncryptedCmf), std::end(kEncryptedCmf));
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "Win_SPWin_RDEV_LesMX_EXWin_RCX.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);
    CHECK(root->entryCount() == 1);
    CHECK(root->findByGuid(0x1111ULL).empty());
}

// Most locale manifests list no entries, so there is no entry index to check
// and nothing but the records and the padding says whether a key was right.
// Same origin as kEncryptedCmf.
// 144 bytes: 48-byte header + 96 encrypted (87 meaningful, 9 of padding)
// build 152736, name 'Win_SPWin_RCN_LenUS_text_EExt.cmf'
// key cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd
// iv  d9c59b10ec54b7123560d9c59b10ec54
// clang-format off
static const u8 kEncryptedLocaleCmf[] = {
    0xA0, 0x54, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1A, 0x66, 0x6D, 0x63,
    0xC7, 0xAF, 0x5F, 0x7C, 0xD2, 0x24, 0x02, 0xDE, 0x8B, 0x5E, 0xD6, 0x39,
    0x8F, 0x69, 0xE0, 0xEF, 0xAB, 0x97, 0x87, 0xCB, 0x31, 0x58, 0xFF, 0x96,
    0xF7, 0xAD, 0x79, 0x7B, 0x6F, 0xAE, 0x6C, 0xE6, 0x89, 0x30, 0xD8, 0x15,
    0x97, 0x53, 0x11, 0x42, 0x00, 0xFA, 0xDB, 0xD2, 0xA9, 0x8E, 0x77, 0x3C,
    0x6E, 0x6F, 0xEF, 0xF4, 0x49, 0x4D, 0xA6, 0x91, 0x46, 0xE9, 0x6F, 0xA2,
    0x48, 0xAC, 0x04, 0x8B, 0x7C, 0x02, 0xBE, 0xBF, 0x1A, 0x81, 0x83, 0xD8,
    0x68, 0x9E, 0x08, 0xEC, 0xD0, 0x2D, 0x22, 0xDF, 0x46, 0xE4, 0x68, 0x46,
    0x72, 0x17, 0x1C, 0xD3, 0xE3, 0x3F, 0xCB, 0x1C, 0x84, 0x73, 0x3F, 0x89,
};
// clang-format on

static std::unique_ptr<OwRoot> openLocaleCmf(const std::string& name, u32 build) {
    std::vector<u8> cmf(std::begin(kEncryptedLocaleCmf), std::end(kEncryptedLocaleCmf));
    for (int i = 0; i < 4; ++i)
        cmf[size_t(i)] = u8(build >> (8 * i));
    CKeyResolver resolver = [cmf](std::span<const u8, 16>) { return cmf; };
    return OwRoot::fromManifestEntries({{"1", makeCKey(0x30), 0, 1, 0, name, ""}}, resolver);
}

TEST_CASE("OW root decrypts an encrypted CMF with no entries", "[casc][ow_root][crypto]") {
    auto root = openLocaleCmf("Win_SPWin_RCN_LenUS_text_EExt.cmf", 152736);
    REQUIRE(root != nullptr);
    CHECK(root->entryCount() == 4);

    auto found = root->findByGuid(0x00E0000000000C0BULL);
    REQUIRE(found.size() == 1);
    CHECK(found[0]->cKey[0] == 0xC2);
}

// A build nobody has ported falls back to the closest generator below it. That
// guess is nearly always wrong, and used to be taken at its word here: on
// 156318 it put 8.7 million junk records in the index.
TEST_CASE("OW root rejects a wrong key for a CMF with no entries", "[casc][ow_root][crypto]") {
    auto unported = openLocaleCmf("Win_SPWin_RCN_LenUS_text_EExt.cmf", 156318);
    REQUIRE(unported != nullptr);
    CHECK(unported->entryCount() == 1);

    // The right key under the wrong name spoils only the first block, which
    // here is the first record.
    auto misnamed = openLocaleCmf("Win_SPWin_RCN_LenUS_text_EExx.cmf", 152736);
    REQUIRE(misnamed != nullptr);
    CHECK(misnamed->entryCount() == 1);
}

// ============================================================================
// Win and WinPrism manifests
// ============================================================================

namespace {

struct TwinRun {
    std::unique_ptr<OwRoot> root;
    std::vector<u8> fetched; ///< First key byte of every manifest asked for.
};

/// Open a root over @p manifests, whose key bytes pick the asset each manifest
/// contributes. A key in @p unreadable resolves to nothing.
TwinRun openTwins(std::vector<std::pair<std::string, u8>> manifests,
                  std::vector<u8> unreadable = {}) {
    TwinRun run;
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        run.fetched.push_back(cKey[0]);
        if (std::find(unreadable.begin(), unreadable.end(), cKey[0]) != unreadable.end())
            return {};
        return buildCmfV26({{0x0D0000000000001DULL, makeCKey(u8(cKey[0] + 0x80))}});
    };
    std::vector<OwRootFileEntry> entries;
    for (auto const& [name, key] : manifests)
        entries.push_back({"1", makeCKey(key), 0, 1, 0, name, ""});
    run.root = OwRoot::fromManifestEntries(std::move(entries), resolver);
    std::sort(run.fetched.begin(), run.fetched.end());
    return run;
}

} // namespace

TEST_CASE("OW root reads the Prism twin of a manifest", "[casc][ow_root]") {
    // Both spellings, and the Win one listed first as the real root has it.
    for (bool lower : {false, true}) {
        INFO("lowercase " << lower);
        std::string win = "TactManifest/Win_SPWin_RCN_EExt.cmf";
        std::string prism = "TactManifest/WinPrism_SPWin_RCN_EExt.cmf";
        if (lower) {
            for (auto* s : {&win, &prism})
                std::transform(s->begin(), s->end(), s->begin(),
                               [](unsigned char c) { return char(std::tolower(c)); });
        }
        auto run = openTwins({{win, 0x10}, {prism, 0x20}});
        REQUIRE(run.root != nullptr);

        CHECK(run.fetched == std::vector<u8>{0x20});
        auto found = run.root->findByGuid(0x0D0000000000001DULL);
        REQUIRE(found.size() == 1);
        CHECK(found[0]->cKey == makeCKey(0xA0));

        // Not read is not hidden: the manifest itself is still a file.
        CHECK_FALSE(run.root->findByPath(win).empty());
    }
}

TEST_CASE("OW root falls back to Win when Prism does not load", "[casc][ow_root]") {
    auto run = openTwins({{"Win_SPWin_RCN_EExt.cmf", 0x10}, {"WinPrism_SPWin_RCN_EExt.cmf", 0x20}},
                         {0x20});
    REQUIRE(run.root != nullptr);
    CHECK(run.fetched == std::vector<u8>{0x10, 0x20});
    auto found = run.root->findByGuid(0x0D0000000000001DULL);
    REQUIRE(found.size() == 1);
    CHECK(found[0]->cKey == makeCKey(0x90));
}

TEST_CASE("OW root pairs manifests by region and locale", "[casc][ow_root]") {
    // Only RCN has a twin. The other region and the locale keep their own.
    auto run = openTwins({{"Win_SPWin_RCN_EExt.cmf", 0x10},
                          {"Win_SPWin_RDEV_EExt.cmf", 0x11},
                          {"Win_SPWin_RCN_LenUS_text_EExt.cmf", 0x12},
                          {"WinPrism_SPWin_RCN_EExt.cmf", 0x20}});
    REQUIRE(run.root != nullptr);
    CHECK(run.fetched == std::vector<u8>{0x11, 0x12, 0x20});
    CHECK(run.root->findByGuid(0x0D0000000000001DULL).size() == 3);
}

// Overwatch stores no filenames, so a GUID's 12-bit type is the only thing that
// can make the tree searchable. Assets carry it as an extension: a name where
// we have identified the type, its hex digits where we have not.
TEST_CASE("OW root names assets by type", "[casc][ow_root]") {
    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {0x08D000000000A877ULL, makeCKey(0xE0)}, // Wwise audio
        {0x0D0000000000001DULL, makeCKey(0xE1)}, // model
        {0x0D908000F651AA2FULL, makeCKey(0xE2)}, // bundle
        {0x0C00000000000001ULL, makeCKey(0xE3)}, // texture
        {0x0020000000000001ULL, makeCKey(0xE4)}, // a type this build never registers
        {0x0554000000000001ULL, makeCKey(0xE5)}, // a GUID the client would reject
    };

    auto cmfBlob = buildCmfV26(cmfHashEntries);
    auto cmfCKey = makeCKey(0x10);
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return cmfBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    // The type is not the leading hex of the GUID: the client bit-reverses the
    // top 16 bits and adds one, so 0D00 is type 0x00C and 08D0 is type 0x0B2.
    auto audio = root->findByGuid(0x08D000000000A877ULL);
    REQUIRE(audio.size() == 1);
    CHECK(root->assetPath(*audio[0]).ends_with("08d000000000a877.voicewemfile"));

    auto model = root->findByGuid(0x0D0000000000001DULL);
    REQUIRE(model.size() == 1);
    CHECK(root->assetPath(*model[0]).ends_with("0d0000000000001d.model"));

    auto bundle = root->findByGuid(0x0D908000F651AA2FULL);
    REQUIRE(bundle.size() == 1);
    CHECK(root->assetPath(*bundle[0]).ends_with("0d908000f651aa2f.binary_package_data"));

    auto texture = root->findByGuid(0x0C00000000000001ULL);
    REQUIRE(texture.size() == 1);
    CHECK(root->assetPath(*texture[0]).ends_with("0c00000000000001.txtr"));

    // A type id the client knows about but never registers keeps the id.
    auto unregistered = root->findByGuid(0x0020000000000001ULL);
    REQUIRE(unregistered.size() == 1);
    CHECK(root->assetPath(*unregistered[0]).ends_with("0020000000000001.041"));

    // A GUID with no type id at all. Its raw field, 0x554, would read as a
    // perfectly ordinary type id, so it has to be marked as not being one.
    auto rejected = root->findByGuid(0x0554000000000001ULL);
    REQUIRE(rejected.size() == 1);
    CHECK(root->assetPath(*rejected[0]).ends_with("0554000000000001.x554"));
}

// Paths gained an extension after callers had already been built against the
// bare GUID form, so both have to resolve.
TEST_CASE("OW root finds assets with or without the extension", "[casc][ow_root]") {
    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {0x08D000000000A877ULL, makeCKey(0xE0)},
    };

    auto cmfBlob = buildCmfV26(cmfHashEntries);
    auto cmfCKey = makeCKey(0x10);
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return cmfBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    std::string const named = root->assetPath(*root->findByGuid(0x08D000000000A877ULL)[0]);
    std::string const bare = named.substr(0, named.find_last_of('.'));

    CHECK_FALSE(root->findByPath(named).empty());
    CHECK_FALSE(root->findByPath(bare).empty());
    CHECK(root->findByPath(bare + ".wrong").empty());
}

// ============================================================================
// Path synthesis and index construction
// ============================================================================

// Assets carry no path of their own any more, so enumerate() is what has to
// produce them — listFiles and findFiles both reach the root through it.
TEST_CASE("OW root enumerate names every asset", "[casc][ow_root]") {
    std::vector<std::pair<u64, std::array<u8, 16>>> cmfHashEntries = {
        {0x0C00000000000001ULL, makeCKey(0xA0)},
        {0x0D0000000000001DULL, makeCKey(0xA1)},
        {0x08D000000000A877ULL, makeCKey(0xA2)},
    };

    auto cmfBlob = buildCmfV26(cmfHashEntries);
    auto cmfCKey = makeCKey(0x10);
    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), cmfCKey.data(), 16) == 0)
            return cmfBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", cmfCKey, 0, 1, 0, "Win_SPWin_RCN_LesES_Speech_EExt.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    std::vector<std::string> paths;
    root->enumerate([&](const RootEntry&, std::string_view path) {
        paths.emplace_back(path);
        return true;
    });

    // One manifest row plus the three assets, every one of them named.
    REQUIRE(paths.size() == 4);
    for (auto& p : paths)
        CHECK_FALSE(p.empty());

    CHECK(paths[0] == "win_spwin_rcn_leses_speech_eext.cmf");
    CHECK(paths[1] == R"(contentmanifestfiles\windows-rcn\eses\speech\)"
                      "0c00000000000001.txtr");
    CHECK(paths[2].ends_with("0d0000000000001d.model"));
    CHECK(paths[3].ends_with("08d000000000a877.voicewemfile"));

    // What enumerate hands out has to agree with the direct accessor.
    for (auto& p : paths)
        CHECK_FALSE(root->findByPath(p).empty());
}

// The GUID index is built by merging each manifest's records rather than
// sorting them all, which is only correct while the merge reproduces what a
// stable sort by GUID would have given. Two manifests whose GUID ranges
// interleave is the case that tells them apart.
TEST_CASE("OW root GUID index merges manifests in order", "[casc][ow_root]") {
    // Each manifest is internally sorted, and the two interleave.
    std::vector<std::pair<u64, std::array<u8, 16>>> first = {
        {0x0C00000000000001ULL, makeCKey(0xB0)},
        {0x0C00000000000005ULL, makeCKey(0xB1)},
        {0x0C00000000000009ULL, makeCKey(0xB2)},
    };
    std::vector<std::pair<u64, std::array<u8, 16>>> second = {
        {0x0C00000000000003ULL, makeCKey(0xC0)},
        {0x0C00000000000005ULL, makeCKey(0xC1)}, // same GUID as the first manifest
        {0x0C00000000000007ULL, makeCKey(0xC2)},
    };

    auto firstBlob = buildCmfV26(first);
    auto secondBlob = buildCmfV26(second);
    auto firstCKey = makeCKey(0x20);
    auto secondCKey = makeCKey(0x21);

    CKeyResolver resolver = [&](std::span<const u8, 16> cKey) -> std::vector<u8> {
        if (std::memcmp(cKey.data(), firstCKey.data(), 16) == 0)
            return firstBlob;
        if (std::memcmp(cKey.data(), secondCKey.data(), 16) == 0)
            return secondBlob;
        return {};
    };

    std::vector<OwRootFileEntry> manifestEntries = {
        {"1", firstCKey, 0, 1, 0, "Win_SPWin_RCN.cmf", ""},
        {"2", secondCKey, 0, 1, 0, "Win_SPWin_RDEV.cmf", ""},
    };

    auto root = OwRoot::fromManifestEntries(std::move(manifestEntries), resolver);
    REQUIRE(root != nullptr);

    for (u64 guid : {0x0C00000000000001ULL, 0x0C00000000000003ULL, 0x0C00000000000007ULL,
                     0x0C00000000000009ULL})
        CHECK(root->findByGuid(guid).size() == 1);

    // The shared GUID reaches both, and the manifest listed first comes first —
    // the ordering a stable sort guaranteed and the merge has to keep.
    auto shared = root->findByGuid(0x0C00000000000005ULL);
    REQUIRE(shared.size() == 2);
    CHECK(shared[0]->cKey == makeCKey(0xB1));
    CHECK(shared[1]->cKey == makeCKey(0xC1));
    CHECK(root->assetPath(*shared[0]).starts_with(R"(contentmanifestfiles\windows-rcn\)"));
    CHECK(root->assetPath(*shared[1]).starts_with(R"(contentmanifestfiles\windows-rdev\)"));

    CHECK(root->findByGuid(0x0C00000000000002ULL).empty());
}
