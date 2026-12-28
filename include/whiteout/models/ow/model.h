// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file model.h
 * @brief An Overwatch model (`00C`, or `118` for heroes since Overwatch 2):
 *        submeshes, skeleton and hardpoints.
 *
 * A submesh is decoded to floats with only the vertices it draws. Its material
 * is a key: a look (`01A`) says which material that key means. Space is metres,
 * Y up, facing +Z, left at +X; triangles are counter-clockwise from outside.
 */

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/ow/cloth.h>
#include <whiteout/models/ow/guid.h>
#include <whiteout/models/ow/ragdoll.h>
#include <whiteout/models/ow/skeleton.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::ow {

/// The levels of detail a submesh is drawn at, one bit each. A lower bit is a
/// more detailed level; a submesh every level shares has all of them.
using LodMask = u8;
/// Asks for the level with the most triangles. That is not always bit 0: in some
/// models only the parts every level shares have it.
inline constexpr LodMask kMostDetailed = 0;
inline constexpr LodMask kAllLods = 0xFF;
inline constexpr LodMask kFinestLod = 1;

inline constexpr u32 kMaxUvSets = 3;

/// Up to eight bones; an unused lane has weight 0. Bones index the model's
/// skeleton, and the weights sum to 1.
struct Influence {
    std::array<u16, 8> bones{};
    std::array<f32, 8> weights{};
};

struct Submesh {
    /// Set on overlays that are drawn blended, such as lashes and glass.
    static constexpr u16 kOverlayFlag = 0x20;

    LodMask lods = 0;
    u16 flags = 0;
    u32 material = 0; ///< Index into Model::materialKeys.
    /// The parts it belongs to, a bit for each of Model::partIds: it is drawn while
    /// one of them is shown. With every bit set it belongs to none, and is always
    /// drawn.
    static constexpr u64 kNoPart = ~u64{0};
    u64 parts = kNoPart;
    /// Those that have to be shown besides, all of them.
    u64 neededParts = 0;
    /// Whether it is drawn while @p shown are, a bit for each of Model::partIds.
    bool drawnWith(u64 shown) const {
        return parts == kNoPart || ((parts & shown) != 0 && (shown & neededParts) == neededParts);
    }
    /// The views that draw it, a bit for each. A hero model's props are in all
    /// three, and its body and its arms in one.
    u8 views = 0;
    bool prop() const {
        return views == 7;
    }

    std::vector<Vector3f> positions;
    std::vector<Vector3f> normals;
    std::vector<Vector4f> tangents;                    ///< w is the handedness. Empty when absent.
    std::array<std::vector<Vector2f>, kMaxUvSets> uvs; ///< Empty past the ones stored.
    std::vector<Vector4f> colors;                      ///< Empty when absent.
    std::vector<Influence> influences;                 ///< Empty on a rigid submesh.
    std::vector<u32> indices;                          ///< Three a triangle.

    bool overlay() const {
        return (flags & kOverlayFlag) != 0;
    }
};

/// A place on the model that other entities attach to.
struct Hardpoint {
    Guid id = 0;
    std::optional<u32> bone; ///< Index into the skeleton; absent when the hardpoint is on none.
    Vector3f position{0.0f, 0.0f, 0.0f};
    Quaternion rotation{0.0f, 0.0f, 0.0f, 1.0f};
};

struct Model {
    std::vector<u64> materialKeys; ///< What a look's entries are matched by.
    /// What can be shown and hidden: hair for under a hat and without one, a form,
    /// a prop. Several models call the same thing by the same number. A look says
    /// which are shown to begin with (Look::shownParts).
    std::vector<u32> partIds;
    std::vector<Submesh> submeshes;
    Skeleton skeleton; ///< No bones on a rigid model.
    std::vector<Hardpoint> hardpoints;
    std::vector<Cloth> cloths;
    Ragdoll ragdoll;

    /// The numbers of the parts @p submesh belongs to.
    std::vector<u32> partsOf(const Submesh& submesh) const;
    /// The bits of the parts that @p ids name, as Submesh::drawnWith takes them.
    u64 partBits(std::span<const u32> ids) const;
    /// @brief Leave this model, read with every level, with its most detailed alone,
    ///        most of which is in @p finest, a file of its own (kFinestLevel) read
    ///        with this model's skeleton. That one has keys of its own and this model's
    ///        parts.
    void setFinestLevel(const Model& finest);
    /// The bit of the level with the most triangles; 0 without submeshes.
    LodMask mostDetailed() const;
};

/// Reads another file of the game; empty when it is not to be had. About one
/// model in seven keeps its vertices in `161` files.
using FetchFile = std::function<std::vector<u8>(Guid)>;

} // namespace whiteout::models::ow
