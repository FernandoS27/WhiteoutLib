// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// d4::Game over the install: the CoreTOC, the layout file, lookups, reads,
// the parse cache and the vector field view. The counts are pinned for
// test::d4::kPinnedBuild.

#include <catch2/catch_test_macros.hpp>

#include <whiteout/sno/d4/game.h>
#include <whiteout/sno/d4/particle.h>
#include <whiteout/sno/d4/weather.h>

#include "d4_install.h"

#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::sno;

namespace {

/// The pinned install's Game, or nothing (with a warning) when there is no
/// install or it is another build.
std::optional<test::d4::Install>& install() {
    static std::optional<test::d4::Install> i = test::d4::openInstall();
    return i;
}

const d4::Game* game() {
    static std::optional<d4::Game> g = [] {
        std::optional<d4::Game> out;
        if (install() && install()->pinned()) {
            out = test::d4::openGame(*install());
        }
        return out;
    }();
    return g ? &*g : nullptr;
}

bool skip() {
    if (!install()) {
        WARN("no Diablo IV install (set WHITEOUT_CASC_D4): MADE NO CLAIMS");
        return true;
    }
    if (!install()->pinned()) {
        WARN("Diablo IV build " << install()->build << " is not " << test::d4::kPinnedBuild
                                << ": MADE NO CLAIMS");
        return true;
    }
    return false;
}

} // namespace

TEST_CASE("d4 Game builds CASC paths from the group", "[sno][d4]") {
    CHECK(d4::Game::path(SnoGroup::Actor, "fallen_shaman") == "base:meta\\Actor\\fallen_shaman.acr");
    CHECK(d4::Game::path(SnoGroup::Texture, "x", "paylow") == "base:paylow\\Texture\\x.tex");
    CHECK_FALSE(d4::Game::path(SnoGroup::None, "x").has_value());
}

TEST_CASE("d4 Game refuses a storage with no CoreTOC", "[sno][d4]") {
    std::vector<std::string> issues;
    auto g = d4::Game::open([](const std::string&) { return std::optional<std::vector<u8>>{}; }, &issues);
    CHECK_FALSE(g.has_value());
    REQUIRE(issues.size() == 1);
    CHECK(issues[0] == "base:coretoc.dat is missing");
}

TEST_CASE("d4 Game opens the install", "[sno][d4][install]") {
    if (skip()) {
        return;
    }
    std::vector<std::string> issues;
    auto g = test::d4::openGame(*install(), &issues);
    REQUIRE(g.has_value());
    CHECK(issues.empty());
    CHECK(g->toc().size() == 886443);
    CHECK(g->toc().entriesForGroup(SnoGroup::Appearance).size() == 69177);

    const SnoLayoutReport& r = g->layoutReport();
    INFO("layout v" << r.version << ": " << r.types << " types, " << r.unknownTypes << " unknown, "
                    << r.movedFields << " moved, " << r.droppedFields << " dropped, " << r.unnamedFields
                    << " unnamed, " << r.changedTypes.size() << " changed");
    // Measured on the pinned build: the registry is one patch behind the layout
    // file in 3 types, and names none of the 1,669 fields it cannot read.
    CHECK(r.version == 2);
    CHECK(r.types == 3093);
    CHECK(r.unknownTypes == 56);
    CHECK(r.movedFields == 1);
    CHECK(r.droppedFields == 0);
    CHECK(r.unnamedFields == 1669);
    CHECK(r.changedTypes.size() == 3);
}

TEST_CASE("d4 Game finds and reads the Fallen Shaman", "[sno][d4][install]") {
    if (skip()) {
        return;
    }
    REQUIRE(game());
    const TocEntry* e = game()->find(SnoGroup::Actor, "fallen_shaman");
    REQUIRE(e);
    CHECK(game()->find(SnoGroup::Actor, "Fallen_Shaman") == e);
    CHECK(game()->find(e->snoId) == e);

    auto bytes = game()->read(*e);
    REQUIRE(bytes.has_value());
    CHECK(bytes->meta.size() > 16);

    std::vector<std::string> issues;
    auto actor = game()->parse(e->snoId, &issues);
    REQUIRE(actor);
    CHECK(issues.empty());
    CHECK(actor->typeName == "ActorDefinition");
    CHECK(actor->snoId == e->snoId);

    // The actor names its appearance, whose geometry is in the payload.
    const SnoValue* app = actor->root.field("snoAppearance");
    REQUIRE(app);
    REQUIRE(app->isRef());
    const TocEntry* appEntry = game()->find(app->asRef().snoId);
    REQUIRE(appEntry);
    CHECK(appEntry->group == SnoGroup::Appearance);
    auto appBytes = game()->read(*appEntry);
    REQUIRE(appBytes.has_value());
    CHECK_FALSE(appBytes->payload.empty());
}

TEST_CASE("d4 Game shares one parsed file per id", "[sno][d4][install]") {
    if (skip()) {
        return;
    }
    REQUIRE(game());
    const TocEntry* e = game()->find(SnoGroup::Actor, "fallen_shaman");
    REQUIRE(e);
    auto a = game()->parse(e->snoId);
    auto b = game()->parse(e->snoId);
    REQUIRE(a);
    CHECK(a.get() == b.get());

    std::vector<std::string> issues;
    CHECK_FALSE(game()->parse(-12345, &issues));
    REQUIRE(issues.size() == 1);
    CHECK(issues[0] == "SNO -12345 is not in the CoreTOC");
}

TEST_CASE("d4 Game reads a vector field", "[sno][d4][install]") {
    if (skip()) {
        return;
    }
    REQUIRE(game());
    const TocEntry* e = game()->find(SnoGroup::VectorField, "genericVectorField_5_5_5");
    REQUIRE(e);
    std::vector<std::string> issues;
    auto field = game()->vectorField(e->snoId, &issues);
    REQUIRE(field);
    CHECK(issues.empty());
    CHECK(field->dimX == 5);
    CHECK(field->dimY == 5);
    CHECK(field->dimZ == 5);
    CHECK(field->samples.size() == 125);
}

TEST_CASE("d4 Game reads a weather and puts its parents' fields under it", "[sno][d4][install]") {
    if (skip()) {
        return;
    }
    REQUIRE(game());
    const auto id = [](std::string_view name) {
        const TocEntry* e = game()->find(SnoGroup::Weather, name);
        REQUIRE(e);
        return e->snoId;
    };
    std::vector<std::string> issues;
    auto w = game()->weather(id("weather_default"), &issues);
    REQUIRE(w);
    CHECK(issues.empty());
    CHECK(w->parent == -1);
    CHECK(w->sunEnabled == true);
    CHECK(w->sun.azimuth == 355.f);
    CHECK(w->hero[0].altitude == 47.f);
    CHECK_FALSE(w->hero[1].azimuth.has_value());
    // The two paths the display reads: 2^EV / 8, and the tone map's white.
    REQUIRE(w->paths.get("pathManualExposureEV"));
    CHECK(w->paths.get("pathManualExposureEV")->nodes.front().min.x == 1.f);
    REQUIRE(w->paths.get("pathTonemapWhiteLevel"));
    CHECK(w->paths.get("pathTonemapWhiteLevel")->nodes.front().min.x == 20.f);

    auto preview = game()->weather(id("weather_preview"), &issues);
    REQUIRE(preview);
    REQUIRE(preview->skylightTexture);
    CHECK(game()->find(*preview->skylightTexture)->name == "uffizi_f32_pbr");

    // A child keeps what it sets and takes the rest.
    const i32 child = id("IGC_NBT_Weather_HarbingerArena_2110");
    auto own = game()->weather(child, &issues);
    REQUIRE(own);
    REQUIRE(own->parent != -1);
    auto parent = game()->weather(own->parent, &issues);
    auto whole = d4::resolveWeather(*game(), child, &issues);
    REQUIRE((parent && whole));
    CHECK(issues.empty());
    CHECK(whole->paths.paths.size() > own->paths.paths.size());
    for (const auto& [name, path] : own->paths.paths) {
        CHECK(whole->paths.get(name)->nodes.size() == path.nodes.size());
    }
    for (const auto& [name, path] : parent->paths.paths) {
        CHECK(whole->paths.get(name) != nullptr);
    }
}
