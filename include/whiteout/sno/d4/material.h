// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// A Diablo IV material's data (`.mat`): textures by `eShaderTex` slot, its
/// MaterialValues by name, and texture-animation layers. Which shader draws it
/// comes from the shader map, read elsewhere.

#include <whiteout/sno/d4/common.h>

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace whiteout::sno {
struct SnoFile;
}

namespace whiteout::sno::d4 {

class Game;

/// `FrameAnim`: a flipbook's timing.
struct FrameAnim {
    i32 playbackMode = 0;
    Range frameRate;
    Range startFrame;
    u32 randomSeed = 0;
    Range delay;
    /// `unk_ca71af4`: the frames follow the particle's life, not the rate.
    bool overLife = false;
};

enum class TexAnimKind : u8 { Scale, FrameByFrame, FrameByFrameCurve, Translation, TranslationCurve, Unknown };

/// One `ptTexAnim` layer. Every subtype has the UV scale; the rest belongs to
/// the subtypes the comments name.
struct TexAnimLayer {
    TexAnimKind kind = TexAnimKind::Scale;
    u32 type = 0; ///< `dwType`
    f32 uScale = 1.f, vScale = 1.f;
    // FrameByFrame, FrameByFrameCurve
    FrameAnim frames;
    bool scaleUVsToFrame = false;
    InterpPath framesOverTime; ///< FrameByFrameCurve
    Range duration;            ///< FrameByFrameCurve
    // Translation; the three ranges are unnamed in the registry (unk_803e8a7,
    // unk_42b1708, unk_e5b0c7f), read beside the U, V and rotation values they follow.
    f32 uInitial = 0.f, vInitial = 0.f, rotationInitial = 0.f;
    Range uRange, vRange, rotationRange;
    InterpScalar uVelocityScalar, vVelocityScalar;
    i32 pinTranslation = 0, orderOperation = 0;
    u32 uSeed = 0, vSeed = 0, rotationSeed = 0;
    Vector2f offset{0.f, 0.f};
    // Translation, TranslationCurve
    u32 animFlags = 0;
    InterpScalar uScaleScalar, vScaleScalar;
    InterpPath pathU, pathV; ///< TranslationCurve
};

struct MaterialTexture {
    i32 slot = 0; ///< `eShaderTex`
    i32 texture = -1;
    std::vector<TexAnimLayer> animation;
    i32 animStateIndex = -1;
};

struct MaterialValue {
    i32 snoId = -1;
    std::string name; ///< The MaterialValue file's name
    bool vector = false;
    Vector4f value{0.f, 0.f, 0.f, 0.f}; ///< A scalar in x
    i32 lightGroup = 0;
    std::optional<InterpPath> graph; ///< Over time, when the value is animated
};

struct Material {
    i32 snoId = -1;
    u32 flags = 0;
    i32 shaderMap = -1;
    i32 valueSetOverride = -1; ///< A MaterialValueSet
    i32 sortPriority = 0;
    std::vector<MaterialTexture> textures;
    std::vector<MaterialValue> values;
    i32 texAnimStateCount = 0;
    i32 surface = -1;
    f32 duration = 0.f;
    f32 outroDuration = 0.f;
    /// `tFxAnimatedInfluences.eIndices`: the detail map (1..3, 0 none) each dye
    /// region 1..8 draws; the draw's CBAppearance rows 14..15 [data].
    std::array<i32, 8> detailMaps{};
    PathSet paths; ///< pathPlaybackMultiplier, pathPlaybackController

    const MaterialTexture* texture(i32 slot) const {
        for (const MaterialTexture& t : textures)
            if (t.slot == slot)
                return &t;
        return nullptr;
    }
    const MaterialValue* value(std::string_view name) const {
        for (const MaterialValue& v : values)
            if (v.name == name)
                return &v;
        return nullptr;
    }
};

std::optional<Material> readMaterial(const Game& game, std::shared_ptr<const SnoFile> file,
                                     std::vector<std::string>* issues = nullptr);

} // namespace whiteout::sno::d4
