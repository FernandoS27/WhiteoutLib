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

static ItemTier readTier(const Obj& t) {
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
    return tier;
}

// A fixed array of images by class, each with a default and a female one.
static std::array<GenderIcon, 8> iconsOf(const Obj& o, const char* field) {
    std::array<GenderIcon, 8> out{};
    std::span<const SnoValue> const list = o.list(field);
    for (size_t i = 0; i < list.size() && i < out.size(); ++i) {
        Obj image(&list[i], "InventoryImages", o.issues());
        out[i] = {image.u("hDefaultImage"), image.u("hFemaleImage")};
    }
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
    for (const SnoValue& v : root.list("arItemTiers"))
        out.tiers.push_back(readTier(Obj(&v, "ItemTier", issues)));
    for (const SnoValue& v : root.obj("tIconicLooks", "IconicLookDataArray").list("arCompleteLooks")) {
        Obj whole(&v, "CompleteIconicLook", issues);
        Obj l = whole.obj("tIconicLook", "IconicLookData");
        IconicLook look;
        look.tier = readTier(whole.obj("tItemTier", "ItemTier"));
        look.female = l.b("nIsFemale");
        look.face = l.sno("snoFace");
        look.hairStyle = l.sno("snoHairStyle");
        look.facialHair = l.sno("snoFacialHair");
        look.jewelry = l.sno("snoJewelry");
        look.makeup = l.sno("snoMakeup");
        look.markingShape = l.sno("snoMarkingShape");
        look.markingColor = l.sno("snoMarkingColor");
        look.hairColor = l.sno("snoHairColor");
        look.eyeColor = l.sno("snoEyeColor");
        look.skin = static_cast<i32>(l.i("nSkinColorChoice"));
        out.iconicLooks.push_back(look);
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
    out.transmog = root.b("bIsTransmog");
    out.icons = iconsOf(root, "tInvImages");
    out.icon = root.u("unk_75d565b");
    return out;
}

std::optional<StoreProduct> readStoreProduct(const Game&, std::shared_ptr<const SnoFile> file,
                                             std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "StoreProductDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    StoreProduct out;
    out.snoId = file->snoId;
    out.item = root.sno("snoItemTransmog");
    out.markingShape = root.sno("snoMarkingShape");
    out.jewelry = root.sno("snoJewelry");
    out.hairStyle = root.sno("snoHairStyle");
    out.facialHair = root.sno("snoFacialHair");
    out.origin = static_cast<i32>(root.i("ePointOfOrigin"));
    out.season = root.sno("snoAssociatedSeason");
    out.catalog = root.sno("snoAssociatedCatalog");
    out.expansion = root.sno("snoAssociatedExpansion");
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
        out.icons.fill({root.u("hIconImage"), 0});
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
    if (type == "FacialHairDefinition" || type == "HairStyleDefinition")
        out.icons = iconsOf(root, "tIcons");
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

// A fixed array of three DT_RGBACOLORs, as RGBA bytes.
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

std::optional<HairColor> readHairColor(const Game&, std::shared_ptr<const SnoFile> file,
                                       std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "HairColorDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    HairColor out;
    out.snoId = file->snoId;
    out.order = static_cast<i32>(root.i("nSortOrder"));
    out.usableByClass = usable(root);
    out.colors = colors3(root, "rgbaColors");
    out.colors2 = colors3(root, "rgbaColors2");
    out.influence = root.f("flHairColorInfluence");
    return out;
}

std::optional<EyeColor> readEyeColor(const Game&, std::shared_ptr<const SnoFile> file,
                                     std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "EyeColorDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    EyeColor out;
    out.snoId = file->snoId;
    out.order = static_cast<i32>(root.i("nSortOrder"));
    out.usableByClass = usable(root);
    out.display = views::rgbaOf(root.get("rgbaUIDisplayColor"));
    out.emissiveMask = root.sno("snoEmissiveMask");
    EyeLook& o = out.look;
    o.irisInner = views::rgbaOf(root.get("rgbaIrisInner"));
    o.irisOuter = views::rgbaOf(root.get("rgbaIrisOuter"));
    o.irisBrightness = root.f("flIrisBrightness");
    o.irisRotation = root.f("flIrisRotation");
    o.irisRoughness = root.f("flIrisRoughness");
    o.irisShadowIntensity = root.f("flIrisShadowIntensity");
    o.irisEmissiveStrength = root.f("flIrisEmissiveStrength");
    o.limbusBlur = root.f("flLimbusBlur");
    o.limbusBrightness = root.f("flLimbusBrightness");
    o.limbusThickness = root.f("flLimbusThickness");
    o.pupilSize = root.f("flPupilSize");
    o.scleraRednessAmount = root.f("flScleraRednessAmount");
    o.scleraRednessRotation = root.f("flScleraRednessRotation");
    o.scleraBrightness = root.f("flScleraBrightness");
    o.scleraRoughness = root.f("flScleraRoughness");
    o.scleraEmissiveStrength = root.f("flScleraEmissiveStrength");
    return out;
}

std::optional<MarkingColor> readMarkingColor(const Game&, std::shared_ptr<const SnoFile> file,
                                             std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "MarkingColorDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    MarkingColor out;
    out.snoId = file->snoId;
    out.order = static_cast<i32>(root.i("nSortOrder"));
    out.look.tattoo = root.b("fIsTattoo");
    if (const SnoValue* p = root.get("arPaintColorSamples"); p && p->isArray() && p->asArray().isColorF()) {
        const auto& c = p->asArray().asColorFData();
        for (size_t i = 0; i < c.size() && i < out.look.paint.size(); ++i)
            out.look.paint[i] = {c[i].r, c[i].g, c[i].b, c[i].a};
    }
    out.look.roughness = root.f("flPaintRoughness");
    out.look.metalness = root.f("flPaintMetalness");
    return out;
}

std::optional<MarkingShape> readMarkingShape(const Game&, std::shared_ptr<const SnoFile> file,
                                             std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "MarkingShapeDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    MarkingShape out;
    out.snoId = file->snoId;
    out.classRestriction = static_cast<i32>(root.i("eClassRestriction", -1));
    out.maskFace = root.sno("snoMaskFace");
    out.maskBody = root.sno("snoMaskBody");
    out.defaultColor = root.sno("snoDefaultColor");
    out.emissiveStrength = root.f("flEmissiveStrength");
    out.unk8da03ab = static_cast<i32>(root.i("unk_8da03ab"));
    out.unk2ad0099 = static_cast<i32>(root.i("unk_2ad0099"));
    out.icon = root.u("hIconImage");
    return out;
}

std::optional<Makeup> readMakeup(const Game&, std::shared_ptr<const SnoFile> file,
                                 std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "MakeupDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Makeup out;
    out.snoId = file->snoId;
    out.usableByClass = usable(root);
    out.texture = root.sno("snoMakeup");
    out.intensity = root.f("flIntensity");
    out.roughness = root.f("flRoughness");
    out.metalness = root.f("flMetalness");
    out.icon = root.u("hIconImage");
    return out;
}

std::optional<CustomizationChoices> readCustomizationChoices(const Game& game, std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    const TocEntry* entry = game.find(SnoGroup::Global, "customization");
    std::shared_ptr<const SnoFile> file = entry ? game.parse(entry->snoId, issueList) : nullptr;
    Obj root = views::rootOf(file.get(), "GlobalDefinition", issues);
    if (!root.valid())
        return std::nullopt;
    // The content is polymorphic: dwType names each element's type.
    for (const SnoValue& c : root.list("ptContent")) {
        if (Obj(&c, "GlobalBase", issues).u("dwType") != hashTypeName("GlobalCustomizationData"))
            continue;
        Obj data(&c, "GlobalCustomizationData", issues);
        CustomizationChoices out;
        out.dyes = data.ints("arInitialDyes");
        out.faces = data.ints("arFaceChoices");
        out.hairStyles = data.ints("arHairStyleChoices");
        out.facialHairs = data.ints("arFacialHairChoices");
        out.hairColors = data.ints("arHairColorChoices");
        out.markingShapes = data.ints("arMarkingShapeChoices");
        out.markingColors = data.ints("arMarkingColorChoices");
        out.jewelry = data.ints("arJewelryChoices");
        out.eyeColors = data.ints("arEyeColorChoices");
        out.makeups = data.ints("arMakeupChoices");
        out.fallbackFace = data.sno("snoFallbackFace");
        out.fallbackHairStyle = data.sno("snoFallbackHairStyle");
        out.fallbackHairColor = data.sno("snoFallbackHairColor");
        out.fallbackEyeColor = data.sno("snoFallbackEyeColor");
        out.fallbackMarkingColor = data.sno("snoFallbackMarkingColor");
        return out;
    }
    issues.add("the customization file has no GlobalCustomizationData");
    return std::nullopt;
}

std::optional<CustomizationFallbacks> readCustomizationFallbacks(const Game& game,
                                                                 std::vector<std::string>* issueList) {
    const auto choices = readCustomizationChoices(game, issueList);
    if (!choices)
        return std::nullopt;
    const auto hair = game.hairColor(choices->fallbackHairColor, issueList);
    const auto eye = game.eyeColor(choices->fallbackEyeColor, issueList);
    const auto marking = game.markingColor(choices->fallbackMarkingColor, issueList);
    if (!hair || !eye || !marking)
        return std::nullopt;

    CustomizationFallbacks out;
    out.hairColors = hair->colors;
    out.hairColors2 = hair->colors2;
    out.hairInfluence = hair->influence;
    out.eye = eye->look;
    out.marking = marking->look;
    return out;
}

} // namespace whiteout::sno::d4
