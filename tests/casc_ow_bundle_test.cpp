// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// casc_ow_bundle_test: Overwatch assets that live inside a bundle.
///
/// The CMF gives such an asset a content key no encoding table lists, so it can
/// only be read as a slice of the bundle. These check the table of contents,
/// the placing of assets, and then the whole way through Storage, where an
/// asset has to be indistinguishable from one with a file of its own.

#include "../src/whiteout/storages/casc/roots/ow/ow_bundle.h"
#include "../src/whiteout/storages/casc/roots/ow_root.h"
#include "../src/whiteout/storages/common/md5.h"

#include <whiteout/storages/casc/storage.h>
#include <whiteout/storages/casc/storage_writable.h>
#include <whiteout/utils/simple_thread_pool.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;
namespace ow = whiteout::storages::casc::ow;

namespace {

using Key = std::array<u8, 16>;
using Bytes = std::vector<u8>;

constexpr u64 kBundleA = 0x0D90000000000001ULL;
constexpr u64 kBundleB = 0x0D90800000000002ULL;
constexpr u64 kAnim = 0x0A00000000000010ULL;
constexpr u64 kModel = 0x0D00000000000011ULL;
constexpr u64 kTexture = 0x0C00000000000012ULL;

void put(Bytes& out, u64 value, size_t bytes) {
    for (size_t i = 0; i < bytes; ++i)
        out.push_back(u8(value >> (8 * i)));
}

Bytes text(const std::string& s) {
    return {s.begin(), s.end()};
}

Key keyOf(const Bytes& data) {
    return storages::common::md5Hash(data);
}

using Assets = std::vector<std::pair<u64, Bytes>>;

/// A bundle holding @p assets back to back behind its table.
Bytes buildBundle(const Assets& assets, size_t offsetSize = 2) {
    Bytes out;
    put(out, assets.size(), 4);
    put(out, offsetSize, 1);
    size_t at = 5 + assets.size() * (8 + offsetSize);
    for (auto const& [guid, data] : assets) {
        put(out, guid, 8);
        put(out, at, offsetSize);
        at += data.size();
    }
    for (auto const& asset : assets)
        out.insert(out.end(), asset.second.begin(), asset.second.end());
    return out;
}

/// A plaintext CMF listing @p assets by their real size and content key.
Bytes buildCmf(Assets assets) {
    std::sort(assets.begin(), assets.end());
    Bytes out;
    put(out, 156318, 4);
    out.resize(32);
    put(out, assets.size(), 4);
    put(out, 0, 8);
    put(out, 0x1B666D63, 4);
    for (auto const& [guid, data] : assets) {
        put(out, guid, 8);
        put(out, data.size(), 4);
        put(out, 0, 1);
        auto const key = keyOf(data);
        out.insert(out.end(), key.begin(), key.end());
    }
    return out;
}

/// Files by content key, standing in for an archive.
struct FakeArchive {
    std::map<Key, Bytes> files;

    void add(const Bytes& data) {
        files[keyOf(data)] = data;
    }
    CKeyResolver reader() const {
        return [this](std::span<const u8, 16> cKey) -> Bytes {
            Key key;
            std::copy(cKey.begin(), cKey.end(), key.begin());
            auto it = files.find(key);
            return it == files.end() ? Bytes{} : it->second;
        };
    }
    /// The encoding key is the content key with its first byte flipped.
    OwRoot::CKeyLocator locator() const {
        return [this](std::span<const u8, 16> cKey) -> std::optional<Key> {
            Key key;
            std::copy(cKey.begin(), cKey.end(), key.begin());
            if (!files.contains(key))
                return std::nullopt;
            return encodingKey(key);
        };
    }
    static Key encodingKey(Key key) {
        key[0] ^= 0xFF;
        return key;
    }
};

std::unique_ptr<OwRoot> openRoot(FakeArchive& archive, const std::map<std::string, Assets>& cmfs) {
    std::vector<OwRootFileEntry> rows;
    for (auto const& [name, assets] : cmfs) {
        auto const cmf = buildCmf(assets);
        archive.add(cmf);
        rows.push_back({"1", keyOf(cmf), 0, 1, 0, name, ""});
    }
    return OwRoot::fromManifestEntries(std::move(rows), archive.reader());
}

const RootEntry& only(const OwRoot& root, u64 guid) {
    auto found = root.findByGuid(guid);
    REQUIRE(found.size() == 1);
    return *found[0];
}

} // namespace

TEST_CASE("Bundle table of contents reads in every offset width", "[casc][ow_bundle]") {
    Assets const assets = {{kAnim, text("anim")}, {kModel, text("a model")}, {kTexture, {}}};
    for (size_t width : {1, 2, 4}) {
        INFO("offset width " << width);
        auto const bundle = buildBundle(assets, width);
        auto const table = ow::parseBundle(bundle);
        REQUIRE(table.has_value());
        REQUIRE(table->size() == 3);
        for (size_t i = 0; i < assets.size(); ++i) {
            auto const& entry = (*table)[i];
            CHECK(entry.guid == assets[i].first);
            auto const& want = assets[i].second;
            REQUIRE(entry.offset + want.size() <= bundle.size());
            CHECK(std::equal(want.begin(), want.end(), bundle.begin() + entry.offset));
        }
    }
}

TEST_CASE("Bundle table of contents rejects what is not one", "[casc][ow_bundle]") {
    auto const good = buildBundle({{kAnim, text("anim")}, {kModel, text("a model")}});
    REQUIRE(ow::parseBundle(good).has_value());

    CHECK_FALSE(ow::parseBundle({}).has_value());
    CHECK_FALSE(ow::parseBundle(std::span(good).first(4)).has_value());
    CHECK_FALSE(ow::parseBundle(std::span(good).first(20)).has_value()); // table cut short
    CHECK_FALSE(ow::parseBundle(Bytes(64, 0)).has_value());              // a zero-filled bundle

    auto bad = good;
    bad[4] = 3; // no such offset width
    CHECK_FALSE(ow::parseBundle(bad).has_value());
    bad = good;
    bad[3] = 0xFF; // four billion entries
    CHECK_FALSE(ow::parseBundle(bad).has_value());
    bad = good;
    bad[13] = 2; // an asset inside the table
    CHECK_FALSE(ow::parseBundle(bad).has_value());
    bad = good;
    bad[14] = 0xFF; // an asset past the end
    CHECK_FALSE(ow::parseBundle(bad).has_value());
}

TEST_CASE("OW root places bundled assets", "[casc][ow_root][ow_bundle]") {
    auto const anim = text("anim data"), model = text("model data"), texture = text("pixels");
    auto const bundle = buildBundle({{kModel, model}, {kAnim, anim}, {kTexture, texture}});

    FakeArchive archive;
    archive.add(bundle);
    archive.add(texture); // this one has a file of its own as well
    auto root = openRoot(
        archive, {{"WinPrism_SPWin_RCN_EExt.cmf",
                   {{kBundleA, bundle}, {kAnim, anim}, {kModel, model}, {kTexture, texture}}}});
    REQUIRE(root != nullptr);
    CHECK(only(*root, kAnim).containerOffset == 0);

    CHECK(root->attachBundles(archive.locator(), archive.reader()) == 2);

    for (auto const& [guid, data] : Assets{{kAnim, anim}, {kModel, model}}) {
        auto const& e = only(*root, guid);
        REQUIRE(e.containerOffset != 0);
        REQUIRE(e.containerSize == data.size());
        CHECK(std::equal(data.begin(), data.end(),
                         bundle.begin() + std::ptrdiff_t(e.containerOffset)));
        CHECK(e.eKey == FakeArchive::encodingKey(keyOf(bundle)));
        CHECK(e.cKey == keyOf(data)); // still the asset's own
        CHECK(e.fileSize == data.size());
    }
    CHECK(only(*root, kTexture).containerOffset == 0);
    CHECK(only(*root, kBundleA).containerOffset == 0);
}

// One GUID can hold different data per region, so a region's asset has to come
// out of that region's bundle.
TEST_CASE("OW root keeps bundles to their own region", "[casc][ow_root][ow_bundle]") {
    auto const cn = text("model for one region"), kr = text("model for the other");
    auto const cnBundle = buildBundle({{kModel, cn}});
    auto const krBundle = buildBundle({{kModel, kr}});

    FakeArchive archive;
    archive.add(cnBundle);
    archive.add(krBundle);
    auto root =
        openRoot(archive, {{"WinPrism_SPWin_RCN_EExt.cmf", {{kBundleA, cnBundle}, {kModel, cn}}},
                           {"WinPrism_SPWin_RKR_EExt.cmf", {{kBundleA, krBundle}, {kModel, kr}}}});
    REQUIRE(root != nullptr);
    CHECK(root->attachBundles(archive.locator(), archive.reader()) == 2);

    auto const found = root->findByGuid(kModel);
    REQUIRE(found.size() == 2);
    CHECK(found[0]->eKey == FakeArchive::encodingKey(keyOf(cnBundle)));
    CHECK(found[1]->eKey == FakeArchive::encodingKey(keyOf(krBundle)));
}

// One region's index is what a viewer wants, and what it keeps still has to read
// out of whichever region's bundle holds it.
TEST_CASE("OW root keeps one region", "[casc][ow_root][ow_bundle]") {
    auto const shared = text("text both regions have"), other = text("text one region has");
    auto const cnBundle = buildBundle({{kModel, shared}});
    FakeArchive archive;
    archive.add(cnBundle);
    archive.add(other);
    std::map<std::string, Assets> const manifests = {
        {"WinPrism_SPWin_RCN_EExt.cmf", {{kBundleA, cnBundle}, {kModel, shared}, {kAnim, other}}},
        {"WinPrism_SPWin_RDEV_EExt.cmf", {{kModel, shared}, {kTexture, other}}},
        {"WinPrism_SPWin_RDEV_LenUS_Text_EExt.cmf", {{kBundleB, other}}}};
    auto root = openRoot(archive, manifests);
    REQUIRE(root != nullptr);
    root->attachBundles(archive.locator(), archive.reader());

    CHECK(root->keepRegion("rzz") == 0); // no such region: nothing is lost
    REQUIRE(root->findByGuid(kModel).size() == 2);
    CHECK(root->keepRegion("RDEV") == 3);
    CHECK(root->keepRegion("rdev") == 0);

    CHECK(only(*root, kModel).eKey == FakeArchive::encodingKey(keyOf(cnBundle)));
    CHECK(root->findByGuid(kAnim).empty());
    CHECK(root->assetPath(only(*root, kTexture)).starts_with("contentmanifestfiles\\windows-rdev\\0c"));
    CHECK(root->assetPath(only(*root, kBundleB))
              .starts_with("contentmanifestfiles\\windows-rdev\\enus\\text\\"));
    CHECK(root->findByPath("WinPrism_SPWin_RCN_EExt.cmf").size() == 1); // the manifests stay
}

// An install lists every region but holds only its own region's bundles. The
// same content under another region's entry is still the same content.
TEST_CASE("OW root serves an asset from another region's bundle", "[casc][ow_root][ow_bundle]") {
    auto const shared = text("text both regions have"), other = text("text one region has");
    auto const here = buildBundle({{kModel, shared}, {kAnim, other}});
    auto const absent = buildBundle({{kAnim, shared}, {kModel, shared}, {kTexture, other}});

    FakeArchive archive;
    archive.add(here);
    auto root = openRoot(
        archive,
        {{"WinPrism_SPWin_RCN_EExt.cmf",
          {{kBundleB, absent}, {kModel, shared}, {kAnim, shared}, {kTexture, text("gone")}}},
         {"WinPrism_SPWin_RDEV_EExt.cmf", {{kBundleA, here}, {kModel, shared}, {kAnim, other}}}});
    REQUIRE(root != nullptr);
    CHECK(root->attachBundles(archive.locator(), archive.reader()) == 4);

    auto const slice = [&](const RootEntry& e) {
        REQUIRE(e.eKey == FakeArchive::encodingKey(keyOf(here)));
        auto const at = here.begin() + std::ptrdiff_t(e.containerOffset);
        return Bytes(at, at + std::ptrdiff_t(e.containerSize));
    };
    auto const models = root->findByGuid(kModel), anims = root->findByGuid(kAnim);
    REQUIRE(models.size() == 2);
    REQUIRE(anims.size() == 2);
    CHECK(slice(*models[0]) == shared);
    CHECK(slice(*models[1]) == shared);
    // One GUID, two contents: each entry gets its own, not its namesake's.
    CHECK(slice(*anims[0]) == shared);
    CHECK(slice(*anims[1]) == other);
    CHECK(only(*root, kTexture).containerOffset == 0);
}

TEST_CASE("OW root skips a bundle it cannot use", "[casc][ow_root][ow_bundle]") {
    auto const anim = text("anim data"), model = text("model data");
    // The first bundle is locked or absent, and the second also carries kAnim.
    auto const locked = buildBundle({{kAnim, anim}, {kModel, model}});
    auto const open = buildBundle({{kAnim, anim}});
    Assets const listed = {{kBundleA, locked}, {kBundleB, open}, {kAnim, anim}, {kModel, model}};

    FakeArchive archive;
    archive.add(open);
    auto root = openRoot(archive, {{"WinPrism_SPWin_RCN_EExt.cmf", listed}});
    REQUIRE(root != nullptr);
    CHECK(root->attachBundles(archive.locator(), archive.reader()) == 1);
    CHECK(only(*root, kAnim).eKey == FakeArchive::encodingKey(keyOf(open)));
    CHECK(only(*root, kModel).containerOffset == 0);

    // Located but unreadable, as a bundle whose key is missing is.
    archive.add(locked);
    auto again = openRoot(archive, {{"WinPrism_SPWin_RCN_EExt.cmf", listed}});
    auto const lockedReader = [&](std::span<const u8, 16> cKey) -> Bytes {
        auto data = archive.reader()(cKey);
        return data == locked ? Bytes{} : data;
    };
    CHECK(again->attachBundles(archive.locator(), lockedReader) == 1);
    CHECK(only(*again, kAnim).eKey == FakeArchive::encodingKey(keyOf(open)));
}

TEST_CASE("OW bundled assets read like files", "[casc][ow_root][ow_bundle]") {
    std::string const dir = "test_casc_ow_bundle";
    std::filesystem::remove_all(dir);

    // Long enough that the bundle is several BLTE frames.
    Bytes anim(150000), model(90000);
    for (size_t i = 0; i < anim.size(); ++i)
        anim[i] = u8(i * 7 + (i >> 9));
    for (size_t i = 0; i < model.size(); ++i)
        model[i] = u8(i * 13 + (i >> 7));
    auto const texture = text("a texture with its own file");
    auto const missing = text("an asset no bundle has");
    auto const bundle = buildBundle({{kModel, model}, {kAnim, anim}}, 4);

    CreateOptions create;
    create.rootFormat = RootFormat::Overwatch;
    auto writable = StorageWritable::create(create);
    REQUIRE(writable);
    REQUIRE(writable.writeFile("winprism_spwin_rcn_eext.cmf",
                               buildCmf({{kBundleA, bundle},
                                         {kAnim, anim},
                                         {kModel, model},
                                         {kTexture, texture},
                                         {0x0D00000000000099ULL, missing}})));
    REQUIRE(writable.writeFile("a.bundle", bundle));
    REQUIRE(writable.writeFile("a.texture", texture));
    REQUIRE(writable.save(dir));

    std::string const base = "contentmanifestfiles\\windows-rcn\\";
    std::map<std::string, Bytes> const want = {{base + "0a00000000000010.anim", anim},
                                               {base + "0d00000000000011.model", model},
                                               {base + "0c00000000000012.txtr", texture}};
    std::string const absent = base + "0d00000000000099.model";

    utils::SimpleThreadPool workers(4);
    for (interfaces::WorkerPool* pool : {static_cast<interfaces::WorkerPool*>(nullptr),
                                         static_cast<interfaces::WorkerPool*>(&workers)}) {
        INFO("pool " << (pool != nullptr));
        OpenOptions opts;
        opts.path = dir;
        opts.pool = pool;
        auto storage = Storage::open(opts);
        REQUIRE(storage.has_value());
        REQUIRE(storage->rootFormat() == RootFormat::Overwatch);

        std::vector<BatchReadRequest> requests;
        for (auto const& [path, data] : want) {
            INFO(path);
            CHECK(storage->readFile(path) == data);
            CHECK(storage->fileSize(path) == data.size());
            auto const info = storage->fileInfo(path);
            REQUIRE(info.has_value());
            CHECK(info->cKey == keyOf(data));
            requests.push_back({path});
        }
        CHECK_FALSE(storage->readFile(absent).has_value());

        auto const results = storage->readBatch(requests);
        REQUIRE(results.size() == want.size());
        size_t i = 0;
        for (auto const& [path, data] : want) {
            INFO(path << " " << results[i].error);
            CHECK(results[i].success);
            CHECK(results[i++].data == data);
        }

        // A listing hides what cannot be read, and shows the rest at its own size.
        std::map<std::string, u64> listed;
        storage->enumerate([&](const EnumerateEntry& e) {
            listed[std::string(e.path)] = e.fileSize;
            return true;
        });
        for (auto const& [path, data] : want) {
            INFO(path);
            REQUIRE(listed.contains(path));
            CHECK(listed[path] == data.size());
        }
        CHECK_FALSE(listed.contains(absent));
    }
    std::filesystem::remove_all(dir);
}
