// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/connect.h>

#include <algorithm>
#include <array>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/interpolate.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/ops.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../modelling_common.h"
#include "../weld.h"
#include "kit.h"
#include "regions.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using namespace welddetail;
using modellingdetail::cornerAt;
using modellingdetail::dotOf;
using modellingdetail::facesAround;
using modellingdetail::facesBeside;
using modellingdetail::foldsOver;
using modellingdetail::joined;
using modellingdetail::kFlatRatio64;
using modellingdetail::lengthOf;
using modellingdetail::liveEdges;
using modellingdetail::loopOf;
using modellingdetail::newell;
using modellingdetail::newellUnit;
using modellingdetail::placesOf;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::sortedUnique;
using modellingdetail::ToolScope;
using modellingdetail::Twins;
using modellingdetail::verticesOf;
using modellingdetail::whyNotCut;

} // namespace

namespace modellingdetail {

/// Every edge of @p mesh that runs between two of @p vertices, as a set of
/// point pairs, so "already joined" is asked once.
bool joined(const Topology& topology, u32 a, u32 b) {
    return topology.findHalfedge(VertexId(a), VertexId(b)).valid() ||
           topology.findHalfedge(VertexId(b), VertexId(a)).valid();
}

/// @p face's corner at @p vertex: its halfedge leaving it, or an invalid id.
HalfedgeId cornerAt(const Topology& topology, FaceId face, u32 vertex) {
    for (const HalfedgeId h : topology.fh(face)) {
        if (topology.from(h).value() == vertex) {
            return h;
        }
    }
    return HalfedgeId();
}

/// Why cutting @p face between its corners at vertices @p a and @p b would be
/// wrong, or `None`: each half must keep the face's winding with area, and
/// cross no side of its own. A diagonal across a concave face's notch fails
/// (CON-3, EXT-9), and so does one that only runs along corners in line (MTX-9).
ModelRefusal whyNotCut(const Mesh& mesh, FaceId face, u32 a, u32 b) {
    const std::vector<u32> loop = loopOf(mesh.topology(), face);
    const std::vector<Vector3f> places = placesOf(positionsOf(mesh), loop);
    const auto ia = std::find(loop.begin(), loop.end(), a);
    const auto ib = std::find(loop.begin(), loop.end(), b);
    if (ia == loop.end() || ib == loop.end() || ia == ib) {
        return ModelRefusal::None;
    }
    const Vector3d n = newellUnit(places);
    f64 longest = 0.0;
    for (std::size_t i = 0; i < places.size(); ++i) {
        longest = std::max(longest, lengthOf(places[(i + 1) % places.size()] - places[i]));
    }
    const std::size_t count = loop.size();
    for (const auto& [first, last] : {std::pair{ia, ib}, std::pair{ib, ia}}) {
        std::vector<Vector3f> half;
        for (std::size_t k = static_cast<std::size_t>(first - loop.begin());; k = (k + 1) % count) {
            half.push_back(places[k]);
            if (k == static_cast<std::size_t>(last - loop.begin())) {
                break;
            }
        }
        const f64 area = 0.5 * dotOf(newell(half), n);
        const f64 least = kFlatRatio64 * longest * longest;
        if (area < -least || foldsOver(half)) {
            return ModelRefusal::DiagonalOutside;
        }
        if (area <= least) {
            return ModelRefusal::WouldFold;
        }
    }
    return ModelRefusal::None;
}

} // namespace modellingdetail

ModelPlan PlanInsertVertex(Mesh& handed, EdgeId edge, f32 t) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& mesh = tool.mesh();
    const Topology& topology = tool.topology();
    if (edge.value() >= topology.edgeCount() || topology.isDeleted(edge)) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    t = std::clamp(t, 0.0f, 1.0f);
    {
        // A vertex on an end would be a zero-length edge and a copy in its
        // neighbour's point (IV-3).
        const std::span<const Vector3f> at = positionsOf(mesh);
        const HalfedgeId h = Topology::halfedge(edge, 0);
        const f64 length = lengthOf(at[topology.to(h).value()] - at[topology.from(h).value()]);
        const f64 tolerance = CoincidenceTolerance(mesh);
        if (t * length <= tolerance || (1.0f - t) * length <= tolerance) {
            return tool.refuse(ModelRefusal::ZeroAmount);
        }
    }
    // A crack's twin edges are this edge too (Q5): each is split at the same
    // place, so the twins stay matched and no T opens across the crack (IV-4).
    std::vector<std::pair<u32, f32>> splits{{edge.value(), t}};
    {
        const PointTable points = skinning::BuildPointTable(mesh);
        const u32 first = pointOf(points, topology.from(Topology::halfedge(edge, 0)).value());
        for (const u32 twin : Twins(mesh, points).of(edge.value())) {
            const bool same =
                pointOf(points, topology.from(Topology::halfedge(EdgeId(twin), 0)).value()) ==
                first;
            splits.emplace_back(twin, same ? t : 1.0f - t);
        }
    }
    for (const auto& [e, at] : splits) {
        const VertexId made = SplitEdge(tool.arm(), EdgeId(e), at);
        if (!made.valid()) {
            continue;
        }
        ++plan.changed;
        plan.selection.vertices.push_back(made.value());
        // Its two halves are the old edge's, flags and all (Q7): it makes no
        // edge, and the faces round it are drawn and shaded again.
        plan.reshade.push_back(made.value());
        const Topology& built = std::as_const(mesh).topology();
        for (const HalfedgeId h : built.voh(made)) {
            if (const FaceId face = built.face(h); face.valid() && !built.isDeleted(face)) {
                plan.changedFaces.push_back(face.value());
            }
        }
    }
    if (plan.changed == 0) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    plan.changedFaces = sortedUnique(std::move(plan.changedFaces));
    return tool.done();
}

ModelPlan PlanDivide(Mesh& handed, const ElementSet& edges, u32 segments) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    if (segments < 2) {
        return tool.refuse(ModelRefusal::ZeroAmount); // nothing to divide into
    }
    ModelPlan& plan = tool.plan();
    // The edges are taken by their ends: a split renumbers, so an edge's id
    // does not survive the one before it.
    std::vector<std::pair<u32, u32>> chosen;
    {
        const Topology& topology = tool.topology();
        for (const u32 e : liveEdges(topology, edges.edges)) {
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            chosen.emplace_back(topology.from(h).value(), topology.to(h).value());
        }
    }
    if (chosen.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    Mesh& mesh = tool.arm();
    for (const auto& [a, b] : chosen) {
        // Each cut leaves the piece towards `b`, so the next one is taken at
        // the parameter that divides what is left.
        u32 from = a;
        for (u32 i = 1; i < segments; ++i) {
            const Topology& topology = std::as_const(mesh).topology();
            const HalfedgeId h = topology.findHalfedge(VertexId(from), VertexId(b));
            if (!h.valid()) {
                break;
            }
            const f32 t = 1.0f / static_cast<f32>(segments - i + 1);
            const VertexId made = SplitEdge(mesh, Topology::edge(h), t);
            if (!made.valid()) {
                break;
            }
            plan.selection.vertices.push_back(made.value());
            ++plan.changed;
            from = made.value();
        }
    }
    if (plan.changed == 0) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    // The pieces are the old edges', flags and all (Q7): only shaded again.
    plan.reshade.insert(plan.reshade.end(), plan.selection.vertices.begin(),
                        plan.selection.vertices.end());
    plan.changedFaces = facesAround(mesh, plan.selection.vertices);
    return tool.done();
}

ModelPlan PlanConnectVertices(Mesh& handed, const PointTable& points, const ElementSet& vertices) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    const std::vector<u32> chosen = verticesOf(tool.mesh(), points, vertices);
    if (chosen.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    ModelPlan& plan = tool.plan();
    std::vector<u8> picked(tool.topology().vertexCount(), 0);
    for (const u32 v : chosen) {
        if (v < picked.size()) {
            picked[v] = 1;
        }
    }
    // Every face holding two or more, by its own vertices: a cut renumbers the
    // faces, so each is found again by the pair it is cut between.
    struct Cut {
        u32 a = kInvalidId;
        u32 b = kInvalidId;
    };
    std::vector<Cut> cuts;
    bool anyFace = false;
    {
        const Topology& topology = tool.topology();
        for (u32 f = 0; f < topology.faceCount(); ++f) {
            if (topology.isDeleted(FaceId(f))) {
                continue;
            }
            std::vector<u32> loop;
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                const u32 v = topology.from(h).value();
                if (v < picked.size() && picked[v] != 0) {
                    loop.push_back(v);
                }
            }
            if (loop.size() < 2) {
                continue;
            }
            anyFace = true;
            // Consecutive selected corners in loop order, each pair joined
            // once — 3ds Max's rule, which turns a hexagon's 0, 2 and 4 into an
            // inner triangle. A pair of two is one cut, not a cut and its twin.
            const std::size_t pairs = loop.size() == 2 ? 1 : loop.size();
            for (std::size_t i = 0; i < pairs; ++i) {
                const u32 a = loop[i];
                const u32 b = loop[(i + 1) % loop.size()];
                if (!joined(topology, a, b)) {
                    cuts.push_back({a, b});
                }
            }
        }
    }
    if (!anyFace) {
        return tool.refuse(ModelRefusal::NotOneFace);
    }
    if (cuts.empty()) {
        return tool.refuse(ModelRefusal::DiagonalExists);
    }
    Mesh& mesh = tool.arm();
    for (const Cut& cut : cuts) {
        mesh.ensureConnectivity();
        const Topology& topology = std::as_const(mesh).topology();
        // The face the pair still shares, if the cuts before this one left one.
        FaceId face;
        for (const HalfedgeId h : topology.voh(VertexId(cut.a))) {
            const FaceId candidate = topology.face(h);
            if (!candidate.valid() || topology.isDeleted(candidate)) {
                continue;
            }
            for (const HalfedgeId other : topology.fh(candidate)) {
                if (topology.from(other).value() == cut.b) {
                    face = candidate;
                }
            }
            if (face.valid()) {
                break;
            }
        }
        if (!face.valid() || joined(topology, cut.a, cut.b)) {
            continue;
        }
        const HalfedgeId from = cornerAt(topology, face, cut.a);
        const HalfedgeId to = cornerAt(topology, face, cut.b);
        if (!from.valid() || !to.valid()) {
            continue;
        }
        if (const ModelRefusal why = whyNotCut(mesh, face, cut.a, cut.b);
            why != ModelRefusal::None) {
            plan.refusal = why;
            return tool.done();
        }
        if (!SplitFaceAt(mesh, from, to).valid()) {
            continue; // §2.7.8's refusal: a second edge between one pair
        }
        ++plan.changed;
        const Topology& built = std::as_const(mesh).topology();
        if (const HalfedgeId made = built.findHalfedge(VertexId(cut.a), VertexId(cut.b));
            made.valid()) {
            plan.selection.edges.push_back(Topology::edge(made).value());
            plan.touchedEdges.push_back(Topology::edge(made).value());
        }
    }
    if (plan.changed == 0) {
        return tool.refuse(ModelRefusal::DiagonalExists);
    }
    plan.changedFaces = facesBeside(mesh, plan.touchedEdges);
    plan.selection.normalise();
    return tool.done();
}

ModelPlan PlanConnectEdges(Mesh& handed, const PointTable& points, const ElementSet& edges,
                           const ConnectParams& params) {
    (void)points;
    ToolScope tool(handed);
    if (params.pinch != 0.0f) {
        return tool.refuse(ModelRefusal::NotBuiltYet); // the spread is a later phase
    }
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const u32 segments = std::max(1u, params.segments);
    // The selected edges by their ends: every split renumbers.
    std::vector<std::pair<u32, u32>> chosen;
    {
        const Topology& topology = tool.topology();
        for (const u32 e : liveEdges(topology, edges.edges)) {
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            chosen.emplace_back(topology.from(h).value(), topology.to(h).value());
        }
    }
    if (chosen.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    Mesh& mesh = tool.arm();
    // The faces the selected edges lie in, as they are: the slide reads each
    // new vertex's corners from the face they were cut out of (CON-1).
    std::unordered_map<u32, SourcePolygon> before;
    {
        const Topology& topology = std::as_const(mesh).topology();
        for (const auto& [a, b] : chosen) {
            const HalfedgeId h = topology.findHalfedge(VertexId(a), VertexId(b));
            for (u32 side = 0; h.valid() && side < 2; ++side) {
                const FaceId face = topology.face(Topology::halfedge(Topology::edge(h), side));
                if (face.valid() && !before.count(face.value())) {
                    before.emplace(face.value(), CapturePolygon(mesh, face));
                }
            }
        }
    }
    std::unordered_map<u32, u32> parentOf; // a cut's new face -> the face it came from
    // Every selected edge's own new vertices, in order from its first end, and
    // which faces each edge was in.
    struct Split {
        std::vector<u32> made;            ///< `segments` vertices, first end first.
        std::vector<u32> faces;           ///< The faces it lay in, as they were.
        Vector3f along{0.0f, 0.0f, 0.0f}; ///< Its direction, times its length.
        u32 first = kInvalidId;           ///< Its ends, which say which way it runs.
        u32 last = kInvalidId;
    };
    std::vector<Split> splits;
    for (const auto& [a, b] : chosen) {
        mesh.ensureConnectivity();
        Split split;
        {
            const Topology& topology = std::as_const(mesh).topology();
            const std::span<const Vector3f> at = positionsOf(mesh);
            const HalfedgeId h = topology.findHalfedge(VertexId(a), VertexId(b));
            if (!h.valid()) {
                continue;
            }
            for (u32 side = 0; side < 2; ++side) {
                if (const FaceId face = topology.face(Topology::halfedge(Topology::edge(h), side));
                    face.valid() && !topology.isDeleted(face)) {
                    split.faces.push_back(face.value());
                }
            }
            if (a < at.size() && b < at.size()) {
                split.along = at[b] - at[a];
            }
            split.first = a;
            split.last = b;
        }
        u32 from = a;
        for (u32 i = 1; i <= segments; ++i) {
            const Topology& topology = std::as_const(mesh).topology();
            const HalfedgeId h = topology.findHalfedge(VertexId(from), VertexId(b));
            if (!h.valid()) {
                break;
            }
            const f32 t = 1.0f / static_cast<f32>(segments + 2 - i);
            const VertexId made = SplitEdge(mesh, Topology::edge(h), t);
            if (!made.valid()) {
                break;
            }
            split.made.push_back(made.value());
            from = made.value();
        }
        if (!split.made.empty()) {
            splits.push_back(std::move(split));
        }
    }
    if (splits.empty()) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    // Each face that held exactly two selected edges is cut between their
    // vertices, first to last so that no two cuts cross. A face that held three
    // or more keeps its vertices and is counted.
    std::unordered_map<u32, std::vector<u32>> inFace; // face -> the splits in it
    for (u32 i = 0; i < splits.size(); ++i) {
        for (const u32 f : splits[i].faces) {
            inFace[f].push_back(i);
        }
    }
    // An edge's own direction is whichever halfedge came first, so each split
    // is turned to run the way its neighbours across a face do. Otherwise a
    // face's second loop joins across its first, and the slide moves the loop
    // one way on some edges and the other way on the rest.
    {
        mesh.ensureConnectivity();
        const Topology& topology = std::as_const(mesh).topology();
        const std::span<const Vector3f> at = positionsOf(mesh);
        // Next to each other round the face the two share: the side between them.
        const auto near = [&](u32 face, u32 a, u32 b) {
            if (a == b) {
                return true;
            }
            for (const HalfedgeId h : topology.fh(FaceId(face))) {
                const u32 from = topology.from(h).value();
                const u32 to = topology.to(h).value();
                if ((from == a && to == b) || (from == b && to == a)) {
                    return true;
                }
            }
            return false;
        };
        const auto sameWay = [&](u32 face, const Split& p, const Split& q) {
            if (near(face, p.first, q.first) || near(face, p.last, q.last)) {
                return true;
            }
            if (near(face, p.first, q.last) || near(face, p.last, q.first)) {
                return false;
            }
            return (at[p.first] - at[q.first]).length() + (at[p.last] - at[q.last]).length() <=
                   (at[p.first] - at[q.last]).length() + (at[p.last] - at[q.first]).length();
        };
        std::vector<u8> seen(splits.size(), 0);
        for (u32 root = 0; root < splits.size(); ++root) {
            if (seen[root]) {
                continue;
            }
            seen[root] = 1;
            std::vector<u32> open{root};
            while (!open.empty()) {
                const u32 i = open.back();
                open.pop_back();
                for (const u32 f : splits[i].faces) {
                    for (const u32 j : inFace[f]) {
                        if (seen[j]) {
                            continue;
                        }
                        seen[j] = 1;
                        Split& next = splits[j];
                        if (!sameWay(f, splits[i], next)) {
                            std::reverse(next.made.begin(), next.made.end());
                            std::swap(next.first, next.last);
                            next.along = next.along * -1.0f;
                        }
                        open.push_back(j);
                    }
                }
            }
        }
    }
    std::vector<u32> faces;
    for (const auto& entry : inFace) {
        faces.push_back(entry.first);
    }
    std::sort(faces.begin(), faces.end());
    for (const u32 f : faces) {
        const std::vector<u32>& which = inFace[f];
        if (which.size() < 2) {
            continue;
        }
        if (which.size() > 2) {
            ++plan.kept; // three or more: its vertices only (§3.14)
            continue;
        }
        const Split& first = splits[which[0]];
        const Split& second = splits[which[1]];
        for (u32 i = 0; i < segments; ++i) {
            const u32 a = first.made[std::min<std::size_t>(i, first.made.size() - 1)];
            const u32 b = second.made[std::min<std::size_t>(i, second.made.size() - 1)];
            mesh.ensureConnectivity();
            const Topology& topology = std::as_const(mesh).topology();
            if (joined(topology, a, b)) {
                continue;
            }
            // The face the two now share: the cuts before this one split it.
            FaceId face;
            for (const HalfedgeId h : topology.voh(VertexId(a))) {
                const FaceId candidate = topology.face(h);
                if (!candidate.valid() || topology.isDeleted(candidate)) {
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
            if (!from.valid() || !to.valid()) {
                continue;
            }
            const FaceId cut = SplitFaceAt(mesh, from, to);
            if (!cut.valid()) {
                continue;
            }
            parentOf[cut.value()] = face.value();
            ++plan.changed;
            const Topology& built = std::as_const(mesh).topology();
            if (const HalfedgeId made = built.findHalfedge(VertexId(a), VertexId(b));
                made.valid()) {
                plan.selection.edges.push_back(Topology::edge(made).value());
                plan.touchedEdges.push_back(Topology::edge(made).value());
            }
        }
    }
    if (plan.changed == 0 && plan.kept == 0) {
        // No face held two of the edges: nothing to join, and Max adds
        // nothing either (CON-5).
        return tool.refuse(ModelRefusal::NotOneFace);
    }
    // Each new vertex's corners, one class per face they were cut out of,
    // re-sampled from it wherever the slide takes them: along the edge, inside
    // that face.
    {
        const Topology& topology = std::as_const(mesh).topology();
        const auto rootOf = [&](u32 f) {
            for (auto up = parentOf.find(f); up != parentOf.end(); up = parentOf.find(f)) {
                f = up->second;
            }
            return f;
        };
        for (const Split& split : splits) {
            for (const u32 v : split.made) {
                std::vector<std::pair<u32, std::vector<HalfedgeId>>> classes;
                for (const HalfedgeId h : topology.voh(VertexId(v))) {
                    if (!topology.face(h).valid()) {
                        continue;
                    }
                    const u32 root = rootOf(topology.face(h).value());
                    auto found = std::find_if(classes.begin(), classes.end(),
                                              [&](const auto& c) { return c.first == root; });
                    if (found == classes.end()) {
                        classes.push_back({root, {}});
                        found = classes.end() - 1;
                    }
                    found->second.push_back(h);
                }
                for (std::size_t i = 0; i < classes.size(); ++i) {
                    const auto source = before.find(classes[i].first);
                    if (source == before.end()) {
                        continue;
                    }
                    Resample resample;
                    resample.targetVertex = i == 0 ? v : kInvalidId;
                    resample.targetCorners = std::move(classes[i].second);
                    resample.source = source->second;
                    plan.resamples.push_back(std::move(resample));
                }
            }
        }
    }
    // Slide: each new vertex runs along its own edge, over the room between the
    // neighbours it was cut between (§3.14). 0 is where it already is.
    {
        const std::span<const Vector3f> at = positionsOf(mesh);
        const f32 room = 1.0f / static_cast<f32>(segments + 1);
        for (const Split& split : splits) {
            for (const u32 v : split.made) {
                VertexMotion motion;
                motion.vertex = v;
                motion.base = v < at.size() ? at[v] : Vector3f{0.0f, 0.0f, 0.0f};
                motion.direction = split.along * room;
                plan.motions.push_back(motion);
                plan.selection.vertices.push_back(v);
            }
        }
        std::sort(plan.motions.begin(), plan.motions.end(),
                  [](const VertexMotion& a, const VertexMotion& b) { return a.vertex < b.vertex; });
    }
    // The pieces of the selected edges are theirs, flags and all (Q7): the
    // crease rule reads only the new edges across the faces.
    plan.reshade.insert(plan.reshade.end(), plan.selection.vertices.begin(),
                        plan.selection.vertices.end());
    plan.changedFaces = facesAround(mesh, plan.selection.vertices);
    plan.touchedEdges = sortedUnique(std::move(plan.touchedEdges));
    plan.selection.normalise();
    plan.amountMin = -1.0f;
    plan.amountMax = 1.0f;
    AmountRange(mesh, plan); // a hundredth short of a neighbour, as the other tools stop (CON-2)
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
