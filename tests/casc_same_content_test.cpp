// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file casc_same_content_test.cpp
/// @brief A saved storage lists each content once in ENCODING, with all its encodings, and
///        stores each blob once.

#include "whiteout/storages/casc/codec/blte.h"
#include "whiteout/storages/casc/tables/config.h"
#include "whiteout/storages/casc/tables/encoding.h"
#include "whiteout/storages/casc/tables/index.h"
#include "whiteout/storages/common/byte_order.h"
#include "whiteout/storages/common/hex.h"
#include "whiteout/storages/common/md5.h"

#include <whiteout/storages/casc/storage_writable.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;
using whiteout::storages::common::md5Hash;
using whiteout::storages::common::readBE32;

namespace fs = std::filesystem;

namespace {

using Key = std::array<u8, 16>;

constexpr size_t kLocalHeaderSize = 30;
constexpr size_t kPageSize = 4096;

struct TestDir {
    fs::path path;
    explicit TestDir(const std::string& name) : path(fs::temp_directory_path() / name) {
        clear();
    }
    ~TestDir() {
        clear();
    }
    TestDir(const TestDir&) = delete;
    TestDir& operator=(const TestDir&) = delete;
    void clear() const {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::vector<u8> readAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

Key keyAt(const u8* at) {
    Key key{};
    std::copy_n(at, key.size(), key.begin());
    return key;
}

/// The pages of a decoded ENCODING table, read without the library's parser.
struct Pages {
    std::vector<std::pair<Key, std::vector<Key>>> contents; ///< CKey and its EKeys, in file order.
    std::vector<Key> eKeys;                                 ///< Of the EKey pages, in file order.

    explicit Pages(const std::vector<u8>& table) {
        REQUIRE(table.size() > 22);
        u32 const cKeyPages = readBE32(table.data() + 9);
        u32 const eKeyPages = readBE32(table.data() + 13);
        const u8* const first = table.data() + 22 + readBE32(table.data() + 18) + cKeyPages * 32;
        REQUIRE(first + (cKeyPages + eKeyPages) * kPageSize + eKeyPages * 32 ==
                table.data() + table.size());
        for (u32 p = 0; p < cKeyPages; ++p) {
            const u8* const page = first + p * kPageSize;
            size_t at = 0;
            while (at + 22 < kPageSize && page[at] != 0) {
                size_t const count = page[at];
                REQUIRE(at + 22 + count * 16 <= kPageSize);
                std::vector<Key> keys;
                for (size_t i = 0; i < count; ++i) {
                    keys.push_back(keyAt(page + at + 22 + i * 16));
                }
                contents.emplace_back(keyAt(page + at + 6), std::move(keys));
                at += 22 + count * 16;
            }
        }
        const u8* const second = first + cKeyPages * kPageSize + eKeyPages * 32;
        for (u32 p = 0; p < eKeyPages; ++p) {
            for (size_t at = 0; at + 25 <= kPageSize; at += 25) {
                Key const key = keyAt(second + p * kPageSize + at);
                if (key != Key{}) {
                    eKeys.push_back(key);
                }
            }
        }
    }

    /// Keys are unique and increase; the EKey pages list exactly the EKeys of the contents.
    void check() const {
        for (size_t i = 1; i < contents.size(); ++i) {
            CHECK(contents[i - 1].first < contents[i].first);
        }
        for (size_t i = 1; i < eKeys.size(); ++i) {
            CHECK(eKeys[i - 1] < eKeys[i]);
        }
        std::set<Key> named;
        for (auto const& [cKey, keys] : contents) {
            named.insert(keys.begin(), keys.end());
        }
        CHECK(std::equal(named.begin(), named.end(), eKeys.begin(), eKeys.end()));
    }

    std::vector<Key> eKeysOf(const Key& cKey) const {
        for (auto const& [key, keys] : contents) {
            if (key == cKey) {
                return keys;
            }
        }
        return {};
    }
};

/// The tables and the only archive of a small saved storage.
struct Saved {
    IndexTable index;
    std::vector<u8> archive;
    std::vector<u8> encoding;

    explicit Saved(const fs::path& storage) {
        fs::path const data = storage / "Data";
        BuildConfig config;
        for (auto const& entry : fs::recursive_directory_iterator(data / "config")) {
            if (!entry.is_regular_file()) {
                continue;
            }
            auto const bytes = readAll(entry.path());
            if (std::string(bytes.begin(), bytes.end()).find("encoding = ") != std::string::npos) {
                config = parseBuildConfig(bytes);
            }
        }
        index = IndexTable::load(data.string());
        archive = readAll(data / "data" / "data.000");
        encoding = decode(config.encodingEKey);
    }

    std::vector<u8> decode(const Key& eKey) const {
        auto const* entry = index.find(std::span<const u8>(eKey).first(9));
        REQUIRE(entry != nullptr);
        REQUIRE(entry->archiveIndex == 0);
        REQUIRE(entry->encodedSize >= kLocalHeaderSize);
        REQUIRE(size_t(entry->archiveOffset) + entry->encodedSize <= archive.size());
        auto const decoded = blteDecode(std::span<const u8>(archive).subspan(
            entry->archiveOffset + kLocalHeaderSize, entry->encodedSize - kLocalHeaderSize));
        REQUIRE(decoded.success);
        return decoded.data;
    }

    /// The archive holds each blob the index names, and holds it once.
    void checkNoBlobIsStoredTwice() const {
        size_t at = 0;
        std::set<Key> keys;
        while (at + kLocalHeaderSize <= archive.size()) {
            Key key = keyAt(archive.data() + at);
            std::reverse(key.begin(), key.end());
            CHECK(keys.insert(key).second);
            at += kLocalHeaderSize + storages::common::readLE32(archive.data() + at + 16);
        }
        CHECK(at == archive.size());
        CHECK(keys.size() == index.entryCount());
    }
};

} // namespace

TEST_CASE("Files with the same content are one ENCODING entry", "[casc][same_content]") {
    auto const format = GENERATE(RootFormat::Tvfs, RootFormat::Wow, RootFormat::WowTvfs,
                                 RootFormat::Diablo3, RootFormat::Diablo4, RootFormat::Overwatch);
    CAPTURE(static_cast<int>(format));
    TestDir const dir("whiteout_same_content");
    std::vector<u8> const same(4096, 42);
    std::vector<u8> const other(4096, 43);
    WriteOptions raw;
    raw.compress = false;
    CreateOptions opts;
    opts.rootFormat = format;
    auto writer = StorageWritable::create(opts);
    REQUIRE(writer.writeFile("one.bin", same));
    REQUIRE(writer.writeFile("two.bin", same));
    REQUIRE(writer.writeFile("raw.bin", same, raw));
    REQUIRE(writer.writeFile("other.bin", other));
    REQUIRE(writer.save(dir.path.string()));

    Saved const saved(dir.path);
    Pages const pages(saved.encoding);
    pages.check();
    saved.checkNoBlobIsStoredTwice();
    auto const eKeys = pages.eKeysOf(md5Hash(same));
    CHECK(eKeys.size() == 2); // Compressed and raw.
    for (auto const& eKey : eKeys) {
        CHECK(saved.decode(eKey) == same);
    }

    auto const reopened = Storage::open(dir.path.string());
    REQUIRE(reopened);
    for (const char* path : {"one.bin", "two.bin", "raw.bin"}) {
        CAPTURE(path);
        CHECK(reopened->readFile(path) == same);
    }
    CHECK(reopened->readFile("other.bin") == other);

    // The root names the content, so it is not listed again under its CKey.
    auto const cKeyName = storages::common::hexEncode16(md5Hash(same));
    size_t listedByCKey = 0;
    reopened->enumerate([&](const EnumerateEntry& entry) {
        listedByCKey += entry.path == cKeyName;
        return true;
    });
    CHECK(listedByCKey == 0);

    // Saved again without a change, every file keeps its content.
    TestDir const again("whiteout_same_content_again");
    auto copy = StorageWritable::open(dir.path.string());
    REQUIRE(copy);
    REQUIRE(copy->save(again.path.string()));
    Saved const savedAgain(again.path);
    Pages(savedAgain.encoding).check();
    savedAgain.checkNoBlobIsStoredTwice();
    auto const last = Storage::open(again.path.string());
    REQUIRE(last);
    for (const char* path : {"one.bin", "two.bin", "raw.bin"}) {
        CAPTURE(path);
        CHECK(last->readFile(path) == same);
    }
    CHECK(last->readFile("other.bin") == other);
}

TEST_CASE("A storage with a lazy ENCODING table can copy either encoding of a content",
          "[casc][same_content]") {
    std::string const kept = GENERATE("packed.bin", "raw.bin");
    CAPTURE(kept);
    TestDir const first("whiteout_same_content_lazy_first");
    TestDir const second("whiteout_same_content_lazy_second");
    // Enough contents for several CKey pages. The one with the lowest CKey, so the first of a
    // page, is there in two encodings.
    std::vector<std::vector<u8>> contents;
    for (u32 i = 0; i < 300; ++i) {
        contents.emplace_back(512, u8(i));
        contents.back()[0] = u8(i >> 8);
    }
    std::sort(contents.begin(), contents.end(),
              [](auto const& a, auto const& b) { return md5Hash(a) < md5Hash(b); });
    WriteOptions raw;
    raw.compress = false;
    auto writer = StorageWritable::create();
    REQUIRE(writer.writeFile("packed.bin", contents[0]));
    REQUIRE(writer.writeFile("raw.bin", contents[0], raw));
    for (size_t i = 1; i < contents.size(); ++i) {
        REQUIRE(writer.writeFile("other" + std::to_string(i) + ".bin", contents[i]));
    }
    REQUIRE(writer.save(first.path.string()));
    REQUIRE(Pages(Saved(first.path).encoding).contents[0].second.size() == 2);

    OpenOptions opts;
    opts.path = first.path.string();
    opts.flags = StorageFeatureFlags::LazyEncodingFrames;
    auto reopened = StorageWritable::open(opts);
    REQUIRE(reopened);
    // Only this file stays, so that no other one has loaded the page when save() looks it up.
    REQUIRE(reopened->deleteFile(kept == "raw.bin" ? "packed.bin" : "raw.bin"));
    for (size_t i = 1; i < contents.size(); ++i) {
        REQUIRE(reopened->deleteFile("other" + std::to_string(i) + ".bin"));
    }
    REQUIRE(reopened->save(second.path.string()));

    auto const last = Storage::open(second.path.string());
    REQUIRE(last);
    CHECK(last->readFile(kept) == contents[0]);
}

TEST_CASE("A file added to a reopened storage joins the entry of its content",
          "[casc][same_content]") {
    TestDir const first("whiteout_same_content_first");
    TestDir const second("whiteout_same_content_second");
    std::vector<u8> const same(4096, 42);
    auto writer = StorageWritable::create();
    REQUIRE(writer.writeFile("one.bin", same));
    REQUIRE(writer.save(first.path.string()));

    // The TVFS root holds only 9 bytes of each CKey. ENCODING has to keep all 16.
    auto reopened = StorageWritable::open(first.path.string());
    REQUIRE(reopened);
    REQUIRE(reopened->writeFile("two.bin", same));
    REQUIRE(reopened->save(second.path.string()));

    Saved const saved(second.path);
    Pages const pages(saved.encoding);
    pages.check();
    saved.checkNoBlobIsStoredTwice();
    CHECK(pages.eKeysOf(md5Hash(same)).size() == 1);
    CHECK(pages.contents.size() == 3); // The file, the root and the download manifest.

    auto const last = Storage::open(second.path.string());
    REQUIRE(last);
    CHECK(last->readFile("one.bin") == same);
    CHECK(last->readFile("two.bin") == same);
}

namespace {

EncodingEntry makeEntry(u8 cKey, u32 eKey, u64 size) {
    EncodingEntry entry;
    entry.cKey.fill(cKey);
    entry.eKey[0] = 1;
    entry.eKey[1] = u8(eKey >> 8);
    entry.eKey[2] = u8(eKey);
    entry.fileSize = size;
    return entry;
}

} // namespace

TEST_CASE("ENCODING lists all encodings of a content in one entry", "[casc][same_content]") {
    EncodingTable table;
    for (u32 i : {3u, 1u, 3u, 2u}) {
        table.insert(makeEntry(7, i, 100));
    }
    // Other contents that lie in the blob of the first one.
    table.insert(makeEntry(5, 3, 40));
    Pages const pages(table.serialize());
    pages.check();
    REQUIRE(pages.contents.size() == 2);
    CHECK(pages.contents[1].second == std::vector<Key>{makeEntry(7, 3, 0).eKey,
                                                       makeEntry(7, 1, 0).eKey,
                                                       makeEntry(7, 2, 0).eKey});
    CHECK(pages.eKeys.size() == 3);
}

TEST_CASE("ENCODING does not join entries that differ in size or have no CKey",
          "[casc][same_content]") {
    EncodingTable table;
    SECTION("no CKey") {
        table.insert(makeEntry(0, 1, 100));
        table.insert(makeEntry(0, 2, 100));
    }
    SECTION("another size") {
        // The first names a bundle that holds the content, the second the content itself.
        table.insert(makeEntry(7, 1, 5000));
        table.insert(makeEntry(7, 2, 100));
    }
    Pages const pages(table.serialize());
    REQUIRE(pages.contents.size() == 2);
    CHECK(pages.contents[0].second == std::vector<Key>{makeEntry(0, 1, 0).eKey});
    CHECK(pages.contents[1].second == std::vector<Key>{makeEntry(0, 2, 0).eKey});
}

TEST_CASE("ENCODING joins entries of one size around one of another size", "[casc][same_content]") {
    EncodingTable table;
    table.insert(makeEntry(7, 1, 100));
    table.insert(makeEntry(7, 2, 5000));
    table.insert(makeEntry(7, 3, 100));
    Pages const pages(table.serialize());
    REQUIRE(pages.contents.size() == 2);
    CHECK(pages.contents[0].second ==
          std::vector<Key>{makeEntry(7, 1, 0).eKey, makeEntry(7, 3, 0).eKey});
    CHECK(pages.contents[1].second == std::vector<Key>{makeEntry(7, 2, 0).eKey});
}

TEST_CASE("ENCODING takes as many encodings of a content as a page holds", "[casc][same_content]") {
    EncodingTable table;
    for (u32 i = 0; i < 254; ++i) {
        table.insert(makeEntry(7, i, 100));
        table.insert(makeEntry(7, i, 100));
    }
    table.insert(makeEntry(9, 300, 100));
    Pages const pages(table.serialize());
    pages.check();
    REQUIRE(pages.contents.size() == 2);
    CHECK(pages.contents[0].second.size() == 254);
    auto const parsed = EncodingTable::parse(table.serialize());
    CHECK(parsed.findByCKey(makeEntry(7, 0, 0).cKey) != nullptr);
    CHECK(parsed.findByCKey(makeEntry(9, 0, 0).cKey) != nullptr);

    table.insert(makeEntry(7, 254, 100));
    CHECK(table.serialize().empty());
}
