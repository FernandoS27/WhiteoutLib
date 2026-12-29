// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file projector_upgrade.h
 * @brief A projector's depth fade as StarCraft II reads it
 *
 * The 4.8 client sets flag 0x2 on every `PROJ` below v5 it loads, and under
 * that flag fades by 1 whatever `attenuationDistance` says (0x102859C20). The
 * parser keeps the record as read, for a Save As.
 */

#include "structures.h"

namespace whiteout {
namespace m3 {

/// Whether the game ignores @p projector's own `attenuationDistance`.
inline bool HasFixedFade(const Projector& projector) {
    const i32 version = projector.getVersion();
    return (version >= 0 && version < 5) || hasFlag(projector.flags, ProjectorFlag::UnknownFlag0x2);
}

/// The attenuation distance the game fades @p projector by.
inline f32 FadeDistance(const Projector& projector) {
    return HasFixedFade(projector) ? 1.0f : projector.attenuationDistance;
}

} // namespace m3
} // namespace whiteout
