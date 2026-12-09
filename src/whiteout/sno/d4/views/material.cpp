// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include <whiteout/sno/d4/material.h>

namespace whiteout::sno::d4 {

using views::Obj;

static FrameAnim readFrameAnim(const Obj& f) {
    FrameAnim out;
    if (!f.valid())
        return out;
    out.playbackMode = static_cast<i32>(f.i("ePlaybackMode"));
    out.frameRate = f.range("tFrameRateRange");
    out.startFrame = f.range("tStartFrameRange");
    out.randomSeed = f.u("dwFrameRandomSeed");
    out.delay = f.range("tAnimationDelayRange");
    out.overLife = f.i("unk_ca71af4") != 0;
    return out;
}

static TexAnimLayer readTexAnim(const SnoValue& v, views::Issues& issues) {
    TexAnimLayer out;
    Obj a(&v, "TexAnim", issues);
    out.type = a.u("dwType");
    out.uScale = a.f("flUScale", 1.f);
    out.vScale = a.f("flVScale", 1.f);
    switch (out.type) {
    case hashTypeName("TexAnim"):
        out.kind = TexAnimKind::Scale;
        break;
    case hashTypeName("TexAnimFrameByFrame"):
        out.kind = TexAnimKind::FrameByFrame;
        out.frames = readFrameAnim(a.obj("tFrameAnim", "FrameAnim"));
        out.scaleUVsToFrame = a.b("fScaleUVsToFrame");
        break;
    case hashTypeName("TexAnimFrameByFrameCurve"):
        out.kind = TexAnimKind::FrameByFrameCurve;
        out.frames = readFrameAnim(a.obj("tFrameAnim", "FrameAnim"));
        out.framesOverTime = a.path("pathFramesOverTime");
        out.duration = a.range("tDuration");
        out.scaleUVsToFrame = a.b("fScaleUVsToFrame");
        break;
    case hashTypeName("TexAnimTranslation"):
        out.kind = TexAnimKind::Translation;
        out.uInitial = a.f("flUTransInitial");
        out.uRange = a.range("unk_803e8a7");
        out.uVelocityScalar = a.scalar("tUTransVelScalar");
        out.vInitial = a.f("flVTransInitial");
        out.vRange = a.range("unk_42b1708");
        out.vVelocityScalar = a.scalar("tVTransVelScalar");
        out.pinTranslation = static_cast<i32>(a.i("ePinTranslation"));
        out.orderOperation = static_cast<i32>(a.i("eOrderOperation"));
        out.uSeed = a.u("dwURandomSeed");
        out.vSeed = a.u("dwVRandomSeed");
        out.animFlags = a.u("dwAnimFlags");
        out.rotationRange = a.range("unk_e5b0c7f");
        out.offset = {a.f("fXOffset"), a.f("fYOffset")};
        out.rotationInitial = a.f("aRotationInitial");
        out.rotationSeed = a.u("dwRotationRandomSeed");
        out.uScaleScalar = a.scalar("tUScaleScalar");
        out.vScaleScalar = a.scalar("tVScaleScalar");
        break;
    case hashTypeName("TexAnimTranslationCurve"):
        out.kind = TexAnimKind::TranslationCurve;
        out.pathU = a.path("pathU");
        out.pathV = a.path("pathV");
        out.animFlags = a.u("dwAnimFlags");
        out.uScaleScalar = a.scalar("tUScaleScalar");
        out.vScaleScalar = a.scalar("tVScaleScalar");
        break;
    default:
        out.kind = TexAnimKind::Unknown;
        issues.add("texture animation subtype " + views::subtypeName(out.type) + " is not read");
        break;
    }
    return out;
}

/// One `ptRunTimeMaterialValues` entry's scalar or vector values.
static void readValues(const Game& game, const Obj& set, bool vector, std::vector<MaterialValue>& out) {
    std::span<const SnoValue> const graphs = set.list(vector ? "arMaterialVectorGraphs" : "arMaterialScalarGraphs");
    for (const SnoValue& v : set.list(vector ? "arMaterialVectorValues" : "arMaterialScalarValues")) {
        Obj t = Obj(&v, "MaterialValueEntry", set.issues()).obj("tValue", "MaterialValueEntry.tValue");
        MaterialValue mv;
        mv.snoId = t.sno("snoMaterialValue");
        mv.name = views::nameOf(game, mv.snoId);
        mv.vector = vector;
        mv.value = vector ? t.vec4("value") : Vector4f{t.f("value"), 0.f, 0.f, 0.f};
        mv.lightGroup = static_cast<i32>(t.i("eLightGroup"));
        i64 const graph = t.i("nPathValGraphIndex", -1);
        if (graph >= 0 && static_cast<size_t>(graph) < graphs.size())
            mv.graph = Obj(&graphs[graph], "MaterialGraph", set.issues()).path("pathValGraph");
        else if (graph >= 0)
            set.issues().add("a material value's graph index is out of range");
        out.push_back(std::move(mv));
    }
}

std::optional<Material> readMaterial(const Game& game, std::shared_ptr<const SnoFile> file,
                                     std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "MaterialDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Material out;
    out.snoId = file->snoId;
    out.flags = root.u("dwFlags");
    Obj uber = root.obj("tUberMaterial", "UberMaterial");
    out.shaderMap = uber.sno("snoShaderMap");
    out.valueSetOverride = uber.sno("snoMaterialValueSetOverride");
    out.sortPriority = static_cast<i32>(uber.obj("mat", "Material").i("nSortPri"));
    for (const SnoValue& v : uber.list("ptMatTexList")) {
        Obj e(&v, "MaterialTextureEntry", issues);
        Obj t = e.obj("tMatTex", "MaterialTexture");
        MaterialTexture mt;
        mt.slot = static_cast<i32>(e.i("eShaderTex"));
        mt.texture = t.sno("snoTex");
        for (const SnoValue& a : t.list("ptTexAnim"))
            mt.animation.push_back(readTexAnim(a, issues));
        mt.animStateIndex = static_cast<i32>(t.i("nTexAnimStateIndex", -1));
        out.textures.push_back(std::move(mt));
    }
    for (const SnoValue& v : uber.list("ptRunTimeMaterialValues")) {
        Obj set(&v, "RunTimeMaterialValues", issues);
        readValues(game, set, false, out.values);
        readValues(game, set, true, out.values);
    }
    out.texAnimStateCount = static_cast<i32>(uber.i("nTexAnimStateCount"));
    out.surface = root.sno("snoSurface");
    out.duration = root.f("flDuration");
    out.outroDuration = root.f("tOutroDuration");
    const std::vector<i32> detail = root.obj("tFxAnimatedInfluences", "FxAnimatedInfluences").ints("eIndices");
    for (size_t i = 0; i < detail.size() && i < out.detailMaps.size(); ++i)
        out.detailMaps[i] = detail[i];
    out.paths = root.paths();
    return out;
}

} // namespace whiteout::sno::d4
