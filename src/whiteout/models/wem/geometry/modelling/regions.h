// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Extrude's regions (§3.8), which Inset, Duplicate and the wall UVs grow too.

#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../modelling_common.h"
#include "../rebuild.h"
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

// regions.cpp
Grown growRegion(const Mesh& mesh, const Twins& twins, const std::vector<u32>& region,
                 const std::vector<u32>& regionOf, u32 index, detail::RebuildMapping& mapping,
                 const std::vector<u8>& pinned, bool borders);
u32 useAt(const Grown& grown, u32 vertex, u32 face);
u32 appendWall(detail::RebuildMapping& mapping, const std::unordered_map<u32, u32>& ordinalOf,
               const u32 (&loop)[4], const HalfedgeId (&sources)[4], u32 sourceFace);
std::vector<Grown> growRings(const Mesh& mesh, const Twins& twins,
                             const std::vector<std::vector<u32>>& regions,
                             const std::vector<u32>& regionOf,
                             const std::unordered_map<u32, u32>& ordinalOf,
                             const std::vector<u32>& base, detail::RebuildMapping& mapping,
                             ModelPlan& plan, const std::vector<u8>& pinned, u32 segments = 1,
                             bool borders = true);
std::vector<u32> copiesOf(const std::vector<Grown>& rings);
f32 shellFactor(const Vector3f& normal, std::span<const std::pair<Vector3f, f32>> faces);
f32 cornerAngle(const Topology& topology, std::span<const Vector3f> places, HalfedgeId h);

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
