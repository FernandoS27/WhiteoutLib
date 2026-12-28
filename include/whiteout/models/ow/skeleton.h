// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file skeleton.h
 * @brief An Overwatch skeleton. Bones have ids, not names; a clip and a
 *        hardpoint name a bone by its id.
 *
 * Space is the model's: metres, Y up, facing +Z, left at +X.
 */

#include <array>
#include <optional>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::ow {

/// Scale, then rotation, then translation.
struct BoneTransform {
    Quaternion rotation{0.0f, 0.0f, 0.0f, 1.0f};
    Vector3f scale{1.0f, 1.0f, 1.0f};
    Vector3f translation{0.0f, 0.0f, 0.0f};
};

/// The bones that carry a piece of cloth before anything simulates it.
struct ClothHold {
    std::array<u16, 4> bones{};
    std::array<f32, 4> weights{}; ///< They sum to 1, or are all 0 for no hold.
};

struct Bone {
    /// Absent on some of the bones only the cloth drives.
    std::optional<u32> id;
    i32 parent = -1;     ///< Always before the bone itself.
    bool cloth = false;  ///< Driven by the cloth, not by clips.
    BoneTransform local; ///< Relative to the parent, at rest.
    BoneTransform world; ///< At rest: what a vertex is bound to.
    /// On a cloth bone, whose parent is the root and not what it hangs from:
    /// posed by the blend of these, the cloth is where a simulation starts.
    ClothHold hold;
};

struct Skeleton {
    std::vector<Bone> bones;
    /// The bone each index in a mesh's vertices stands for.
    std::vector<u16> meshBones;

    std::optional<u32> find(u32 boneId) const;
};

} // namespace whiteout::models::ow
