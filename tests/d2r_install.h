// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// The Diablo II Resurrected install the `[install]` arms read, through CASC.
///
/// `WHITEOUT_CASC_D2R` names the install, else the Battle.net records are asked.
/// No install is not a failure: the caller skips. Paths take the
/// `data:` prefix (`data:data/hd/...`); lookup ignores case and slash direction.

#include "test_data.h"

#include <whiteout/common_types.h>
#include <whiteout/storages/casc/storage.h>
#include <whiteout/utils/blizzard_game_finder.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace whiteout::test::d2r {

inline std::optional<storages::casc::Storage> openInstall() {
    std::vector<std::string> dirs;
    if (const char* env = whiteout::test::pathFromEnv("WHITEOUT_CASC_D2R")) {
        dirs.emplace_back(env);
    }
    for (const utils::BlizzardGameInfo& game : utils::findBlizzardGames()) {
        if (game.game == utils::BlizzardGame::DiabloIIResurrected) {
            dirs.push_back(game.path);
        }
    }
    for (const std::string& dir : dirs) {
        if (!std::filesystem::exists(std::filesystem::path(dir) / ".build.info")) {
            continue;
        }
        if (auto storage = storages::casc::Storage::open(dir)) {
            return storage;
        }
    }
    return std::nullopt;
}

/// A file by its CASC path; empty when absent.
inline std::vector<u8> readInstallFile(const storages::casc::Storage& storage, const std::string& path) {
    auto bytes = storage.readFile(path);
    return bytes ? std::move(*bytes) : std::vector<u8>{};
}

#ifdef WHITEOUT_TEST_SOURCE_DIR
/// A file under tests/data/d2r/.
inline std::string readTestData(const std::string& name) {
    std::ifstream in(std::filesystem::path(WHITEOUT_TEST_SOURCE_DIR) / "data" / "d2r" / name, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}
#endif

} // namespace whiteout::test::d2r
