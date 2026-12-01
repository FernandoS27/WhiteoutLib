// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file skeleton.h
 * @brief A Diablo II Resurrected skeleton: a unit's `.skeleton`, or the subset a
 *        `.model` carries for its meshes.
 *
 * Bones are in Granny's terms: a local transform relative to the parent, and the
 * inverse of the bone's world matrix in the bind pose. Space is Maya's: Y up,
 * feet.
 */

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::d2r {

/// A local transform: position, orientation and a row-major 3x3 scale/shear,
/// each present when its flag is set.
struct BoneTransform {
    enum Flags : u32 { HasPosition = 1, HasOrientation = 2, HasScaleShear = 4 };

    u32 flags = 0;
    Vector3f position{0.0f, 0.0f, 0.0f};
    Quaternion orientation{0.0f, 0.0f, 0.0f, 1.0f};
    std::array<f32, 9> scaleShear = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
};

struct Bone {
    std::string name;
    i32 parent = -1;
    BoneTransform local;
    std::array<f32, 16> inverseWorld{}; ///< As stored: row vectors, translation in the last row.
};

struct Skeleton {
    std::string name;
    std::vector<Bone> bones;

    /// A bone by its exact name.
    std::optional<u32> find(std::string_view boneName) const;
    /// A bone by name, ignoring ASCII case (`R_Weapon_Attach` and `R_weapon_attach`).
    std::optional<u32> findIgnoringCase(std::string_view boneName) const;
};

} // namespace whiteout::models::d2r
