// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// What dresses a player over the install: the customisation lists, the skins,
// the iconic looks, an item's icons and name, and the frames of the interface's
// atlases. The counts are pinned for test::d4::kPinnedBuild.

#include <catch2/catch_test_macros.hpp>

#include <whiteout/sno/d4/actor.h>
#include <whiteout/sno/d4/game.h>
#include <whiteout/sno/d4/interface.h>
#include <whiteout/sno/d4/player.h>

#include "d4_install.h"

#include <algorithm>
#include <set>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::sno;

namespace {

std::optional<test::d4::Install>& install() {
    static std::optional<test::d4::Install> i = test::d4::openInstall();
    return i;
}

const d4::Game* game() {
    static std::optional<d4::Game> g = [] {
        std::optional<d4::Game> out;
        if (install() && install()->pinned())
            out = test::d4::openGame(*install());
        return out;
    }();
    if (!g)
        WARN("no Diablo IV " << test::d4::kPinnedBuild << ": MADE NO CLAIMS");
    return g ? &*g : nullptr;
}

std::shared_ptr<const SnoFile> parse(SnoGroup group, const char* name) {
    const TocEntry* e = game()->find(group, name);
    return e ? game()->parse(e->snoId) : nullptr;
}

} // namespace

TEST_CASE("d4 plainText leaves the marks out", "[sno][d4]") {
    CHECK(d4::plainText("[ms]Helm") == "Helm");
    CHECK(d4::plainText("{c_gold}Red{/c} Cap ") == "Red Cap");
    CHECK(d4::plainText("Cap [of two words]") == "Cap [of two words]");
    CHECK(d4::plainText("  ").empty());
    CHECK(d4::plainText("|5 Goatee : Split Brows;") == "Goatee");
    CHECK(d4::plainText("|5 Goatee : Split Brows;", 1) == "Split Brows");
    CHECK(d4::plainText("|5 Goatee : Split Brows;", 2) == "Split Brows");
    CHECK(d4::plainText("[ms]The |4Cap:Caps; of {d}", 1) == "The Caps of");
}

TEST_CASE("d4 customization: the creation lists", "[sno][d4][install]") {
    if (!game())
        return;
    std::vector<std::string> issues;
    const auto c = d4::readCustomizationChoices(*game(), &issues);
    REQUIRE(c);
    CHECK(issues.empty());
    CHECK(c->faces.size() == 4);
    CHECK(c->hairStyles.size() == 27);
    CHECK(c->facialHairs.size() == 17);
    CHECK(c->hairColors.size() == 31);
    CHECK(c->eyeColors.size() == 17);
    CHECK(c->makeups.size() == 22);
    CHECK(c->jewelry.size() == 32);
    CHECK(c->markingShapes.size() == 35);
    CHECK(c->markingColors.size() == 14);

    // Each reads as what its list says it is.
    for (const i32 id : c->hairColors)
        CHECK(game()->hairColor(id, &issues));
    for (const i32 id : c->eyeColors)
        CHECK(game()->eyeColor(id, &issues));
    for (const i32 id : c->makeups)
        CHECK(game()->makeup(id, &issues));
    for (const i32 id : c->markingShapes)
        CHECK(game()->markingShape(id, &issues));
    for (const i32 id : c->markingColors)
        CHECK(game()->markingColor(id, &issues));
    CHECK(issues.empty());
}

TEST_CASE("d4 player: skins, iris and iconic looks", "[sno][d4][install]") {
    if (!game())
        return;
    const TocEntry* e = game()->find(SnoGroup::Actor, "barbarianM");
    REQUIRE(e);
    const auto actor = game()->actor(e->snoId);
    REQUIRE(actor);
    REQUIRE(actor->skinColors.size() == 32);
    CHECK(actor->skinColors.back().label == "HairStylePreviewColor");
    CHECK(actor->irisSize == 3.55f);

    size_t classes = 0;
    for (const TocEntry& c : game()->toc().entriesForGroup(SnoGroup::PlayerClass)) {
        const auto pc = game()->playerClass(c.snoId);
        if (!pc || pc->iconicLooks.empty())
            continue;
        ++classes;
        INFO(c.name);
        CHECK(pc->iconicLooks.size() == 8);
        for (const d4::IconicLook& look : pc->iconicLooks) {
            CHECK(game()->find(look.face));
            CHECK(look.skin >= 0);
            CHECK(look.skin < 32);
        }
    }
    CHECK(classes == 8);
}

TEST_CASE("d4 interface: an item's name and its icon's frame", "[sno][d4][install]") {
    if (!game())
        return;
    const TocEntry* e = game()->find(SnoGroup::Item, "Chest_Cosmetic_Rogue_150_stor");
    REQUIRE(e);
    const auto item = game()->item(e->snoId);
    REQUIRE(item);
    // The rogue's class alone wears it, so it has that class's icon.
    const auto worn = std::find(item->usableByClass.begin(), item->usableByClass.end(), true);
    REQUIRE(worn != item->usableByClass.end());
    const u32 icon = item->icons[static_cast<size_t>(worn - item->usableByClass.begin())].male;
    REQUIRE(icon != 0);

    const auto names = parse(SnoGroup::StringList, "Item_Chest_Cosmetic_Rogue_150_stor");
    REQUIRE(names);
    const std::vector<d4::StringEntry> strings = d4::readStringList(*names);
    CHECK(std::any_of(strings.begin(), strings.end(),
                      [](const d4::StringEntry& s) { return s.label == "Name" && !d4::plainText(s.text).empty(); }));

    size_t atlases = 0, frames = 0, bad = 0;
    std::set<u32> handles;
    for (const TocEntry& t : game()->toc().entriesForGroup(SnoGroup::Texture)) {
        if (t.name.rfind("2D", 0) != 0)
            continue;
        // The description alone: parseEntry would read the pixels too.
        const auto bytes = install()->storage.readFile(*d4::Game::path(t.group, t.name));
        const auto file = bytes ? game()->reader().parse(*bytes, t.group) : std::nullopt;
        if (!file)
            continue;
        ++atlases;
        for (const d4::TextureFrame& f : d4::readTextureFrames(*file)) {
            ++frames;
            bad += !(f.u0 >= 0.f && f.v0 >= 0.f && f.u1 <= 1.f && f.v1 <= 1.f && f.u0 < f.u1 && f.v0 < f.v1);
            handles.insert(f.handle);
        }
    }
    CHECK(atlases == 6401);
    CHECK(frames == 32342);
    CHECK(bad == 0);
    CHECK(handles.count(icon) == 1);
}
