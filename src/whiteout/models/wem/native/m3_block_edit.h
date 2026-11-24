// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// A material's `.m3` block rewritten in place, as every edit that renumbers
/// what a block names does it (a merge's slots, a removed slot).

#include <utility>
#include <variant>

#include <whiteout/models/wem/materials/material.h>
#include <whiteout/models/wem/native/m3_material.h>

namespace whiteout {
namespace models {
namespace wem {

/// @p edit over @p material's `.m3` block, when it holds one and @p edit says
/// it changed it: the sync state carries over, both halves moving together.
template <class F>
void EditM3Block(Material& material, F&& edit) {
    const auto* found = std::get_if<native::M3Material>(&material.Native());
    if (found == nullptr) {
        return;
    }
    native::M3Material block = *found;
    if (!edit(block)) {
        return;
    }
    const NativeSync sync = material.sync();
    if (sync == NativeSync::NativeAuthoritative) {
        material.SetNativeAuthoritative(std::move(block));
    } else {
        material.SetNativeInSync(std::move(block));
        if (sync == NativeSync::CommonEdited) {
            material.MutableCommon();
        }
    }
}

} // namespace wem
} // namespace models
} // namespace whiteout
