// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Types the Diablo IV views share: transforms, bounds, hardpoint links,
/// interpolation paths, and the game's name hashes.

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace whiteout::sno::d4 {

/// A transform composed T·R·S (Hamilton quaternion). PRTransform reads with
/// scale 1.
struct Prs {
    Quaternion q{0.f, 0.f, 0.f, 1.f};
    Vector3f translation{0.f, 0.f, 0.f};
    Vector3f scale{1.f, 1.f, 1.f};
};

/// `{wp, wvExt}`: centre and half extent.
struct Aabb {
    Vector3f center{0.f, 0.f, 0.f};
    Vector3f extent{0.f, 0.f, 0.f};
};

struct Sphere {
    Vector3f center{0.f, 0.f, 0.f};
    f32 radius = 0.f;
};

/// DT_RANGE: two values whose meaning the owner gives (often base and spread).
struct Range {
    f32 a = 0.f;
    f32 b = 0.f;
};

/// A hardpoint named by hash (hashLowerColon of `HP_*`); 0 = none.
struct HardpointLink {
    u32 hash = 0;
    u32 flag = 0;
};

/// Where a weapon sits on a hardpoint, per item type or item actor.
struct HardpointOffset {
    HardpointLink link;
    Vector3f offset{0.f, 0.f, 0.f};
    Quaternion rotation{0.f, 0.f, 0.f, 1.f};
};

struct HardpointOffsets {
    /// An item actor's `fHardpointOffsetsHinting`: without it the item type's
    /// offsets apply too.
    bool hinting = false;
    std::vector<HardpointOffset> male, female;
};

/// InterpolationScalar: an input remapped onto the path's time or value.
struct InterpScalar {
    i32 function = 0;
    u32 flags = 0;
    Range input;
    Range remap;
    i32 easing = 0;
    u32 formulaName = 0;
};

/// What an interpolation path's nodes hold.
enum class PathValue : u8 { Float, Int, Uint, Color, Vec2, Vec3, Vec4 };

/// One node, widened to four floats: integer values as their value, colours
/// as their bytes (0-255), unused components 0.
struct InterpNode {
    Vector4f min{0.f, 0.f, 0.f, 0.f};
    Vector4f max{0.f, 0.f, 0.f, 0.f};
    f32 time = 0.f;
};

/// An `InterpolationPath_*` or `VectorPath`, as stored; evaluating it is the runtime's.
struct InterpPath {
    PathValue value = PathValue::Float;
    f32 loopStart = 0.f;
    f32 loopEnd = 1.f;
    i32 distribution = 0;
    i32 minMaxBehavior = 0;
    u32 flags = 0;
    std::vector<InterpScalar> scalars;
    std::vector<InterpNode> nodes;
};

/// The paths of one definition by field name (`pathParticleScale`, ...). A
/// path the file leaves empty is absent.
struct PathSet {
    std::map<std::string, InterpPath, std::less<>> paths;

    const InterpPath* get(std::string_view field) const {
        auto it = paths.find(field);
        return it == paths.end() ? nullptr : &it->second;
    }
};

/// djb33 over the lowercased name, 32-bit, each `:`-separated part hashed on
/// its own: h("A:B") = 33·h(A) + 58 + h(B) (the game's `Hash_Djb33LowerColon`).
/// Hardpoint, look, slot and NPC component names hash with it.
u32 hashLowerColon(std::string_view name);

/// djb33 over the name as written, 32-bit: polymorphic subtypes' `dwType`.
constexpr u32 hashTypeName(std::string_view name) {
    u32 h = 0;
    for (char c : name)
        h = h * 33u + static_cast<u8>(c);
    return h;
}

} // namespace whiteout::sno::d4
