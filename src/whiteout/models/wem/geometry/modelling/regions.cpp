// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "regions.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/interpolate.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../disjoint_set.h"
#include "../modelling_common.h"
#include "../rebuild.h"
#include "../weld.h"
#include "face_rebuild.h"
#include "kit.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using namespace welddetail;
using modellingdetail::copiesOf;
using modellingdetail::cornerAngle;
using modellingdetail::faceArea;
using modellingdetail::freshGroups;
using modellingdetail::Grown;
using modellingdetail::growRegion;
using modellingdetail::growRings;
using modellingdetail::kNegligible;
using modellingdetail::pairKey;
using modellingdetail::positionsOf;
using modellingdetail::regionsOf;
using modellingdetail::shellFactor;
using modellingdetail::sortedUnique;
using modellingdetail::touchFaces;
using modellingdetail::turned;
using modellingdetail::Twins;
using modellingdetail::unitOr;
using modellingdetail::useAt;

} // namespace

namespace modellingdetail {

/// A face's area-weighted normal: its area times its unit normal, from Newell's
/// formula, which holds for a polygon of any valence.
Vector3f faceArea(const Mesh& mesh, FaceId face) {
    const Vector3d twice = newell(placesOf(positionsOf(mesh), loopOf(mesh.topology(), face)));
    return Vector3f{static_cast<f32>(twice.x * 0.5), static_cast<f32>(twice.y * 0.5),
                    static_cast<f32>(twice.z * 0.5)};
}

Vector3f unitOr(const Vector3f& v, const Vector3f& fallback) {
    const f32 length = v.length();
    return length > kNegligible ? v * (1.0f / length) : fallback;
}

/// The selected faces grouped into regions (§3.8): connected across edges and
/// across twin edges. `perFace` puts each face in a region of its own.
std::vector<std::vector<u32>> regionsOf(const Mesh& mesh, const Twins& twins,
                                        const std::vector<u32>& chosen, bool perFace) {
    std::vector<std::vector<u32>> regions;
    if (perFace) {
        for (const u32 f : chosen) {
            regions.push_back({f});
        }
        return regions;
    }
    const Topology& topology = mesh.topology();
    DisjointSet sets(topology.faceCount());
    std::vector<u8> listed(topology.faceCount(), 0);
    for (const u32 f : chosen) {
        listed[f] = 1;
    }
    const auto join = [&](u32 a, u32 b) {
        if (listed[a] != 0 && listed[b] != 0) {
            sets.attach(b, a);
        }
    };
    for (const u32 f : chosen) {
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            const FaceId across = topology.face(Topology::opposite(h));
            if (across.valid() && !topology.isDeleted(across)) {
                join(f, across.value());
                continue;
            }
            // A crack: the face on the far side of the twin edge is as good as
            // a neighbour, so a crease the weld kept apart is one region.
            for (const u32 other : twins.of(Topology::edge(h).value())) {
                for (u32 side = 0; side < 2; ++side) {
                    const FaceId beside = topology.face(Topology::halfedge(EdgeId(other), side));
                    if (beside.valid() && !topology.isDeleted(beside)) {
                        join(f, beside.value());
                    }
                }
            }
        }
    }
    std::unordered_map<u32, std::vector<u32>> groups;
    for (const u32 f : chosen) {
        groups[sets.find(f)].push_back(f);
    }
    for (auto& entry : groups) {
        regions.push_back(sortedUnique(std::move(entry.second)));
    }
    std::sort(regions.begin(), regions.end());
    return regions;
}

/// @p region's boundary and its per-fan copies, added to @p build's
/// vertices (§3.8). A boundary edge has exactly one side in *this* region; a
/// twin edge with both sides in it has none. `regionOf` names every face's
/// region, so By Polygon walls the edge between two chosen faces twice.
Grown growRegion(const Mesh& mesh, const Twins& twins, const std::vector<u32>& region,
                 const std::vector<u32>& regionOf, u32 index, FaceRebuild& build,
                 const std::vector<u8>& pinned, bool borders) {
    Grown grown;
    const Topology& topology = mesh.topology();
    const auto selected = [&](FaceId f) {
        return f.valid() && f.value() < regionOf.size() && regionOf[f.value()] == index;
    };
    // Sorted ids, not a flag per mesh vertex: By Polygon grows a region per
    // face, and a whole-mesh press would clear the mesh's worth each time.
    std::vector<u32> onBoundary;
    for (const u32 f : region) {
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            const FaceId across = topology.face(Topology::opposite(h));
            if (selected(across)) {
                continue; // an inside edge
            }
            bool twinInside = false;
            bool twinned = false;
            if (!across.valid()) {
                for (const u32 other : twins.of(Topology::edge(h).value())) {
                    twinned = true;
                    for (u32 side = 0; side < 2; ++side) {
                        twinInside =
                            twinInside ||
                            selected(topology.face(Topology::halfedge(EdgeId(other), side)));
                    }
                }
            }
            if (twinInside) {
                continue; // a crease the region holds both sides of
            }
            if (!across.valid() && !twinned && !borders) {
                grown.holes.push_back(h);
                continue;
            }
            grown.boundary.push_back(h);
            onBoundary.push_back(topology.from(h).value());
            onBoundary.push_back(topology.to(h).value());
        }
    }
    onBoundary = sortedUnique(std::move(onBoundary));
    // Every vertex of the region: the ones on its boundary are copied once per
    // fan of its faces, the rest move as they are.
    std::vector<u32> vertices;
    for (const u32 f : region) {
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            vertices.push_back(topology.from(h).value());
        }
    }
    for (const u32 v : sortedUnique(std::move(vertices))) {
        if (v < pinned.size() && pinned[v] != 0) {
            continue; // a hinge's vertex (§3.8): neither copied nor moved
        }
        if (!std::binary_search(onBoundary.begin(), onBoundary.end(), v)) {
            grown.inside.push_back(v);
            continue;
        }
        // The fan's runs, rotated so none wraps: one copy per run, which keeps
        // a region that touches itself at a vertex manifold.
        std::vector<u32> around;
        for (const HalfedgeId h : topology.voh(VertexId(v))) {
            if (!topology.isBoundary(h)) {
                around.push_back(topology.face(h).value());
            }
        }
        if (around.empty()) {
            continue;
        }
        std::size_t start = 0;
        for (std::size_t i = 0; i < around.size(); ++i) {
            if (!selected(FaceId(around[i]))) {
                start = (i + 1) % around.size();
                break;
            }
        }
        u32 current = kInvalidId;
        for (std::size_t i = 0; i < around.size(); ++i) {
            const u32 f = around[(start + i) % around.size()];
            if (!selected(FaceId(f))) {
                current = kInvalidId;
                continue;
            }
            if (current == kInvalidId) {
                current = build.addVertex(v);
                grown.copies.push_back(current);
                grown.copiedFrom.push_back(v);
            }
            grown.copyOfFan[pairKey(v, f)] = current;
        }
    }
    return grown;
}

/// The new vertex @p face uses at @p vertex: its copy when the fan has one,
/// else the vertex itself.
u32 useAt(const Grown& grown, u32 vertex, u32 face) {
    const auto found = grown.copyOfFan.find(pairKey(vertex, face));
    return found == grown.copyOfFan.end() ? vertex : found->second;
}

/// The rings Extrude and Inset both build (§3.8): every region's faces moved
/// onto their per-fan copies, and one quad on each boundary edge, wound the way
/// the region face's own halfedge runs and taking that face's two corners at
/// the edge (§3.12's zero-width strip). Nothing moves here: the amount does
/// that. The regions' `Grown` come back for the caller to aim. With @p segments
/// above 1 each wall is that many rows, each copy climbing through its rungs.
std::vector<Grown> growRings(const Mesh& mesh, const Twins& twins,
                             const std::vector<std::vector<u32>>& regions,
                             const std::vector<u32>& regionOf, FaceRebuild& build, ModelPlan& plan,
                             const std::vector<u8>& pinned, u32 segments, bool borders) {
    const Topology& topology = mesh.topology();
    std::vector<Grown> grown;
    for (u32 r = 0; r < regions.size(); ++r) {
        grown.push_back(growRegion(mesh, twins, regions[r], regionOf, r, build, pinned, borders));
        Grown& made = grown.back();
        if (segments > 1) {
            made.rungs.resize(made.copies.size());
            for (std::size_t i = 0; i < made.copies.size(); ++i) {
                for (u32 k = 1; k < segments; ++k) {
                    made.rungs[i].push_back(build.addVertex(made.copiedFrom[i]));
                }
            }
        }
        // Row k's corner over @p vertex: the vertex at the bottom, its copy at
        // the top, a rung between. A vertex that is its own copy (pinned) is
        // every row's.
        const auto rung = [&](u32 vertex, u32 copy, u32 k) {
            if (k == 0 || copy == vertex) {
                return vertex;
            }
            return k >= segments ? copy : made.rungs[copy - made.copies.front()][k - 1];
        };
        for (const u32 f : regions[r]) {
            u32 corner = build.firstCorner(f);
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                build.setCorner(corner++, useAt(made, topology.from(h).value(), f));
            }
            plan.changedFaces.push_back(f);
            plan.selection.faces.push_back(f);
        }
        for (const HalfedgeId h : made.boundary) {
            const u32 f = topology.face(h).value();
            const u32 from = topology.from(h).value();
            const u32 to = topology.to(h).value();
            const u32 fromCopy = useAt(made, from, f);
            const u32 toCopy = useAt(made, to, f);
            const HalfedgeId next = topology.next(h);
            const HalfedgeId sources[4] = {h, next, next, h};
            u32 first = kInvalidId;
            for (u32 k = 0; k < segments; ++k) {
                const u32 loop[4] = {rung(from, fromCopy, k), rung(to, toCopy, k),
                                     rung(to, toCopy, k + 1), rung(from, fromCopy, k + 1)};
                const u32 ring = build.addWall(loop, sources, f);
                if (ring != kInvalidId) {
                    plan.changedFaces.push_back(ring);
                    first = first == kInvalidId ? ring : first;
                }
            }
            made.walls.push_back(first);
        }
    }
    return grown;
}

/// Every edge of every face a tool changed, for §3.12's derivations.
void touchFaces(const Mesh& mesh, ModelPlan& plan) {
    const Topology& topology = std::as_const(mesh).topology();
    for (const u32 f : plan.changedFaces) {
        if (f >= topology.faceCount() || topology.isDeleted(FaceId(f))) {
            continue;
        }
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            plan.touchedEdges.push_back(Topology::edge(h).value());
        }
    }
    plan.touchedEdges = sortedUnique(std::move(plan.touchedEdges));
    plan.changedFaces = sortedUnique(std::move(plan.changedFaces));
    plan.selection.normalise();
}

/// The fresh merge groups @p made ask for, so nothing welds a copy back onto
/// what it came from, and a fresh `apart` stamp, so no point joins it to its
/// source either (Q8).
void freshGroups(Mesh& mesh, const std::vector<u32>& made) {
    if (made.empty()) {
        return;
    }
    const std::span<u32> groups = MergeGroupsOf(mesh);
    u32 next = FreshMergeGroup(mesh);
    for (const u32 v : made) {
        if (v < groups.size()) {
            groups[v] = next++;
        }
    }
    MarkApart(mesh, made);
}

/// Every per-fan copy @p rings made, and every rung between, ascending.
std::vector<u32> copiesOf(const std::vector<Grown>& rings) {
    std::vector<u32> made;
    for (const Grown& grown : rings) {
        made.insert(made.end(), grown.copies.begin(), grown.copies.end());
        for (const std::vector<u32>& rungs : grown.rungs) {
            made.insert(made.end(), rungs.begin(), rungs.end());
        }
    }
    return sortedUnique(std::move(made));
}

/// The miter of two offset lines: where the line `amount` in from one edge
/// meets the line `amount` in from the other, per unit of amount, given each
/// edge's unit inward perpendicular. None when the edges fold back on each
/// other to within @p fold (`1 + first.second`).
std::optional<Vector3f> miterOf(const Vector3f& first, const Vector3f& second, f32 fold) {
    const f32 open = 1.0f + first.dot(second);
    if (!(open > fold)) {
        return std::nullopt;
    }
    return (first + second) * (1.0f / open);
}

/// @p v turned about the unit @p axis by the angle whose cosine is @p c and
/// sine @p s (Rodrigues).
Vector3f turned(const Vector3f& v, const Vector3f& axis, f32 c, f32 s) {
    return v * c + cross(axis, v) * s + axis * (axis.dot(v) * (1.0f - c));
}

/// @p v turned by @p radians about the unit @p axis.
Vector3f turned(const Vector3f& v, const Vector3f& axis, f32 radians) {
    return turned(v, axis, std::cos(radians), std::sin(radians));
}

/// Blender's shell factor: how much further than its normal a point moves so
/// each face it carries ends up the full amount off its old plane, the faces
/// weighted by their angle at it. Held at 10, past which they nearly fold.
f32 shellFactor(const Vector3f& normal, std::span<const std::pair<Vector3f, f32>> faces) {
    f32 shell = 0.0f;
    f32 weight = 0.0f;
    for (const auto& [face, angle] : faces) {
        const f32 cosine = std::abs(normal.dot(face));
        shell += angle * (cosine < 0.1f ? 10.0f : 1.0f / cosine);
        weight += angle;
    }
    return weight > kNegligible ? shell / weight : 1.0f;
}

/// The angle @p face makes at the corner @p h leaves from.
f32 cornerAngle(const Topology& topology, std::span<const Vector3f> places, HalfedgeId h) {
    const u32 v = topology.from(h).value();
    const u32 next = topology.to(h).value();
    const u32 prev = topology.from(topology.prev(h)).value();
    if (v >= places.size() || next >= places.size() || prev >= places.size()) {
        return 0.0f;
    }
    const Vector3f a = unitOr(places[next] - places[v], Vector3f{0.0f, 0.0f, 0.0f});
    const Vector3f b = unitOr(places[prev] - places[v], Vector3f{0.0f, 0.0f, 0.0f});
    return std::acos(std::clamp(a.dot(b), -1.0f, 1.0f));
}

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
