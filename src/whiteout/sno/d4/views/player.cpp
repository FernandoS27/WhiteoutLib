// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include <whiteout/sno/d4/game.h>
#include <whiteout/sno/d4/player.h>

namespace whiteout::sno::d4 {

using views::Obj;

static std::array<bool, 8> usable(const Obj& o) {
    std::array<bool, 8> out{};
    std::vector<i32> const v = o.ints("fUsableByClass");
    for (size_t i = 0; i < v.size() && i < out.size(); ++i)
        out[i] = v[i] != 0;
    return out;
}

std::optional<PlayerClass> readPlayerClass(const Game&, std::shared_ptr<const SnoFile> file,
                                           std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "PlayerClassDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    PlayerClass out;
    out.snoId = file->snoId;
    out.actorMale = root.sno("snoActorMale");
    out.actorFemale = root.sno("snoActorFemale");
    for (const SnoValue& v : root.list("arItemTiers")) {
        Obj t(&v, "ItemTier", issues);
        ItemTier tier;
        tier.head = t.sno("snoHead");
        tier.torso = t.sno("snoTorso");
        tier.feet = t.sno("snoFeet");
        tier.hands = t.sno("snoHands");
        tier.legs = t.sno("snoLegs");
        tier.mainHand = t.sno("snoMainHand");
        tier.offHand = t.sno("snoOffHand");
        tier.twoHandBlunt = t.sno("snoTwoHandBlunt");
        tier.twoHandSlash = t.sno("snoTwoHandSlash");
        tier.twoHandRanged = t.sno("snoTwoHandRanged");
        tier.oneHandMain = t.sno("snoOneHandMain");
        tier.oneHandOff = t.sno("snoOneHandOff");
        tier.dye = t.sno("snoDye");
        tier.name = t.u("szName");
        out.tiers.push_back(tier);
    }
    return out;
}

std::optional<Item> readItem(const Game&, std::shared_ptr<const SnoFile> file, std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "ItemDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Item out;
    out.snoId = file->snoId;
    out.actor = root.sno("snoActor");
    out.itemType = root.sno("snoItemType");
    out.magicType = static_cast<i32>(root.i("eMagicType"));
    out.flags = root.u("dwFlags");
    out.initialDyes = root.ints("ptInitialDyes");
    out.componentStyleType = static_cast<i32>(root.i("eComponentStyleType"));
    out.componentStyle = root.u("dwComponentStyle");
    out.baseItem = root.sno("snoBaseItem");
    out.usableByClass = usable(root);
    return out;
}

std::optional<ItemType> readItemType(const Game&, std::shared_ptr<const SnoFile> file,
                                     std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "ItemTypeDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    ItemType out;
    out.snoId = file->snoId;
    out.flags = root.u("dwFlags");
    out.packSlot = static_cast<i32>(root.i("ePackSlot"));
    out.bodySlots = root.ints("arBodySlots");
    out.labels = root.ints("arItemLabels");
    out.weaponClass = static_cast<i32>(root.i("eWeaponClass"));
    out.usableByClass = usable(root);
    std::span<const SnoValue> const offsets = root.list("tHardpointOffsets");
    for (size_t i = 0; i < offsets.size() && i < out.hardpointOffsets.size(); ++i)
        out.hardpointOffsets[i] = views::readHardpointOffsets(Obj(&offsets[i], "ItemTypeHardpointOffsets", issues));
    return out;
}

std::optional<AppearanceSet> readAppearanceSet(const Game&, std::shared_ptr<const SnoFile> file,
                                               std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "AppearanceSetDefinition", issues);
    if (!root.valid())
        return std::nullopt;
    return AppearanceSet{file->snoId, root.ints("arAppearances")};
}

std::optional<Dye> readDye(const Game&, std::shared_ptr<const SnoFile> file, std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "DyeDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Dye out;
    out.snoId = file->snoId;
    out.hidden = root.b("fHiddenFromUI");
    if (const SnoValue* c = root.get("arColorSamples"); c && c->isArray() && c->asArray().isColorF()) {
        const auto& colors = c->asArray().asColorFData();
        for (size_t i = 0; i < colors.size() && i < out.colors.size(); ++i)
            out.colors[i] = {colors[i].r, colors[i].g, colors[i].b, colors[i].a};
    } else {
        issues.add("DyeDefinition.arColorSamples is not a colour array");
    }
    std::vector<f32> const rough = root.floats("flRoughness");
    std::copy_n(rough.begin(), std::min(rough.size(), out.roughness.size()), out.roughness.begin());
    if (const SnoValue* s = root.get("rgbaWardrobeColorSwatch"); s && s->isArray() && s->asArray().isColor()) {
        const auto& swatch = s->asArray().asColorData();
        for (size_t i = 0; i < swatch.size() && i < out.swatch.size(); ++i)
            out.swatch[i] = {swatch[i].r, swatch[i].g, swatch[i].b, swatch[i].a};
    }
    return out;
}

std::optional<Customization> readCustomization(const Game&, std::shared_ptr<const SnoFile> file,
                                               std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    if (!file)
        return std::nullopt;
    const std::string& type = file->typeName;
    if (type != "FaceDefinition" && type != "HairStyleDefinition" && type != "FacialHairDefinition" &&
        type != "JewelryDefinition") {
        issues.add("SNO " + std::to_string(file->snoId) + " is a " + type + ", not a customisation entry");
        return std::nullopt;
    }
    Obj root(&file->root, type.c_str(), issues);
    Customization out;
    out.snoId = file->snoId;
    if (type == "JewelryDefinition") {
        out.classRestriction = static_cast<i32>(root.i("eClassRestriction", -1));
        out.usableByClass.fill(true);
        out.hideable = root.i("unk_59b49ef") != 0;
    } else {
        out.usableByClass = usable(root);
    }
    if (type == "FacialHairDefinition") {
        out.shellMaterialMale = root.sno("snoShellMaterialM");
        out.shellMaterialFemale = root.sno("snoShellMaterialF");
        out.style = root.u("unk_2ab2122");
    } else {
        out.style = root.u("dwSubObjectStyle");
    }
    return out;
}

std::optional<NpcComponentSet> readNpcComponentSet(const Game&, std::shared_ptr<const SnoFile> file,
                                                   std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "NPCComponentSetDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    NpcComponentSet out;
    out.snoId = file->snoId;
    out.appearances = root.ints("arAppearances");
    out.skinColors = root.ints("arSkinColors");
    out.hairColors = root.ints("arHairColors");
    out.equipmentDyes = root.ints("arEquipmentDyes");
    // Fixed arrays of four lists, one per component type.
    std::span<const SnoValue> const ids = root.list("arNPCComponentIdsPerType");
    std::span<const SnoValue> const styles = root.list("arNPCComponentStylesPerType");
    for (size_t i = 0; i < 4; ++i) {
        if (i < ids.size()) {
            std::vector<i32> const v = views::intsOf(&ids[i]);
            out.componentIdsPerType[i].assign(v.begin(), v.end());
        }
        if (i < styles.size())
            out.componentStylesPerType[i] = views::intsOf(&styles[i]);
    }
    return out;
}

// A DT_RGBACOLOR field or a fixed array of them, as RGBA bytes.
static std::array<u8, 4> color(const Obj& o, const char* field) {
    const SnoValue* v = o.get(field);
    if (!v || !v->isColor())
        return {};
    const SnoColor& c = v->asColor();
    return {c.r, c.g, c.b, c.a};
}

static std::array<std::array<u8, 4>, 3> colors3(const Obj& o, const char* field) {
    std::array<std::array<u8, 4>, 3> out{};
    const SnoValue* v = o.get(field);
    if (!v || !v->isArray() || !v->asArray().isColor())
        return out;
    const auto& c = v->asArray().asColorData();
    for (size_t i = 0; i < c.size() && i < out.size(); ++i)
        out[i] = {c[i].r, c[i].g, c[i].b, c[i].a};
    return out;
}

std::optional<CustomizationFallbacks> readCustomizationFallbacks(const Game& game,
                                                                 std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    const TocEntry* entry = game.find(SnoGroup::Global, "customization");
    std::shared_ptr<const SnoFile> file = entry ? game.parse(entry->snoId, issueList) : nullptr;
    Obj root = views::rootOf(file.get(), "GlobalDefinition", issues);
    if (!root.valid())
        return std::nullopt;
    // The content is polymorphic: dwType names each element's type.
    i32 hair = -1, eye = -1, marking = -1;
    for (const SnoValue& c : root.list("ptContent")) {
        if (Obj(&c, "GlobalBase", issues).u("dwType") != hashTypeName("GlobalCustomizationData"))
            continue;
        Obj data(&c, "GlobalCustomizationData", issues);
        hair = data.sno("snoFallbackHairColor");
        eye = data.sno("snoFallbackEyeColor");
        marking = data.sno("snoFallbackMarkingColor");
    }
    // Held while their trees are read.
    std::vector<std::shared_ptr<const SnoFile>> files;
    const auto open = [&](i32 id, const char* type) {
        std::shared_ptr<const SnoFile> f = id >= 0 ? game.parse(id, issueList) : nullptr;
        if (f)
            files.push_back(f);
        return views::rootOf(f.get(), type, issues);
    };
    Obj h = open(hair, "HairColorDefinition"), e = open(eye, "EyeColorDefinition"),
        m = open(marking, "MarkingColorDefinition");
    if (!h.valid() || !e.valid() || !m.valid())
        return std::nullopt;

    CustomizationFallbacks out;
    out.hairColors = colors3(h, "rgbaColors");
    out.hairColors2 = colors3(h, "rgbaColors2");
    out.hairInfluence = h.f("flHairColorInfluence");
    CustomizationFallbacks::Eye& o = out.eye;
    o.irisInner = color(e, "rgbaIrisInner");
    o.irisOuter = color(e, "rgbaIrisOuter");
    o.irisBrightness = e.f("flIrisBrightness");
    o.irisRotation = e.f("flIrisRotation");
    o.irisRoughness = e.f("flIrisRoughness");
    o.irisShadowIntensity = e.f("flIrisShadowIntensity");
    o.irisEmissiveStrength = e.f("flIrisEmissiveStrength");
    o.limbusBlur = e.f("flLimbusBlur");
    o.limbusBrightness = e.f("flLimbusBrightness");
    o.limbusThickness = e.f("flLimbusThickness");
    o.pupilSize = e.f("flPupilSize");
    o.scleraRednessAmount = e.f("flScleraRednessAmount");
    o.scleraRednessRotation = e.f("flScleraRednessRotation");
    o.scleraBrightness = e.f("flScleraBrightness");
    o.scleraRoughness = e.f("flScleraRoughness");
    o.scleraEmissiveStrength = e.f("flScleraEmissiveStrength");
    out.marking.tattoo = m.b("fIsTattoo");
    if (const SnoValue* p = m.get("arPaintColorSamples"); p && p->isArray() && p->asArray().isColorF()) {
        const auto& c = p->asArray().asColorFData();
        for (size_t i = 0; i < c.size() && i < out.marking.paint.size(); ++i)
            out.marking.paint[i] = {c[i].r, c[i].g, c[i].b, c[i].a};
    }
    out.marking.roughness = m.f("flPaintRoughness");
    out.marking.metalness = m.f("flPaintMetalness");
    return out;
}

} // namespace whiteout::sno::d4
