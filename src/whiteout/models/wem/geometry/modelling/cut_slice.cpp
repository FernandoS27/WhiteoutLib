// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/cut_slice.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/delete_flip.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/ops.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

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

using detail::RebuildMapping;
using namespace welddetail;
using modellingdetail::cornerAt;
using modellingdetail::cornerBases;
using modellingdetail::faceArea;
using modellingdetail::facesBeside;
using modellingdetail::freshGroups;
using modellingdetail::joined;
using modellingdetail::loopOf;
using modellingdetail::newellUnit;
using modellingdetail::placesOf;
using modellingdetail::positionsOf;
using modellingdetail::sortedUnique;
using modellingdetail::toDouble;
using modellingdetail::ToolScope;
using modellingdetail::unitOr;
using modellingdetail::whyNotCut;

/// Whether @p at lies inside the polygon @p places (even-odd), on the plane
/// its Newell normal faces most.
bool insideLoop(std::span<const Vector3f> places, const Vector3f& at) {
    const Vector3d n = newellUnit(places);
    const u32 drop = std::abs(n.x) >= std::abs(n.y) && std::abs(n.x) >= std::abs(n.z) ? 0u
                     : std::abs(n.y) >= std::abs(n.z)                                 ? 1u
                                                                                      : 2u;
    const auto flat = [drop](const Vector3f& p) {
        const Vector3d q = toDouble(p);
        return std::array<f64, 2>{q.data[(drop + 1) % 3], q.data[(drop + 2) % 3]};
    };
    const std::array<f64, 2> q = flat(at);
    bool inside = false;
    for (std::size_t i = 0, j = places.size() - 1; i < places.size(); j = i++) {
        const std::array<f64, 2> a = flat(places[i]);
        const std::array<f64, 2> b = flat(places[j]);
        if ((a[1] > q[1]) != (b[1] > q[1]) &&
            q[0] < a[0] + (q[1] - a[1]) * (b[0] - a[0]) / (b[1] - a[1])) {
            inside = !inside;
        }
    }
    return inside;
}

} // namespace

ModelPlan PlanCut(Mesh& handed, const PointTable& points, const CutPoint& from, const CutPoint& to,
                  const Vector3f& plane) {
    (void)points;
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    const Vector3f normal = unitOr(plane, Vector3f{0.0f, 0.0f, 1.0f});
    // Each end as a vertex: a click on one is itself, a click along an edge is
    // `SplitEdge`'s, and a click inside a face is where the chain left it.
    const auto realise = [&](const CutPoint& point, f32 t) -> u32 {
        mesh.ensureConnectivity();
        const Topology& topology = std::as_const(mesh).topology();
        if (point.vertex != kInvalidId && point.vertex < topology.vertexCount() &&
            !topology.isDeleted(VertexId(point.vertex))) {
            return point.vertex;
        }
        if (point.edge != kInvalidId && point.edge < topology.edgeCount() &&
            !topology.isDeleted(EdgeId(point.edge))) {
            const VertexId made = SplitEdge(mesh, EdgeId(point.edge), std::clamp(t, 0.0f, 1.0f));
            return made.valid() ? made.value() : kInvalidId;
        }
        return kInvalidId;
    };
    // The far end first: splitting an edge renumbers the near end's, but a
    // vertex keeps its id, so the near end is taken against what is left. Both
    // on one edge: the split keeps the edge's id on the piece from its first
    // end, so a near click past the far one lies on the other piece (CUT-2).
    const bool oneEdge = from.vertex == kInvalidId && to.vertex == kInvalidId &&
                         from.edge == to.edge &&
                         from.edge < std::as_const(mesh).topology().edgeCount();
    const u32 farEnd =
        oneEdge
            ? std::as_const(mesh).topology().to(Topology::halfedge(EdgeId(from.edge), 0)).value()
            : kInvalidId;
    const u32 target = realise(to, to.t);
    CutPoint near = from;
    f32 nearT = from.t;
    if (oneEdge && target != kInvalidId) {
        const f32 split = std::clamp(to.t, 0.0f, 1.0f);
        const f32 t = std::clamp(from.t, 0.0f, 1.0f);
        if (t == split) {
            return tool.refuse(ModelRefusal::NothingToSlice);
        }
        if (t < split) {
            nearT = t / split;
        } else {
            const Topology& topology = std::as_const(mesh).topology();
            const HalfedgeId piece = topology.findHalfedge(VertexId(target), VertexId(farEnd));
            near.edge = piece.valid() ? Topology::edge(piece).value() : kInvalidId;
            const f32 along = (t - split) / (1.0f - split);
            nearT = piece.valid() && Topology::halfedge(Topology::edge(piece), 0) == piece
                        ? along
                        : 1.0f - along;
        }
    }
    const u32 start = realise(near, nearT);
    if (start == kInvalidId || target == kInvalidId || start == target) {
        return tool.refuse(ModelRefusal::NothingToSlice);
    }
    // The walk: from the vertex it is at, the face that carries on towards the
    // target, and the edge of that face the plane crosses.
    u32 here = start;
    // The plane is the one the two clicks and the eye made, and it stands for
    // the whole walk: re-anchoring it at each step would let it drift off the
    // line the user drew and cross an edge it had already cut.
    const Vector3f anchor = positionsOf(mesh)[start];
    std::vector<u32> chain{start};
    // Each step across a face, checked first: a step outside a concave face,
    // or along corners in line, refuses the whole cut.
    std::vector<std::pair<u32, u32>> made;
    ModelRefusal refused = ModelRefusal::None;
    const auto cutAcross = [&](FaceId face, u32 a, u32 b) {
        const Topology& topology = std::as_const(mesh).topology();
        const HalfedgeId one = cornerAt(topology, face, a);
        const HalfedgeId two = cornerAt(topology, face, b);
        if (!one.valid() || !two.valid() || joined(topology, a, b)) {
            return;
        }
        if (const ModelRefusal why = whyNotCut(mesh, face, a, b); why != ModelRefusal::None) {
            refused = why;
            return;
        }
        if (SplitFaceAt(mesh, one, two).valid()) {
            made.emplace_back(a, b);
        }
    };
    const u32 guard = std::as_const(mesh).topology().faceCount() + 2;
    for (u32 step = 0; step < guard && here != target; ++step) {
        mesh.ensureConnectivity();
        const Topology& topology = std::as_const(mesh).topology();
        const std::span<const Vector3f> at = positionsOf(mesh);
        const Vector3f towards = at[target] - at[here];
        FaceId best;
        u32 crossed = kInvalidId;  // the edge of `best` the plane crosses
        u32 straight = kInvalidId; // a vertex already on the plane, which is used as it is
        f32 nearest = -FLT_MAX;
        const f32 tolerance = CoincidenceTolerance(mesh);
        for (const HalfedgeId h : topology.voh(VertexId(here))) {
            const FaceId face = topology.face(h);
            if (!face.valid() || topology.isDeleted(face)) {
                continue;
            }
            // Does this face hold the target? Then the cut ends inside it.
            bool holds = false;
            for (const HalfedgeId other : topology.fh(face)) {
                holds = holds || topology.from(other).value() == target;
            }
            if (holds) {
                best = face;
                crossed = kInvalidId;
                straight = kInvalidId; // a corner an earlier face had on the plane is not this
                                       // face's (MTX-14)
                nearest = FLT_MAX;
                break;
            }
            // A corner of this face that the plane already runs through is the
            // crossing: stepping onto it cuts no sliver beside it (§3.14).
            bool onCorner = false;
            for (const HalfedgeId other : topology.fh(face)) {
                const u32 v = topology.from(other).value();
                if (v == here || std::abs((at[v] - anchor).dot(normal)) > tolerance) {
                    continue;
                }
                const f32 reach = (at[v] - at[here]).dot(towards);
                onCorner = onCorner || reach > 0.0f;
                if (reach > 0.0f && reach > nearest) {
                    nearest = reach;
                    best = face;
                    crossed = kInvalidId;
                    straight = v;
                }
            }
            if (onCorner) {
                continue; // this face has its crossing already
            }
            // Else the edge of this face, not at `here`, that the plane crosses
            // on the far side, furthest along the way to the target.
            for (const HalfedgeId other : topology.fh(face)) {
                const u32 a = topology.from(other).value();
                const u32 b = topology.to(other).value();
                if (a == here || b == here) {
                    continue;
                }
                const f32 first = (at[a] - anchor).dot(normal);
                const f32 second = (at[b] - anchor).dot(normal);
                if ((first > 0.0f && second > 0.0f) || (first < 0.0f && second < 0.0f)) {
                    continue; // both on one side: the plane misses this edge
                }
                if (std::abs(first) <= tolerance || std::abs(second) <= tolerance) {
                    continue; // it meets the plane at an end: that corner is the crossing
                }
                const f32 span = first - second;
                const f32 t = span == 0.0f ? 0.5f : first / span;
                const Vector3f where = at[a] + (at[b] - at[a]) * t;
                const f32 reach = (where - at[here]).dot(towards);
                if (reach > nearest) {
                    nearest = reach;
                    best = face;
                    crossed = Topology::edge(other).value();
                    straight = kInvalidId;
                }
            }
        }
        if (!best.valid()) {
            break;
        }
        if (crossed == kInvalidId && straight != kInvalidId) {
            // Onto that corner: a cut across the face, and the walk carries on
            // from there.
            cutAcross(best, here, straight);
            if (refused != ModelRefusal::None) {
                break;
            }
            chain.push_back(straight);
            here = straight;
            continue;
        }
        if (crossed == kInvalidId) {
            // The target is in this face: one cut across it, unless an edge
            // already runs between them — a segment along an existing edge is
            // that edge, and nothing is made (§3.14).
            cutAcross(best, here, target);
            if (refused != ModelRefusal::None) {
                break;
            }
            chain.push_back(target);
            here = target;
            break;
        }
        // Cross it: a vertex at the crossing, then the cut from `here` to it.
        const HalfedgeId edge = Topology::halfedge(EdgeId(crossed), 0);
        const u32 a = topology.from(edge).value();
        const u32 b = topology.to(edge).value();
        const f32 first = (at[a] - anchor).dot(normal);
        const f32 second = (at[b] - anchor).dot(normal);
        const f32 span = first - second;
        const VertexId crossing =
            SplitEdge(mesh, EdgeId(crossed), span == 0.0f ? 0.5f : first / span);
        if (!crossing.valid()) {
            break;
        }
        mesh.ensureConnectivity();
        {
            const Topology& built = std::as_const(mesh).topology();
            FaceId face;
            for (const HalfedgeId h : built.voh(VertexId(here))) {
                const FaceId candidate = built.face(h);
                if (!candidate.valid() || built.isDeleted(candidate)) {
                    continue;
                }
                for (const HalfedgeId other : built.fh(candidate)) {
                    if (built.from(other).value() == crossing.value()) {
                        face = candidate;
                    }
                }
                if (face.valid()) {
                    break;
                }
            }
            if (face.valid()) {
                cutAcross(face, here, crossing.value());
                if (refused != ModelRefusal::None) {
                    break;
                }
            }
        }
        chain.push_back(crossing.value());
        here = crossing.value();
    }
    if (refused != ModelRefusal::None) {
        plan.refusal = refused;
        return tool.done();
    }
    // A walk that stopped short -- at a hole, or a border -- did not reach the
    // second click, and a cut is the line between the two (CUT-3).
    if (chain.size() < 2 || here != target) {
        return tool.refuse(ModelRefusal::NothingToSlice);
    }
    mesh.ensureConnectivity();
    const Topology& built = std::as_const(mesh).topology();
    for (std::size_t i = 0; i + 1 < chain.size(); ++i) {
        if (const HalfedgeId h = built.findHalfedge(VertexId(chain[i]), VertexId(chain[i + 1]));
            h.valid()) {
            plan.selection.edges.push_back(Topology::edge(h).value());
            ++plan.changed;
        }
    }
    if (plan.changed == 0) {
        return tool.refuse(ModelRefusal::NothingToSlice);
    }
    // The crease rule reads only the edges the cut made (Q7): one it ran along
    // keeps its flags, and the vertices it went through are shaded again.
    for (const auto& [a, b] : made) {
        if (const HalfedgeId h = built.findHalfedge(VertexId(a), VertexId(b)); h.valid()) {
            plan.touchedEdges.push_back(Topology::edge(h).value());
        }
    }
    plan.touchedEdges = sortedUnique(std::move(plan.touchedEdges));
    plan.reshade.insert(plan.reshade.end(), chain.begin(), chain.end());
    plan.changedFaces = facesBeside(mesh, plan.selection.edges);
    // Where the cut ended, which is where a chain's next segment starts.
    plan.selection.vertices.push_back(chain.back());
    plan.selection.normalise();
    return tool.done();
}

ModelPlan PlanSlice(Mesh& handed, const PointTable& points, const ElementSet& faces,
                    const SliceParams& params) {
    (void)points;
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    const Vector3f normal = unitOr(params.normal, Vector3f{0.0f, 0.0f, 1.0f});
    const f32 tolerance = CoincidenceTolerance(mesh);
    const auto distanceOf = [&](const Vector3f& at) { return (at - params.origin).dot(normal); };
    // Which faces the slice may touch: the selection, or all of them. A split
    // appends its new half past the end, and that half is a wanted face's.
    std::vector<u8> wanted;
    {
        const Topology& topology = std::as_const(mesh).topology();
        wanted.assign(topology.faceCount(), faces.faces.empty() ? 1 : 0);
        for (const u32 f : faces.faces) {
            if (f < wanted.size()) {
                wanted[f] = 1;
            }
        }
    }
    const auto isWanted = [&](FaceId f) {
        return f.valid() && (f.index() >= wanted.size() || wanted[f.index()] != 0);
    };
    // A vertex of a wanted face within the tolerance is put on the plane and
    // used as a crossing: that is what keeps a sliver from being cut off beside
    // it. One no wanted face uses stays where it is (SLC-4).
    {
        const std::span<Vector3f> at =
            mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
        const Topology& topology = std::as_const(mesh).topology();
        for (u32 v = 0; v < at.size() && v < topology.vertexCount(); ++v) {
            if (topology.isDeleted(VertexId(v)) || !topology.outgoing(VertexId(v)).valid()) {
                continue;
            }
            const f32 distance = distanceOf(at[v]);
            if (distance == 0.0f || std::abs(distance) > tolerance) {
                continue;
            }
            bool used = false;
            for (const HalfedgeId h : topology.voh(VertexId(v))) {
                used = used || isWanted(topology.face(h));
            }
            if (used) {
                at[v] = at[v] - normal * distance;
            }
        }
    }
    // Which side of the plane each vertex is on, settled here and not asked
    // again: a snapped vertex is *on* it, whatever the float says afterwards.
    std::vector<i8> side;
    {
        const Topology& topology = std::as_const(mesh).topology();
        const std::span<const Vector3f> at = positionsOf(mesh);
        side.assign(topology.vertexCount(), 0);
        for (u32 v = 0; v < side.size() && v < at.size(); ++v) {
            const f32 distance = distanceOf(at[v]);
            side[v] = std::abs(distance) <= tolerance ? 0 : (distance > 0.0f ? 1 : -1);
        }
    }
    const auto sideOf = [&](u32 vertex) { return vertex < side.size() ? side[vertex] : 0; };
    // Every edge the plane crosses strictly, by its ends: each split renumbers.
    std::vector<std::pair<u32, u32>> crossing;
    {
        const Topology& topology = std::as_const(mesh).topology();
        for (u32 e = 0; e < topology.edgeCount(); ++e) {
            if (topology.isDeleted(EdgeId(e))) {
                continue;
            }
            bool touched = false;
            for (u32 half = 0; half < 2 && !touched; ++half) {
                const FaceId face = topology.face(Topology::halfedge(EdgeId(e), half));
                touched = face.valid() && face.value() < wanted.size() && wanted[face.value()] != 0;
            }
            if (!touched) {
                continue;
            }
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            const u32 a = topology.from(h).value();
            const u32 b = topology.to(h).value();
            if (sideOf(a) * sideOf(b) < 0) {
                crossing.emplace_back(a, b);
            }
        }
    }
    std::vector<u32> onPlane; // the vertices the cut runs through
    for (const auto& [a, b] : crossing) {
        mesh.ensureConnectivity();
        const Topology& topology = std::as_const(mesh).topology();
        const std::span<const Vector3f> at = positionsOf(mesh);
        const HalfedgeId h = topology.findHalfedge(VertexId(a), VertexId(b));
        if (!h.valid()) {
            continue;
        }
        const f32 first = distanceOf(at[a]);
        const f32 second = distanceOf(at[b]);
        if (first == second) {
            continue;
        }
        const VertexId made = SplitEdge(mesh, Topology::edge(h), first / (first - second));
        if (!made.valid()) {
            continue;
        }
        // The lerp lands it on the plane to the float's own precision; the
        // distance it has left is taken off, so the cut is exactly flat.
        const std::span<Vector3f> places =
            mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
        places[made.value()] = places[made.value()] - normal * distanceOf(places[made.value()]);
        onPlane.push_back(made.value());
    }
    {
        // The vertices the plane already ran through are on the cut too.
        const Topology& topology = std::as_const(mesh).topology();
        for (u32 v = 0; v < topology.vertexCount(); ++v) {
            if (!topology.isDeleted(VertexId(v)) && sideOf(v) == 0) {
                onPlane.push_back(v);
            }
        }
    }
    onPlane = sortedUnique(std::move(onPlane));
    // Each face the cut crosses, split between its crossings in order along the
    // plane's line through it.
    std::vector<std::pair<u32, u32>> cuts;
    {
        const Topology& topology = std::as_const(mesh).topology();
        const std::span<const Vector3f> at = positionsOf(mesh);
        std::vector<u8> here(topology.vertexCount(), 0);
        for (const u32 v : onPlane) {
            if (v < here.size()) {
                here[v] = 1;
            }
        }
        for (u32 f = 0; f < topology.faceCount(); ++f) {
            if (topology.isDeleted(FaceId(f)) || (f < wanted.size() && wanted[f] == 0)) {
                continue;
            }
            std::vector<u32> on;
            bool above = false;
            bool below = false;
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                const u32 v = topology.from(h).value();
                if (v < here.size() && here[v] != 0) {
                    on.push_back(v);
                } else {
                    above = above || sideOf(v) > 0;
                    below = below || sideOf(v) < 0;
                }
            }
            if (on.size() < 2 || !above || !below) {
                continue; // it only touches the plane, or lies along it
            }
            // Along the plane's line through this face: the crossings in order,
            // and each step between two of them that runs inside the face, so
            // a concave face cut four times gets two edges and not a cross, and
            // a reflex corner the plane only grazes ends no step (MTX-6).
            const Vector3f line =
                unitOr(cross(normal, faceArea(mesh, FaceId(f))), Vector3f{1.0f, 0.0f, 0.0f});
            std::sort(on.begin(), on.end(),
                      [&](u32 a, u32 b) { return at[a].dot(line) < at[b].dot(line); });
            const std::vector<Vector3f> places = placesOf(at, loopOf(topology, FaceId(f)));
            for (std::size_t i = 0; i + 1 < on.size(); ++i) {
                if (!joined(topology, on[i], on[i + 1]) &&
                    insideLoop(places, (at[on[i]] + at[on[i + 1]]) * 0.5f)) {
                    cuts.emplace_back(on[i], on[i + 1]);
                }
            }
        }
    }
    for (const auto& [a, b] : cuts) {
        mesh.ensureConnectivity();
        const Topology& topology = std::as_const(mesh).topology();
        if (joined(topology, a, b)) {
            continue;
        }
        FaceId face;
        for (const HalfedgeId h : topology.voh(VertexId(a))) {
            const FaceId candidate = topology.face(h);
            if (!isWanted(candidate) || topology.isDeleted(candidate)) {
                continue;
            }
            for (const HalfedgeId other : topology.fh(candidate)) {
                if (topology.from(other).value() == b) {
                    face = candidate;
                }
            }
            if (face.valid()) {
                break;
            }
        }
        if (!face.valid()) {
            continue;
        }
        const HalfedgeId from = cornerAt(topology, face, a);
        const HalfedgeId to = cornerAt(topology, face, b);
        if (!from.valid() || !to.valid() || !SplitFaceAt(mesh, from, to).valid()) {
            continue;
        }
        ++plan.changed;
        const Topology& built = std::as_const(mesh).topology();
        if (const HalfedgeId made = built.findHalfedge(VertexId(a), VertexId(b)); made.valid()) {
            plan.selection.edges.push_back(Topology::edge(made).value());
            plan.touchedEdges.push_back(Topology::edge(made).value());
        }
    }
    mesh.ensureConnectivity();
    const Topology& sliced = std::as_const(mesh).topology();
    const std::span<const Vector3f> slicedAt = positionsOf(mesh);
    // A face's side: where its corners off the plane are; a face no cut parted
    // (one outside the selection) goes by its mean.
    const auto faceSide = [&](FaceId f) {
        bool above = false;
        bool below = false;
        f32 sum = 0.0f;
        for (const HalfedgeId h : sliced.fh(f)) {
            const u32 v = sliced.from(h).value();
            above = above || sideOf(v) > 0;
            below = below || sideOf(v) < 0;
            sum += distanceOf(slicedAt[v]);
        }
        if (above != below) {
            return above ? 1 : -1;
        }
        return sum > 0.0f ? 1 : (sum < 0.0f ? -1 : 0);
    };
    // The cut: the edges just made, and for Split and Remove the edges already
    // lying on the plane between two wanted faces on its two sides -- a centre
    // loop the plane runs along parts there (SLC-3).
    std::vector<u8> onCut(sliced.edgeCount(), 0);
    for (const u32 e : plan.touchedEdges) {
        onCut[e] = 1;
    }
    if (params.mode != SliceMode::Cut) {
        for (u32 e = 0; e < sliced.edgeCount(); ++e) {
            if (onCut[e] != 0 || sliced.isDeleted(EdgeId(e))) {
                continue;
            }
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            const FaceId a = sliced.face(h);
            const FaceId b = sliced.face(Topology::opposite(h));
            if (sideOf(sliced.from(h).value()) == 0 && sideOf(sliced.to(h).value()) == 0 &&
                isWanted(a) && isWanted(b) && faceSide(a) * faceSide(b) < 0) {
                onCut[e] = 1;
                plan.selection.edges.push_back(e);
                plan.touchedEdges.push_back(e);
                ++plan.changed;
            }
        }
    }
    if (plan.changed == 0) {
        return tool.refuse(ModelRefusal::NothingToSlice);
    }
    if (params.mode == SliceMode::Remove) {
        // One side of the wanted faces goes, through Delete's own rebuild
        // (§3.7); a face outside the selection stays wherever it is (SLC-1).
        ElementSet gone;
        for (u32 f = 0; f < sliced.faceCount(); ++f) {
            if (!sliced.isDeleted(FaceId(f)) && isWanted(FaceId(f)) &&
                faceSide(FaceId(f)) == (params.keepPositive ? -1 : 1)) {
                gone.faces.push_back(f);
            }
        }
        if (!gone.faces.empty()) {
            ModelPlan dropped = PlanDelete(mesh, gone);
            if (dropped.refused()) {
                plan.refusal = dropped.refusal;
                return tool.done();
            }
            plan.reshade = std::move(dropped.reshade); // the corners the gone faces leave (FUZ-6)
            // The rebuild renumbered the cut: it is found again as the open
            // border on the plane, which is re-shaded.
            plan.selection.edges.clear();
            plan.touchedEdges.clear();
            plan.changedFaces.clear();
            const Topology& kept = std::as_const(mesh).topology();
            const std::span<const Vector3f> keptAt = positionsOf(mesh);
            for (u32 e = 0; e < kept.edgeCount(); ++e) {
                const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
                if (!kept.isDeleted(EdgeId(e)) && kept.isBoundary(EdgeId(e)) &&
                    std::abs(distanceOf(keptAt[kept.from(h).value()])) <= tolerance &&
                    std::abs(distanceOf(keptAt[kept.to(h).value()])) <= tolerance) {
                    plan.touchedEdges.push_back(e);
                }
            }
        }
    } else if (params.mode == SliceMode::Split) {
        // The two sides part along the cut, as an edge split does: round each
        // vertex on it, the faces that meet across an edge off the cut stay
        // one group, and every group but the one on the kept (positive) side
        // takes a copy of its own. A vertex the cut only ends at stays one, and
        // nothing is copied that no face would use (SLC-5).
        const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
        detail::RebuildMapping mapping = detail::identityMapping(mesh);
        const std::vector<u32> base = cornerBases(mapping.faces);
        // Each side of each cut edge, as (face, corner ordinal), to find the
        // two borders it opens once the rebuild has renumbered the edges.
        std::vector<std::pair<u32, u32>> sides;
        std::vector<u32> ends;
        for (u32 e = 0; e < sliced.edgeCount(); ++e) {
            if (onCut[e] == 0) {
                continue;
            }
            for (u32 half = 0; half < 2; ++half) {
                const HalfedgeId h = Topology::halfedge(EdgeId(e), half);
                const FaceId f = sliced.face(h);
                if (!f.valid()) {
                    continue;
                }
                u32 ordinal = 0;
                for (const HalfedgeId w : sliced.fh(f)) {
                    if (w == h) {
                        break;
                    }
                    ++ordinal;
                }
                sides.emplace_back(f.value(), ordinal);
            }
            ends.push_back(sliced.from(Topology::halfedge(EdgeId(e), 0)).value());
            ends.push_back(sliced.to(Topology::halfedge(EdgeId(e), 0)).value());
        }
        std::vector<u32> copies;
        for (const u32 v : sortedUnique(std::move(ends))) {
            std::vector<u32> around;
            std::vector<u32> group;
            for (const HalfedgeId h : sliced.voh(VertexId(v))) {
                if (const FaceId f = sliced.face(h); f.valid()) {
                    around.push_back(f.value());
                    group.push_back(static_cast<u32>(group.size()));
                }
            }
            const auto indexOf = [&](FaceId f) {
                return static_cast<u32>(std::find(around.begin(), around.end(), f.value()) -
                                        around.begin());
            };
            const auto rootOf = [&](u32 i) {
                while (group[i] != i) {
                    i = group[i];
                }
                return i;
            };
            for (const HalfedgeId h : sliced.voh(VertexId(v))) {
                const FaceId a = sliced.face(h);
                const FaceId b = sliced.face(Topology::opposite(h));
                if (a.valid() && b.valid() && onCut[Topology::edge(h).value()] == 0) {
                    group[rootOf(indexOf(a))] = rootOf(indexOf(b));
                }
            }
            u32 keeper = rootOf(0);
            for (u32 i = 0; i < around.size(); ++i) {
                if (faceSide(FaceId(around[i])) > 0) {
                    keeper = rootOf(i);
                    break;
                }
            }
            std::unordered_map<u32, u32> copyOfGroup;
            for (u32 i = 0; i < around.size(); ++i) {
                const u32 root = rootOf(i);
                if (root == keeper) {
                    continue;
                }
                auto copy = copyOfGroup.find(root);
                if (copy == copyOfGroup.end()) {
                    copy = copyOfGroup.emplace(root, static_cast<u32>(mapping.vertexSource.size()))
                               .first;
                    mapping.vertexSource.push_back(v);
                    copies.push_back(copy->second);
                }
                u32 corner = base[around[i]];
                for (const HalfedgeId h : sliced.fh(FaceId(around[i]))) {
                    if (sliced.from(h).value() == v) {
                        mapping.faces.cornerVertex[corner] = copy->second;
                    }
                    ++corner;
                }
            }
        }
        if (!copies.empty()) {
            mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
            const detail::RebuildResult result =
                detail::rebuild(mesh, std::move(mapping), snapshot);
            if (!result.ok) {
                return tool.refuse(ModelRefusal::WouldFold);
            }
            // The copies are their own points, so nothing welds them back (Q8).
            freshGroups(mesh, copies);
            // The cut again, as the borders it opened: the faces keep their
            // places and corner order through an identity rebuild.
            plan.selection.edges.clear();
            plan.touchedEdges.clear();
            const Topology& parted = std::as_const(mesh).topology();
            for (const auto& [f, ordinal] : sides) {
                if (f >= parted.faceCount() || parted.isDeleted(FaceId(f))) {
                    continue;
                }
                u32 k = 0;
                for (const HalfedgeId h : parted.fh(FaceId(f))) {
                    if (k++ == ordinal) {
                        plan.selection.edges.push_back(Topology::edge(h).value());
                        plan.touchedEdges.push_back(Topology::edge(h).value());
                        break;
                    }
                }
            }
        }
    }
    plan.touchedEdges = sortedUnique(std::move(plan.touchedEdges));
    plan.selection.edges = sortedUnique(std::move(plan.selection.edges));
    plan.changedFaces = facesBeside(mesh, plan.touchedEdges);
    const Topology& built = std::as_const(mesh).topology();
    // Every corner of a face the cut parted: its far corners' fans now weigh
    // a smaller face (FUZ-6).
    for (const u32 f : plan.changedFaces) {
        for (const HalfedgeId h : built.fh(FaceId(f))) {
            plan.reshade.push_back(built.from(h).value());
        }
    }
    plan.reshade = sortedUnique(std::move(plan.reshade));
    plan.selection.normalise();
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
