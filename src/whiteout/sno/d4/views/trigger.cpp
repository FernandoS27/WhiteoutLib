// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

namespace whiteout::sno::d4 {

using views::Obj;

namespace {

TriggerCleanup readCleanup(const Obj& c) {
    TriggerCleanup out;
    if (!c.valid())
        return out;
    out.onOwnerDeath = static_cast<i32>(c.i("eOnOwnerDeath"));
    out.onAnimationEnd = static_cast<i32>(c.i("eOnAnimationEnd"));
    out.onSequenceEnd = static_cast<i32>(c.i("eOnSequenceEnd"));
    out.onOwnerResurrection = static_cast<i32>(c.i("eOnOwnerResurrection"));
    out.onOwnerDeletion = static_cast<i32>(c.i("eOnOwnerDeletion"));
    out.onOwnerPaused = static_cast<i32>(c.i("eOnOwnerPaused"));
    return out;
}

std::array<HardpointLink, 2> readLinks(const Obj& e, const char* field) {
    std::array<HardpointLink, 2> out{};
    std::span<const SnoValue> const links = e.list(field);
    for (size_t i = 0; i < links.size() && i < out.size(); ++i) {
        Obj info = Obj(&links[i], "HardpointLink", e.issues()).obj("tInfo", "HardpointInfo");
        out[i] = {info.u("dwHash"), info.u("dwHashFlag")};
    }
    return out;
}

RopeAttachPoint readAttach(const Obj& a) {
    return {a.link("tHardpointLink"), a.u("tTargetLocatorName"), static_cast<i32>(a.i("eTargetType")),
            a.prs("transformLocalOffset")};
}

TriggerEventData readData(const Obj& e, u32 type) {
    switch (type) {
    case hashTypeName("TriggerEventAddObject"): {
        AddObjectEvent o;
        o.group = e.snoGroup("snoname");
        o.sno = e.sno("snoname");
        o.duration = e.f("tDuration");
        o.flags = e.u("dwTriggerFlags");
        o.flagsEx = e.u("dwTriggerFlagsEx");
        o.cleanup = readCleanup(e.obj("tCleanup", "TriggerCleanup"));
        o.links = readLinks(e, "tHardpointLinks");
        o.effectGroupLink = e.link("tEffectGroupHardpointLink");
        o.transform = e.prs("transform");
        o.scale = e.f("flScale", 1.f);
        o.scalar = e.vec2("vecScalar");
        o.addType = static_cast<i32>(e.i("eAddType"));
        o.doNotParent = e.b("fDoNotParent");
        o.billboard = e.b("fBillboard");
        o.blendIn = e.f("flBlendInTime");
        o.blendOut = e.f("flBlendOutTime");
        o.seed = e.u("dwSeed");
        o.lookHash = e.obj("tLookLink", "LookLink").u("dwLookHash");
        o.appearanceOverride = e.sno("snoAppearanceOverride");
        o.animSetOverride = e.sno("snoAnimSetOverride");
        o.shaderMapOverride = e.u("dwShaderMapOverride", 0xFFFFFFFFu);
        o.attractorVolume = static_cast<i32>(e.i("eAttractorVolume"));
        o.attractorRadius = e.f("flAttractorVolumeRadius");
        o.attractorHeight = e.f("flAttractorVolumeHeight");
        return o;
    }
    case hashTypeName("TriggerEventSpawnObject"): {
        SpawnObjectEvent o;
        o.group = e.snoGroup("snoname");
        o.sno = e.sno("snoname");
        o.flags = e.u("dwTriggerFlags");
        o.flagsEx = e.u("dwTriggerFlagsEx");
        o.links = readLinks(e, "tHardpointLinks");
        o.effectGroupLink = e.link("tEffectGroupHardpointLink");
        o.transform = e.prs("transform");
        o.scale = e.f("flScale", 1.f);
        o.scalar = e.vec2("vecScalar");
        o.seed = e.u("dwSeed");
        o.lookHash = e.obj("tLookLink", "LookLink").u("dwLookHash");
        o.shaderMapOverride = e.u("dwShaderMapOverride", 0xFFFFFFFFu);
        o.life = e.f("dwSpawnedActorLife");
        return o;
    }
    case hashTypeName("TriggerEventAddEffectGroup"): {
        AddEffectGroupEvent o;
        o.effectGroup = e.sno("snoEffectGroup");
        o.flags = e.u("dwTriggerFlags");
        o.flagsEx = e.u("dwTriggerFlagsEx");
        o.links = readLinks(e, "tHardpointLinks");
        o.effectGroupLink = e.link("tEffectGroupHardpointLink");
        o.transform = e.prs("transform");
        o.scale = e.vec3("vecScale");
        o.scalar = e.vec2("vecScalar");
        o.playOnOwner = e.b("fPlayOnOwner");
        o.overrideScalars = e.b("fOverrideScalarValues");
        o.overrideHardpoint = e.b("fOverrideHardpoint");
        return o;
    }
    case hashTypeName("TriggerEventAddTrail"): {
        AddTrailEvent o;
        o.trail = e.sno("snoTrail");
        o.duration = e.f("tDuration");
        o.flags = e.u("dwTriggerFlags");
        o.flagsEx = e.u("dwTriggerFlagsEx");
        o.cleanup = readCleanup(e.obj("tCleanup", "TriggerCleanup"));
        o.base = e.link("trailBase");
        // unk_526c582: the trail's further links (Trail_Create reads them after trailBase).
        for (const SnoValue& l : e.list("unk_526c582")) {
            Obj info = Obj(&l, "HardpointLink", e.issues()).obj("tInfo", "HardpointInfo");
            o.extraLinks.push_back({info.u("dwHash"), info.u("dwHashFlag")});
        }
        o.scalar = e.vec2("vecScalar");
        o.seed = e.u("dwSeed");
        return o;
    }
    case hashTypeName("TriggerEventAddRope"): {
        AddRopeEvent o;
        o.rope = e.sno("snoRope");
        o.duration = e.f("tDuration");
        o.flags = e.u("dwTriggerFlags");
        o.flagsEx = e.u("dwTriggerFlagsEx");
        o.cleanup = readCleanup(e.obj("tCleanup", "TriggerCleanup"));
        std::span<const SnoValue> const ends = e.list("tDefaultRopeAttachPoints");
        for (size_t i = 0; i < ends.size() && i < o.ends.size(); ++i)
            o.ends[i] = readAttach(Obj(&ends[i], "RopeEventAttachPoint", e.issues()));
        for (const SnoValue& a : e.list("arAdditionalAttachPoints"))
            o.extra.push_back(readAttach(Obj(&a, "RopeEventAttachPoint", e.issues())));
        o.scalar = e.vec2("vecScalar");
        o.seed = e.u("dwSeed");
        return o;
    }
    case hashTypeName("TriggerEventChangeLook"): {
        ChangeLookEvent o;
        o.appearance = e.sno("snoAppearance");
        o.lookHash = e.obj("tLookLink", "LookLink").u("dwLookHash");
        o.affectOwner = e.b("fAffectOwner");
        return o;
    }
    default:
        return OtherEvent{};
    }
}

} // namespace

MsgEvent views::readMsgEvent(const Obj& msg) {
    MsgEvent out;
    if (!msg.valid())
        return out;
    out.msgKey = static_cast<i32>(msg.i("dwMsgKey"));
    out.cooldown = msg.f("tCooldown");
    out.id = msg.u("dwID");
    for (const SnoValue& v : msg.list("ptTriggerEvent")) {
        TriggerEvent ev;
        const SnoValue* type = v.field("dwType");
        ev.type = type ? static_cast<u32>(views::integral(*type).value_or(0)) : 0;
        ev.typeName = views::subtypeName(ev.type);
        Obj e(&v, ev.typeName.empty() ? "TriggerEvent" : ev.typeName.c_str(), msg.issues());
        Obj c = e.obj("tConditions", "TriggerConditions");
        if (c.valid()) {
            ev.conditions.chance = c.f("flChance", 1.f);
            ev.conditions.delay = c.f("tDelay");
            ev.conditions.mute = c.b("bMute");
            ev.conditions.flags = c.u("dwConditionFlags");
            ev.conditions.performance = static_cast<i32>(c.i("ePerformanceBehavior"));
        }
        ev.data = readData(e, ev.type);
        out.events.push_back(std::move(ev));
    }
    return out;
}

} // namespace whiteout::sno::d4
