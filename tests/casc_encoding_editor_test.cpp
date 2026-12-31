// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_encoding_editor_test: lossless ENCODING editor.
///
/// The fixtures in tests/data/casc_encoding come from an independent Python writer (see its
/// README). One case is gated on real data: set WHITEOUT_ENCODING_FILE to a decoded ENCODING
/// file and, to compare the edit with the same writer, WHITEOUT_ENCODING_EXPECTED to that file
/// after it added the 1000 files of additions(1000).

#include <whiteout/storages/casc/encoding_editor.h>

#include "whiteout/storages/casc/codec/blte.h"
#include "whiteout/storages/common/md5.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;
using whiteout::storages::common::md5Hash;
using Key = std::array<u8, 16>;
using Bytes = std::vector<u8>;
using Reason = EncodingRefusal::Reason;

namespace {

Bytes readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

Bytes fixture(const char* name) {
    return readFile(std::string(WHITEOUT_ENCODING_FIXTURE_DIR) + "/" + name);
}

Key nameKey(const std::string& name) {
    return md5Hash(Bytes(name.begin(), name.end()));
}

/// An ordered, non-zero key.
Key key(u32 n) {
    return {0x10, u8(n >> 24), u8(n >> 16), u8(n >> 8), u8(n)};
}

std::vector<EncodingFile> additions(u32 count) {
    std::vector<EncodingFile> out;
    for (u32 i = 0; i < count; ++i) {
        std::string const n = std::to_string(i);
        out.push_back({nameKey("add-c-" + n), 1000 + i, {{nameKey("add-e-" + n), 900 + i, i % 3}}});
    }
    return out;
}

EncodingFile file(u32 c, std::initializer_list<u32> eKeys) {
    EncodingFile f{key(c), 100 + c, {}};
    for (u32 const e : eKeys)
        f.blobs.push_back({key(e), 50 + e, 0});
    return f;
}

void be(Bytes& out, u64 value, int bytes) {
    for (int i = bytes - 1; i >= 0; --i)
        out.push_back(u8(value >> (8 * i)));
}

void put(Bytes& out, const Key& k) {
    out.insert(out.end(), k.begin(), k.end());
}

/// A synthetic ENCODING file. Rows are written in the order given, so bad files can be made.
struct Table {
    std::vector<EncodingFile> files;
    std::vector<EncodingBlob> blobs; ///< Set by of(): the files' blobs sorted by EKey.
    std::vector<std::string> specs{"n", "z"};
    u16 cKB = 1;
    u16 eKB = 1;
    bool marker = true;
    size_t filesPerPage = 0; ///< 0: greedy.
    size_t firstEPage = 0;   ///< Entries on the first EKey page; 0: greedy.
    std::string trailer;     ///< "" for the seven-part one matching the sections.

    static Table of(std::vector<EncodingFile> files) {
        Table t;
        for (const auto& f : files)
            t.blobs.insert(t.blobs.end(), f.blobs.begin(), f.blobs.end());
        std::sort(t.blobs.begin(), t.blobs.end(),
                  [](const auto& a, const auto& b) { return a.eKey < b.eKey; });
        t.files = std::move(files);
        return t;
    }

    Bytes build() const {
        using Pages = std::vector<std::pair<Key, Bytes>>;
        Pages cPages, ePages;
        size_t onPage = 0;
        for (const auto& f : files) {
            Bytes entry;
            be(entry, f.blobs.size(), 1);
            be(entry, f.fileSize, 5);
            put(entry, f.cKey);
            for (const auto& b : f.blobs)
                put(entry, b.eKey);
            if (cPages.empty() || cPages.back().second.size() + entry.size() > cKB * 1024u ||
                (filesPerPage && onPage == filesPerPage)) {
                cPages.push_back({f.cKey, {}});
                onPage = 0;
            }
            cPages.back().second.insert(cPages.back().second.end(), entry.begin(), entry.end());
            ++onPage;
        }
        for (const auto& b : blobs) {
            if (ePages.empty() || ePages.back().second.size() + 25 > eKB * 1024u ||
                (firstEPage && ePages.size() == 1 && ePages[0].second.size() == firstEPage * 25))
                ePages.push_back({b.eKey, {}});
            Bytes& page = ePages.back().second;
            put(page, b.eKey);
            be(page, b.eSpec, 4);
            be(page, b.encodedSize, 5);
        }
        if (marker && !ePages.empty() && ePages.back().second.size() + 25 <= eKB * 1024u) {
            Bytes& page = ePages.back().second;
            page.resize(page.size() + 16);
            be(page, 0xFFFFFFFF, 4);
            be(page, 0, 5);
        }
        Bytes pool;
        for (const auto& s : specs) {
            pool.insert(pool.end(), s.begin(), s.end());
            pool.push_back(0);
        }

        Bytes out{'E', 'N', 1, 16, 16};
        be(out, cKB, 2);
        be(out, eKB, 2);
        be(out, cPages.size(), 4);
        be(out, ePages.size(), 4);
        out.push_back(0);
        be(out, pool.size(), 4);
        out.insert(out.end(), pool.begin(), pool.end());
        for (auto* pages : {&cPages, &ePages}) {
            size_t const size = (pages == &cPages ? cKB : eKB) * 1024u;
            for (auto& [first, page] : *pages) {
                page.resize(size);
                put(out, first);
                put(out, md5Hash(page));
            }
            for (const auto& [first, page] : *pages)
                out.insert(out.end(), page.begin(), page.end());
        }
        std::string tail = trailer;
        if (tail.empty()) {
            tail = "b:{22=n," + std::to_string(pool.size()) + "=z," +
                   std::to_string(cPages.size() * 32) + "=n," +
                   std::to_string(cPages.size() * cKB * 1024) + "=n," +
                   std::to_string(ePages.size() * 32) + "=n," +
                   std::to_string(ePages.size() * eKB * 1024) + "=n,*=z}";
        }
        out.insert(out.end(), tail.begin(), tail.end());
        return out;
    }
};

/// Opens, and serializes back unchanged.
EncodingEditor roundTrip(const Bytes& data) {
    auto editor = EncodingEditor::open(data);
    REQUIRE(editor.has_value());
    CHECK((editor->serialize() == data)); // No expansion: these can be tens of MB.
    return std::move(*editor);
}

u32 be32(const u8* p) {
    return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | u32(p[3]);
}

void checkEncode(const EncodingEditor& editor) {
    auto const decoded = editor.serialize();
    auto const encoded = editor.encode();
    REQUIRE(encoded.has_value());
    auto const back = blteDecode(encoded->blob);
    REQUIRE(back.success);
    CHECK((back.data == decoded));
    CHECK(encoded->cKey == md5Hash(decoded));
    CHECK(encoded->decodedSize == decoded.size());
    CHECK(encoded->encodedSize == encoded->blob.size());
    u32 const headerSize = be32(encoded->blob.data() + 4);
    CHECK(headerSize == 12 + 24 * 7);
    CHECK(encoded->eKey == md5Hash(std::span<const u8>(encoded->blob).first(headerSize)));
    std::string modes;
    size_t at = headerSize;
    for (size_t i = 0; i < 7; ++i) {
        modes += char(encoded->blob[at]);
        at += be32(encoded->blob.data() + 12 + 24 * i);
    }
    CHECK(modes == "NZNNNNZ");
}

size_t pageCount(const Bytes& data, size_t headerOffset) {
    return be32(data.data() + headerOffset);
}

} // namespace

TEST_CASE("EncodingEditor reads and edits like the reference writer", "[casc][encoding]") {
    auto const base = fixture("base.encoding");
    REQUIRE_FALSE(base.empty());
    auto editor = roundTrip(base);
    CHECK(editor.fileCount() == 100);
    CHECK(editor.blobCount() == 112);
    CHECK(editor.validate());
    CHECK(editor.eSpecCount() == 3);
    CHECK(editor.eSpec(2) == "b:{64K*=z}");
    CHECK(editor.eSpec(3).empty());
    CHECK(editor.findESpec("z") == 1u);
    CHECK_FALSE(editor.findESpec("zz").has_value());

    auto const two = editor.findFile(nameKey("base-c-9"));
    REQUIRE(two.has_value());
    CHECK(two->fileSize == 2009);
    REQUIRE(two->blobs.size() == 2);
    CHECK(two->blobs[0].eKey == nameKey("base-e-9"));
    CHECK(two->blobs[1].eKey == nameKey("base-e2-9"));
    CHECK(two->blobs[0].encodedSize == 1509);
    CHECK(two->blobs[0].eSpec == 9 % 3);
    CHECK(editor.findFile(nameKey("base-c-10"))->blobs[0].eSpec == 10 % 3);
    CHECK(editor.findBlob(nameKey("base-e2-9"))->encodedSize == 1509);
    CHECK_FALSE(editor.findFile(key(1)).has_value());
    CHECK_FALSE(editor.findBlob(key(1)).has_value());
    CHECK_FALSE(editor.findFile(Bytes(9)).has_value());
    checkEncode(editor);

    auto const added = additions(30);
    CHECK(editor.add(added));
    CHECK(editor.fileCount() == 130);
    CHECK(editor.blobCount() == 142);
    CHECK(editor.validate());
    auto const expected = fixture("added.encoding");
    CHECK((editor.serialize() == expected));
    CHECK(editor.findFile(added[7].cKey)->blobs[0].encodedSize == 907);
    checkEncode(editor);
    roundTrip(expected);
}

TEST_CASE("EncodingEditor handles page boundaries", "[casc][encoding]") {
    SECTION("one entry") {
        auto editor = roundTrip(Table::of({file(1, {1})}).build());
        CHECK(editor.fileCount() == 1);
        CHECK(editor.validate());
        checkEncode(editor);
    }
    SECTION("many ESpecs") {
        Table t = Table::of({file(1, {1})});
        for (int i = 0; i < 5000; ++i)
            t.specs.push_back("b:{" + std::to_string(i) + "*=z}");
        t.blobs[0].eSpec = 5001;
        auto const editor = roundTrip(t.build());
        CHECK(editor.eSpecCount() == 5002);
        CHECK(editor.eSpec(5001) == "b:{4999*=z}");
        CHECK(editor.findESpec("b:{4999*=z}") == 5001u);
        CHECK(editor.findBlob(key(1))->eSpec == 5001);
    }
    SECTION("two EKeys of a file on two EKey pages") {
        std::vector<EncodingFile> files{file(0, {1, 1000})};
        for (u32 i = 1; i < 60; ++i)
            files.push_back(file(i, {i + 1}));
        auto const data = Table::of(files).build();
        CHECK(pageCount(data, 13) == 2);
        auto const editor = roundTrip(data);
        CHECK(editor.validate());
        REQUIRE(editor.findFile(key(0))->blobs.size() == 2);
        CHECK(editor.findFile(key(0))->blobs[1].encodedSize == 1050);
    }
    SECTION("exactly full CKey page") {
        // 17 one-key and 7 two-key entries: 17 * 38 + 7 * 54 = 1024.
        std::vector<EncodingFile> files;
        for (u32 i = 0; i < 24; ++i)
            files.push_back(i < 17 ? file(i, {i + 1}) : file(i, {i + 1, i + 500}));
        auto const data = Table::of(files).build();
        CHECK(pageCount(data, 9) == 1);
        auto editor = roundTrip(data);
        EncodingFile const more = file(100, {900});
        CHECK(editor.add({&more, 1}));
        files.push_back(more);
        CHECK((editor.serialize() == Table::of(files).build()));
        CHECK(pageCount(editor.serialize(), 9) == 2);
    }
    SECTION("last EKey page filled exactly, then overflowed") {
        // 25 KiB pages hold exactly 1024 slots.
        std::vector<EncodingFile> files;
        for (u32 i = 0; i < 1023; ++i)
            files.push_back(file(i, {i + 1}));
        Table t = Table::of(files);
        t.eKB = 25;
        auto editor = roundTrip(t.build()); // Partial: ends in a marker.
        for (u32 n : {1023u, 1024u}) {
            EncodingFile const more = file(n, {n + 1});
            CHECK(editor.add({&more, 1}));
            files.push_back(more);
            Table expected = Table::of(files);
            expected.eKB = 25;
            CHECK((editor.serialize() == expected.build()));
        }
        files.pop_back();
        Table full = Table::of(files);
        full.eKB = 25;
        auto const data = full.build();
        CHECK(pageCount(data, 13) == 1);
        // A full page says nothing about markers: a partial one after an edit gets one.
        auto reopened = roundTrip(data);
        EncodingFile const more = file(1024, {1025});
        CHECK(reopened.add({&more, 1}));
        CHECK((reopened.serialize() == editor.serialize()));
    }
    SECTION("a last page without a marker keeps none until edited") {
        Table t = Table::of({file(1, {1})});
        t.marker = false;
        auto editor = roundTrip(t.build());
        EncodingFile const more = file(2, {2});
        CHECK(editor.add({&more, 1}));
        CHECK((editor.serialize() == Table::of({file(1, {1}), more}).build()));
    }
    SECTION("pages that are not greedy are re-paged, with a new trailing ESpec") {
        std::vector<EncodingFile> files;
        for (u32 i = 0; i < 20; ++i)
            files.push_back(file(i, {i + 1}));
        Table t = Table::of(files);
        t.filesPerPage = 3;
        auto const editor = EncodingEditor::open(t.build());
        REQUIRE(editor.has_value());
        CHECK((editor->serialize() == Table::of(files).build()));
    }
    SECTION("re-paging a full last EKey page into a partial one adds the marker") {
        std::vector<EncodingFile> files;
        for (u32 i = 0; i < 1029; ++i)
            files.push_back(file(i, {i + 1}));
        Table t = Table::of(files);
        t.eKB = 25;
        auto const greedy = t.build();
        t.firstEPage = 5;
        auto const editor = EncodingEditor::open(t.build());
        REQUIRE(editor.has_value());
        CHECK((editor->serialize() == greedy));
    }
    SECTION("an added file may have several blobs") {
        auto editor = roundTrip(Table::of({file(5, {5})}).build());
        std::vector<EncodingFile> const more{file(9, {9, 2, 7}), file(1, {8})};
        CHECK(editor.add(more));
        CHECK((editor.serialize() ==
               Table::of({file(1, {8}), file(5, {5}), file(9, {9, 2, 7})}).build()));
        CHECK(editor.validate());
        CHECK(editor.findFile(key(9))->blobs[2].eKey == key(7));
    }
}

TEST_CASE("EncodingEditor::add adds all or nothing", "[casc][encoding]") {
    auto const data = Table::of({file(1, {1}), file(2, {2, 3})}).build();
    auto editor = roundTrip(data);

    auto refused = [&](EncodingFile bad, Reason reason, const Key& about) {
        std::vector<EncodingFile> const batch{file(50, {50}), std::move(bad)};
        EncodingRefusal refusal{Reason::NotEditable, {}};
        CHECK_FALSE(editor.add(batch, &refusal));
        CHECK(refusal.reason == reason);
        CHECK(refusal.key == about);
        CHECK(editor.fileCount() == 2);
        CHECK((editor.serialize() == data));
    };
    refused(file(2, {60}), Reason::DuplicateCKey, key(2));
    refused(file(50, {60}), Reason::DuplicateCKey, key(50));
    refused(file(60, {3}), Reason::DuplicateEKey, key(3));
    refused(file(60, {50}), Reason::DuplicateEKey, key(50));
    refused(file(60, {61, 61}), Reason::DuplicateEKey, key(61));
    refused({key(60), 1, {{Key{}, 1, 0}}}, Reason::ZeroEKey, Key{});
    refused({key(60), 1, {{key(61), 1, 2}}}, Reason::BadESpec, key(61));
    refused({key(60), 1, {}}, Reason::BadBlobCount, key(60));
    EncodingFile wide{key(60), 1, {}};
    for (u32 i = 0; i < 63; ++i) // 22 + 63 * 16 > 1024
        wide.blobs.push_back({key(100 + i), 1, 0});
    refused(wide, Reason::BadBlobCount, key(60));
    refused({key(60), u64(1) << 40, {{key(61), 1, 0}}}, Reason::SizeTooLarge, key(60));
    refused({key(60), 1, {{key(61), u64(1) << 40, 0}}}, Reason::SizeTooLarge, key(61));
    CHECK(editor.add({}));

    // An EKey that only a CKey entry names is taken too.
    Table t = Table::of({file(1, {1, 4})});
    t.blobs.pop_back();
    auto partial = roundTrip(t.build());
    CHECK_FALSE(partial.validate());
    CHECK(partial.findFile(key(1))->blobs[1].eSpec == EncodingEditor::kNoESpec);
    EncodingFile const taken = file(2, {4});
    EncodingRefusal refusal;
    CHECK_FALSE(partial.add({&taken, 1}, &refusal));
    CHECK(refusal.reason == Reason::DuplicateEKey);
}

TEST_CASE("EncodingEditor without the seven-part trailing ESpec only reads", "[casc][encoding]") {
    for (const char* trailer : {"z", "b:{22=n,*=z}", "b:{22=n,4=z,32=n,1024=n,32=n,1024=n,*=x}"}) {
        Table t = Table::of({file(1, {1})});
        t.trailer = trailer;
        auto editor = roundTrip(t.build());
        EncodingFile const more = file(2, {2});
        EncodingRefusal refusal;
        CHECK_FALSE(editor.add({&more, 1}, &refusal));
        CHECK(refusal.reason == Reason::NotEditable);
        CHECK_FALSE(editor.encode().has_value());
    }
}

TEST_CASE("EncodingEditor::open refuses damaged files", "[casc][encoding]") {
    auto const good = Table::of({file(1, {1}), file(2, {2})}).build();
    REQUIRE(EncodingEditor::open(good).has_value());
    auto opens = [](const Bytes& data) { return EncodingEditor::open(data).has_value(); };
    // Header 22, pool 4, CKey index 32, CKey page 1024, EKey index 32, EKey page 1024.
    size_t const cToc = 26, cPage = cToc + 32, eToc = cPage + 1024, ePage = eToc + 32;
    auto rehash = [](Bytes data, size_t toc, size_t page) {
        Key const md5 = md5Hash(std::span<const u8>(data).subspan(page, 1024));
        std::copy(md5.begin(), md5.end(), data.begin() + toc + 16);
        return data;
    };

    SECTION("page MD5") {
        for (size_t const at : {cPage + 3, ePage + 1000}) {
            Bytes bad = good;
            bad[at] ^= 1;
            CHECK_FALSE(opens(bad));
        }
    }
    SECTION("first key in the index") {
        for (size_t const toc : {cToc, eToc}) {
            Bytes bad = good;
            bad[toc + 8] ^= 1;
            CHECK_FALSE(opens(bad));
        }
    }
    SECTION("unsorted or repeated keys") {
        CHECK_FALSE(opens(Table::of({file(2, {2}), file(1, {1})}).build()));
        CHECK_FALSE(opens(Table::of({file(1, {1}), file(1, {2})}).build()));
        Table swapped = Table::of({file(1, {1}), file(2, {2})});
        std::swap(swapped.blobs[0], swapped.blobs[1]);
        CHECK_FALSE(opens(swapped.build()));
        CHECK_FALSE(opens(Table::of({file(1, {1}), file(2, {1})}).build()));
    }
    SECTION("ESpec index and block") {
        Table t = Table::of({file(1, {1})});
        t.blobs[0].eSpec = 2;
        CHECK_FALSE(opens(t.build()));
        t.blobs[0].eSpec = 0;
        t.specs = {"n", "", "z"};
        CHECK_FALSE(opens(t.build()));
        Bytes bad = good;
        bad[25] = 'z'; // No closing NUL.
        CHECK_FALSE(opens(bad));
    }
    SECTION("bytes after the last entry") {
        Bytes bad = good;
        bad[cPage + 1000] = 1;
        CHECK_FALSE(opens(rehash(bad, cToc, cPage)));
        bad = good;
        bad[ePage + 1000] = 1;
        CHECK_FALSE(opens(rehash(bad, eToc, ePage)));
        bad = good;
        bad[ePage + 50] = 1; // The marker's key.
        CHECK_FALSE(opens(rehash(bad, eToc, ePage)));
    }
    SECTION("an entry that leaves its page") {
        Bytes bad = good;
        bad[cPage] = 200;
        CHECK_FALSE(opens(rehash(bad, cToc, cPage)));
    }
    SECTION("header") {
        // Magic, version, key sizes, the reserved byte, then zero page sizes and counts.
        for (size_t const at : {0, 2, 3, 4, 17}) {
            Bytes bad = good;
            bad[at] ^= 4;
            CHECK_FALSE(opens(bad));
        }
        for (auto const& [at, size] : {std::pair{5, 2}, {7, 2}, {9, 4}, {13, 4}, {18, 4}}) {
            Bytes bad = good;
            std::fill_n(bad.begin() + at, size, u8{0});
            CHECK_FALSE(opens(bad));
            std::fill_n(bad.begin() + at, size, u8{0xFF}); // Far longer than the data.
            CHECK_FALSE(opens(bad));
        }
    }
    SECTION("truncation at every byte") {
        size_t const end = ePage + 1024;
        for (size_t n = 0; n < end; ++n)
            CHECK_FALSE(opens(Bytes(good.begin(), good.begin() + n)));
        // Inside the trailing ESpec it cannot be told apart; such a file takes no entries.
        for (size_t n = end; n < good.size(); ++n) {
            auto const editor = EncodingEditor::open(Bytes(good.begin(), good.begin() + n));
            REQUIRE(editor.has_value());
            CHECK_FALSE(editor->encode().has_value());
        }
    }
}

TEST_CASE("EncodingEditor on a real ENCODING file", "[casc][encoding][real]") {
    const char* path = std::getenv("WHITEOUT_ENCODING_FILE");
    if (!path)
        SKIP("WHITEOUT_ENCODING_FILE is not set");
    auto const data = readFile(path);
    REQUIRE_FALSE(data.empty());
    auto editor = roundTrip(data);
    CHECK(editor.validate());
    checkEncode(editor);

    auto const added = additions(1000);
    REQUIRE(editor.add(added));
    CHECK(editor.validate());
    auto const out = editor.serialize();
    checkEncode(editor);
    roundTrip(out);
    if (const char* expected = std::getenv("WHITEOUT_ENCODING_EXPECTED")) {
        CHECK((out == readFile(expected)));
    } else {
        WARN("WHITEOUT_ENCODING_EXPECTED is not set: the edit is not compared");
    }
}
