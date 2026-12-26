// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include <whiteout/sno/d4/game.h>
#include <whiteout/sno/d4/weather.h>

#include <algorithm>

namespace whiteout::sno::d4 {

using views::Obj;

static std::optional<f32> optFloat(const Obj& o, const char* field) {
    return o.opt(field) ? std::optional<f32>(o.f(field)) : std::nullopt;
}

static std::optional<bool> optBool(const Obj& o, const char* field) {
    return o.opt(field) ? std::optional<bool>(o.b(field)) : std::nullopt;
}

static std::optional<i32> optSno(const Obj& o, const char* field) {
    return o.opt(field) ? std::optional<i32>(o.sno(field)) : std::nullopt;
}

template <typename T>
static void fill(std::optional<T>& mine, const std::optional<T>& theirs) {
    if (!mine)
        mine = theirs;
}

static void fill(Weather::Direction& mine, const Weather::Direction& theirs) {
    fill(mine.altitude, theirs.altitude);
    fill(mine.azimuth, theirs.azimuth);
}

void Weather::inherit(const Weather& from) {
    fill(sunEnabled, from.sunEnabled);
    fill(sun, from.sun);
    for (size_t k = 0; k < hero.size(); ++k) {
        fill(hero[k], from.hero[k]);
        fill(monster[k], from.monster[k]);
    }
    fill(skylightTexture, from.skylightTexture);
    fill(gradingDay, from.gradingDay);
    fill(gradingNight, from.gradingNight);
    fill(sunGiColorOverride, from.sunGiColorOverride);
    // Neither map's insert replaces a key this has.
    paths.paths.insert(from.paths.paths.begin(), from.paths.paths.end());
    modifiers.insert(from.modifiers.begin(), from.modifiers.end());
}

std::optional<Weather> readWeather(const Game&, std::shared_ptr<const SnoFile> file,
                                   std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "WeatherDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Weather out;
    out.snoId = file->snoId;
    out.parent = root.sno("snoParentWeather");

    const Obj set = root.obj("hOptionalWeatherFields", "WeatherFields");
    out.sunEnabled = optBool(set, "fSunEnabled");
    out.sun = {optFloat(set, "flSunAltitude"), optFloat(set, "flSunAzimuth")};
    out.hero[0] = {optFloat(set, "flHeroDirectAltitude"), optFloat(set, "flHeroDirectAzimuth")};
    out.hero[1] = {optFloat(set, "flHeroDirectAltitude2"), optFloat(set, "flHeroDirectAzimuth2")};
    out.monster[0] = {optFloat(set, "flMonsterDirectAltitude"), optFloat(set, "flMonsterDirectAzimuth")};
    out.monster[1] = {optFloat(set, "flMonsterDirectAltitude2"), optFloat(set, "flMonsterDirectAzimuth2")};
    out.skylightTexture = optSno(set, "snoSkylightTex");
    out.sunGiColorOverride = optBool(set, "fLightGridSunGIColorOverride");
    out.paths = set.paths();

    const Obj grading = root.obj("tColorCorrection", "ColorCorrectionParams")
                            .obj("hOptionalColorCorrectionParamsFields", "ColorCorrectionFields");
    out.gradingDay = optSno(grading, "snoTexCorrectionDay");
    out.gradingNight = optSno(grading, "snoTexCorrectionNight");

    const Obj modifiers = root.obj("tModifiers", "WeatherModifiers").obj("hOptionalModifiersFields", "ModifierFields");
    if (modifiers.valid())
        for (const auto& [name, value] : modifiers.value()->asObject()) {
            const Obj m(&value, "WeatherModifier", issues);
            if (m.valid())
                out.modifiers.emplace(name.c_str(), Weather::Modifier{m.b("bModulate"), m.path("path")});
        }
    return out;
}

std::optional<Weather> resolveWeather(const Game& game, i32 snoId, std::vector<std::string>* issues) {
    std::optional<Weather> out = game.weather(snoId, issues);
    if (!out)
        return out;
    std::vector<i32> seen{snoId};
    for (i32 next = out->parent; next != -1;) {
        if (std::find(seen.begin(), seen.end(), next) != seen.end()) {
            if (issues)
                issues->push_back("weather " + std::to_string(snoId) + " is its own ancestor");
            break;
        }
        seen.push_back(next);
        const std::optional<Weather> parent = game.weather(next, issues);
        if (!parent)
            break;
        out->inherit(*parent);
        next = parent->parent;
    }
    return out;
}

} // namespace whiteout::sno::d4
