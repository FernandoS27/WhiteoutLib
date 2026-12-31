// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file casc_save_refuse_test.cpp
/// @brief save() fails, and leaves the storage alone, when the new storage would
///        lose files or get a root of another kind.

#include <whiteout/storages/casc/storage.h>
#include <whiteout/storages/casc/storage_writable.h>
#include <whiteout/utils/simple_thread_pool.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#ifndef WHITEOUT_MNDX_FIXTURE_DIR
#error "WHITEOUT_MNDX_FIXTURE_DIR must point at tests/data/mndx"
#endif

using namespace whiteout;
using namespace whiteout::storages::casc;

namespace fs = std::filesystem;

namespace {

constexpr u32 kSaveFailedCode = 0x20;

std::vector<u8> pattern(size_t size, u8 seed) {
    std::vector<u8> data(size);
    for (size_t i = 0; i < size; ++i)
        data[i] = static_cast<u8>(i * 31 + seed);
    return data;
}

std::vector<u8> readAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void writeAll(const fs::path& path, const std::vector<u8>& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
}

/// Every file below @p dir with its bytes.
std::map<std::string, std::vector<u8>> snapshot(const fs::path& dir) {
    std::map<std::string, std::vector<u8>> files;
    for (auto const& entry : fs::recursive_directory_iterator(dir))
        if (entry.is_regular_file())
            files[fs::relative(entry.path(), dir).generic_string()] = readAll(entry.path());
    return files;
}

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
        fs::remove_all(path.string() + ".tmp_save", ec);
        fs::remove_all(path.string() + ".old_save", ec);
    }
};

enum class Loss {
    NotIndexed, ///< The index does not know the blob, as in a partial install.
    NoArchive,  ///< The index points into an archive that is not there.
};

/// Makes the blob with @p eKey unavailable by editing its 18-byte .idx record
/// (9-byte key, 5-byte archive and offset, 4-byte size).
bool loseBlob(const fs::path& storage, const std::array<u8, 16>& eKey, Loss loss) {
    for (auto const& entry : fs::directory_iterator(storage / "Data" / "data")) {
        if (entry.path().extension() != ".idx")
            continue;
        auto bytes = readAll(entry.path());
        auto const it = std::search(bytes.begin(), bytes.end(), eKey.begin(), eKey.begin() + 9);
        if (it == bytes.end())
            continue;
        if (loss == Loss::NotIndexed)
            it[8] = static_cast<u8>(it[8] ^ 0xFF);
        else
            it[9] = 0x7F;
        writeAll(entry.path(), bytes);
        return true;
    }
    return false;
}

/// A storage with a.bin, b.bin and c.bin, where b.bin's blob is not available.
void makePartialStorage(const fs::path& path, Loss loss) {
    auto writer = StorageWritable::create();
    REQUIRE(writer.writeFile("a.bin", pattern(300, 1)));
    REQUIRE(writer.writeFile("b.bin", pattern(400, 2)));
    REQUIRE(writer.writeFile("c.bin", pattern(500, 3)));
    REQUIRE(writer.save(path.string()));

    std::array<u8, 16> eKey{};
    {
        auto storage = Storage::open(path.string());
        REQUIRE(storage);
        auto const info = storage->fileInfo("b.bin");
        REQUIRE(info);
        eKey = info->eKey;
    }
    REQUIRE(loseBlob(path, eKey, loss));

    auto storage = Storage::open(path.string());
    REQUIRE(storage);
    REQUIRE(storage->fileExists("b.bin"));
    REQUIRE_FALSE(storage->readFile("b.bin"));
    REQUIRE(storage->readFile("a.bin") == pattern(300, 1));
    REQUIRE(storage->readFile("c.bin") == pattern(500, 3));
}

/// A storage whose root is the committed synthetic MNDX root: the root goes in as a
/// file, and the build config is then edited to name that file as the root.
void makeMndxStorage(const fs::path& path) {
    auto const root = readAll(fs::path(WHITEOUT_MNDX_FIXTURE_DIR) / "synthetic_mndx.mndx");
    REQUIRE_FALSE(root.empty());
    auto writer = StorageWritable::create();
    REQUIRE(writer.writeFile("root", root));
    REQUIRE(writer.save(path.string()));

    std::string key;
    {
        auto storage = Storage::open(path.string());
        REQUIRE(storage);
        auto const info = storage->fileInfo("root");
        REQUIRE(info);
        for (u8 const byte : info->cKey) {
            char hex[3];
            std::snprintf(hex, sizeof(hex), "%02x", byte);
            key += hex;
        }
    }
    for (auto const& entry : fs::recursive_directory_iterator(path / "Data" / "config")) {
        if (!entry.is_regular_file())
            continue;
        auto bytes = readAll(entry.path());
        std::string text(bytes.begin(), bytes.end());
        auto const at = text.find("root = ");
        if (at == std::string::npos)
            continue;
        text.replace(at + 7, key.size(), key);
        writeAll(entry.path(), {text.begin(), text.end()});
    }

    auto storage = Storage::open(path.string());
    REQUIRE(storage);
    REQUIRE(storage->rootFormat() == RootFormat::Mndx);
}

} // namespace

TEST_CASE("save refuses to replace a file it cannot read with an empty one",
          "[casc][save_refuse]") {
    auto const loss = GENERATE(Loss::NotIndexed, Loss::NoArchive);
    bool const parallel = GENERATE(false, true);
    CAPTURE(loss == Loss::NotIndexed, parallel);
    TestDir const dir("whiteout_save_refuse_partial");
    makePartialStorage(dir.path, loss);
    auto const before = snapshot(dir.path);

    utils::SimpleThreadPool pool(2);
    OpenOptions opts;
    opts.path = dir.path.string();
    opts.pool = parallel ? &pool : nullptr;
    auto writer = StorageWritable::open(opts);
    REQUIRE(writer);
    REQUIRE(writer->writeFile("d.bin", pattern(10, 4)));

    CHECK_FALSE(writer->save());
    CHECK(Storage::lastError() == kSaveFailedCode);
    CHECK(snapshot(dir.path) == before);
    // The storage stays usable, with the change still pending.
    CHECK(writer->readFile("a.bin") == pattern(300, 1));
    CHECK(writer->readFile("d.bin") == pattern(10, 4));
}

TEST_CASE("save works once the unreadable file is replaced or deleted", "[casc][save_refuse]") {
    bool const replace = GENERATE(true, false);
    CAPTURE(replace);
    TestDir const dir("whiteout_save_refuse_resolved");
    makePartialStorage(dir.path, Loss::NotIndexed);

    auto writer = StorageWritable::open(dir.path.string());
    REQUIRE(writer);
    REQUIRE((replace ? writer->writeFile("b.bin", pattern(50, 5)) : writer->deleteFile("b.bin")));
    REQUIRE(writer->save());

    auto storage = Storage::open(dir.path.string());
    REQUIRE(storage);
    CHECK(storage->readFile("a.bin") == pattern(300, 1));
    CHECK(storage->readFile("c.bin") == pattern(500, 3));
    CHECK(storage->fileExists("b.bin") == replace);
    if (replace)
        CHECK(storage->readFile("b.bin") == pattern(50, 5));
}

TEST_CASE("save refuses a storage whose root format it cannot write", "[casc][save_refuse]") {
    TestDir const dir("whiteout_save_refuse_mndx");
    makeMndxStorage(dir.path);
    auto const before = snapshot(dir.path);

    auto writer = StorageWritable::open(dir.path.string());
    REQUIRE(writer);
    REQUIRE(writer->writeFile("new.bin", pattern(10, 4)));

    CHECK_FALSE(writer->save());
    CHECK(Storage::lastError() == kSaveFailedCode);
    CHECK(snapshot(dir.path) == before);
}

TEST_CASE("save refuses a new storage with a root format it cannot write", "[casc][save_refuse]") {
    TestDir const dir("whiteout_save_refuse_new");
    CreateOptions opts;
    opts.rootFormat = GENERATE(RootFormat::Mndx, RootFormat::Agent, RootFormat::Unknown);
    auto writer = StorageWritable::create(opts);
    REQUIRE(writer.writeFile("a.bin", pattern(10, 1)));

    CHECK_FALSE(writer.save(dir.path.string()));
    CHECK(Storage::lastError() == kSaveFailedCode);
    CHECK_FALSE(fs::exists(dir.path));
}
