// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/m3/material_upgrade.h>

namespace whiteout {
namespace m3 {

bool UpgradeStandardMaterial(StandardMaterial& material) {
    const i32 version = material.getVersion();
    if (version < 0 || version >= kUpgradedStandardMaterialVersion) {
        return false;
    }
    if (version <= 16) {
        // 0x400 marked a shadow-only mesh. It stays undrawn and casts the
        // transparent shadow; every other record is drawn.
        constexpr MaterialFlag kShadowOnly = static_cast<MaterialFlag>(0x400u);
        if (hasFlag(material.flags, kShadowOnly)) {
            material.flags &= ~MaterialFlag::DepthPrepass;
            material.flags |= MaterialFlag::NoShadowsCast | MaterialFlag::TransparentShadows;
        } else {
            material.flags |= MaterialFlag::GeometryVisible;
        }
    }
    if (version <= 17) {
        for (LayerBlendOp* op : {&material.emissiveBlendMode1, &material.emissiveBlendMode2}) {
            if (*op == LayerBlendOp::Lerp) {
                *op = LayerBlendOp::Add;
            }
        }
    }
    // Below v19 these four bits meant something else.
    material.flags &= ~(MaterialFlag::NormalBlend | MaterialFlag::NormalBlend2 | MaterialFlag::SimulateRoughness |
                        MaterialFlag::PixelForwardLighting);
    // An environment mask read the alpha, or with RGB selected was not read.
    if (auto& mask = material.environmentMaskLayer; mask.has_value()) {
        if (mask->colorType == ColorChannelSelect::RGBA) {
            mask->colorType = ColorChannelSelect::Alpha;
        } else if (mask->colorType == ColorChannelSelect::RGB) {
            mask->texturePath.clear();
        }
    }
    material.forceVersion(kUpgradedStandardMaterialVersion);
    return true;
}

} // namespace m3
} // namespace whiteout
