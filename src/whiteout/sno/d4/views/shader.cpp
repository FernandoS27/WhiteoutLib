// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include <whiteout/sno/d4/game.h>
#include <whiteout/sno/d4/material.h>
#include <whiteout/sno/d4/shader.h>
#include <whiteout/sno/sno_reader.h>

#include <cstring>

namespace whiteout::sno::d4 {

using views::Obj;

std::optional<ShaderMap> readShaderMap(const Game& game, std::shared_ptr<const SnoFile> file,
                                       std::vector<std::string>* issueList) {
    (void)game;
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "ShaderMapDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    ShaderMap out;
    out.snoId = file->snoId;
    // The tag map holds only the roles a map sets.
    Obj fields = root.obj("hOptionalShaderMapFields", "ShaderMapDefinitionOptionalFieldMapDefaults");
    const auto role = [&](const char* name) {
        const SnoValue* v = fields.valid() ? fields.opt(name) : nullptr;
        return v ? views::refId(*v) : -1;
    };
    out.medium = role("snoMedDefault");
    out.minimum = role("snoMinDefault");
    out.high = role("snoHighDefault");
    out.fur = role("snoFur");
    out.disableEffects = root.b("bDisableShaderEffects");
    for (const SnoValue& v : root.list("arShaderOverrides")) {
        Obj o(&v, "ShaderOverride", issues);
        out.overrides.push_back({o.u("dwShaderMapOverride"), o.sno("snoMedDefault"), o.sno("snoFur")});
    }
    return out;
}

static RenderState readState(const Obj& p) {
    RenderState s;
    s.sortPriorityOffset = static_cast<i32>(p.i("nSortPriorityOffset"));
    s.cull = static_cast<i32>(p.i("eCullMode"));
    s.depthWrite = p.b("fZBufferWriteEnable");
    s.depthFunc = static_cast<i32>(p.i("eZBufferCompareFunc"));
    s.depthBias = p.f("flZBias");
    s.slopeBias = p.f("flZSlopeScaleBias");
    s.alphaTest = p.b("fAlphaTestEnable");
    s.alphaFunc = static_cast<i32>(p.i("eAlphaTestCompareFunc"));
    s.alphaRef = static_cast<u8>(p.i("bAlphaTestRefValue"));
    for (const SnoValue& v : p.list("arAlphaBlend")) {
        Obj b(&v, "AlphaBlendFactors", p.issues());
        BlendTarget t;
        t.enable = b.b("fAlphaBlendEnable");
        t.op = static_cast<i32>(b.i("eBlendOp"));
        t.src = static_cast<i32>(b.i("eSrcBlendFactor"));
        t.dst = static_cast<i32>(b.i("eDestBlendFactor"));
        t.separateAlpha = b.b("fSeparateAlphaBlendEnable");
        t.opAlpha = static_cast<i32>(b.i("eBlendOpAlpha"));
        t.srcAlpha = static_cast<i32>(b.i("eSrcBlendFactorAlpha"));
        t.dstAlpha = static_cast<i32>(b.i("eDestBlendFactorAlpha"));
        t.writeMask = static_cast<u8>((b.b("fRWriteEnable") ? 1 : 0) | (b.b("fGWriteEnable") ? 2 : 0) |
                                      (b.b("fBWriteEnable") ? 4 : 0) | (b.b("fAWriteEnable") ? 8 : 0));
        s.blend.push_back(t);
    }
    const Obj st = p.obj("tStencilParams", "StencilParams");
    s.stencil.enable = st.b("fStencilBufferEnable");
    s.stencil.ref = static_cast<u8>(st.u("dwStencilBufferRefValue"));
    s.stencil.readMask = static_cast<u8>(st.u("dwStencilReadMask"));
    s.stencil.writeMask = static_cast<u8>(st.u("dwStencilWriteMask"));
    const auto face = [&](const char* func, const char* fail, const char* depthFail, const char* pass) {
        return StencilFace{static_cast<i32>(st.i(func)), static_cast<i32>(st.i(fail)), static_cast<i32>(st.i(depthFail)),
                           static_cast<i32>(st.i(pass))};
    };
    s.stencil.front = face("eFrontStencilBufferCompareFunc", "eFrontStencilOpFail", "eFrontStencilOpZFail",
                           "eFrontStencilOpPass");
    s.stencil.back = face("eBackStencilBufferCompareFunc", "eBackStencilOpFail", "eBackStencilOpZFail",
                          "eBackStencilOpPass");
    return s;
}

static ShaderPass readPass(const Game& game, const Obj& p) {
    ShaderPass out;
    out.layer = static_cast<i32>(p.i("eRenderLayer"));
    out.shaderEffect = p.sno("snoShaderEffect");
    out.state = readState(p.obj("tRenderParams", "RenderParams"));
    out.flags = p.u("dwFlags");
    std::vector<u32> const flags = p.uints("dwShaderPermFlags");
    std::span<const SnoValue> const perms = p.list("ptPerms");
    if (flags.size() != perms.size())
        p.issues().add("a shader pass lists " + std::to_string(flags.size()) + " permutation flags for " +
                       std::to_string(perms.size()) + " permutations");
    for (size_t i = 0; i < perms.size(); ++i) {
        Obj perm(&perms[i], "ShaderPermutation", p.issues());
        ShaderPerm sp;
        sp.flags = i < flags.size() ? flags[i] : 0u;
        sp.uvSlots = perm.ints("unk_e3331b5");
        sp.flipbookSlots = perm.ints("unk_a2b58a8");
        std::span<const SnoValue> const programs = perm.list("tPrograms");
        for (size_t k = 0; k < programs.size() && k < sp.programs.size(); ++k) {
            Obj prog(&programs[k], "ShaderPermShaderProgram", p.issues());
            sp.programs[k].slots = prog.ints("ptResourceSlot");
            sp.programs[k].samplers = prog.ints("unk_d4d5dbb");
        }
        out.perms.push_back(std::move(sp));
    }
    for (const SnoValue& v : p.list("tUsedScalarMaterialValues")) {
        Obj u(&v, "MaterialScalarValuesUsed", p.issues());
        UsedValue uv;
        uv.value = u.sno("snoMaterialValue");
        uv.name = views::nameOf(game, uv.value);
        uv.defaultValue = {u.f("flDefaultValue"), 0.f, 0.f, 0.f};
        out.scalars.push_back(std::move(uv));
    }
    for (const SnoValue& v : p.list("tUsedVectorMaterialValues")) {
        Obj u(&v, "MaterialVectorValuesUsed", p.issues());
        UsedValue uv;
        uv.value = u.sno("snoMaterialValue");
        uv.name = views::nameOf(game, uv.value);
        uv.defaultValue = u.vec4("vDefaultValue");
        out.vectors.push_back(std::move(uv));
    }
    for (const SnoValue& v : p.list("tUsedStaticBranchMaterialValues")) {
        Obj u(&v, "StaticBranchMaterialValuesUsed", p.issues());
        StaticBranch b;
        b.value = u.sno("snoMaterialValue");
        b.name = views::nameOf(game, b.value);
        b.bitOffset = static_cast<i32>(u.i("nBitOffset"));
        b.positions = u.floats("ptBitRangePositions");
        b.defaultValue = u.f("flDefaultValue");
        out.staticBranches.push_back(std::move(b));
    }
    for (const SnoValue& v : p.list("tDefaultTextures")) {
        Obj t(&v, "DefaultTextureInfo", p.issues());
        out.defaultTextures.push_back({static_cast<i32>(t.i("eShaderTex")), t.sno("snoTexture")});
    }
    for (const SnoValue& v : p.list("pBBEFormulas")) {
        Obj f(&v, "ShaderNodeBBEFormula", p.issues());
        out.bbeFormulas.push_back({f.u("dwFormulaHash"), f.b("bEvaluateOnce")});
    }
    return out;
}

std::optional<Shader> readShader(const Game& game, std::shared_ptr<const SnoFile> file,
                                 std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    Obj root = views::rootOf(file.get(), "ShaderDefinition", issues);
    if (!root.valid())
        return std::nullopt;

    Shader out;
    out.snoId = file->snoId;
    out.renderLayers = root.u("dwRenderLayers");
    for (const SnoValue& v : root.list("ptPasses"))
        out.passes.push_back(readPass(game, Obj(&v, "RenderPass", issues)));
    out.refusesEffects = root.i("unk_2f4ebc8") != 0;
    for (const SnoValue& v : root.list("arDisabledShaderFX"))
        out.disabledEffects.push_back(Obj(&v, "ShaderFXEntry", issues).u("dwShaderMapOverride"));
    for (const SnoValue& v : root.list("arRemappedShaderFX")) {
        Obj r(&v, "ShaderFXRemapEntry", issues);
        out.remappedEffects.emplace_back(r.u("dwSourceShaderMapOverride"), r.sno("snoTargetShaderFX"));
    }
    return out;
}

std::vector<ScalarFormula> readScalarFormulas(const Game& game, std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    const TocEntry* entry = game.find(SnoGroup::Global, "globals");
    std::shared_ptr<const SnoFile> file = entry ? game.parse(entry->snoId, issueList) : nullptr;
    Obj root = views::rootOf(file.get(), "GlobalDefinition", issues);
    std::vector<ScalarFormula> out;
    if (!root.valid())
        return out;
    // The content is polymorphic: dwType names each element's type.
    for (const SnoValue& c : root.list("ptContent")) {
        if (Obj(&c, "GlobalBase", issues).u("dwType") != hashTypeName("GlobalData"))
            continue;
        for (const SnoValue& v : Obj(&c, "GlobalData", issues).list("tScalarFormulas")) {
            Obj f(&v, "ScalarFunctionFormula", issues);
            out.push_back({f.u("szName"), f.f("flDefaultValue")});
        }
    }
    if (out.empty())
        issues.add("the globals hold no scalar formulas");
    return out;
}

std::optional<AvRenderSettings> readAvRenderSettings(const Game& game, std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    const TocEntry* entry = game.find(SnoGroup::Global, "av");
    std::shared_ptr<const SnoFile> file = entry ? game.parse(entry->snoId, issueList) : nullptr;
    Obj root = views::rootOf(file.get(), "GlobalDefinition", issues);
    if (root.valid()) {
        for (const SnoValue& c : root.list("ptContent")) {
            if (Obj(&c, "GlobalBase", issues).u("dwType") != hashTypeName("GlobalAVData"))
                continue;
            Obj av(&c, "GlobalAVData", issues);
            AvRenderSettings out;
            out.taaOpaque = av.f("unk_25055f1");
            out.taaTransparent = av.f("unk_808753f");
            out.hairAlbedo = {av.f("unk_c393e43"), av.f("unk_5149854"), av.f("unk_83c9b2a"), av.f("unk_8e6396a")};
            out.hairRim = {av.f("unk_922b1da"), av.f("unk_b08e030"), av.f("unk_26ab22f"), av.f("unk_55f065")};
            out.hairScatter = {av.f("unk_c8a3761"), av.f("unk_e661bd7")};
            out.translucencyNormalOffset = av.f("flTranslucencyNormalOffset");
            return out;
        }
    }
    issues.add("the globals hold no GlobalAVData");
    return std::nullopt;
}

std::vector<ShaderMapOverrideDef> readShaderMapOverrides(const Game& game, std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    const TocEntry* entry = game.find(SnoGroup::Global, "globals");
    std::shared_ptr<const SnoFile> file = entry ? game.parse(entry->snoId, issueList) : nullptr;
    Obj root = views::rootOf(file.get(), "GlobalDefinition", issues);
    std::vector<ShaderMapOverrideDef> out;
    if (!root.valid())
        return out;
    for (const SnoValue& c : root.list("ptContent")) {
        if (Obj(&c, "GlobalBase", issues).u("dwType") != hashTypeName("GlobalData"))
            continue;
        for (const SnoValue& v : Obj(&c, "GlobalData", issues).list("arShaderMapOverrides")) {
            Obj o(&v, "ShaderMapOverride", issues);
            ShaderMapOverrideDef d;
            d.value = o.u("dwValue");
            d.sortPriority = static_cast<i32>(o.i("nSortPriority"));
            d.persistsOnDeath = o.b("bPersistsOnDeath");
            d.hideAppearanceVfx = o.b("bHideAppearanceVFX");
            Obj fields = o.obj("hOptionalShaderMapOverrideFields", "ShaderMapOverrideOptionalFieldMapDefaults");
            if (const SnoValue* fx = fields.valid() ? fields.opt("snoShaderEffect") : nullptr) {
                d.hasEffect = true;
                d.shaderEffect = views::refId(*fx);
            }
            out.push_back(d);
        }
    }
    if (out.empty())
        issues.add("the globals hold no shader-map states");
    return out;
}

std::span<const u8> shaderProgram(const SnoFile& file, size_t pass, size_t perm, u32 stage) {
    const SnoValue* blob = file.root.field("pShaderData");
    if (!blob || !blob->isArray() || !blob->asArray().isByte() || stage >= 4)
        return {};
    const std::span<const u8> b = blob->asArray().asByteData();
    const auto rd32 = [&](size_t at) -> std::optional<u32> {
        if (at + 4 > b.size())
            return std::nullopt;
        u32 v;
        std::memcpy(&v, &b[at], 4);
        return v;
    };
    const auto count = rd32(8 * pass), table = rd32(8 * pass + 4);
    if (!count || !table || perm >= *count)
        return {};
    const size_t entry = *table + 16 * (stage + 4 * perm);
    const auto off = rd32(entry), size = rd32(entry + 4);
    if (!off || !size || *size == 0 || u64(*off) + *size > b.size())
        return {};
    const std::span<const u8> program = b.subspan(*off, *size);
    if (program.size() >= 60 && std::memcmp(&program[56], "DXBC", 4) == 0)
        return program.subspan(56);
    if (program.size() >= 4 && std::memcmp(program.data(), "DXBC", 4) == 0)
        return program;
    return {};
}

const ShaderPerm* ShaderPass::perm(u32 wanted) const {
    for (const ShaderPerm& p : perms)
        if (p.flags == wanted)
            return &p;
    return nullptr;
}

i32 ShaderPass::defaultTexture(i32 slot) const {
    for (const DefaultTexture& t : defaultTextures)
        if (t.slot == slot)
            return t.texture;
    return -1;
}

i32 textureFor(const Material& material, const ShaderPass& pass, i32 slot) {
    if (const MaterialTexture* t = material.texture(slot); t && t->texture >= 0)
        return t->texture;
    return pass.defaultTexture(slot);
}

static const MaterialValue* materialValue(const Material& material, i32 snoId) {
    for (const MaterialValue& v : material.values)
        if (v.snoId == snoId)
            return &v;
    return nullptr;
}

std::optional<Vector4f> valueFor(const Material& material, const ShaderPass& pass, std::string_view name) {
    if (const MaterialValue* v = material.value(name))
        return v->value;
    for (const auto* list : {&pass.scalars, &pass.vectors})
        for (const UsedValue& u : *list)
            if (u.name == name)
                return u.defaultValue;
    for (const StaticBranch& b : pass.staticBranches)
        if (b.name == name)
            return Vector4f{b.defaultValue, 0.f, 0.f, 0.f};
    return std::nullopt;
}

bool isEngineBranch(std::string_view name) {
    // SnoShader_BuildPassEngineBranchInfo (0x140E65890).
    for (std::string_view e : {"Low Quality", "Use Wetness", "Use Snowiness", "isElite", "ST Wind LOD", "Has Ocean",
                               "pigment scalar", "color"})
        if (name == e)
            return true;
    return false;
}

u32 permutationFlags(const Material& material, const ShaderPass& pass, u32 engineBits) {
    u32 flags = engineBits;
    for (const StaticBranch& b : pass.staticBranches) {
        f32 value = b.defaultValue;
        if (isEngineBranch(b.name))
            value = 0.f;
        else if (const MaterialValue* v = materialValue(material, b.value))
            value = v->value.x;
        u32 idx = 0;
        if (b.positions.empty()) {
            idx = value != 0.f ? 1u : 0u;
        } else {
            for (size_t r = 0; r < b.positions.size(); ++r)
                if (value == b.positions[r]) {
                    idx = static_cast<u32>(r);
                    break;
                }
        }
        flags |= idx << b.bitOffset;
    }
    return flags;
}

std::array<Vector3f, 2> uvMatrix(const MaterialTexture& texture) {
    // sub_140D56E20, at rest: the first layer's scale, and a translation
    // layer's initial offset, which sub_140D55F20 divides by the scale first.
    std::array<Vector3f, 2> m{Vector3f{1.f, 0.f, 0.f}, Vector3f{0.f, 1.f, 0.f}};
    if (texture.animation.empty())
        return m;
    const TexAnimLayer& a = texture.animation.front();
    switch (a.kind) {
    case TexAnimKind::Scale:
        m[0].x = a.uScale;
        m[1].y = a.vScale;
        break;
    case TexAnimKind::Translation:
        m[0] = {a.uScale, 0.f, a.uInitial};
        m[1] = {0.f, a.vScale, a.vInitial};
        break;
    case TexAnimKind::TranslationCurve:
        m[0].x = a.uScale;
        m[1].y = a.vScale;
        break;
    default:
        break;
    }
    return m;
}

} // namespace whiteout::sno::d4
