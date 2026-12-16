// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include <whiteout/sno/d4/physics.h>

#include <algorithm>

namespace whiteout::sno::d4 {

using views::Obj;

static Polytope readPolytope(const Obj& p) {
    Polytope out;
    out.vertices = p.vec3s("ptVertices");
    for (const SnoValue& v : p.list("ptPlanes")) {
        Obj pl(&v, "dmPlaneMirror", p.issues());
        Vector3f const n = pl.vec3("normal");
        out.planes.push_back({n.x, n.y, n.z, pl.f("offset")});
    }
    for (const SnoValue& v : p.list("ptSubEdges")) {
        Obj e(&v, "dmSubEdgeMirror", p.issues());
        out.subEdges.push_back({static_cast<i8>(e.i("twinOffset")), static_cast<u8>(e.i("tail")),
                                static_cast<u8>(e.i("left")), static_cast<u8>(e.i("next"))});
    }
    std::span<const u8> const faces = p.bytes("ptFaceSubEdges");
    out.faceSubEdges.assign(faces.begin(), faces.end());
    Obj m = p.obj("polytopeDataMirror", "dmPolytopeDataMirror");
    out.centroid = m.vec3("m_centroid");
    out.volume = m.f("m_volume");
    out.area = m.f("m_area");
    if (static_cast<size_t>(m.i("m_VertexCount")) != out.vertices.size() ||
        static_cast<size_t>(m.i("m_FaceCount")) != out.planes.size() ||
        static_cast<size_t>(m.i("m_SubEdgeCount")) != out.subEdges.size())
        p.issues().add("a polytope's counts disagree with its arrays");
    return out;
}

CollisionShape views::readCollisionShape(const Obj& s) {
    CollisionShape out;
    out.flags = s.u("dwFlags");
    out.type = static_cast<i32>(s.i("eType"));
    out.material = static_cast<i32>(s.i("eMaterial"));
    out.degrade = static_cast<i32>(s.i("nDegrade"));
    out.densityFactor = s.f("flDensityFactor");
    out.explosionFactor = s.f("flExplosionFactor");
    out.velocityFactor = s.f("flVelocityFactor");
    for (const SnoValue& v : s.list("pPolytopeData"))
        out.polytopes.push_back(readPolytope(Obj(&v, "PolytopeData", s.issues())));
    out.p1 = s.vec3("wp1");
    out.p2 = s.vec3("wp2");
    out.radius = s.f("flRadius");
    return out;
}

Constraint views::readConstraint(const Obj& c) {
    Constraint out;
    out.hash = c.u("dwHash");
    out.flags = c.u("dwFlags");
    out.type = static_cast<i32>(c.i("eType"));
    out.bone1 = static_cast<i32>(c.i("nBone1", -1));
    out.bone2 = static_cast<i32>(c.i("nBone2", -1));
    out.frame1 = c.prs("localFrame1");
    out.frame2 = c.prs("localFrame2");
    out.revoluteLow = c.f("flRevoluteAngleLow");
    out.revoluteHigh = c.f("flRevoluteAngleHigh");
    out.coneAngle = c.f("flRagdollConeAngle");
    out.twistLow = c.f("flRagdollTwistLow");
    out.twistHigh = c.f("flRagdollTwistHigh");
    out.unk100 = static_cast<i32>(c.i("unk_9d701d6"));
    out.friction = c.f("flFriction");
    out.compliance = c.f("flCompliance");
    out.angularHertz = c.f("flAngularFrequencyHz");
    out.angularDampingRatio = c.f("flAngularDampingRatio");
    out.linearHertz = c.f("flLinearFrequencyHz");
    out.linearDampingRatio = c.f("flLinearDampingRatio");
    out.motor = static_cast<i32>(c.i("unk_66d7e12"));
    out.duration = c.f("flDuration");
    out.motorDampingRatio = c.f("flMotorDampingRatio");
    out.strength = c.range("flStrengthRange");
    out.ignoreGravity = c.b("fIgnoreGravity");
    out.twistAxis = c.quat("qTwistAxis");
    out.particleSystem = c.sno("snoParticleSystemSno");
    out.unk172 = c.f("unk_5cad7b9");
    return out;
}

template <class T>
static std::vector<T> copyOf(std::span<const T> s) {
    return {s.begin(), s.end()};
}

ClothData views::readClothData(const Obj& d) {
    ClothData out;
    views::Issues& issues = d.issues();
    Obj m = d.obj("clothDataMirror", "dmClothDataMirror");
    std::span<const u8> const name = m.bytes("name");
    out.name.assign(name.begin(), std::find(name.begin(), name.end(), u8{0}));
    out.density = m.f("density");
    auto word = [&](const char* f) { return static_cast<u16>(m.i(f)); };
    out.vertexCount = word("vertexCount");
    out.vertexCapacity = word("vertexCapacity");
    out.kinematicCount = word("kinematicCount");
    out.triangleCount = word("triangleCount");
    out.constraintCount = word("constraintCount");
    out.bendCount = word("unk_9460e91");
    out.maxLevel = word("maxLevel");
    out.boneCount = word("boneCount");
    out.driverCount = word("driverCount");

    out.bindVertices = d.vec4s("ptBindVertices");
    out.bindNormals = d.vec4s("ptBindNormals");
    out.invMasses = d.floats("ptInvMasses");
    out.blendWeights = d.floats("ptBlendWeights");
    out.animBlendFractions = d.floats("ptAnimBlendFractions");
    for (const SnoValue& v : d.list("ptDeltaFrames")) {
        Obj f(&v, "dmMtxMirror", issues);
        out.deltaFrames.push_back({f.vec4("rx"), f.vec4("ry"), f.vec4("rz"), f.vec4("p")});
    }
    out.levels = copyOf(d.words("ptLevels"));
    out.attachmentLengths = d.floats("ptAttachmentLengths");
    out.parentIndices = copyOf(d.words("ptParentIndices"));
    out.kinematicRoots = copyOf(d.words("ptKinematicRoots"));
    out.tangentIndices = copyOf(d.words("ptTangentIndices"));
    out.weights = d.vec4s("ptWeights");
    out.driverInfluences = copyOf(d.words("ptDriverInfluences"));
    out.followerIndices = copyOf(d.words("ptFollowerIndices"));
    out.triangles = copyOf(d.words("ptTriangles"));
    out.constraintIndices = copyOf(d.words("ptConstraintIndices"));
    out.constraintLengths = d.floats("ptConstraintLengths");
    out.bendTriangles = copyOf(d.words("unk_8ecbb2b"));
    out.bendWeights = d.floats("unk_9f71907");
    const char* const clusterFields[4] = {"ptWarpClusters", "ptWeftClusters", "ptShearClusters", "ptBendClusters"};
    for (size_t i = 0; i < 4; ++i)
        for (const SnoValue& v : d.list(clusterFields[i])) {
            Obj c(&v, "dmConstraintClusterMirror", issues);
            out.clusters[i].push_back({static_cast<u16>(c.i("startIndex")), static_cast<u16>(c.i("endIndex"))});
        }
    for (const SnoValue& v : d.list("ptCapsuleDefs")) {
        Obj c(&v, "dmClothCapsuleDefMirror", issues);
        Obj t = c.obj("localTransform", "dmTransformMirror");
        ClothData::Capsule cap;
        cap.position = t.vec4("q");
        cap.rotation = t.vec4("p");
        cap.scale = c.vec4("scale");
        cap.radius1 = c.f("radius1");
        cap.radius2 = c.f("radius2");
        cap.height = c.f("height");
        cap.friction = c.f("friction");
        cap.bone = static_cast<u16>(c.i("boneIndex"));
        cap.solver = static_cast<u8>(c.i("solver"));
        cap.hide = static_cast<u8>(c.i("hide"));
        out.capsules.push_back(cap);
    }
    for (const SnoValue& v : d.list("ptPlaneDefs")) {
        Obj p(&v, "dmClothPlaneDefMirror", issues);
        Obj t = p.obj("localTransform", "dmTransformMirror");
        out.planes.push_back({t.vec4("q"), t.vec4("p"), p.f("stiffness"), p.f("friction"),
                              static_cast<u16>(p.i("boneIndex"))});
    }
    for (const SnoValue& v : d.list("ptDriverBindPose")) {
        Obj f(&v, "dmFrameMirror", issues);
        out.driverBindPose.push_back({f.vec4("q"), f.vec4("p"), f.vec4("s")});
    }
    out.driverMap = copyOf(d.words("ptDriverMap"));

    size_t const cap = out.vertexCapacity;
    bool const sized = out.bindVertices.size() == cap && out.bindNormals.size() == cap &&
                       out.invMasses.size() == cap && out.followerIndices.size() == out.vertexCount &&
                       out.driverInfluences.size() == cap * 4 && out.weights.size() == cap &&
                       out.triangles.size() == size_t{out.triangleCount} * 3 &&
                       out.constraintIndices.size() == size_t{out.constraintCount} * 2 &&
                       out.driverBindPose.size() == out.driverCount && out.driverMap.size() == out.boneCount;
    if (cap < out.vertexCount || out.kinematicCount > out.vertexCount || !sized)
        issues.add("a cloth's arrays disagree with its counts");
    return out;
}

std::optional<Cloth> readCloth(const Game&, std::shared_ptr<const SnoFile> file,
                               std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "ClothDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Cloth out;
    out.snoId = file->snoId;
    out.flags = root.u("dwFlags");
    out.relaxSteps = static_cast<i32>(root.i("unk_2a6986f"));
    Obj t = root.obj("tClothTuning", "dmClothTuningMirror");
    out.gravity = t.vec3("vGravity");
    out.selfWind = t.vec3("vSelfWind");
    out.windRotation = t.vec4("ptInvTransform");
    i64 const bone = t.i("boneIndex", -1);
    out.bone = bone < 0 || bone == 0xFFFF ? -1 : static_cast<i32>(bone);
    out.iterations = static_cast<i32>(t.i("nIterations"));
    out.actorTrackingFactor = t.f("flActorTrackingFactor");
    out.boneTrackingFactor = t.f("flBoneTrackingFactor");
    out.stretchingStiffness = t.f("flStretchingStiffness");
    out.horizontalStiffness = t.f("flHorizontalStiffness");
    out.shearStiffness = t.f("flShearStiffness");
    out.bendingStiffness = t.f("flBendingStiffness");
    out.explosionFactor = t.f("flExplosionFactor");
    out.impulseCap = t.f("flImpulseCap");
    out.impulseFactor = t.f("flImpulseFactor");
    out.windFactor = t.f("flWindFactor");
    out.dragFactor = t.f("flDragFactor");
    out.liftFactor = t.f("flLiftFactor");
    out.dampingFactor = t.f("flDampingFactor");
    out.skinOffset = t.f("flSkinOffset");
    out.skinExponent = t.f("flSkinExponent");
    out.skinStiffness = t.f("flSkinStiffness");
    out.attachmentStiffness = t.f("flAttachmentStiffness");
    out.blendHertzAdd = t.f("flBlendHertzAdd");
    out.blendHertz = t.f("flBlendHertz");
    out.blendDampingRatio = t.f("flBlendDampingRatio");
    out.animBlendFraction = t.f("flAnimBlendFraction");
    out.density = t.f("flDensity");
    out.frictionScale = t.f("flFrictionScale");
    out.flatten = static_cast<i32>(t.i("fFlatten"));
    out.useShapeCollision = static_cast<i32>(t.i("fUseShapeCollision"));
    out.isStatic = static_cast<i32>(t.i("fIsStatic"));
    out.heightField = static_cast<i32>(t.i("unk_cb063a7"));
    out.heightFieldCellsPerUnit = static_cast<i32>(t.i("unk_73a63cf"));
    out.solverOverride = static_cast<i32>(t.i("eSolverOverride"));
    out.bendModel = static_cast<i32>(t.i("eBendModel"));
    out.heightFieldFriction = root.f("unk_570fcff");
    out.capsuleFriction = root.f("unk_b8886b");
    out.unk212 = root.f("unk_a3b3e2");
    out.planeFriction = root.f("unk_c5496ae");
    out.planePush = root.f("unk_fc18a85");
    out.worldWindStrength = root.f("flWorldWindStrength");
    out.selfWindAmplitude = root.range("tSelfWindAmplitudeRange");
    out.selfWindFrequency = root.range("tSelfWindFrequencyRange");
    out.ambientSound = root.sno("snoAmbientSound");
    return out;
}

} // namespace whiteout::sno::d4
