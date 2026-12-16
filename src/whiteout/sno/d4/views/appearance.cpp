// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include <whiteout/sno/d4/appearance.h>
#include <whiteout/sno/d4/physics.h>

#include <algorithm>

namespace whiteout::sno::d4 {

using views::Obj;

static Bone readBone(const Obj& b) {
    Bone out;
    out.hash = b.u("dwHash");
    out.flags = b.u("dwFlags");
    i64 const parent = b.i("nParentIndex", -1);
    out.parent = parent < 0 || parent == 0xFFFF ? -1 : static_cast<i32>(parent);
    out.lod = static_cast<u16>(b.i("nLOD"));
    out.trueBoneLod = static_cast<u16>(b.i("nTrueBoneLOD"));
    out.particleSystem = b.sno("snoParticleSystem");
    out.bounds = b.sphere("wsBounds");
    out.transform = b.prs("transform");
    out.transformInv = b.prs("transformInv");
    out.transformParentRel = b.prs("transformParentRel");
    out.transformSkinningInv = b.prs("transformSkinningInv");
    for (const SnoValue& v : b.list("ptShapes"))
        out.shapes.push_back(views::readCollisionShape(Obj(&v, "CollisionShape", b.issues())));
    for (const SnoValue& v : b.list("ptConstraint"))
        out.constraints.push_back(views::readConstraint(Obj(&v, "ConstraintParameters", b.issues())));
    return out;
}

static Hardpoint readHardpoint(const Obj& h) {
    Hardpoint hp;
    HardpointLink const info = h.link("tInfo");
    hp.hash = info.hash;
    hp.hashFlag = info.flag;
    hp.bone = static_cast<i32>(h.i("nBoneIndex", -1));
    hp.ignoreParentOrientation = h.b("bIgnoreParentOrientation");
    hp.transform = h.prs("transform");
    return hp;
}

static CollisionCapsule readCollisionCapsule(const Obj& c) {
    CollisionCapsule out;
    out.radiusA = c.f("flRadiusA");
    out.radiusB = c.f("flRadiusB");
    out.length = c.f("flLength");
    out.hardpoint = readHardpoint(c.obj("tHardpoint", "Hardpoint"));
    out.shapeFlags = c.u("dwShapeFlags");
    out.navBehavior = static_cast<i32>(c.i("eNavBehavior"));
    return out;
}

static Skeleton readSkeleton(const Obj& data) {
    Skeleton out;
    out.baseBoneCount = static_cast<i32>(data.i("nBaseBoneCount"));
    out.clothBoneCount = static_cast<i32>(data.i("nClothBoneCount"));
    out.maxAnimLod = static_cast<i32>(data.i("nMaxAnimLOD"));
    for (const SnoValue& v : data.list("ptBoneStructure")) {
        out.bones.push_back(readBone(Obj(&v, "BoneStructure", data.issues())));
        out.bones.back().cloth = static_cast<i32>(out.bones.size()) > out.baseBoneCount;
    }
    for (const SnoValue& v : data.list("ptHardpoints"))
        out.hardpoints.push_back(readHardpoint(Obj(&v, "Hardpoint", data.issues())));
    for (const SnoValue& v : data.list("ptLoopConstraints"))
        out.loopConstraints.push_back(views::readConstraint(Obj(&v, "ConstraintParameters", data.issues())));
    for (const SnoValue& v : data.list("ptGlobalComponentClothCapsules")) {
        Obj c(&v, "GlobalComponentClothCapsule", data.issues());
        out.clothCapsules.emplace_back(readCollisionCapsule(c.obj("tCapsule", "CollisionCapsule")),
                                       c.u("dwSlotHash"));
    }
    out.ragdollDegrade = data.u("uRagdollDegrade");
    for (Bone& b : out.bones) {
        if (b.parent >= static_cast<i32>(out.bones.size())) {
            data.issues().add("a bone's parent is out of range");
            b.parent = -1;
        }
    }
    return out;
}

static VertexBuffer readVertexBuffer(const Obj& vb) {
    VertexBuffer out;
    out.format = static_cast<i32>(vb.i("eVBFormat"));
    out.stride = vb.u("dwVertStride");
    for (const SnoValue& v : vb.list("ptVertexElems")) {
        Obj e(&v, "VertexElem", vb.issues());
        out.elements.push_back({e.u("eSemantic"), e.u("eFormat"), e.u("nOffset")});
    }
    out.elementPerSemantic.fill(0xFF);
    std::span<const u8> const per = vb.bytes("pnVertexElemPerSemantic");
    std::copy_n(per.begin(), std::min(per.size(), out.elementPerSemantic.size()),
                out.elementPerSemantic.begin());
    out.optional = vb.b("fOptional");
    out.bytes = vb.bytes("ptChunkVertices");
    for (const VertexElement& e : out.elements) {
        if (e.offset >= out.stride)
            vb.issues().add("a vertex element lies past its stride (format " + std::to_string(out.format) + ")");
    }
    return out;
}

NameInfo views::readNameInfo(const Obj& n) {
    NameInfo out;
    if (!n.valid())
        return out;
    out.type = static_cast<i32>(n.i("eType"));
    out.flags = n.u("dwFlags");
    out.persona = static_cast<u8>(n.i("dwPersona"));
    out.state = static_cast<u8>(n.i("dwState"));
    out.style = n.u("dwStyle");
    out.slotHash = n.u("dwSlotHash");
    out.npcComponentNameHash = n.u("dwNPCComponentNameHash");
    out.detailHash = n.u("dwDetailHash");
    out.conditionStyle = n.u("unk_c15f7d2");
    out.conditionSlot = n.u("unk_92fdd14");
    out.conditionComponent = n.u("unk_b0b7d46");
    return out;
}

static SubObject readSubObject(const Obj& so, const std::vector<VertexBuffer>& vbs) {
    SubObject out;
    out.flags = so.u("dwFlags");
    out.hash = so.u("dwSubObjectHash");
    out.materialIndex = static_cast<i32>(so.i("nMaterialIndex"));
    out.vertexBuffer = static_cast<i32>(so.i("nVertBufferIndex"));
    out.indexBuffer = static_cast<i32>(so.i("nIndexBufferIndex"));
    out.baseLodSubObject = static_cast<i32>(so.i("nBaseLODSubObjectIndex", -1));
    out.boneParent = static_cast<i32>(so.i("nSubObjectBoneParentIndex", -1));
    out.maxLod = static_cast<i32>(so.i("nSubObjectMaxLOD", -1));
    out.shaderMapOverride = so.u("dwShaderMapOverride", 0xFFFFFFFFu);
    out.bounds = so.aabb("aabbBounds");
    out.nameInfo = views::readNameInfo(so.obj("tNameInfo", "SubObjectNameInfo"));
    for (const SnoValue& v : so.list("ptClothData"))
        out.cloth.push_back(views::readClothData(Obj(&v, "ClothData", so.issues())));
    out.hasCloth = !out.cloth.empty();
    for (const SnoValue& v : so.list("ptShapes"))
        out.shapes.push_back(views::readCollisionShape(Obj(&v, "CollisionShape", so.issues())));

    u32 const stride = out.vertexBuffer >= 0 && static_cast<size_t>(out.vertexBuffer) < vbs.size()
                           ? vbs[out.vertexBuffer].stride
                           : 0;
    if (!stride)
        so.issues().add("a sub-object names a vertex buffer that does not exist");
    for (const SnoValue& v : so.list("ptSegments")) {
        Obj s(&v, "SubObjectSegment", so.issues());
        Segment seg;
        seg.boneIds = s.ints("pBoneIDs");
        seg.vertexCount = s.u("nVertCount");
        u32 const offset = s.u("nVertOffset");
        if (stride && offset % stride)
            so.issues().add("a segment's vertex offset is not a whole vertex");
        seg.firstVertex = stride ? offset / stride : 0;
        seg.indexCount = s.u("nIndexCount");
        seg.indexOffset = s.u("nIndexOffset");
        out.segments.push_back(std::move(seg));
    }
    return out;
}

static Chunk readChunk(const Obj& c) {
    Chunk out;
    out.bounds = c.aabb("aabbBounds");
    for (const SnoValue& v : c.list("ptChunkVertexBuffers"))
        out.vertexBuffers.push_back(readVertexBuffer(Obj(&v, "ChunkVertexBuffer", c.issues())));
    for (const SnoValue& v : c.list("ptChunkIndexBuffers")) {
        Obj ib(&v, "ChunkIndexBuffer", c.issues());
        out.indexBuffers.push_back({ib.words("pdwChunkIndices"), ib.b("fOptional")});
    }
    for (const SnoValue& v : c.list("ptLODs")) {
        Obj l(&v, "GeoSet", c.issues());
        Lod lod;
        lod.distance = l.f("flLODDistance");
        lod.baseSubObjectIndexMap = l.ints("ptBaseSubObjectIndexMap");
        for (const SnoValue& s : l.list("ptSubObjects"))
            lod.subObjects.push_back(readSubObject(Obj(&s, "SubObject", c.issues()), out.vertexBuffers));
        out.lods.push_back(std::move(lod));
    }
    return out;
}

static LookMaterial readLookMaterial(const Obj& s) {
    LookMaterial out;
    out.flags = s.u("dwFlags");
    out.material = s.sno("snoMaterial");
    out.overrideMaterial = s.sno("snoOverrideMaterial");
    out.cloth = s.sno("snoCloth");
    out.highQualityCloth = s.sno("snoHighQualityClothOverride");
    out.effectGroup = s.sno("snoEffectGroup");
    out.variantMaterials = s.ints("arVariantMaterials");
    return out;
}

static void readCurve(const Obj& o, const char* field, std::array<f32, 20>& out) {
    std::vector<f32> const v = o.floats(field);
    if (v.size() != out.size())
        o.issues().add(std::string("SpeedTree curve ") + field + " holds " + std::to_string(v.size()) + " samples");
    std::copy_n(v.begin(), std::min(v.size(), out.size()), out.begin());
}

static SpeedTreeGust readGust(const Obj& p) {
    return {p.f("fStrengthResponse"), p.f("fDirectionResponse"), p.f("fGustFrequency"),
            p.f("fGustStrengthMin"),  p.f("fGustStrengthMax"),   p.f("fGustDurationMin"),
            p.f("fGustDurationMax"),  p.f("fGustRiseScalar"),    p.f("fGustFallScalar")};
}

static SpeedTreeWind8 readWind8(const Obj& p) {
    SpeedTreeWind8 w;
    w.gust = readGust(p);
    w.globalHeight = p.f("fGlobalHeight");
    w.fullBranchMove = p.f("fFullBranchMove");
    w.fullRipple = p.f("fFullRipple");
    w.boundsMin = p.vec3("vBoundingBoxMin");
    w.boundsMax = p.vec3("vBoundingBoxMax");
    w.refreshSecondary = p.f("fRefreshSecondary");
    w.unknown76 = p.f("unk_fbebc6e");
    w.branchStretch = p.f("fBranchStretch");
    w.shimmer = p.f("fShimmer");
    for (auto [field, level] : {std::pair{"sShared", &w.shared}, std::pair{"sBranch", &w.branch}}) {
        Obj l = p.obj(field, "SpeedTree8BranchWindLevel");
        readCurve(l, "afFrequency", level->frequency);
        readCurve(l, "afBend", level->bend);
        readCurve(l, "afTurbulence", level->turbulence);
        readCurve(l, "afFlexibility", level->flexibility);
        level->turbulenceIndependence = l.f("fTurbulenceIndependence");
    }
    Obj r = p.obj("sRipple", "SpeedTree8RippleGroup");
    readCurve(r, "afBend", w.ripple.bend);
    readCurve(r, "afTurbulenceFrequency", w.ripple.turbulenceFrequency);
    readCurve(r, "afTurbulence", w.ripple.turbulence);
    w.ripple.turbulenceIndependence = r.f("fTurbulenceIndependence");
    w.isGrass = p.f("fIsGrass");
    return w;
}

static SpeedTreeWind9 readWind9(const Obj& p) {
    SpeedTreeWind9 w;
    w.gust = readGust(p);
    w.boundsMin = p.vec3("vBoundingBoxMin");
    w.boundsMax = p.vec3("vBoundingBoxMax");
    w.unknown60 = p.f("unk_a966ba1");
    w.unknown64 = p.f("unk_9f57522");
    for (auto [field, level] : {std::pair{"sShared", &w.shared}, std::pair{"sBranch1", &w.branch1},
                                std::pair{"sBranch2", &w.branch2}}) {
        Obj l = p.obj(field, "SpeedTree9BranchWindLevel");
        readCurve(l, "afBend", level->bend);
        readCurve(l, "afOscillation", level->oscillation);
        readCurve(l, "afSpeed", level->speed);
        readCurve(l, "afTurbulence", level->turbulence);
        readCurve(l, "afFlexibility", level->flexibility);
        level->independence = l.f("fIndependence");
    }
    Obj r = p.obj("sRipple", "SpeedTree9RippleGroup");
    readCurve(r, "afPlanar", w.ripple.planar);
    readCurve(r, "afDirectional", w.ripple.directional);
    readCurve(r, "afSpeed", w.ripple.speed);
    readCurve(r, "afFlexibility", w.ripple.flexibility);
    w.ripple.independence = r.f("fIndependence");
    w.ripple.shimmer = r.f("fShimmer");
    w.unknown1608 = p.f("unk_96a49a4");
    const char* const enabled[] = {"bDoShared", "bDoBranch1", "bDoBranch2", "bDoRipple", "bDoShimmer"};
    for (size_t i = 0; i < w.enabled.size(); ++i)
        w.enabled[i] = static_cast<i32>(p.i(enabled[i]));
    w.unknown1632 = static_cast<i32>(p.i("unk_5a3c411"));
    w.windIndependence = p.f("fWindIndependence");
    return w;
}

static SpeedTreeWind readSpeedTreeWind(const Obj& root, views::Issues& issues) {
    std::span<const SnoValue> const list = root.list("ptSpeedTreeWind");
    if (list.empty())
        return {};
    if (list.size() > 1)
        issues.add("an appearance holds " + std::to_string(list.size()) + " SpeedTree winds, the first is read");
    // The element is polymorphic: dwType names its type.
    u32 const type = Obj(&list[0], "SpeedTreeWindBase", issues).u("dwType");
    switch (type) {
    case hashTypeName("SpeedTreeWind8"):
        return readWind8(Obj(&list[0], "SpeedTreeWind8", issues).obj("tParams", "SpeedTreeWind8Params"));
    case hashTypeName("SpeedTreeWind9"):
        return readWind9(Obj(&list[0], "SpeedTreeWind9", issues).obj("tParams", "SpeedTreeWind9Params"));
    default:
        issues.add("SpeedTree wind subtype " + views::subtypeName(type) + " is not read");
        return {};
    }
}

std::optional<Appearance> readAppearance(const Game&, std::shared_ptr<const SnoFile> file,
                                         std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "AppearanceDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Appearance out;
    out.snoId = file->snoId;
    out.flags = root.u("dwFlags");
    Obj st = root.obj("tStructure", "AppearanceDefinition.tStructure");
    out.structureFlags = st.u("dwFlags");
    out.bounds = st.aabb("aabbBounds");
    out.sphere = st.sphere("wsBounds");
    for (const SnoValue& v : st.list("ptChunks"))
        out.chunks.push_back(readChunk(Obj(&v, "Chunk", issues)));
    std::span<const SnoValue> const boneData = st.list("ptBoneData");
    if (!boneData.empty())
        out.skeleton = readSkeleton(Obj(&boneData[0], "BoneData", issues));
    for (const SnoValue& v : st.list("ptCollisionCapsules"))
        out.collisionCapsules.push_back(readCollisionCapsule(Obj(&v, "CollisionCapsule", issues)));

    for (const SnoValue& v : root.list("ptAppearanceLooks"))
        out.looks.push_back(Obj(&v, "AppearanceLook", issues).u("szLookName"));
    for (const SnoValue& v : root.list("ptAppearanceMaterials")) {
        Obj m(&v, "AppearanceMaterial", issues);
        AppearanceMaterial am;
        am.hash = m.u("dwMaterialHash");
        am.personaMaterial = m.b("fPersonaMaterial");
        am.persona = static_cast<u8>(m.i("dwPersona"));
        for (const SnoValue& s : m.list("ptSOAs"))
            am.looks.push_back(readLookMaterial(Obj(&s, "SubObjectAppearance", issues)));
        if (am.looks.size() != out.looks.size())
            issues.add("a material has " + std::to_string(am.looks.size()) + " looks, the appearance " +
                       std::to_string(out.looks.size()));
        out.materials.push_back(std::move(am));
    }
    for (const SnoValue& v : root.list("arLookVariantMap")) {
        Obj m(&v, "LookVariantMap", issues);
        LookVariantMap map;
        map.lookVariant = m.u("dwLookVariant");
        for (const SnoValue& o : m.list("arLookVariantOverrides")) {
            Obj ov(&o, "LookVariantOverride", issues);
            map.overrides.emplace_back(ov.obj("tBaseLook", "LookLink").u("dwLookHash"),
                                       ov.obj("tOverrideLook", "LookLink").u("dwLookHash"));
        }
        out.lookVariants.push_back(std::move(map));
    }
    out.lookVariant = root.u("dwLookVariant", 0xFFFFFFFFu);
    out.speedTreeWind = readSpeedTreeWind(root, issues);
    out.file = std::move(file);
    return out;
}

size_t Appearance::findLook(u32 hash) const {
    for (size_t i = 0; i < looks.size(); ++i)
        if (looks[i] == hash)
            return i;
    if (!looks.empty()) {
        u32 const qualified = looks[0] * 33u + static_cast<u32>(':') + hash;
        for (size_t i = 0; i < looks.size(); ++i)
            if (looks[i] == qualified)
                return i;
    }
    return 0;
}

const LookMaterial* Appearance::lookMaterial(const SubObject& so, size_t look) const {
    if (so.materialIndex < 0 || static_cast<size_t>(so.materialIndex) >= materials.size())
        return nullptr;
    const auto& entries = materials[so.materialIndex].looks;
    return look < entries.size() ? &entries[look] : nullptr;
}

} // namespace whiteout::sno::d4
