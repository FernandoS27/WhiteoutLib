// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Diablo IV weathers (`.wth`): the sun, the lights that follow the heroes and
/// the monsters, the sky's light, the exposure and the grading of a place.
/// Only what lights a scene is read; fog, clouds, rain and water are not.

#include <whiteout/sno/d4/common.h>

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace whiteout::sno {
struct SnoFile;
}

namespace whiteout::sno::d4 {

class Game;

/// A file stores only the fields it sets. One it leaves out is its parent
/// weather's, and past the last parent the engine's default, so every field
/// here is optional.
struct Weather {
    /// Which way a light travels: toward `azimuth` about +Z, `altitude`
    /// degrees down from the horizon.
    struct Direction {
        std::optional<f32> altitude, azimuth;
    };
    /// A change to a value once it is evaluated: multiplied, else added.
    struct Modifier {
        bool multiply = false;
        InterpPath path;
    };

    i32 snoId = -1;
    i32 parent = -1; ///< `snoParentWeather`, -1 for none.
    std::optional<bool> sunEnabled;
    Direction sun;
    std::array<Direction, 2> hero;    ///< `flHeroDirect*`: lights only the heroes.
    std::array<Direction, 2> monster; ///< `flMonsterDirect*`: lights only the monsters.
    /// The cube the sky's light is read from. -1 when the file sets none: the
    /// game then captures the place itself.
    std::optional<i32> skylightTexture;
    /// The 64³ grading tables by day and by night.
    std::optional<i32> gradingDay, gradingNight;
    /// `fLightGridSunGIColorOverride`: `pathSunGIColorOverride` stands in for
    /// the sun's colour in the light it bounces.
    std::optional<bool> sunGiColorOverride;
    /// Every path of the weather by field name (`pathSunColor`,
    /// `pathHeroPointIntensity`, ...), over the time of day: 0 and 1 are midnight,
    /// 0.5 noon.
    PathSet paths;
    /// `tModifiers` by field name (`tSunIntensity`, ...).
    std::map<std::string, Modifier, std::less<>> modifiers;

    /// Take from `from` whatever this leaves unset.
    void inherit(const Weather& from);
};

/// The file as stored.
std::optional<Weather> readWeather(const Game& game, std::shared_ptr<const SnoFile> file,
                                   std::vector<std::string>* issues = nullptr);

/// The weather with its parents' fields under its own.
std::optional<Weather> resolveWeather(const Game& game, i32 snoId,
                                      std::vector<std::string>* issues = nullptr);

} // namespace whiteout::sno::d4
