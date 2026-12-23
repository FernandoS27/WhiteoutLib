// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include <whiteout/sno/d4/particle.h>

namespace whiteout::sno::d4 {

using views::Obj;

static Emitter readEmitter(const Obj& e) {
    u32 const type = e.u("dwType");
    switch (type) {
    case hashTypeName("EmitterPointData"):
        return PointEmitter{};
    case hashTypeName("EmitterBoxData"):
        return BoxEmitter{e.b("fEvenDistribution"), e.path("pathBoxExtents")};
    case hashTypeName("EmitterCylinderData"): {
        CylinderEmitter c;
        c.facing = static_cast<i32>(e.i("eFacing"));
        c.wedge = e.path("pathWedge");
        c.even = e.b("fEvenDistribution");
        c.radius = e.path("pathRadius");
        c.edgeWidthEnabled = e.b("fEnableEdgeWidth");
        c.outerEdge = e.b("fEnableOuterEdge");
        c.edgeWidth = e.path("pathEdgeWidth");
        c.height = e.path("pathHeight");
        return c;
    }
    case hashTypeName("EmitterSphericalCapData"):
        return SphericalCapEmitter{static_cast<i32>(e.i("eFacing")), e.path("pathCone"), e.path("pathRadius")};
    case hashTypeName("EmitterSubObjectData"):
        return SubObjectEmitter{e.b("fSequential"), e.u("szSubObjectName"), e.path("pathSequentialRange")};
    default:
        e.issues().add("emitter subtype " + views::subtypeName(type) + " is not read");
        return UnknownEmitter{type};
    }
}

std::optional<ParticleSystem> readParticleSystem(const Game&, std::shared_ptr<const SnoFile> file,
                                                 std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "ParticleDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    ParticleSystem out;
    out.snoId = file->snoId;
    out.type = static_cast<i32>(root.i("eType"));
    out.flags = root.u("dwFlags");
    out.flagsEx = root.u("dwFlagsEx");
    out.flagsEx2 = root.u("dwFlagsEx2");
    out.systemDuration = root.f("tSystemDuration");
    out.outroDuration = root.f("tOutroDuration");
    out.prepumpDuration = root.f("tPrepumpDuration");
    out.systemDurationScalar = root.scalar("tSystemDurationScalar");
    out.renderDistance = static_cast<i32>(root.i("eRenderDistance"));
    out.uvFlipping = static_cast<i32>(root.i("eUVFlippingMode"));
    out.material = root.sno("snoMaterial");
    out.houdini = root.sno("snoHoudini");
    out.appearance = root.sno("snoAppearance");
    out.actor = root.sno("snoActor");
    out.physics = root.sno("snoPhysics");
    out.spawnOnCollision = root.sno("snoSpawnOnCollision");
    out.vectorField = root.sno("snoVectorField");
    out.normalBias = root.f("flNormalBias");
    out.collisionRadius = root.f("unk_471cfa5");
    out.windFactor = root.f("flWindFactor");
    out.explosionFactor = root.f("flExplosionFactor");
    out.explosionFriction = root.f("flExplosionFriction");
    out.mass = root.f("flMass");
    out.maxSystems = root.u("dwMaxSystems");
    out.lowFxMultiplier = root.f("flLowFXMultiplier", 1.f);
    out.clutterZOffset = root.f("flClutterZOffset");
    out.lookHash = root.obj("tLookLink", "LookLink").u("dwLookHash");
    out.shaderMapOverride = root.u("dwShaderMapOverride", 0xFFFFFFFFu);
    out.ssOrientationOffset = root.quat("qSSOrientationOffset");
    for (const SnoValue& v : root.list("ptEmitter"))
        out.emitters.push_back(readEmitter(Obj(&v, "EmitterDataBase", issues)));
    out.facing = static_cast<i32>(root.i("nFacing"));
    out.secondaryFacing = static_cast<i32>(root.i("nSecondaryFacing", 20));
    out.blendPercentage = root.f("flBlendPercentage", 1.f);
    out.alignment = static_cast<i32>(root.i("eAlignment"));
    out.alignmentOffset = root.vec3("alignmentOffset");
    out.decalDepth = root.f("unk_a79a409");
    out.normalBend = root.f("unk_daaa964");
    out.boundingRadius = root.f("wdBoundingRadius");
    out.minSize = root.u("dwMinSize");
    out.maxSize = root.u("dwMaxSize");
    out.distanceFromCamera = root.f("flDistanceFromCamera");
    out.nearSpawnRadius = root.f("flNearSpawnRadius");
    out.mergeDistance = root.f("unk_63d7722");
    out.groundProbeOffset = root.f("unk_5a7f188");
    out.vectorFieldDim = root.vec3("vecVectorFieldDim");
    out.vectorFieldAddressMode = static_cast<i32>(root.i("eVectorFieldAddressMode"));
    out.vectorFieldScrollSpeed = root.f("flVectorFieldScrollSpeed");
    out.paths = root.paths();
    return out;
}

std::optional<VectorField> readVectorField(const Game&, std::shared_ptr<const SnoFile> file,
                                           std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "VectorFieldDefinition", issues);
    if (!root.valid())
        return std::nullopt;
    VectorField out;
    out.snoId = file->snoId;
    out.dimX = static_cast<i32>(root.i("nDimX"));
    out.dimY = static_cast<i32>(root.i("nDimY"));
    out.dimZ = static_cast<i32>(root.i("nDimZ"));
    out.magMin = root.f("flMagMin");
    out.magMax = root.f("flMagMax");
    out.bounds = root.aabb("aabb");
    out.samples = root.vec3s("ptSamples");
    const i64 n = static_cast<i64>(out.dimX) * out.dimY * out.dimZ;
    if (out.dimX < 1 || out.dimY < 1 || out.dimZ < 1 || static_cast<i64>(out.samples.size()) != n) {
        issues.add("VectorFieldDefinition: " + std::to_string(out.samples.size()) + " samples for a " +
                   std::to_string(out.dimX) + "x" + std::to_string(out.dimY) + "x" + std::to_string(out.dimZ) +
                   " grid");
        return std::nullopt;
    }
    return out;
}

} // namespace whiteout::sno::d4
