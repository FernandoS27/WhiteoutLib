// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file cloth.h
 * @brief A piece of cloth in an Overwatch model, as the game's solver takes it:
 *        a net of particles cooked offline, and the settings (`081`) it is
 *        simulated with.
 *
 * It is Domino's cloth, the engine Diablo IV has too, and the same record as its
 * `ptClothData` (whiteout/sno/d4/physics.h).
 */

#include <array>
#include <string>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/ow/guid.h>
#include <whiteout/models/ow/skeleton.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::ow {

struct Cloth {
    /// An index that names nothing.
    static constexpr u16 kNone = 0xFFFF;

    struct Particle {
        Vector4f rest{0.0f, 0.0f, 0.0f, 0.0f}; ///< In the model's space.
        /// It stays on this side of where it is attached.
        Vector4f attachNormal{0.0f, 0.0f, 0.0f, 0.0f};
        f32 inverseMass = 0.0f; ///< 0 for one that does not move by itself.
        /// How much of ClothSettings::pullFrequency pulls it back to where its
        /// bones have it.
        f32 pullWeight = 0.0f;
        /// Weight for its area, which resists the wind; 0: the cloth's density.
        f32 density = 0.0f;
        /// The bone it drives, in the frame of its triangles.
        std::array<Vector4f, 4> frame{};
        u16 level = 0; ///< How many particles it hangs from what holds it.
        f32 tetherLength = 0.0f;
        u16 parent = kNone;     ///< The particle above it.
        u16 tetherRoot = kNone; ///< The held particle it hangs from.
        u16 neighbour = 0;      ///< Gives its frame a direction.
        std::array<f32, 4> weights{};
        std::array<u16, 4> holders{}; ///< Into @ref bones: what it is skinned to.
        u16 drives = kNone;           ///< A bone of the skeleton.
    };
    /// Two particles and how far apart they are kept.
    struct Link {
        u16 a = 0;
        u16 b = 0;
        f32 length = 0.0f;
    };
    struct Bend {
        std::array<u16, 3> particles{};
        std::array<f32, 3> weights{};
    };
    /// Links that share no particle, from @c begin up to @c end.
    struct Batch {
        u16 begin = 0;
        u16 end = 0;
    };
    /// Along X in its bone's frame.
    struct Capsule {
        Vector4f position{0.0f, 0.0f, 0.0f, 0.0f};
        Vector4f rotation{0.0f, 0.0f, 0.0f, 1.0f};
        Vector4f scale{1.0f, 1.0f, 1.0f, 1.0f};
        std::array<f32, 2> radii{}; ///< At -X and at +X.
        f32 length = 0.0f;
        f32 friction = 0.0f;
        u16 bone = kNone; ///< Of the skeleton.
        u8 mode = 0;
    };
    /// Keeps the cloth on the side its Z points to.
    struct Plane {
        Vector4f position{0.0f, 0.0f, 0.0f, 0.0f};
        Vector4f rotation{0.0f, 0.0f, 0.0f, 1.0f};
        f32 push = 0.0f;
        f32 friction = 0.0f;
        u16 bone = kNone;
    };

    std::string name;
    Guid settings = 0; ///< A ClothSettings file.
    f32 density = 0.0f;
    u32 particleCount = 0;
    u32 heldCount = 0; ///< The first of the particles, which only follow their bones.
    u32 levelCount = 0;
    /// Rounded up to whole fours; only the first @ref particleCount are cloth.
    std::vector<Particle> particles;
    std::vector<std::array<u16, 3>> triangles;
    std::vector<Link> links;
    std::vector<Bend> bends;
    /// Of @ref links: along the hang, across it, diagonal, and over every second one.
    std::array<std::vector<Batch>, 4> phases;
    std::vector<Capsule> capsules;
    std::vector<Plane> planes;
    std::vector<u16> bones;           ///< Of the skeleton: the ones it hangs from and collides with.
    std::vector<BoneTransform> binds; ///< Theirs, in the model's space.
};

struct ClothSettings {
    Vector3f gravity{0.0f, -10.0f, 0.0f};
    Vector3f wind{0.0f, 0.0f, 0.0f};
    /// Of the four phases, in Cloth::phases' order.
    f32 warpStiffness = 1.0f;
    f32 weftStiffness = 1.0f;
    f32 shearStiffness = 0.1f;
    f32 bendStiffness = 0.2f;
    f32 tetherStiffness = 0.2f;
    f32 attachStiffness = 0.0f;
    f32 attachScale = -0.5f;
    f32 attachExponent = 1.0f;
    f32 frameInertia = 0.0f;
    f32 parentInertia = -1.0f; ///< Below 0: as @ref frameInertia.
    f32 impulseScale = 1.0f;
    f32 impulseLimit = 1.0f;
    f32 windGain = 1.0f;
    f32 airResistance = 1.0f;
    f32 lift = 0.5f;
    f32 damping = 0.1f;
    f32 pullFrequency = 0.0f;
    f32 pullDamping = 0.7f;
    u32 iterations = 2;
    bool bendByCentroid = true; ///< Else the last phase is a distance as the others are.
    u8 capsuleMode = 0;         ///< 0: each capsule's own.
    bool collides = true;
};

} // namespace whiteout::models::ow
