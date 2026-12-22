// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// The Diablo IV install the `[install]` arms read, through CASC.
///
/// `WHITEOUT_CASC_D4` names the install, else the Battle.net records are asked.
/// No install is not a failure: the caller skips. The pinned
/// counts belong to one build: on another, a test prints MADE NO CLAIMS and
/// skips (`pinned()`).

#include "test_data.h"

#include <whiteout/common_types.h>
#include <whiteout/sno/d4/game.h>
#include <whiteout/storages/casc/storage.h>
#include <whiteout/utils/blizzard_game_finder.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace whiteout::test::d4 {

/// The build the pinned counts were measured on.
inline constexpr const char* kPinnedBuild = "3.3.0.74415";

struct Install {
    storages::casc::Storage storage;
    std::string dir;
    std::string build; ///< The active row's Version in `.build.info`

    bool pinned() const {
        return build == kPinnedBuild;
    }
};

/// The Version column of the active row of `.build.info`.
inline std::string buildOf(const std::filesystem::path& dir) {
    std::ifstream in(dir / ".build.info");
    std::string line;
    std::vector<std::string> header;
    auto split = [](const std::string& s) {
        std::vector<std::string> out;
        std::stringstream ss(s);
        std::string cell;
        while (std::getline(ss, cell, '|')) {
            out.push_back(cell.substr(0, cell.find('!')));
        }
        return out;
    };
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        if (header.empty()) {
            header = split(line);
            continue;
        }
        std::vector<std::string> row = split(line);
        std::string version, active;
        for (size_t i = 0; i < header.size() && i < row.size(); ++i) {
            if (header[i] == "Version") {
                version = row[i];
            } else if (header[i] == "Active") {
                active = row[i];
            }
        }
        if (active == "1") {
            return version;
        }
    }
    return {};
}

inline std::optional<Install> openInstall() {
    std::vector<std::string> dirs;
    if (const char* env = whiteout::test::pathFromEnv("WHITEOUT_CASC_D4")) {
        dirs.emplace_back(env);
    }
    for (const utils::BlizzardGameInfo& game : utils::findBlizzardGames()) {
        if (game.game == utils::BlizzardGame::DiabloIV) {
            dirs.push_back(game.path);
        }
    }
    for (const std::string& dir : dirs) {
        if (!std::filesystem::exists(std::filesystem::path(dir) / ".build.info")) {
            continue;
        }
        if (auto storage = storages::casc::Storage::open(dir)) {
            return Install{std::move(*storage), dir, buildOf(dir)};
        }
    }
    return std::nullopt;
}

/// A Game reading through the install's storage, which must outlive it.
inline std::optional<sno::d4::Game> openGame(const Install& install, std::vector<std::string>* issues = nullptr) {
    const storages::casc::Storage* storage = &install.storage;
    return sno::d4::Game::open([storage](const std::string& path) { return storage->readFile(path); }, issues);
}

} // namespace whiteout::test::d4
