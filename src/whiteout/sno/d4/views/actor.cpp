// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include <whiteout/sno/d4/actor.h>

namespace whiteout::sno::d4 {

using views::Obj;

static void readOffsets(const Obj& o, const char* field, std::vector<HardpointOffset>& list) {
    for (const SnoValue& v : o.list(field)) {
        Obj h(&v, "HardpointOffset", o.issues());
        list.push_back({h.link("tHardpointLink"), h.vec3("vecOffset"), h.quat("qRotationOffset")});
    }
}

HardpointOffsets views::readHardpointOffsets(const Obj& o) {
    HardpointOffsets out;
    if (o.valid()) {
        // Only an item actor's (HardpointOffsets) has the flag.
        if (o.opt("fHardpointOffsetsHinting"))
            out.hinting = o.b("fHardpointOffsetsHinting");
        readOffsets(o, "arMaleOffsets", out.male);
        readOffsets(o, "arFemaleOffsets", out.female);
    }
    return out;
}

static HairState readHairState(const Obj& h, const char* suffix) {
    HairState out;
    if (!h.valid())
        return out;
    auto at = [&](const char* name) { return static_cast<i32>(h.i((std::string(name) + suffix).c_str())); };
    out.hair = at("eHairState");
    out.beard = at("eBeardState");
    // The gender override spells it "Jewlery".
    out.jewelry = at(*suffix ? "eJewleryState" : "eJewelryState");
    out.persona = at("ePersonaState");
    out.eye = at("eEyeState");
    out.mouth = at("eMouthState");
    return out;
}

static ActorItemData readItemData(const Obj& d) {
    ActorItemData out;
    out.hairDefault = readHairState(d.obj("tHairStateDefault", "HairAndBeardState"), "");
    out.useClassHair = d.b("fUseClassHairStateOverrides");
    out.useClassGenderHair = d.b("fUseClassHairStateGenderOverrides");
    std::span<const SnoValue> const classHair = d.list("tClassHairStateOverrides");
    for (size_t i = 0; i < classHair.size() && i < out.classHair.size(); ++i)
        out.classHair[i] = readHairState(Obj(&classHair[i], "HairAndBeardState", d.issues()), "");
    std::span<const SnoValue> const genderHair = d.list("tClassHairStateGenderOverrides");
    for (size_t i = 0; i < genderHair.size() && i < out.classGenderHair.size(); ++i)
        out.classGenderHair[i] =
            readHairState(Obj(&genderHair[i], "HairStateGenderOverrides", d.issues()), "GenderOverride");
    std::span<const SnoValue> const offsets = d.list("tHardpointOffsets");
    for (size_t i = 0; i < offsets.size() && i < out.hardpointOffsets.size(); ++i)
        out.hardpointOffsets[i] = views::readHardpointOffsets(Obj(&offsets[i], "HardpointOffsets", d.issues()));
    Obj inv = d.obj("tVisualInvData", "ActorVisualInventoryData");
    out.visualOverride = inv.b("fEnableOverride");
    std::vector<i32> const drawn = inv.ints("snoActor");
    std::vector<i32> const sheathed = inv.ints("snoActor2");
    out.drawn.fill(-1);
    out.sheathed.fill(-1);
    std::copy_n(drawn.begin(), std::min(drawn.size(), out.drawn.size()), out.drawn.begin());
    std::copy_n(sheathed.begin(), std::min(sheathed.size(), out.sheathed.size()), out.sheathed.begin());
    out.icon = d.u("hDefaultImage");
    out.attachHardpoint = d.link("tAttachmentHardpointLink");
    std::span<const SnoValue> const mounts = d.list("tHardpointOffsetsForMounts");
    for (size_t i = 0; i < mounts.size() && i < out.mountOffsets.size(); ++i)
        readOffsets(Obj(&mounts[i], "MountHardpointOffsets", d.issues()), "arMountOffsetsPerType", out.mountOffsets[i]);
    return out;
}

std::optional<Actor> readActor(const Game&, std::shared_ptr<const SnoFile> file, std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "ActorDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Actor out;
    out.snoId = file->snoId;
    out.type = static_cast<i32>(root.i("eType"));
    out.flags = root.u("dwFlags");
    out.flagsEx = root.u("dwFlagsEx");
    out.appearance = root.sno("snoAppearance");
    out.customizationAppearances = root.ints("arCustomizationAppearances");
    out.appearanceSets = root.ints("arAppearanceSets");
    out.animSets = root.ints("arAnimSets");
    out.storeAnimSets = root.ints("arStoreAnimSets");
    out.animTree = root.sno("snoAnimTree");
    for (const SnoValue& v : root.list("arActorAppearanceAddOnEntries")) {
        Obj a(&v, "ActorAppearanceAddOnEntry", issues);
        out.addOns.push_back({a.gbid("gbidAddOnType"), a.sno("snoAppearance"), a.u("dwShaderMapOverride", 0xFFFFFFFFu)});
    }
    out.visualRemap = root.sno("snoVisualRemap");
    for (const SnoValue& v : root.list("arUniqueSubObjectNameInfoPerAppearance")) {
        Obj a(&v, "AppearanceUniqueSubObjectNameInfo", issues);
        std::vector<NameInfo> infos;
        for (const SnoValue& n : a.list("arUniqueSubObjectNameInfos"))
            infos.push_back(views::readNameInfo(Obj(&n, "SubObjectNameInfo", issues)));
        out.nameInfosPerAppearance.emplace_back(a.sno("snoAppearance"), std::move(infos));
    }
    out.variantType = static_cast<i32>(root.i("eVariantType"));
    out.defaultLook = root.obj("tDefaultLook", "LookLink").u("dwLookHash");
    out.defaultShaderMapOverride = root.u("dwDefaultShaderMapOverride", 0xFFFFFFFFu);
    out.gizmoType = static_cast<i32>(root.i("eActorGizmoType", -1));
    out.scale = root.range("tScaleRange");
    out.scaleLimit = root.range("tScaleLimit");
    out.bounds = root.aabb("aabbBounds");
    out.appearanceBounds = root.aabb("aabbAppearanceBoundingBox");
    out.sphere = root.sphere("wsBounds");
    for (const SnoValue& v : root.list("ptMsgTriggeredEvents"))
        out.events.push_back(views::readMsgEvent(Obj(&v, "MsgTriggeredEvent", issues)));
    if (std::span<const SnoValue> p = root.list("ptPlayerData"); !p.empty()) {
        Obj player(&p[0], "ActorPlayerData", issues);
        out.gender = static_cast<i32>(player.i("eGender"));
        out.playerClass = static_cast<i32>(player.i("ePlayerClass"));
        out.irisSize = player.f("flIrisSize");
        for (const SnoValue& v : player.list("arSkinColorChoices")) {
            Obj s(&v, "PersonaSkinColor", issues);
            SkinColor skin;
            skin.base = static_cast<i32>(s.i("eBase"));
            skin.hue = s.f("flHue");
            skin.saturation = s.f("flSaturation");
            skin.value = s.f("flValue");
            skin.darken = s.f("flDarken");
            skin.display = views::rgbaOf(s.get("rgbaUIDisplayColor"));
            skin.label = views::textOf(s.get("szLabel"));
            out.skinColors.push_back(std::move(skin));
        }
    }
    if (std::span<const SnoValue> d = root.list("ptItemData"); !d.empty())
        out.item = readItemData(Obj(&d[0], "ActorItemData", issues));
    if (std::span<const SnoValue> d = root.list("ptNPCData"); !d.empty()) {
        Obj npc(&d[0], "ActorNPCData", issues);
        ActorNpcData data;
        data.componentSet = npc.sno("snoNPCComponentSet");
        data.sheathPreference = static_cast<i32>(npc.i("eSheathPreference"));
        for (const SnoValue& v : npc.list("tGeneratedLooks")) {
            Obj g(&v, "NPCComponentGroup", issues);
            NpcLook look;
            look.name = g.u("sName");
            std::vector<i32> const components = g.ints("arComponents");
            for (size_t i = 0; i < components.size() && i < look.components.size(); ++i)
                look.components[i] = static_cast<u32>(components[i]);
            Obj colors = g.obj("tColorSet", "NPCColorSet");
            std::vector<i32> const dyes = colors.ints("arEquipmentDyes");
            std::copy_n(dyes.begin(), std::min(dyes.size(), look.dyes.size()), look.dyes.begin());
            look.hairColor = static_cast<i32>(colors.i("nHairColor"));
            look.skinColor = static_cast<i32>(colors.i("nSkinColor"));
            data.looks.push_back(look);
        }
        for (const SnoValue& v : npc.list("ptLoadOuts")) {
            Obj l(&v, "NPCItems", issues);
            data.loadOuts.push_back({l.sno("snoMainHand"), l.sno("snoOffHand")});
        }
        out.npc = std::move(data);
    }
    if (std::span<const SnoValue> d = root.list("ptPhysData"); !d.empty()) {
        Obj p(&d[0], "ActorPhysicsData", issues);
        ActorPhysicsData& phys = out.physics.emplace();
        phys.physics = p.sno("snoPhysics");
        phys.partialRagdollPhysics = p.sno("snoPartialRagdollPhysics");
        phys.material = static_cast<i32>(p.i("eMaterial"));
        phys.explosionFactor = p.f("flExplosionFactor");
        phys.windFactor = p.f("flWindFactor");
        phys.partialRagdollResponsiveness = p.f("flPartialRagdollResponsiveness");
        phys.explosionChannel = p.u("dwExplosionChannel");
    }
    if (std::span<const SnoValue> d = root.list("ptMountData"); !d.empty())
        out.mountType = static_cast<i32>(Obj(&d[0], "ActorMountData", issues).i("eMountType"));
    out.topology = static_cast<i32>(root.i("eTopology"));
    if (std::span<const SnoValue> d = root.list("ptMonsterData"); !d.empty()) {
        Obj monster(&d[0], "ActorMonsterData", issues);
        out.monsterWeapons = {monster.sno("snoMainHand"), monster.sno("snoOffHand")};
    }
    return out;
}

std::optional<AnimSet> readAnimSet(const Game& game, std::shared_ptr<const SnoFile> file,
                                   std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "AnimSetDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    AnimSet out;
    out.snoId = file->snoId;
    out.type = static_cast<i32>(root.i("eAnimsetType"));
    out.mountType = static_cast<i32>(root.i("eActorMountType"));
    out.weaponClasses = root.ints("ptWeaponClasses");
    for (const SnoValue& v : root.list("ptPowerEntryList")) {
        Obj e(&v, "AnimSetPowerEntry", issues);
        AnimSetEntry entry;
        entry.power = e.sno("snoPower");
        entry.powerName = views::nameOf(game, entry.power);
        entry.anim = e.sno("snoAnim");
        entry.femaleAnim = e.sno("snoFemaleOverrideAnim");
        out.entries.push_back(std::move(entry));
    }
    for (const SnoValue& v : root.list("ptPowersOverrideList")) {
        Obj o(&v, "AnimSetOverrideEntry", issues);
        i32 const from = o.sno("snoPowerFrom");
        for (const SnoValue& b : o.list("ptBlendOverrideEntries")) {
            Obj e(&b, "AnimSetBlendOverride", issues);
            out.blendOverrides.push_back({from, e.sno("snoPowerTo"), e.f("flBlendTimeOverride")});
        }
    }
    return out;
}

} // namespace whiteout::sno::d4
