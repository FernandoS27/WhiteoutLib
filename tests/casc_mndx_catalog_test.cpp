// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_mndx_catalog_test: offline MNDX catalog (root + optional encoding table).
///
/// Failure cases always run. The real-data cases are gated: set WHITEOUT_MNDX_ROOT (decoded
/// root) and WHITEOUT_MNDX_ENCODING (the BLTE-encoded ENCODING table); set
/// WHITEOUT_MNDX_LISTING to a JSON-lines listing {CKey, EKey, Fullname, ContentSize} to
/// cross-validate every name.

#include "test_data.h"

#include <whiteout/storages/casc/mndx_catalog.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;

namespace {

std::vector<u8> readFile(const char* envName) {
    const char* path = whiteout::test::pathFromEnv(envName);
    if (!path)
        return {};
    std::ifstream f(path, std::ios::binary);
    return std::vector<u8>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string lower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string hexUpper(const std::array<u8, 16>& k) {
    static const char* d = "0123456789ABCDEF";
    std::string s;
    for (u8 b : k) {
        s.push_back(d[b >> 4]);
        s.push_back(d[b & 15]);
    }
    return s;
}

// Value of "key" in one flat JSON line (string with \\ escapes, or a bare number).
std::string jsonField(const std::string& line, const std::string& key) {
    auto p = line.find("\"" + key + "\"");
    if (p == std::string::npos)
        return {};
    p = line.find(':', p) + 1;
    while (line[p] == ' ')
        ++p;
    if (line[p] != '"') {
        auto e = line.find_first_of(",}", p);
        return line.substr(p, e - p);
    }
    std::string out;
    for (++p; line[p] != '"'; ++p) {
        if (line[p] == '\\')
            ++p;
        out.push_back(line[p]);
    }
    return out;
}

} // namespace

TEST_CASE("MndxCatalog rejects malformed input", "[casc][mndx][catalog]") {
    const std::vector<u8> garbage(64, 0xAB);
    CHECK_FALSE(MndxCatalog::open(garbage, {}).has_value());
    CHECK_FALSE(MndxCatalog::open({}, {}).has_value());
}

TEST_CASE("MndxCatalog resolves EKeys and matches a CascLib listing", "[casc][mndx][catalog][corpus]") {
    auto root = readFile("WHITEOUT_MNDX_ROOT");
    auto encoding = readFile("WHITEOUT_MNDX_ENCODING");
    if (root.empty() || encoding.empty())
        SKIP("WHITEOUT_MNDX_ROOT / WHITEOUT_MNDX_ENCODING not set");

    SECTION("a corrupt encoding table is rejected") {
        auto bad = encoding;
        bad.resize(bad.size() / 2);
        CHECK_FALSE(MndxCatalog::open(root, bad).has_value());
    }

    SECTION("without an encoding table EKeys stay zero") {
        auto cat = MndxCatalog::open(root, {});
        REQUIRE(cat);
        CHECK_FALSE(cat->hasEncoding());
        const auto records = cat->records();
        REQUIRE_FALSE(records.empty());
        CHECK(records.front().eKey == std::array<u8, 16>{});
    }

    SECTION("with an encoding table") {
        auto cat = MndxCatalog::open(root, encoding);
        REQUIRE(cat);
        CHECK(cat->hasEncoding());
        const auto info = cat->info();
        const auto records = cat->records();
        const auto names = cat->originalNames();
        REQUIRE(records.size() == info.recordCount);
        REQUIRE(names.size() == records.size());
        CHECK(cat->packages().size() == info.packageCount);

        size_t zeroEKeys = 0;
        for (const auto& r : records)
            zeroEKeys += r.eKey == std::array<u8, 16>{};
        INFO("records without an EKey: " << zeroEKeys);
        CHECK(zeroEKeys == 0);

        // Lookup indexes point at the matching record.
        auto pkg = cat->findPackage(cat->packages().front());
        REQUIRE(pkg);
        CHECK(*pkg == 0);
        const auto& first = records.front();
        auto hit = cat->findInPackage(first.packageIndex, first.path.substr(first.nameOffset));
        REQUIRE(hit);
        CHECK(records[*hit].cKey == first.cKey);
        CHECK(records[*hit].packageIndex == first.packageIndex);

        if (const char* listingPath = std::getenv("WHITEOUT_MNDX_LISTING")) {
            std::unordered_map<std::string, size_t> byName;
            for (size_t i = 0; i < names.size(); ++i)
                byName.emplace(lower(names[i]), i);

            std::ifstream list(listingPath);
            REQUIRE(list.good());
            std::string line;
            size_t lines = 0, missing = 0, cKeyDiff = 0, eKeyDiff = 0, sizeDiff = 0, caseDiff = 0;
            while (std::getline(list, line)) {
                ++lines;
                std::string full = jsonField(line, "Fullname");
                std::replace(full.begin(), full.end(), '\\', '/');
                auto it = byName.find(lower(full));
                if (it == byName.end()) {
                    ++missing;
                    continue;
                }
                const auto& r = records[it->second];
                cKeyDiff += hexUpper(r.cKey) != jsonField(line, "CKey");
                eKeyDiff += hexUpper(r.eKey) != jsonField(line, "EKey");
                sizeDiff += r.size != std::stoull(jsonField(line, "ContentSize"));
                caseDiff += names[it->second] != full;
            }
            CHECK(lines == 666850);
            CHECK(missing == 0);
            CHECK(cKeyDiff == 0);
            CHECK(eKeyDiff == 0);
            CHECK(sizeDiff == 0);
            CHECK(caseDiff == 0);
        }
    }
}
