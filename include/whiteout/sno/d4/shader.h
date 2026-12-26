// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// A Diablo IV shader map (`.shm`) and shader (`.shd`): which program draws a
/// material, and what that program's pass reads and how it blends. With a
/// Material, the textures, values and permutation a draw would use.

#include <whiteout/sno/d4/common.h>

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whiteout::sno {
struct SnoFile;
}

namespace whiteout::sno::d4 {

class Game;
struct Material;
struct MaterialTexture;

/// `arShaderOverrides`: the shaders a gameplay state (`dwShaderMapOverride`) swaps in.
struct ShaderOverride {
    u32 id = 0;
    i32 medium = -1;
    i32 fur = -1;
};

struct ShaderMap {
    i32 snoId = -1;
    /// `hOptionalShaderMapFields.snoMedDefault`: the shader a viewer draws.
    i32 medium = -1;
    i32 minimum = -1, high = -1;
    i32 fur = -1; ///< Fur shells
    bool disableEffects = false; ///< `bDisableShaderEffects`: no state's ShaderFX reaches it
    std::vector<ShaderOverride> overrides;
};

/// One `arAlphaBlend` target. Factors are the game's enum (D3D12's plus one,
/// 11 and 12 the blend factor); ops are D3D12's.
struct BlendTarget {
    bool enable = false;
    i32 op = 1, src = 2, dst = 1;
    bool separateAlpha = false;
    i32 opAlpha = 1, srcAlpha = 2, dstAlpha = 1;
    u8 writeMask = 0xF; ///< R, G, B, A in bits 0..3
};

/// One face of `tStencilParams`, in D3D12's enums.
struct StencilFace {
    i32 func = 8; ///< ALWAYS
    i32 fail = 1, depthFail = 1, pass = 1; ///< KEEP
};

/// `tStencilParams`.
struct StencilState {
    bool enable = false;
    u8 ref = 0, readMask = 0xFF, writeMask = 0xFF;
    StencilFace front, back;
};

/// `tRenderParams`.
struct RenderState {
    i32 sortPriorityOffset = 0; ///< `nSortPriorityOffset`, added to the material's `nSortPri`
    i32 cull = 0;      ///< `eCullMode`
    bool depthWrite = true;
    i32 depthFunc = 0; ///< `eZBufferCompareFunc`
    f32 depthBias = 0.f, slopeBias = 0.f;
    bool alphaTest = false;
    i32 alphaFunc = 0; ///< `eAlphaTestCompareFunc`, D3D12's
    u8 alphaRef = 0;
    std::vector<BlendTarget> blend;
    StencilState stencil;
};

/// A scalar or vector the pass reads, with the shader's default (a scalar in x).
struct UsedValue {
    i32 value = -1; ///< The MaterialValue
    std::string name;
    Vector4f defaultValue{0.f, 0.f, 0.f, 0.f};
};

/// `tUsedStaticBranchMaterialValues`: a value that picks a permutation.
struct StaticBranch {
    i32 value = -1;
    std::string name;
    i32 bitOffset = 0;
    std::vector<f32> positions; ///< Empty: the bit is value != 0
    f32 defaultValue = 0.f;
};

/// One program of a permutation: the texture slots it reads in t-register
/// order and its samplers in s-register order.
struct ShaderProgram {
    std::vector<i32> slots;
    std::vector<i32> samplers;
};

struct ShaderPerm {
    u32 flags = 0; ///< `dwShaderPermFlags`
    /// `unk_e3331b5`: the slots whose UV matrices the vertex program applies;
    /// entry k is CBMatTex rows 4k and 4k + 1.
    std::vector<i32> uvSlots;
    /// `unk_a2b58a8`: the slots of the textures a particle's vertex carries a
    /// flipbook frame for (TEXCOORD12), at most two (`sub_140FED750`).
    std::vector<i32> flipbookSlots;
    /// 0 vertex, 1 pixel, 2 a UAV program, 3 a ray-tracing library.
    std::array<ShaderProgram, 4> programs;
};

/// `pBBEFormulas`: CBActor 59's lane i holds formula i's value for the drawn
/// actor (`CBActor_WriteBBEFormulas_q`, 0x140C919A0).
struct BbeFormula {
    u32 hash = 0; ///< `dwFormulaHash`: a ScalarFormula's `nameHash`
    bool evaluateOnce = false;
};

struct ShaderPass {
    i32 layer = 0; ///< `eRenderLayer`: 14 G-buffer, 1 transparent
    /// `snoShaderEffect`: the ShaderFX this pass draws for, -1 for none. The
    /// game draws every pass of -1, each in its own layer, and the others only
    /// under their effect.
    i32 shaderEffect = -1;
    RenderState state;
    u32 flags = 0;
    std::vector<ShaderPerm> perms;
    std::vector<UsedValue> scalars, vectors;
    std::vector<StaticBranch> staticBranches;
    struct DefaultTexture {
        i32 slot = 0;
        i32 texture = -1;
    };
    std::vector<DefaultTexture> defaultTextures;
    std::vector<BbeFormula> bbeFormulas;

    /// The permutation of exactly these flags, as the game searches; null when none.
    const ShaderPerm* perm(u32 flags) const;
    /// The texture the shader binds to an unset slot; -1 for none.
    i32 defaultTexture(i32 slot) const;
};

struct Shader {
    i32 snoId = -1;
    u32 renderLayers = 0;
    std::vector<ShaderPass> passes;
    /// `unk_2f4ebc8`, `arDisabledShaderFX`, `arRemappedShaderFX`: whether the
    /// shader takes no state's ShaderFX, the states whose ShaderFX it refuses,
    /// and the states it gives a ShaderFX of its own (state, shader).
    bool refusesEffects = false;
    std::vector<u32> disabledEffects;
    std::vector<std::pair<u32, i32>> remappedEffects;
};

std::optional<ShaderMap> readShaderMap(const Game& game, std::shared_ptr<const SnoFile> file,
                                       std::vector<std::string>* issues = nullptr);
std::optional<Shader> readShader(const Game& game, std::shared_ptr<const SnoFile> file,
                                 std::vector<std::string>* issues = nullptr);

/// A GlobalData `tScalarFormulas` entry: a formula over an actor's attributes.
struct ScalarFormula {
    u32 nameHash = 0;       ///< `szName`, stored only as its hash
    f32 defaultValue = 0.f; ///< Its value with no actor to evaluate it on
};

/// The Global "globals" file's scalar formulas; empty, with an issue, when it is missing.
std::vector<ScalarFormula> readScalarFormulas(const Game& game, std::vector<std::string>* issues = nullptr);

/// What the renderer reads of the Global "av" file (`GlobalAVData`): the
/// temporal anti-aliasing's weights and the hair light's constants.
struct AvRenderSettings {
    f32 taaOpaque = 0.f;      ///< `unk_25055f1`: this frame's share where an opaque prop drew
    f32 taaTransparent = 0.f; ///< `unk_808753f`: where an actor or a transparent did
    /// `unk_c393e43` .. `unk_8e6396a`: the albedo's power, the luma range and
    /// the rim's floor (CBStatic 7).
    std::array<f32, 4> hairAlbedo{};
    /// `unk_922b1da` .. `unk_55f065`: the rim light (CBStatic 8).
    std::array<f32, 4> hairRim{};
    /// `unk_c8a3761`, `unk_e661bd7`: the scatter over dark and bright hair (CBStatic 9).
    std::array<f32, 2> hairScatter{};
    f32 translucencyNormalOffset = 0.f; ///< `flTranslucencyNormalOffset` (CBStatic 0.z), metres
};

/// The Global "av" file's; nullopt, with an issue, when it holds no `GlobalAVData`.
std::optional<AvRenderSettings> readAvRenderSettings(const Game& game, std::vector<std::string>* issues = nullptr);

/// A GlobalData `arShaderMapOverrides` entry: a gameplay state an actor's
/// shader maps can take (`dwShaderMapOverride` names it by `value`).
struct ShaderMapOverrideDef {
    u32 value = 0;                  ///< `dwValue`
    i32 sortPriority = 0;           ///< `nSortPriority`: the higher wins over a stacked one
    bool persistsOnDeath = false;   ///< `bPersistsOnDeath`
    bool hideAppearanceVfx = false; ///< `bHideAppearanceVFX`
    /// `hOptionalShaderMapOverrideFields.snoShaderEffect`: a ShaderFX the state
    /// draws instead of a map's own swap. The game tests the key's presence;
    /// `shaderEffect` is -1 when it is absent or not a reference.
    bool hasEffect = false;
    i32 shaderEffect = -1;
};

/// The Global "globals" file's shader-map states; empty, with an issue, when it is missing.
std::vector<ShaderMapOverrideDef> readShaderMapOverrides(const Game& game, std::vector<std::string>* issues = nullptr);

/// The DXIL container of a pass's program, from the shader file's
/// `pShaderData`: pass p's {permutation count, table} at 8p, and per
/// permutation q 16 bytes {offset, size, ...} for each stage s at
/// table + 16(s + 4q). Most programs sit after a 56-byte header. `stage` is
/// ShaderPerm::programs' index; `perm` indexes ShaderPass::perms. Empty when
/// absent. The bytes belong to `file`.
std::span<const u8> shaderProgram(const SnoFile& file, size_t pass, size_t perm, u32 stage);

/// The texture a material draws in `slot` under `pass`: its own, else the
/// shader's default; -1 for none.
i32 textureFor(const Material& material, const ShaderPass& pass, i32 slot);

/// A value by its MaterialValue name: the material's run-time value, else the
/// pass's default (a scalar in x); nullopt when neither has it. An animated
/// value reads as stored.
std::optional<Vector4f> valueFor(const Material& material, const ShaderPass& pass, std::string_view name);

/// The static branches the engine sets, not the material (design §3.7).
bool isEngineBranch(std::string_view name);

/// `ShaderPerm_EvalStaticBranchFlags`: `engineBits` | Σ idx(value) << bitOffset
/// over the pass's static branches, each value the material's, else the
/// branch's default, and 0 for the engine's own. idx is value != 0 with no
/// positions, else the position equal to the value (none adds nothing).
u32 permutationFlags(const Material& material, const ShaderPass& pass, u32 engineBits = 0);

/// A texture's UV transform with no animation state, `uv' = (m[0].xy·uv +
/// m[0].z, m[1].xy·uv + m[1].z)`, from its first `ptTexAnim` layer only (the
/// game reads no other): a scale layer scales; a translation layer scales and
/// offsets by its initial translation; a flipbook is the identity.
std::array<Vector3f, 2> uvMatrix(const MaterialTexture& texture);

} // namespace whiteout::sno::d4
