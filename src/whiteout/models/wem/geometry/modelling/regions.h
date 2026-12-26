// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Extrude's regions (§3.8), which Inset, Duplicate and the wall UVs grow too.

#include <algorithm>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../disjoint_set.h"
#include "../modelling_common.h"
#include "face_rebuild.h"
#include "kit.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace modellingdetail {

// regions.cpp

/// The mesh's border edges keyed by their ends' points: two on one key are
/// twins, which is all the weld left of a crease it kept apart (§2.2). Two
/// faces folded flat onto each other -- a double-sided card's front and back --
/// are no crease: they are two surfaces, and their edges no twins (EXT-2, X13).
class Twins {
public:
    Twins(const Mesh& mesh, const PointTable& points) {
        const Topology& topology = mesh.topology();
        const std::span<const Vector3f> places = positionsOf(mesh);
        keyOf_.assign(topology.edgeCount(), 0);
        normal_.assign(topology.edgeCount(), Vector3f{0.0f, 0.0f, 0.0f});
        inward_.assign(topology.edgeCount(), Vector3f{0.0f, 0.0f, 0.0f});
        const auto pointOf = [&](u32 vertex) {
            return points.pointOf.size() == topology.vertexCount() ? points.pointOf[vertex]
                                                                   : vertex;
        };
        for (u32 e = 0; e < topology.edgeCount(); ++e) {
            if (topology.isDeleted(EdgeId(e)) || !topology.isBoundary(EdgeId(e))) {
                continue;
            }
            HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            const u64 key =
                unorderedKey(pointOf(topology.from(h).value()), pointOf(topology.to(h).value()));
            keyOf_[e] = key;
            byPair_[key].push_back(e);
            if (!topology.face(h).valid()) {
                h = Topology::opposite(h);
            }
            const u32 a = topology.from(h).value();
            const u32 b = topology.to(h).value();
            if (topology.face(h).valid() && a < places.size() && b < places.size()) {
                normal_[e] = unitOr(faceArea(mesh, topology.face(h)), Vector3f{0.0f, 0.0f, 0.0f});
                inward_[e] = cross(normal_[e], places[b] - places[a]); // the face is left of h
            }
        }
    }

    /// The border edges across the crack from @p edge, @p edge aside.
    std::vector<u32> of(u32 edge) const {
        std::vector<u32> out;
        if (edge >= keyOf_.size() || keyOf_[edge] == 0) {
            return out;
        }
        const auto found = byPair_.find(keyOf_[edge]);
        if (found == byPair_.end()) {
            return out;
        }
        for (const u32 other : found->second) {
            const bool folded = normal_[edge].dot(normal_[other]) < -0.99f &&
                                inward_[edge].dot(inward_[other]) > 0.0f;
            if (other != edge && !folded) {
                out.push_back(other);
            }
        }
        return out;
    }

private:
    std::vector<u64> keyOf_;
    std::vector<Vector3f> normal_; ///< Each border edge's face's unit normal.
    std::vector<Vector3f> inward_; ///< Into that face, square to the edge.
    std::unordered_map<u64, std::vector<u32>> byPair_;
};

// regions.cpp
std::vector<std::vector<u32>> regionsOf(const Mesh& mesh, const Twins& twins,
                                        const std::vector<u32>& chosen, bool perFace);

/// The faces round a vertex in `voh` order, each with its fan: the faces that
/// meet across edges a tool keeps whole. Fans are numbered as they first
/// appear, and none runs across a hole.
struct Fans {
    std::vector<u32> faces;
    std::vector<u32> fanOf; ///< Parallel to `faces`.
    u32 count = 0;
    /// Where a walk round `faces` starts so that no fan runs over its end: the
    /// face after the hole, else the first face of a fan.
    u32 start = 0;

    u32 of(u32 face) const {
        const auto at = std::find(faces.begin(), faces.end(), face);
        return at == faces.end() ? kInvalidId : fanOf[static_cast<std::size_t>(at - faces.begin())];
    }
};

/// @p vertex's fans, where the two faces beside an edge are one fan when
/// @p joins takes the edge's halfedge leaving @p vertex.
template <class Joins>
Fans fansAt(const Topology& topology, u32 vertex, Joins&& joins) {
    Fans fans;
    std::vector<HalfedgeId> leaving;
    std::vector<u32> slot; // per step round the vertex: its face's index, or kInvalidId
    for (const HalfedgeId h : topology.voh(VertexId(vertex))) {
        const FaceId f = topology.face(h);
        leaving.push_back(h);
        slot.push_back(f.valid() ? static_cast<u32>(fans.faces.size()) : kInvalidId);
        if (f.valid()) {
            fans.faces.push_back(f.value());
        }
    }
    // A step's halfedge parts its face from the one before it.
    const std::size_t steps = leaving.size();
    bool open = false;
    DisjointSet sets(fans.faces.size());
    for (std::size_t k = 0; k < steps; ++k) {
        const u32 before = slot[(k + steps - 1) % steps];
        if (slot[k] != kInvalidId && before == kInvalidId) {
            fans.start = slot[k];
            open = true;
        } else if (slot[k] != kInvalidId && joins(leaving[k])) {
            sets.unite(slot[k], before);
        }
    }
    std::vector<u32> number(fans.faces.size(), kInvalidId);
    for (u32 i = 0; i < fans.faces.size(); ++i) {
        u32& fan = number[sets.find(i)];
        if (fan == kInvalidId) {
            fan = fans.count++;
        }
        fans.fanOf.push_back(fan);
    }
    for (u32 i = 0; i < fans.faces.size() && !open; ++i) {
        if (fans.fanOf[i] != fans.fanOf[(i + fans.faces.size() - 1) % fans.faces.size()]) {
            fans.start = i;
            break;
        }
    }
    return fans;
}

/// What a region grows: its boundary halfedges (the side inside it), the
/// vertices on them, and one copy of each such vertex per fan of its faces.
struct Grown {
    std::vector<HalfedgeId> boundary; ///< One per boundary edge, face inside the region.
    std::vector<u32> walls; ///< Parallel to `boundary`: its first wall's slot, or kInvalidId.
    /// Region edges on a hole that `borders` off kept as they were: no wall,
    /// and a corner at either end slides along them.
    std::vector<HalfedgeId> holes;
    std::vector<u32> inside; ///< Vertices of the region that are not on its boundary.
    std::unordered_map<u64, u32> copyOfFan; ///< pairKey(vertex, face) -> the copy it uses.
    std::vector<u32> copies;     ///< Every copy made, in the order it was made: consecutive ids.
    std::vector<u32> copiedFrom; ///< Per copy, the vertex it came from.
    /// Per copy, the vertices between it and its vertex when the walls are cut
    /// into rows, bottom first.
    std::vector<std::vector<u32>> rungs;
};

/// What a region tool grows from (§3.8): the mesh as it was, its crack twins,
/// the regions and each face's own, and the rebuild the rings go into.
struct RegionBuild {
    /// @p chosen's regions; with @p perFace (By Polygon) each face is its own.
    RegionBuild(const Mesh& source, const PointTable& table, const std::vector<u32>& chosen,
                bool perFace);
    /// @p chosen as one region, connected or not.
    RegionBuild(const Mesh& source, const PointTable& table, const std::vector<u32>& chosen);

    /// Region @p index's boundary and its per-fan copies, added to the
    /// rebuild's vertices.
    Grown grow(u32 index, const std::vector<u8>& pinned, bool borders);
    /// Every region grown, its faces moved onto their copies and a wall on
    /// each boundary edge.
    std::vector<Grown> growRings(ModelPlan& plan, const std::vector<u8>& pinned, u32 segments = 1,
                                 bool borders = true);

    const Mesh& mesh;
    const PointTable& points;
    const Twins twins;
    const std::vector<std::vector<u32>> regions;
    const std::vector<u32> regionOf; ///< Per face, its region's index or `kInvalidId`.
    FaceRebuild build;
};

// regions.cpp
u32 useAt(const Grown& grown, u32 vertex, u32 face);
u32 rungOf(const Grown& grown, u32 vertex, u32 copy, u32 k, u32 segments);
std::vector<u32> copiesOf(const std::vector<Grown>& rings);
f32 shellFactor(const Vector3f& normal, std::span<const std::pair<Vector3f, f32>> faces);
f32 cornerAngle(const Topology& topology, std::span<const Vector3f> places, HalfedgeId h);

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
