// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// The Overwatch install the `[install]` arms read, through CASC.
///
/// `WHITEOUT_CASC_OW` names the install, else the Battle.net records are asked.
/// No install is not a failure: the caller warns and returns.

#include <whiteout/common_types.h>
#include <whiteout/models/ow/guid.h>
#include <whiteout/storages/casc/storage.h>
#include <whiteout/utils/blizzard_game_finder.h>
#include <whiteout/utils/simple_thread_pool.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace whiteout::test::ow {

/// The pinned counts below were taken on this build; another build only has to
/// read without errors.
inline constexpr const char* kPinnedBuild = "156318";

inline utils::SimpleThreadPool& pool() {
    static utils::SimpleThreadPool threads(
        std::clamp(std::thread::hardware_concurrency() / 2, 2u, 16u));
    return threads;
}

/// @param region The region whose files are indexed; empty for all of them.
inline std::optional<storages::casc::Storage> openInstall(const std::string& region = "rdev") {
    std::vector<std::string> dirs;
    if (const char* env = std::getenv("WHITEOUT_CASC_OW")) {
        dirs.emplace_back(env);
    }
    for (const utils::BlizzardGameInfo& game : utils::findBlizzardGames()) {
        if (game.game == utils::BlizzardGame::Overwatch2) {
            dirs.push_back(game.path);
        }
    }
    for (const std::string& dir : dirs) {
        if (!std::filesystem::exists(std::filesystem::path(dir) / ".build.info")) {
            continue;
        }
        storages::casc::OpenOptions options;
        options.path = dir;
        options.region = region;
        options.pool = &pool();
        if (auto storage = storages::casc::Storage::open(options)) {
            return storage;
        }
    }
    return std::nullopt;
}

/// A file by its GUID; empty when absent or locked.
inline std::vector<u8> readAsset(const storages::casc::Storage& storage, models::ow::Guid guid) {
    auto bytes = storage.readFile(models::ow::assetPath(guid));
    return bytes ? std::move(*bytes) : std::vector<u8>{};
}

} // namespace whiteout::test::ow
