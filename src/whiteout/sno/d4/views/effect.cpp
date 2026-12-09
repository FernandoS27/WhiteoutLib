// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include <whiteout/sno/d4/effect.h>

namespace whiteout::sno::d4 {

using views::Obj;

static EffectItem readItem(const Obj& e) {
    EffectItem out;
    if (!e.valid())
        return out;
    out.weight = e.u("dwWeight");
    out.surfaces = e.ints("snoSurfaces");
    out.weaponItemTypes = e.ints("arWeaponItemTypes");
    out.monsterArchetypes = e.uints("arMonsterArchetypes");
    out.variantTypes = e.ints("arActorVariantTypes");
    out.topology = e.ints("arTopology");
    out.gizmoStates = e.ints("arEffectGizmoStates");
    out.hash = e.u("dwHash");
    out.events = views::readMsgEvent(e.obj("tMsgTriggeredEvents", "MsgTriggeredEvent"));
    return out;
}

std::optional<EffectGroup> readEffectGroup(const Game&, std::shared_ptr<const SnoFile> file,
                                           std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "EffectGroupDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    EffectGroup out;
    out.snoId = file->snoId;
    out.duration = root.f("flDuration");
    out.flags = root.u("dwEffectFlags");
    out.frameRateMode = static_cast<i32>(root.i("eFrameRateMode"));
    out.fallback = readItem(root.obj("tFallbackEffect", "EffectItem"));
    for (const SnoValue& v : root.list("ptEffects"))
        out.items.push_back(readItem(Obj(&v, "EffectItem", issues)));
    out.sortedIndices = root.ints("arSortedEffectIndices");
    out.weightMethod = static_cast<i32>(root.i("nEffectWeightMethod"));
    out.power = root.sno("snoPower");
    out.loopDelay = root.range("tLoopDelay");
    for (const SnoValue& v : root.list("ptHardpoints")) {
        Obj h(&v, "EffectGroupHardpoint", issues);
        out.hardpoints.push_back({h.link("tInfo"), h.prs("transform")});
    }
    out.originLocator = root.u("szOriginLocatorName");
    out.attachedSubObjects = static_cast<i32>(root.i("unk_e7c25e0"));
    return out;
}

std::optional<Trail> readTrail(const Game&, std::shared_ptr<const SnoFile> file, std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "TrailDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Trail out;
    out.snoId = file->snoId;
    out.flags = root.u("dwTrailDefFlags");
    out.baseWidth = root.f("flBaseWidth");
    out.textureRepeat = root.f("fTextureRepeatCount");
    out.circleSegments = static_cast<i32>(root.i("nCircleSegmentCount"));
    out.segments = static_cast<i32>(root.i("nSegmentCount"));
    out.length = root.range("tTrailLengthRange");
    out.duration = root.range("tTrailDurationRange");
    out.systemDuration = root.range("tSystemDurationRange");
    out.systemDurationScalar = root.scalar("tSystemDurationScalar");
    out.durationScalar = root.scalar("tTrailDurationScalar");
    out.lengthScalar = root.scalar("tTrailLengthScalar");
    out.outroDuration = root.f("flOutroDuration");
    out.type = static_cast<i32>(root.i("nTrailType"));
    out.spawnType = static_cast<i32>(root.i("eTrailSpawnType"));
    out.material = root.sno("snoMaterial");
    out.normalAxis = static_cast<i32>(root.i("eNormalAxis", 2));
    out.sineAmplitude = root.range("tSineAmplitudeRange");
    out.sineFrequency = root.range("tSineFrequencyRange");
    out.sineSpeed = root.range("tSineSpeedRange");
    out.maxSystems = root.u("dwMaxSystems");
    out.groundProbeOffset = root.f("unk_5a7f188");
    out.paths = root.paths();
    return out;
}

std::optional<Rope> readRope(const Game&, std::shared_ptr<const SnoFile> file, std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "RopeDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Rope out;
    out.snoId = file->snoId;
    out.flags = root.u("dwRopeFlags");
    out.width = static_cast<i32>(root.i("nWidth"));
    out.traversalWidth = static_cast<i32>(root.i("nTraversalWidth"));
    out.knotsPerMeter = root.f("flKnotsPerMeter");
    out.length = root.f("flLength");
    out.mass = root.f("flMass");
    out.massTaper = root.f("flMassTaperFactor");
    out.massEnd = root.f("flMassEnd");
    out.collisionRadius = root.f("fCollisionRadius");
    out.textureRepeat = root.f("fTextureRepeatCount");
    out.type = static_cast<i32>(root.i("nRopeType"));
    out.circleSegments = static_cast<i32>(root.i("nCircleSegmentCount"));
    out.normalBend = root.f("unk_daaa964");
    out.stiffness = root.f("flStiffness");
    out.uvFlip = static_cast<i32>(root.i("unk_ac6c29b"));
    out.material = root.sno("snoMaterial");
    out.physics = root.sno("snoPhysics");
    out.windFactor = root.f("flWindFactor");
    out.systemDuration = root.range("tSystemDurationRange");
    out.systemDurationScalar = root.scalar("tSystemDurationScalar");
    out.outroDuration = root.f("flOutroDuration");
    out.warmUpSteps = static_cast<i32>(root.i("unk_b1810a4"));
    out.sineWidthAmplitude = root.range("tSineWidthAmplitudeRange");
    out.sineWidthFrequency = root.range("tSineWidthFrequencyRange");
    out.sineWidthSpeed = root.range("tSineWidthSpeedRange");
    out.sineOffsetAmplitude = root.range("tSineOffsetAmplitudeRange");
    out.sineOffsetFrequency = root.range("tSineOffsetFrequencyRange");
    out.sineOffsetSpeed = root.range("tSineOffsetSpeedRange");
    out.noiseFrequency = static_cast<i32>(root.i("nNoiseFrequency"));
    out.noiseRate = root.range("tNoiseRateRange");
    for (const SnoValue& v : root.list("ptMsgTriggeredEvents"))
        out.events.push_back(views::readMsgEvent(Obj(&v, "MsgTriggeredEvent", issues)));
    out.maxSystems = root.u("dwMaxSystems");
    out.paths = root.paths();
    return out;
}

std::optional<Physics> readPhysics(const Game&, std::shared_ptr<const SnoFile> file,
                                   std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "PhysicsDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Physics out;
    out.snoId = file->snoId;
    out.flags = root.u("dwFlags");
    out.maxIterations = static_cast<i32>(root.i("nMaxIterations"));
    out.friction = root.f("flFriction");
    out.rollingResistance = root.f("flRollingResistance");
    out.restitution = root.f("flRestitution");
    out.linearDamping = root.f("flLinearDamping");
    out.angularDamping = root.f("flAngularDamping");
    out.collisionMask = root.u("wCollisionMask");
    out.dragCoeff = root.f("flDragCoeff");
    out.airBuoyancy = root.f("flAirBuoyancy");
    out.accelerationMax = root.f("flAccelerationMax");
    out.speedMax = root.f("flSpeedMax");
    out.gravityMultiplier = root.f("flGravityMultiplier");
    out.randomAccel = root.range("tRandomAccelRange");
    return out;
}

std::optional<Light> readLight(const Game&, std::shared_ptr<const SnoFile> file, std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "LightDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Light out;
    out.snoId = file->snoId;
    out.shapingPreset = root.sno("sShapingPreset");
    out.stylePreset = root.sno("sStylePreset");
    out.timeOfDayPreset = root.sno("sTimeOfDayPreset");
    out.performancePreset = root.sno("sPerformancePreset");
    out.flags = root.u("dwFlags");
    out.priority = static_cast<i32>(root.i("nPriority"));
    out.maxInstances = root.u("dwMaxInstances");
    Obj in = root.obj("tInstanceData", "LightInstanceData");
    out.type = static_cast<i32>(in.i("eType"));
    out.mobility = static_cast<i32>(in.i("eMobility"));
    out.lightGroup = static_cast<i32>(in.i("eLightGroup"));
    out.instanceFlags = in.u("dwFlags");
    out.affectsFlags = in.u("dwAffectsFlags");
    out.affectsGeometry = static_cast<i32>(in.i("eAffectsGeometry"));
    out.projectedTexture = in.obj("tMatTexProjected", "MaterialTexture").sno("snoTex");
    out.flickerAmount = in.range("tFlickerAmount");
    out.flickerDelay = in.range("tFlickerDelay");
    out.danceRadius = in.f("flDanceRadius");
    out.danceDelay = in.range("tDanceDelay");
    out.systemDuration = in.f("nSystemDuration");
    out.outroDuration = in.f("flOutroDuration");
    out.systemDurationScalar = in.scalar("tSystemDurationScalar");
    out.softShadowRadius = in.f("flSoftShadowRadius");
    Obj state = in.obj("tStateA", "LightStateParams");
    out.intensityForFog = state.f("flIntensityForFog");
    out.inverseSquared = state.i("unk_7f495e", 1) != 0;
    out.paths = state.paths();
    for (auto& [name, path] : in.paths().paths)
        out.paths.paths.emplace(name, std::move(path));
    return out;
}

template <typename T, typename Read>
static std::vector<TimedKey<T>> keys(const Obj& k, const char* field, const char* type, Read read) {
    std::vector<TimedKey<T>> out;
    for (const SnoValue& v : k.list(field)) {
        Obj e(&v, type, k.issues());
        out.push_back({e.f("flTime"), read(e)});
    }
    return out;
}

std::optional<HoudiniSim> readHoudiniSim(const Game&, std::shared_ptr<const SnoFile> file,
                                         std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "HoudiniParticlesSimDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    HoudiniSim out;
    out.snoId = file->snoId;
    out.duration = root.f("fSimulationDuration");
    out.radius = root.f("flRadius");
    out.hasRotation = root.b("bHasRotation");
    out.fps = root.f("flFps", 30.f);
    out.compression = root.f("flCompression");
    for (const SnoValue& v : root.list("ptParticlesLifeEvents")) {
        Obj e(&v, "ParticleLifeEvent", issues);
        out.lifeEvents.push_back({static_cast<u16>(e.i("dwParticleIndex")), static_cast<u16>(e.i("dwType")),
                                  e.f("flSystemTime")});
    }
    for (const SnoValue& v : root.list("ptParticlesKeyframes")) {
        Obj k(&v, "ParticleKeyFrames", issues);
        HoudiniParticle p;
        p.positions = keys<Vector3f>(k, "ptPositions", "ParticleSimKeyFramePosition",
                                     [](const Obj& e) { return e.vec3("vPosition"); });
        p.colors = keys<std::array<u8, 4>>(k, "ptColors", "ParticleSimKeyFrameColor", [](const Obj& e) {
            const SnoValue* c = e.get("rgbaColor");
            if (!c || !c->isColor())
                return std::array<u8, 4>{255, 255, 255, 255};
            return std::array<u8, 4>{c->asColor().r, c->asColor().g, c->asColor().b, c->asColor().a};
        });
        p.scales = keys<f32>(k, "ptScales", "ParticleSimKeyFrameScale", [](const Obj& e) { return e.f("flScale"); });
        p.nonUniformScales = keys<Vector3f>(k, "ptNonUniformScales", "ParticleSimKeyFrameNonUniformScale",
                                            [](const Obj& e) { return e.vec3("vScale"); });
        p.rotations = keys<Quaternion>(k, "ptRotations", "ParticleSimKeyFrameRotation",
                                       [](const Obj& e) { return e.quat("qRot"); });
        p.spins = keys<f32>(k, "ptSpins", "ParticleSimKeyFrameSpin", [](const Obj& e) { return e.f("flSpin"); });
        p.distortions = keys<f32>(k, "ptDistortions", "ParticleSimKeyFrameDistortion",
                                  [](const Obj& e) { return e.f("flDistortion"); });
        out.particles.push_back(std::move(p));
    }
    return out;
}

} // namespace whiteout::sno::d4
