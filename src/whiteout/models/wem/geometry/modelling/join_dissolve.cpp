// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/join_dissolve.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iterator>
#include <numeric>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>
#include <queue>

#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../disjoint_set.h"
#include "../modelling_common.h"
#include "../rebuild.h"
#include "../weld.h"
#include "kit.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using namespace welddetail;
using modellingdetail::angleBetween;
using modellingdetail::dividedBy;
using modellingdetail::dotOf;
using modellingdetail::drawnOf;
using modellingdetail::joined;
using modellingdetail::kPi;
using modellingdetail::kTie;
using modellingdetail::lengthOf;
using modellingdetail::liveFaces;
using modellingdetail::loopOf;
using modellingdetail::maskOf;
using modellingdetail::newell;
using modellingdetail::newellUnit;
using modellingdetail::placesOf;
using modellingdetail::positionsOf;
using modellingdetail::sameCorner;
using modellingdetail::sortedUnique;
using modellingdetail::storeRows;
using modellingdetail::toDouble;
using modellingdetail::ToolScope;
using modellingdetail::triangleNormal;

/// §3.2's delimit for joining across interior edge @p edge: the same section
/// and smoothing group, every corner layer equal at both ends, and (when
/// @p flagged) no `seam` or `sharp` on the edge.
bool joinable(const Mesh& mesh, EdgeId edge, bool flagged) {
    const Topology& topology = mesh.topology();
    const HalfedgeId h0 = Topology::halfedge(edge, 0);
    const HalfedgeId h1 = Topology::halfedge(edge, 1);
    const FaceId fa = topology.face(h0);
    const FaceId fb = topology.face(h1);
    if (!fa.valid() || !fb.valid() || fa == fb) {
        return false;
    }
    const std::span<const u32> sections = mesh.faceSections();
    if (fa.index() < sections.size() && fb.index() < sections.size() &&
        sections[fa.index()] != sections[fb.index()]) {
        return false;
    }
    const std::span<const u32> smoothing =
        mesh.attributes.get<const u32>(names::kSmoothGroup, Domain::Face);
    if (fa.index() < smoothing.size() && fb.index() < smoothing.size() &&
        smoothing[fa.index()] != smoothing[fb.index()]) {
        return false;
    }
    if (flagged) {
        const std::span<const u8> seam = mesh.attributes.get<const u8>(names::kSeam, Domain::Edge);
        const std::span<const u8> sharp =
            mesh.attributes.get<const u8>(names::kSharp, Domain::Edge);
        if ((edge.index() < seam.size() && seam[edge.index()] != 0) ||
            (edge.index() < sharp.size() && sharp[edge.index()] != 0)) {
            return false;
        }
    }
    // One corner per vertex survives a join: both sides must already agree.
    return sameCorner(mesh, h0, topology.next(h1)) && sameCorner(mesh, topology.next(h0), h1);
}

/// The loop a join across @p edge would leave, as vertex ids: @p edge's side-0
/// face from past the edge round to it, then the other face the same way.
std::vector<u32> mergedLoop(const Topology& topology, EdgeId edge) {
    std::vector<u32> out;
    for (u32 side = 0; side < 2; ++side) {
        const HalfedgeId h = Topology::halfedge(edge, side);
        for (HalfedgeId walk = topology.next(h); walk != h; walk = topology.next(walk)) {
            out.push_back(topology.from(walk).value());
        }
    }
    return out;
}

} // namespace

namespace modellingdetail {

/// Builds every row once: the table as it stands, with @p rows written over it
/// and @p cleared emptied.
void storeRows(Mesh& mesh, const std::unordered_map<u32, std::vector<u32>>& rows,
               const std::vector<u32>& cleared) {
    const u32 slots = std::as_const(mesh).topology().faceCount();
    FaceTriangulationBuilder builder(slots);
    for (u32 f = 0; f < slots; ++f) {
        builder.set(f, mesh.triangulation.row(f));
    }
    for (const u32 f : cleared) {
        builder.set(f, {});
    }
    for (const auto& [face, row] : rows) {
        builder.set(face, row);
    }
    mesh.triangulation = builder.build();
}

} // namespace modellingdetail

namespace {

std::vector<u8> faceMask(const Mesh& mesh, const ElementSet& faces) {
    const Topology& topology = mesh.topology();
    return maskOf(liveFaces(topology, faces.faces), topology.faceCount());
}

/// The cost of joining triangles (a, b, c) and (b, a, d) across a-b into the
/// quad a, d, b, c: how far it is from flat, from rectangular, and from
/// convex, each on [0, 1]. The three-term sum Blender's join ranks by (R§2.2).
struct QuadShape {
    bool convex = false;
    f64 cost = 0.0;
    f64 worstCorner = 0.0; ///< The largest |corner angle - 90 degrees|.
    f64 bend = 0.0;        ///< The angle between the two triangles' normals.
};

} // namespace

namespace modellingdetail {

Vector3d triangleNormal(const Vector3f& a, const Vector3f& b, const Vector3f& c) {
    const Vector3d n = cross(toDouble(b - a), toDouble(c - a));
    const f64 l = lengthOf(n);
    return l > 0.0 ? dividedBy(n, l) : n;
}

} // namespace modellingdetail

namespace {

f64 triangleArea(const Vector3f& a, const Vector3f& b, const Vector3f& c) {
    return 0.5 * lengthOf(cross(toDouble(b - a), toDouble(c - a)));
}

QuadShape quadShape(const std::array<Vector3f, 4>& q) {
    QuadShape out;
    const Vector3d n = newellUnit(q);
    // Convex, no bowtie: every corner turns the Newell normal's way.
    out.convex = true;
    for (u32 i = 0; i < 4; ++i) {
        const Vector3f& p = q[(i + 3) % 4];
        const Vector3f& c = q[i];
        const Vector3f& x = q[(i + 1) % 4];
        out.convex = out.convex && dotOf(triangleNormal(p, c, x), n) > 0.0;
    }
    // Flatness: the two ways of splitting it, each triangle pair's bend.
    const f64 bend02 =
        angleBetween(triangleNormal(q[0], q[1], q[2]), triangleNormal(q[0], q[2], q[3]));
    const f64 bend13 =
        angleBetween(triangleNormal(q[1], q[2], q[3]), triangleNormal(q[1], q[3], q[0]));
    out.bend = std::max(bend02, bend13);
    const f64 flatness = (bend02 + bend13) / (2.0 * kPi);
    // Rectangularity: each corner's distance from a right angle.
    f64 right = 0.0;
    for (u32 i = 0; i < 4; ++i) {
        const f64 angle =
            angleBetween(toDouble(q[(i + 3) % 4] - q[i]), toDouble(q[(i + 1) % 4] - q[i]));
        const f64 off = std::abs(angle - kPi / 2.0);
        out.worstCorner = std::max(out.worstCorner, off);
        right += off;
    }
    right /= 2.0 * kPi;
    // Concavity: how unequal the two splits' areas are.
    const f64 area02 = triangleArea(q[0], q[1], q[2]) + triangleArea(q[0], q[2], q[3]);
    const f64 area13 = triangleArea(q[1], q[2], q[3]) + triangleArea(q[1], q[3], q[0]);
    const f64 larger = std::max(area02, area13);
    const f64 concave = larger > 0.0 ? 1.0 - std::min(area02, area13) / larger : 1.0;
    out.cost = flatness + right + concave;
    return out;
}

struct Join {
    f64 cost;
    u32 edge;
};

/// Every edge whose two triangles To Quads may join (§3.2), cheapest first.
/// @p chosen, per face, keeps it to those faces; empty is every face.
std::vector<Join> joinCandidates(const Mesh& mesh, const std::vector<u8>& chosen,
                                 const JoinTrianglesParams& params) {
    const std::span<const Vector3f> positions = positionsOf(mesh);
    const Topology& topology = mesh.topology();
    const auto wanted = [&](FaceId f) { return chosen.empty() || chosen[f.index()] != 0; };
    std::vector<Join> candidates;
    for (u32 e = 0; e < topology.edgeCount(); ++e) {
        const EdgeId edge(e);
        if (topology.isDeleted(edge) || topology.isBoundary(edge)) {
            continue;
        }
        const HalfedgeId h0 = Topology::halfedge(edge, 0);
        const HalfedgeId h1 = Topology::halfedge(edge, 1);
        const FaceId fa = topology.face(h0);
        const FaceId fb = topology.face(h1);
        if (!wanted(fa) || !wanted(fb) || topology.valence(fa) != 3 || topology.valence(fb) != 3 ||
            !joinable(mesh, edge, params.delimitFlagged)) {
            continue;
        }
        const u32 a = topology.from(h0).value();
        const u32 b = topology.to(h0).value();
        const u32 c = topology.to(topology.next(h0)).value();
        const u32 d = topology.to(topology.next(h1)).value();
        const std::array<Vector3f, 4> quad{positions[a], positions[d], positions[b], positions[c]};
        const QuadShape shape = quadShape(quad);
        const f64 faceBend = angleBetween(triangleNormal(positions[a], positions[b], positions[c]),
                                          triangleNormal(positions[b], positions[a], positions[d]));
        if (!shape.convex || faceBend > params.faceAngle || shape.worstCorner > params.shapeAngle) {
            continue;
        }
        candidates.push_back({shape.cost, e});
    }
    std::sort(candidates.begin(), candidates.end(), [](const Join& x, const Join& y) {
        return x.cost != y.cost ? x.cost < y.cost : x.edge < y.edge;
    });
    return candidates;
}

} // namespace

std::vector<u8> JoinDiagonals(const Mesh& mesh) {
    const JoinTrianglesParams params;
    std::vector<u8> out;
    if (!mesh.hasConnectivity()) {
        return out;
    }
    const Topology& topology = mesh.topology();
    // A mask even where nothing pairs: it is what tells a walker the mesh has
    // triangles to pass.
    for (u32 f = 0; f < topology.faceCount() && out.empty(); ++f) {
        if (!topology.isDeleted(FaceId(f)) && topology.valence(FaceId(f)) == 3) {
            out.assign(topology.edgeCount(), 0);
        }
    }
    std::vector<u8> taken(topology.faceCount(), 0);
    for (const Join& candidate : joinCandidates(mesh, {}, params)) {
        const HalfedgeId h0 = Topology::halfedge(EdgeId(candidate.edge), 0);
        const HalfedgeId h1 = Topology::halfedge(EdgeId(candidate.edge), 1);
        const FaceId fa = topology.face(h0);
        const FaceId fb = topology.face(h1);
        // Two triangles on the same three vertices make no quad: the join skips them too.
        if (taken[fa.index()] != 0 || taken[fb.index()] != 0 ||
            topology.to(topology.next(h0)) == topology.to(topology.next(h1))) {
            continue;
        }
        taken[fa.index()] = 1;
        taken[fb.index()] = 1;
        out[candidate.edge] = 1;
    }
    return out;
}

ModelPlan PlanJoinTriangles(Mesh& handed, const PointTable& points, const ElementSet& faces,
                            const JoinTrianglesParams& params) {
    (void)points;
    ToolScope tool(handed);
    ModelPlan& plan = tool.plan();
    if (faces.faces.empty()) {
        // A mesh with no face has nothing to join: a no-op, so the Mesh level
        // running it on every mesh is not refused (JQ-2).
        if (tool.mesh().faceSet().faceCount() == 0) {
            plan.renumbers = false;
            return tool.done();
        }
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    Mesh& mesh = tool.commit();
    const Mesh& readable = mesh;
    const std::vector<Join> candidates =
        joinCandidates(readable, faceMask(readable, faces), params);

    std::vector<u8> taken(readable.topology().faceCount(), 0);
    std::unordered_map<u32, std::vector<u32>> rows;
    std::vector<u32> cleared;
    std::vector<u32> joined;
    for (const Join& candidate : candidates) {
        const Topology& topology = readable.topology();
        const EdgeId edge(candidate.edge);
        if (topology.isDeleted(edge)) {
            continue;
        }
        const FaceId fa = topology.face(Topology::halfedge(edge, 0));
        const FaceId fb = topology.face(Topology::halfedge(edge, 1));
        if (taken[fa.index()] != 0 || taken[fb.index()] != 0) {
            continue;
        }
        const FaceId lower = fa.value() < fb.value() ? fa : fb;
        detail::Dissolved dissolved = detail::DissolveEdgeDeferred(mesh, edge, lower);
        if (!dissolved.ok) {
            continue; // a duplicate face, or a repeated vertex: skipped
        }
        taken[fa.index()] = 1;
        taken[fb.index()] = 1;
        rows[dissolved.kept.value()] = std::move(dissolved.joined);
        cleared.push_back(dissolved.gone.value());
        joined.push_back(dissolved.kept.value());
        plan.dissolvedEdges.push_back(edge.value());
    }
    if (!joined.empty()) {
        storeRows(mesh, rows, cleared);
    }
    plan.changed = static_cast<u32>(joined.size());
    if (params.deselectJoined) {
        for (const u32 f : faces.faces) {
            if (f < taken.size() && taken[f] == 0 && !readable.topology().isDeleted(FaceId(f))) {
                plan.selection.faces.push_back(f);
            }
        }
    } else {
        plan.selection.faces = joined;
    }
    plan.selection.normalise();
    plan.renumbers = !joined.empty();
    return tool.done();
}

ModelPlan PlanLimitedDissolve(Mesh& handed, const PointTable& points, const ElementSet& faces,
                              const LimitedDissolveParams& params) {
    (void)points;
    ToolScope tool(handed);
    ModelPlan& plan = tool.plan();
    if (faces.faces.empty()) {
        // A mesh with no face has nothing to join: a no-op, so the Mesh level
        // running it on every mesh is not refused (JQ-2).
        if (tool.mesh().faceSet().faceCount() == 0) {
            plan.renumbers = false;
            return tool.done();
        }
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    Mesh& mesh = tool.commit();
    const Mesh& readable = mesh;
    std::vector<u8> chosen = faceMask(readable, faces);
    const std::span<const Vector3f> positions = positionsOf(readable);
    std::vector<Vector3d> normals(readable.topology().faceCount());
    std::vector<u8> measured(normals.size(), 0);
    const auto normalOf = [&](FaceId f) {
        if (measured[f.index()] == 0) {
            normals[f.index()] = newellUnit(placesOf(positions, loopOf(readable.topology(), f)));
            measured[f.index()] = 1;
        }
        return normals[f.index()];
    };
    // Costs are static (the dihedral between two faces does not change when a
    // third merges elsewhere); equal costs are decided as the region grows.
    struct Dissolve {
        f64 cost;
        u32 edge;
    };
    std::vector<Dissolve> candidates;
    {
        const Topology& topology = readable.topology();
        for (u32 e = 0; e < topology.edgeCount(); ++e) {
            const EdgeId edge(e);
            if (topology.isDeleted(edge) || topology.isBoundary(edge)) {
                continue;
            }
            const FaceId fa = topology.face(Topology::halfedge(edge, 0));
            const FaceId fb = topology.face(Topology::halfedge(edge, 1));
            if (chosen[fa.index()] == 0 || chosen[fb.index()] == 0 ||
                !joinable(readable, edge, params.delimitFlagged)) {
                continue;
            }
            const f64 cost = angleBetween(normalOf(fa), normalOf(fb));
            if (cost <= params.angle) {
                candidates.push_back({cost, e});
            }
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Dissolve& x, const Dissolve& y) {
        return x.cost != y.cost ? x.cost < y.cost : x.edge < y.edge;
    });

    std::vector<u32> cleared;
    std::vector<u32> merged;
    // Among equal costs: prefer leaving each end's two last edges straight.
    const auto penaltyOf = [&](EdgeId edge) {
        const Topology& topology = readable.topology();
        f64 penalty = 0.0;
        for (u32 side = 0; side < 2; ++side) {
            const VertexId v = side == 0 ? topology.from(Topology::halfedge(edge, 0))
                                         : topology.to(Topology::halfedge(edge, 0));
            std::array<VertexId, 2> others;
            u32 count = 0;
            for (const HalfedgeId h : topology.voh(v)) {
                if (Topology::edge(h) != edge && count++ < 2) {
                    others[count - 1] = topology.to(h);
                }
            }
            if (count == 2) {
                const Vector3d u = toDouble(positions[others[0].value()] - positions[v.value()]);
                const Vector3d w = toDouble(positions[others[1].value()] - positions[v.value()]);
                penalty += std::abs(kPi - angleBetween(u, w));
            }
        }
        return penalty;
    };
    // The joins (JP-1) as a union-find over face slots: a region's root is the
    // face each join keeps, the lower slot. An absorbed face's halfedges keep
    // its old slot until the end, so reads go through `faceOf`; a region's row
    // is its faces' own rows chained lower first (§2.3) and its halfedges are
    // named for it once, when every join is done.
    const u32 slots = readable.topology().faceCount();
    DisjointSet regions(slots);
    const auto faceOf = [&](HalfedgeId h) {
        const FaceId f = readable.topology().face(h);
        return f.valid() ? FaceId(regions.find(f.value())) : f;
    };
    std::vector<std::vector<u32>> own(slots);      // per slot, its own drawn row
    std::vector<u32> chainNext(slots, kInvalidId); // the next slot of its region's row
    std::vector<u32> chainTail(slots);             // per root, its row's last slot
    std::iota(chainTail.begin(), chainTail.end(), 0u);
    const auto rowOf = [&](u32 root, std::vector<u32>& out) {
        for (u32 f = root; f != kInvalidId; f = chainNext[f]) {
            out.insert(out.end(), own[f].begin(), own[f].end());
        }
    };
    const auto unionOf = [&](u32 a, u32 b) {
        std::vector<u32> row;
        rowOf(std::min(a, b), row);
        rowOf(std::max(a, b), row);
        return row;
    };
    // Per root, the ranking's cheap facts: its corners, sorted, for a repeat;
    // its Newell vector, which a join adds; a cone round its normal holding
    // every drawn triangle, so the flatness cap is a bound unless the bound is
    // not enough; and what says its row stays a valid cut (`RowValid`) without
    // measuring it -- the row is one, its thinnest triangle, its longest side.
    std::vector<std::vector<u32>> cornerSet(slots);
    std::vector<Vector3d> twice(slots, Vector3d{0.0, 0.0, 0.0}); // the Newell vectors
    std::vector<Vector3d> axis(slots, Vector3d{0.0, 0.0, 1.0});
    std::vector<f64> spread(slots, 0.0);
    std::vector<u8> sound(slots, 0);
    std::vector<f64> thinnest(slots, 0.0); // the least |cross| of a triangle of its row
    std::vector<f64> longest(slots, 0.0);  // its loop's longest side, squared
    const auto unit = [](const Vector3d& v) {
        const f64 length = lengthOf(v);
        return length > 0.0 ? dividedBy(v, length) : v;
    };
    for (u32 f = 0; f < slots; ++f) {
        if (readable.topology().isDeleted(FaceId(f))) {
            continue;
        }
        const std::vector<u32> loop = loopOf(readable.topology(), FaceId(f));
        twice[f] = newell(placesOf(positions, loop));
        for (std::size_t i = 0; i < loop.size(); ++i) {
            const Vector3d side =
                toDouble(positions[loop[(i + 1) % loop.size()]] - positions[loop[i]]);
            longest[f] = std::max(longest[f], dotOf(side, side));
        }
        cornerSet[f] = loop;
        std::sort(cornerSet[f].begin(), cornerSet[f].end());
        own[f] = loop.size() == 3 ? loop : drawnOf(readable, FaceId(f));
        axis[f] = unit(twice[f]);
        thinnest[f] = FLT_MAX;
        for (std::size_t t = 0; t + 2 < own[f].size(); t += 3) {
            const Vector3f& a = positions[own[f][t]];
            const Vector3f& b = positions[own[f][t + 1]];
            const Vector3f& c = positions[own[f][t + 2]];
            spread[f] = std::max(spread[f], angleBetween(axis[f], triangleNormal(a, b, c)));
            thinnest[f] = std::min(thinnest[f], lengthOf(cross(toDouble(b - a), toDouble(c - a))));
        }
        sound[f] = loop.size() == 3 ? (thinnest[f] > 0.0 ? 1 : 0)
                                    : (RowValid(loop, positions, own[f]) ? 1 : 0);
    }
    // Refused now, refused later too: the faces only grow. @p bound: how far
    // the union's triangles may stray from its normal, exact when the cones
    // were not enough.
    const auto quick = [&](u32 e, f64& penalty, f64& bound) {
        const Topology& topology = readable.topology();
        const EdgeId edge(e);
        if (topology.isDeleted(edge) || topology.isBoundary(edge)) {
            return false;
        }
        const u32 a = faceOf(Topology::halfedge(edge, 0)).value();
        const u32 b = faceOf(Topology::halfedge(edge, 1)).value();
        if (a == b) {
            return false;
        }
        const std::vector<u32>& fewer =
            cornerSet[a].size() <= cornerSet[b].size() ? cornerSet[a] : cornerSet[b];
        const std::vector<u32>& more =
            cornerSet[a].size() <= cornerSet[b].size() ? cornerSet[b] : cornerSet[a];
        u32 shared = 0;
        for (const u32 v : fewer) {
            shared += std::binary_search(more.begin(), more.end(), v) ? 1u : 0u;
        }
        if (shared > 2) {
            return false; // the joined loop would repeat a vertex
        }
        const Vector3d n = unit(twice[a] + twice[b]);
        bound =
            std::max(angleBetween(axis[a], n) + spread[a], angleBetween(axis[b], n) + spread[b]);
        if (!(bound <= params.angle)) {
            const std::vector<u32> row = unionOf(a, b);
            bound = 0.0;
            for (std::size_t t = 0; t + 2 < row.size(); t += 3) {
                const f64 off =
                    angleBetween(n, triangleNormal(positions[row[t]], positions[row[t + 1]],
                                                   positions[row[t + 2]]));
                if (off > params.angle) {
                    return false;
                }
                bound = std::max(bound, off);
            }
        }
        penalty = penaltyOf(edge);
        return true;
    };
    // The join `quick` just passed: the row checked, then the edge's two
    // halfedges unlinked as `DissolveEdgeDeferred` does, the faces' pointers
    // left for the end.
    const auto join = [&](u32 e, f64 bound) {
        const EdgeId edge(e);
        const u32 a = faceOf(Topology::halfedge(edge, 0)).value();
        const u32 b = faceOf(Topology::halfedge(edge, 1)).value();
        const u32 kept = std::min(a, b);
        const u32 gone = std::max(a, b);
        // Two valid cuts sharing one side are one valid cut of the joined loop,
        // that side a diagonal, as long as every triangle still faces the
        // joined plane by `RowValid`'s own margin; else it is measured.
        const f64 least = std::min(thinnest[a], thinnest[b]);
        const f64 side = std::max(longest[a], longest[b]);
        const bool sure = sound[a] != 0 && sound[b] != 0 && bound < 1.5 &&
                          0.5 * least * std::cos(bound) > 1.001e-6 * side;
        if (!sure && !RowValid(mergedLoop(readable.topology(), edge), positions, unionOf(a, b))) {
            return false;
        }
        std::vector<u32> joined;
        joined.reserve(cornerSet[a].size() + cornerSet[b].size());
        std::set_union(cornerSet[a].begin(), cornerSet[a].end(), cornerSet[b].begin(),
                       cornerSet[b].end(), std::back_inserter(joined));
        {
            // A face with these corners already there would be its duplicate.
            const Topology& topology = readable.topology();
            for (const HalfedgeId h : topology.voh(topology.from(Topology::halfedge(edge, 0)))) {
                const FaceId g = faceOf(h);
                if (g.valid() && g.value() != a && g.value() != b &&
                    cornerSet[g.value()].size() == joined.size() &&
                    cornerSet[g.value()] == joined) {
                    return false;
                }
            }
        }
        Topology& topology = mesh.topology();
        const u32 keepSide = faceOf(Topology::halfedge(edge, 1)).value() == kept ? 1u : 0u;
        const HalfedgeId h0 = Topology::halfedge(edge, keepSide);
        const HalfedgeId h1 = Topology::halfedge(edge, keepSide ^ 1u);
        const HalfedgeId p0 = topology.prev(h0);
        const HalfedgeId n0 = topology.next(h0);
        const HalfedgeId p1 = topology.prev(h1);
        const HalfedgeId n1 = topology.next(h1);
        const VertexId va = topology.from(h0);
        const VertexId vb = topology.from(h1);
        topology.setNext(p0, n1);
        topology.setNext(p1, n0);
        topology.setFaceHalfedge(FaceId(kept), n0);
        topology.setStatus(FaceId(gone), topology.status(FaceId(gone)) | Status::Deleted);
        topology.setStatus(edge, topology.status(edge) | Status::Deleted);
        topology.setStatus(h0, topology.status(h0) | Status::Deleted);
        topology.setStatus(h1, topology.status(h1) | Status::Deleted);
        if (topology.outgoing(va) == h0) {
            topology.setOutgoing(va, n1);
        }
        if (topology.outgoing(vb) == h1) {
            topology.setOutgoing(vb, n0);
        }
        topology.adjustOutgoing(va);
        topology.adjustOutgoing(vb);
        regions.attach(kept, gone);
        chainNext[chainTail[kept]] = gone;
        chainTail[kept] = chainTail[gone];
        cornerSet[kept] = std::move(joined);
        cornerSet[gone] = {};
        twice[kept] += twice[gone];
        axis[kept] = unit(twice[kept]);
        spread[kept] = bound;
        sound[kept] = 1;
        thinnest[kept] = least;
        longest[kept] = side;
        cleared.push_back(gone);
        merged.push_back(kept);
        plan.dissolvedEdges.push_back(e);
        return true;
    };
    std::vector<u8> waiting(readable.topology().edgeCount(), 0); // queued in the bucket's heap
    for (std::size_t first = 0; first < candidates.size();) {
        std::size_t last = first + 1;
        while (last < candidates.size() && candidates[last].cost - candidates[first].cost <= kTie) {
            ++last;
        }
        // The straightest of the bucket first, lowest id on a tie, from a lazy
        // heap rather than a re-scan of the whole bucket per dissolve (JP-1):
        // an edge's penalty changes only when a dissolve at one of its ends
        // does, and an edge refused once stays refused.
        const auto keyOf = [](f64 penalty) {
            return static_cast<i64>(std::llround(penalty * 1e9));
        };
        using Entry = std::pair<i64, u32>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> heap;
        for (std::size_t i = first; i < last; ++i) {
            f64 penalty = 0.0;
            f64 bound = 0.0;
            if (quick(candidates[i].edge, penalty, bound)) {
                heap.push({keyOf(penalty), candidates[i].edge});
                waiting[candidates[i].edge] = 1;
            }
        }
        while (!heap.empty()) {
            const auto [stored, e] = heap.top();
            heap.pop();
            if (waiting[e] == 0) {
                continue;
            }
            f64 penalty = 0.0;
            f64 bound = 0.0;
            if (!quick(e, penalty, bound)) {
                waiting[e] = 0;
                continue;
            }
            if (keyOf(penalty) > stored) {
                heap.push({keyOf(penalty), e});
                continue;
            }
            const Topology& topology = readable.topology();
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            const VertexId ends[2] = {topology.from(h), topology.to(h)};
            waiting[e] = 0;
            if (!join(e, bound)) {
                continue;
            }
            for (const VertexId end : ends) {
                if (readable.topology().isDeleted(end)) {
                    continue;
                }
                for (const HalfedgeId out : readable.topology().voh(end)) {
                    const u32 near = Topology::edge(out).value();
                    f64 now = 0.0;
                    f64 ignored = 0.0;
                    if (waiting[near] != 0 && quick(near, now, ignored)) {
                        heap.push({keyOf(now), near});
                    }
                }
            }
        }
        first = last;
    }
    if (!merged.empty()) {
        Topology& topology = mesh.topology();
        std::unordered_map<u32, std::vector<u32>> rows;
        for (const u32 f : sortedUnique(merged)) {
            if (topology.isDeleted(FaceId(f))) {
                continue;
            }
            const HalfedgeId start = topology.halfedge(FaceId(f));
            HalfedgeId walk = start;
            do {
                topology.setFace(walk, FaceId(f));
                walk = topology.next(walk);
            } while (walk != start);
            rowOf(f, rows[f]);
        }
        storeRows(mesh, rows, sortedUnique(cleared));
    }
    for (const u32 f : sortedUnique(merged)) {
        if (!readable.topology().isDeleted(FaceId(f))) {
            plan.selection.faces.push_back(f);
        }
    }
    plan.changed = static_cast<u32>(cleared.size());
    plan.renumbers = !merged.empty();
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
