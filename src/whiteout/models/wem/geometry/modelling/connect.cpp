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
using modellingdetail::countCut;
using modellingdetail::facesAround;
using modellingdetail::facesBeside;
using modellingdetail::faceWith;
using modellingdetail::joined;
using modellingdetail::lengthOf;
using modellingdetail::liveEdges;
using modellingdetail::maskOf;
using modellingdetail::Motions;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::sortedUnique;
using modellingdetail::splitFace;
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

/// The live face round @p a that has @p b as a corner too, of the faces
/// @p wanted takes (all of them when it is empty; one past its end is new, and
/// taken). A cut renumbers the faces, so each is found again by its pair.
FaceId faceWith(const Topology& topology, u32 a, u32 b, std::span<const u8> wanted) {
    for (const HalfedgeId h : topology.voh(VertexId(a))) {
        const FaceId face = topology.face(h);
        if (!face.valid() || topology.isDeleted(face) ||
            (face.index() < wanted.size() && wanted[face.index()] == 0)) {
            continue;
        }
        for (const HalfedgeId other : topology.fh(face)) {
            if (topology.from(other).value() == b) {
                return face;
            }
        }
    }
    return FaceId();
}

/// Cuts @p face between its corners at @p a and @p b: the new face, or an
/// invalid id where either is no corner of it or the kernel will not cut, as
/// between a pair an edge already joins (§2.7.8).
FaceId splitFace(Mesh& mesh, FaceId face, u32 a, u32 b) {
    const Topology& topology = std::as_const(mesh).topology();
    const HalfedgeId from = cornerAt(topology, face, a);
    const HalfedgeId to = cornerAt(topology, face, b);
    if (!from.valid() || !to.valid()) {
        return FaceId();
    }
    return SplitFaceAt(mesh, from, to);
}

/// A cut between @p a and @p b in @p plan: one change, and the edge it made
/// selected and touched.
void countCut(const Mesh& mesh, u32 a, u32 b, ModelPlan& plan) {
    ++plan.changed;
    if (const HalfedgeId made = mesh.topology().findHalfedge(VertexId(a), VertexId(b));
        made.valid()) {
        plan.selection.edges.push_back(Topology::edge(made).value());
        plan.touchedEdges.push_back(Topology::edge(made).value());
    }
}

} // namespace modellingdetail

namespace {

/// Divides the edge from @p a to @p b into @p parts even pieces: the new
/// vertices, from @p a's end. Each cut leaves the piece towards @p b, so the
/// next is found again by its ends and taken at the parameter that divides
/// what is left.
std::vector<u32> divideEdge(Mesh& mesh, u32 a, u32 b, u32 parts) {
    std::vector<u32> made;
    u32 from = a;
    for (u32 i = 1; i < parts; ++i) {
        const Topology& topology = std::as_const(mesh).topology();
        const HalfedgeId h = topology.findHalfedge(VertexId(from), VertexId(b));
        if (!h.valid()) {
            break;
        }
        const f32 t = 1.0f / static_cast<f32>(parts - i + 1);
        const VertexId split = SplitEdge(mesh, Topology::edge(h), t);
        if (!split.valid()) {
            break;
        }
        made.push_back(split.value());
        from = split.value();
    }
    return made;
}

} // namespace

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
    // does not survive the one before it. A crack's twin edges are the edge
    // too (Q5): each is divided from its end on the same point, so the twins'
    // new vertices match and no T opens across the crack (IV-4).
    std::vector<std::pair<u32, u32>> chosen;
    {
        const Topology& topology = tool.topology();
        const std::vector<u32> live = liveEdges(topology, edges.edges);
        const PointTable points = skinning::BuildPointTable(tool.mesh());
        const Twins twins(tool.mesh(), points);
        std::vector<u8> taken = maskOf(live, topology.edgeCount());
        const auto endsOf = [&](u32 e) {
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            return std::pair{topology.from(h).value(), topology.to(h).value()};
        };
        for (const u32 e : live) {
            const auto [a, b] = endsOf(e);
            chosen.emplace_back(a, b);
            for (const u32 twin : twins.of(e)) {
                if (taken[twin] != 0) {
                    continue;
                }
                taken[twin] = 1;
                const auto [c, d] = endsOf(twin);
                chosen.push_back(pointOf(points, c) == pointOf(points, a) ? std::pair{c, d}
                                                                          : std::pair{d, c});
            }
        }
    }
    if (chosen.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    Mesh& mesh = tool.arm();
    for (const auto& [a, b] : chosen) {
        for (const u32 made : divideEdge(mesh, a, b, segments)) {
            plan.selection.vertices.push_back(made);
            ++plan.changed;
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
        const FaceId face = faceWith(topology, cut.a, cut.b);
        if (!face.valid() || joined(topology, cut.a, cut.b)) {
            continue;
        }
        if (const ModelRefusal why = whyNotCut(mesh, face, cut.a, cut.b);
            why != ModelRefusal::None) {
            plan.refusal = why;
            return tool.done();
        }
        if (splitFace(mesh, face, cut.a, cut.b).valid()) {
            countCut(mesh, cut.a, cut.b, plan);
        }
    }
    if (plan.changed == 0) {
        return tool.refuse(ModelRefusal::DiagonalExists);
    }
    plan.changedFaces = facesBeside(mesh, plan.touchedEdges);
    plan.selection.normalise();
    return tool.done();
}

namespace {

/// A selected edge cut into pieces: its new vertices, the faces it lay in, and
/// which way it runs.
struct Rail {
    std::vector<u32> made;            ///< `segments` vertices, first end first.
    std::vector<u32> faces;           ///< The faces it lay in, as they were.
    Vector3f along{0.0f, 0.0f, 0.0f}; ///< Its direction, times its length.
    u32 first = kInvalidId;           ///< Its ends, which say which way it runs.
    u32 last = kInvalidId;
    std::vector<u32> twins; ///< The rails across a crack from it (Q5).
};

/// An edge's own direction is whichever halfedge came first, so each rail is
/// turned to run the way its neighbours across a face do, breadth first from
/// each one not yet reached. Otherwise a face's second loop joins across its
/// first, and the slide moves the loop one way on some edges and the other way
/// on the rest. A twin runs from the same point as its partner, so the two
/// slide together and the crack stays shut.
void orientRails(const Mesh& mesh, const PointTable& points, std::vector<Rail>& rails,
                 const std::unordered_map<u32, std::vector<u32>>& inFace) {
    const Topology& topology = mesh.topology();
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
    const auto sameWay = [&](u32 face, const Rail& p, const Rail& q) {
        if (near(face, p.first, q.first) || near(face, p.last, q.last)) {
            return true;
        }
        if (near(face, p.first, q.last) || near(face, p.last, q.first)) {
            return false;
        }
        return (at[p.first] - at[q.first]).length() + (at[p.last] - at[q.last]).length() <=
               (at[p.first] - at[q.last]).length() + (at[p.last] - at[q.first]).length();
    };
    const auto turn = [](Rail& rail) {
        std::reverse(rail.made.begin(), rail.made.end());
        std::swap(rail.first, rail.last);
        rail.along = rail.along * -1.0f;
    };
    std::vector<u8> seen(rails.size(), 0);
    for (u32 root = 0; root < rails.size(); ++root) {
        if (seen[root]) {
            continue;
        }
        seen[root] = 1;
        std::vector<u32> open{root};
        while (!open.empty()) {
            const u32 i = open.back();
            open.pop_back();
            for (const u32 f : rails[i].faces) {
                for (const u32 j : inFace.at(f)) {
                    if (seen[j]) {
                        continue;
                    }
                    seen[j] = 1;
                    if (!sameWay(f, rails[i], rails[j])) {
                        turn(rails[j]);
                    }
                    open.push_back(j);
                }
            }
            for (const u32 j : rails[i].twins) {
                if (seen[j]) {
                    continue;
                }
                seen[j] = 1;
                if (pointOf(points, rails[j].first) != pointOf(points, rails[i].first)) {
                    turn(rails[j]);
                }
                open.push_back(j);
            }
        }
    }
}

/// Each face that held exactly two rails is cut between their vertices, first
/// to last so that no two cuts cross; a face that held three or more keeps its
/// vertices and is counted as left. Each cut's new face is recorded with the
/// face it came from in @p parentOf.
void cutBetweenRails(Mesh& mesh, const std::vector<Rail>& rails,
                     const std::unordered_map<u32, std::vector<u32>>& inFace, u32 segments,
                     std::unordered_map<u32, u32>& parentOf, ModelPlan& plan) {
    std::vector<u32> faces;
    for (const auto& entry : inFace) {
        faces.push_back(entry.first);
    }
    std::sort(faces.begin(), faces.end());
    for (const u32 f : faces) {
        const std::vector<u32>& which = inFace.at(f);
        if (which.size() < 2) {
            continue;
        }
        if (which.size() > 2) {
            ++plan.kept; // three or more: its vertices only (§3.14)
            continue;
        }
        const Rail& first = rails[which[0]];
        const Rail& second = rails[which[1]];
        for (u32 i = 0; i < segments; ++i) {
            const u32 a = first.made[std::min<std::size_t>(i, first.made.size() - 1)];
            const u32 b = second.made[std::min<std::size_t>(i, second.made.size() - 1)];
            mesh.ensureConnectivity();
            const Topology& topology = std::as_const(mesh).topology();
            if (joined(topology, a, b)) {
                continue;
            }
            // The face the two now share: the cuts before this one split it.
            const FaceId face = faceWith(topology, a, b);
            const FaceId cut = face.valid() ? splitFace(mesh, face, a, b) : FaceId();
            if (!cut.valid()) {
                continue;
            }
            parentOf[cut.value()] = face.value();
            countCut(mesh, a, b, plan);
        }
    }
}

/// Each new vertex's corners, one class per face they were cut out of,
/// re-sampled from that face as it was (@p before) wherever the slide takes
/// them: along the edge, inside that face (CON-1).
void resampleRails(const Mesh& mesh, const std::vector<Rail>& rails,
                   const std::unordered_map<u32, SourcePolygon>& before,
                   const std::unordered_map<u32, u32>& parentOf, ModelPlan& plan) {
    const Topology& topology = mesh.topology();
    const auto rootOf = [&](u32 f) {
        for (auto up = parentOf.find(f); up != parentOf.end(); up = parentOf.find(f)) {
            f = up->second;
        }
        return f;
    };
    for (const Rail& rail : rails) {
        for (const u32 v : rail.made) {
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

} // namespace

ModelPlan PlanConnectEdges(Mesh& handed, const PointTable& points, const ElementSet& edges,
                           const ConnectParams& params) {
    ToolScope tool(handed);
    if (params.pinch != 0.0f) {
        return tool.refuse(ModelRefusal::NotBuiltYet); // the spread is a later phase
    }
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const u32 segments = std::max(1u, params.segments);
    // The selected edges by their ends: every split renumbers. A crack's twin
    // edges are the edge too (Q5): each one not chosen is added after them, cut
    // from its end on the same point, so the twins' new vertices match and no T
    // opens across the crack (IV-4).
    std::vector<std::pair<u32, u32>> chosen;
    std::vector<std::vector<u32>> twinsOf; // into `chosen`, both ways
    {
        const Topology& topology = tool.topology();
        const std::vector<u32> live = liveEdges(topology, edges.edges);
        const Twins twins(tool.mesh(), points);
        std::vector<u32> indexOf(topology.edgeCount(), kInvalidId);
        const auto add = [&](u32 e, bool turned) {
            const HalfedgeId h = Topology::halfedge(EdgeId(e), turned ? 1 : 0);
            indexOf[e] = static_cast<u32>(chosen.size());
            chosen.emplace_back(topology.from(h).value(), topology.to(h).value());
            twinsOf.emplace_back();
        };
        for (const u32 e : live) {
            add(e, false);
        }
        for (const u32 e : live) {
            const u32 i = indexOf[e];
            for (const u32 twin : twins.of(e)) {
                if (indexOf[twin] == kInvalidId) {
                    const HalfedgeId h = Topology::halfedge(EdgeId(twin), 0);
                    add(twin, pointOf(points, topology.from(h).value()) !=
                                  pointOf(points, chosen[i].first));
                }
                twinsOf[i].push_back(indexOf[twin]);
                twinsOf[indexOf[twin]].push_back(i);
            }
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
    // Every selected edge divided, with the faces it was in.
    std::vector<Rail> rails;
    std::vector<u32> railOf(chosen.size(), kInvalidId);
    for (u32 c = 0; c < chosen.size(); ++c) {
        const auto [a, b] = chosen[c];
        mesh.ensureConnectivity();
        Rail rail;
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
                    rail.faces.push_back(face.value());
                }
            }
            if (a < at.size() && b < at.size()) {
                rail.along = at[b] - at[a];
            }
            rail.first = a;
            rail.last = b;
        }
        rail.made = divideEdge(mesh, a, b, segments + 1);
        if (!rail.made.empty()) {
            railOf[c] = static_cast<u32>(rails.size());
            rails.push_back(std::move(rail));
        }
    }
    if (rails.empty()) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    for (u32 c = 0; c < chosen.size(); ++c) {
        for (const u32 twin : twinsOf[c]) {
            if (railOf[c] != kInvalidId && railOf[twin] != kInvalidId) {
                rails[railOf[c]].twins.push_back(railOf[twin]);
            }
        }
    }
    std::unordered_map<u32, std::vector<u32>> inFace; // face -> the rails in it
    for (u32 i = 0; i < rails.size(); ++i) {
        for (const u32 f : rails[i].faces) {
            inFace[f].push_back(i);
        }
    }
    mesh.ensureConnectivity();
    orientRails(mesh, points, rails, inFace);
    std::unordered_map<u32, u32> parentOf; // a cut's new face -> the face it came from
    cutBetweenRails(mesh, rails, inFace, segments, parentOf, plan);
    if (plan.changed == 0 && plan.kept == 0) {
        // No face held two of the edges: nothing to join, and Max adds
        // nothing either (CON-5).
        return tool.refuse(ModelRefusal::NotOneFace);
    }
    resampleRails(mesh, rails, before, parentOf, plan);
    // Slide: each new vertex runs along its own edge, over the room between the
    // neighbours it was cut between (§3.14). 0 is where it already is.
    {
        Motions motions(mesh);
        const f32 room = 1.0f / static_cast<f32>(segments + 1);
        for (const Rail& rail : rails) {
            for (const u32 v : rail.made) {
                motions.add(v, rail.along * room);
                plan.selection.vertices.push_back(v);
            }
        }
        motions.into(plan);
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
