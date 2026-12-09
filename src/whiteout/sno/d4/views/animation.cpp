// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include <whiteout/sno/d4/animation.h>

#include <mutex>

namespace whiteout::sno::d4 {

using views::Obj;

struct Animation::Cache {
    std::mutex mutex;
    std::vector<std::shared_ptr<const DecodedCurves>> curves;
    std::vector<bool> tried;
};

static std::vector<std::span<const u8>> blobs(const Obj& data, const char* field) {
    std::vector<std::span<const u8>> out;
    for (const SnoValue& v : data.list(field))
        out.push_back(Obj(&v, "AnimCurve", data.issues()).bytes("ptKeysComp"));
    return out;
}

static Permutation readPermutation(const Obj& p) {
    Permutation out;
    out.id = p.u("uID");
    out.flags = p.u("dwFlags");
    out.fps = p.f("flFrameRate", 30.f);
    out.blendTime = p.f("dwBlendTime");
    out.blendOutTime = p.f("flBlendOutOverrideTime");
    out.blendCurve = static_cast<i32>(p.i("eBlendCurve"));
    out.weight = p.u("dwWeight");
    out.speed = p.range("tSpeedMultRange");
    out.noRestartBlend = p.i("unk_536659a") != 0;
    out.boneCount = static_cast<i32>(p.i("nBoneCount"));
    out.phaseName = p.u("tPhaseName");
    out.phasePlaybackMode = static_cast<i32>(p.i("ePhasePlaybackMode"));
    out.keyframeCount = static_cast<i32>(p.i("nKeyframeCount"));
    out.group = static_cast<u8>(p.i("nPermutationGroup"));
    out.effectGroup = p.sno("snoEffectGroup");
    out.effectGroupUntracked = p.b("bEffectGroupUntracked");
    out.hardpointLink = p.link("tHardpointLink");
    out.avgVelocity = p.vec3("wvAvgVel");
    out.initialOffset = p.prs("transInitialOffset");

    std::span<const SnoValue> const payload = p.list("ptPayloadData");
    if (payload.empty())
        return out;
    Obj data(&payload[0], "AnimPayloadData", p.issues());
    for (const SnoValue& v : data.list("ptBoneNames"))
        out.boneHashes.push_back(Obj(&v, "BoneName", p.issues()).u("szName"));
    out.nonlinearOffset = data.vec3s("pwvNonlinearOffset");
    out.facingYaw = data.floats("pflFacingYaw");
    out.rootScale = data.floats("pflRootScale");
    std::vector<std::span<const u8>> const t = blobs(data, "ptTranslationCurves");
    std::vector<std::span<const u8>> const r = blobs(data, "ptRotationCurves");
    std::vector<std::span<const u8>> const s = blobs(data, "ptScaleCurves");
    out.curves.resize(out.boneHashes.size());
    for (size_t i = 0; i < out.curves.size(); ++i) {
        if (i < t.size())
            out.curves[i].translation = t[i];
        if (i < r.size())
            out.curves[i].rotation = r[i];
        if (i < s.size())
            out.curves[i].scale = s[i];
    }
    out.scaleTable = !s.empty();
    if (t.size() != out.boneHashes.size() || r.size() != out.boneHashes.size())
        p.issues().add("a permutation's curves do not match its bones");
    return out;
}

std::optional<Animation> readAnimation(const Game&, std::shared_ptr<const SnoFile> file,
                                       std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "AnimationDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Animation out;
    out.snoId = file->snoId;
    out.flags = root.u("dwFlags");
    out.playbackMode = static_cast<i32>(root.i("ePlaybackMode"));
    out.selectionOrder = static_cast<i32>(root.i("eSelectionOrder"));
    out.alternates = root.b("bAlternatesAnims");
    out.noReplayBlend = root.i("unk_ba85a8e") != 0;
    out.appearance = root.sno("snoAppearance");
    for (const SnoValue& v : root.list("ptPermutations"))
        out.permutations.push_back(readPermutation(Obj(&v, "AnimPermutation", issues)));
    out.permutationIndices = root.ints("arPermutationIndices");
    out.hasPermutationGroups = root.b("bHasPermutationGroups");
    out.cache = std::make_shared<Animation::Cache>();
    out.cache->curves.resize(out.permutations.size());
    out.cache->tried.resize(out.permutations.size());
    out.file = std::move(file);
    return out;
}

std::shared_ptr<const DecodedCurves> Animation::curves(size_t permutation, std::vector<std::string>* issues) const {
    if (!cache || permutation >= permutations.size())
        return nullptr;
    std::lock_guard lock(cache->mutex);
    if (!cache->tried[permutation]) {
        cache->tried[permutation] = true;
        if (auto decoded = decodeCurves(permutations[permutation], issues))
            cache->curves[permutation] = std::make_shared<const DecodedCurves>(std::move(*decoded));
    }
    return cache->curves[permutation];
}

} // namespace whiteout::sno::d4
