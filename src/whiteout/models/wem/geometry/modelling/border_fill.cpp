// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/border_fill.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/interpolate.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../disjoint_set.h"
#include "../modelling_common.h"
#include "../rebuild.h"
#include "../weld.h"
#include "face_rebuild.h"
#include "kit.h"
#include "regions.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using namespace welddetail;
using modellingdetail::angleBetween;
using modellingdetail::applyResamples;
using modellingdetail::cornerAt;
using modellingdetail::dotOf;
using modellingdetail::faceArea;
using modellingdetail::FaceRebuild;
using modellingdetail::foldsOver;
using modellingdetail::freshGroups;
using modellingdetail::joinLanded;
using modellingdetail::kFlatRatio64;
using modellingdetail::kRadiansPerDegree;
using modellingdetail::kTie;
using modellingdetail::lengthOf;
using modellingdetail::liveEdges;
using modellingdetail::membersOfPoint;
using modellingdetail::newell;
using modellingdetail::newellUnit;
using modellingdetail::placesOf;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::sortedUnique;
using modellingdetail::toDouble;
using modellingdetail::ToolScope;
using modellingdetail::touchFaces;
using modellingdetail::Twins;
using modellingdetail::unitOr;

/// Whether a live face of @p mesh other than @p except has exactly @p corners
/// as its vertices.
bool faceExists(const Mesh& mesh, std::vector<u32> corners, FaceId except = FaceId(),
                FaceId alsoExcept = FaceId()) {
    std::sort(corners.begin(), corners.end());
    const Topology& topology = mesh.topology();
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        const FaceId face(f);
        if (topology.isDeleted(face) || face == except || face == alsoExcept) {
            continue;
        }
        std::vector<u32> theirs;
        for (const HalfedgeId h : topology.fh(face)) {
            theirs.push_back(topology.from(h).value());
        }
        if (theirs.size() != corners.size()) {
            continue;
        }
        std::sort(theirs.begin(), theirs.end());
        if (theirs == corners) {
            return true;
        }
    }
    return false;
}

/// The corner each vertex of a new face round @p loop copies, as Cap's do: its
/// own in the face across the loop's edge it leaves on (@p rim, a face id or
/// kInvalidId), else across the edge it arrives on, else in any face round it
/// (CP-2). An invalid id where there is none, or no vertex (kInvalidId).
std::vector<HalfedgeId> cornersFromBeside(const Topology& topology, std::span<const u32> loop,
                                          std::span<const u32> rim) {
    const std::size_t n = loop.size();
    std::vector<HalfedgeId> corners(n);
    for (std::size_t i = 0; i < n; ++i) {
        const u32 v = loop[i];
        if (v == kInvalidId) {
            continue;
        }
        u32 beside = rim[i] != kInvalidId ? rim[i] : rim[(i + n - 1) % n];
        if (beside == kInvalidId && topology.outgoing(VertexId(v)).valid()) {
            for (const HalfedgeId h : topology.voh(VertexId(v))) {
                if (beside == kInvalidId && topology.face(h).valid()) {
                    beside = topology.face(h).value();
                }
            }
        }
        if (beside != kInvalidId) {
            corners[i] = cornerAt(topology, FaceId(beside), v);
        }
    }
    return corners;
}

/// The lowest of the faces in @p rim, or kInvalidId: the one whose section a
/// new face takes.
u32 lowestOf(std::span<const u32> rim) {
    u32 lowest = kInvalidId;
    for (const u32 f : rim) {
        lowest = std::min(lowest, f);
    }
    return lowest;
}

/// The border loop through @p edge over points (Q5), as its faceless
/// halfedges. A border edge whose twin runs back the other way between the
/// same two points is a crack, not the loop's, and the walk steps over it to
/// the twin side. A crossing that does not come round gives the loop as built;
/// a loop that does not close is empty.
std::vector<HalfedgeId> borderLoop(const Mesh& mesh, const PointTable& points, EdgeId edge) {
    const Topology& topology = mesh.topology();
    const auto cracked = [&](HalfedgeId h) {
        const u32 a = topology.from(h).value();
        const u32 b = topology.to(h).value();
        for (const u32 b2 : membersOfPoint(mesh, points, b)) {
            for (const u32 a2 : membersOfPoint(mesh, points, a)) {
                if (a2 == a && b2 == b) {
                    continue;
                }
                const HalfedgeId back = topology.findHalfedge(VertexId(b2), VertexId(a2));
                if (back.valid() && topology.isBoundary(back)) {
                    return true;
                }
            }
        }
        return false;
    };
    HalfedgeId start = Topology::halfedge(edge, 0);
    if (!topology.isBoundary(start)) {
        start = Topology::opposite(start);
    }
    const bool across = !cracked(start);
    const auto walkFrom = [&](bool crossing) {
        std::vector<HalfedgeId> run;
        HalfedgeId walk = start;
        do {
            run.push_back(walk);
            HalfedgeId next = topology.next(walk);
            if (crossing && cracked(next)) {
                // The next border edge of the point that is not a crack's.
                HalfedgeId found;
                u32 count = 0;
                for (const u32 m : membersOfPoint(mesh, points, topology.to(walk).value())) {
                    for (const HalfedgeId h : topology.voh(VertexId(m))) {
                        if (topology.isBoundary(h) && !cracked(h)) {
                            found = h;
                            ++count;
                        }
                    }
                }
                if (count == 1) {
                    next = found;
                }
            }
            walk = next;
        } while (walk.valid() && walk != start && run.size() <= topology.halfedgeCount());
        if (walk != start) {
            run.clear();
        }
        return run;
    };
    std::vector<HalfedgeId> run = walkFrom(across);
    return run.empty() && across ? walkFrom(false) : run;
}

} // namespace

ModelPlan PlanCap(Mesh& handed, const PointTable& given, EdgeId edge) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    {
        const Topology& topology = tool.topology();
        if (edge.value() >= topology.edgeCount() || topology.isDeleted(edge) ||
            !topology.isBoundary(edge)) {
            return tool.refuse(ModelRefusal::EmptySelection);
        }
    }
    // Planned on a compacted copy, its own points then.
    Mesh work = tool.mesh();
    PointTable compacted;
    const PointTable* points = &given;
    if (std::as_const(work).topology().hasDeleted()) {
        const Topology::Remap remap = GarbageCollect(work);
        edge = EdgeId(edge.value() < remap.edges.size() ? remap.edges[edge.value()] : edge.value());
        compacted = skinning::BuildPointTable(work);
        points = &compacted;
    }
    const Topology& topology = std::as_const(work).topology();
    // The hole's loop; where it steps over a crack, the twin side is zipped.
    const std::vector<HalfedgeId> run = borderLoop(work, *points, edge);
    // Where the walk stepped across, the twins it joined become one vertex.
    std::vector<u32> into(topology.vertexCount());
    std::iota(into.begin(), into.end(), 0u);
    for (std::size_t i = 0; i < run.size(); ++i) {
        const u32 arrived = topology.to(run[i]).value();
        const u32 leaves = topology.from(run[(i + 1) % run.size()]).value();
        if (arrived != leaves) {
            into[std::max(arrived, leaves)] = std::min(arrived, leaves);
        }
    }
    const std::span<const Vector3f> places = positionsOf(work);
    const FaceSet set = work.faceSet();
    const FaceTable table = tableOf(set);
    if (!joinLanded(work, set, table, into, std::vector<Vector3f>(places.begin(), places.end()))
             .empty()) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    std::vector<u32> loop;
    std::vector<HalfedgeId> rim;
    std::vector<u32> rimFaces;
    for (const HalfedgeId walk : run) {
        const u32 v = into[topology.from(walk).value()];
        if (!loop.empty() && (loop.back() == v || loop.front() == v)) {
            continue; // a twin the join took in: one corner
        }
        loop.push_back(v);
        // The rim corner at that vertex: the halfedge leaving it inside the
        // face beside the border edge.
        rim.push_back(topology.next(Topology::opposite(walk)));
        rimFaces.push_back(topology.face(Topology::opposite(walk)).value());
    }
    if (loop.size() < 3) {
        return tool.refuse(ModelRefusal::CapTooShort);
    }
    {
        std::vector<Vector3f> shape;
        for (const u32 v : loop) {
            shape.push_back(places[v]);
        }
        if (foldsOver(shape)) {
            return tool.refuse(ModelRefusal::WouldFold);
        }
    }
    const std::vector<u32> sections(work.faceSections().begin(), work.faceSections().end());
    const Candidate candidate = candidateOf(table, sections, into, true);
    {
        // Capping a lone card would make a two-face pillow, which the next
        // rebuild's duplicate-face rule splits apart again.
        std::vector<u32> sorted = loop;
        std::sort(sorted.begin(), sorted.end());
        u32 corner = 0;
        for (u32 f = 0; f < candidate.faces.faceCount(); ++f) {
            const u32 valence = candidate.faces.faceValence[f];
            std::vector<u32> theirs(candidate.faces.cornerVertex.begin() + corner,
                                    candidate.faces.cornerVertex.begin() + corner + valence);
            corner += valence;
            std::sort(theirs.begin(), theirs.end());
            if (theirs == sorted) {
                return tool.refuse(ModelRefusal::WouldDuplicateFace);
            }
        }
    }
    // The cap closes the loop, so its corners run the other way; each copies
    // the rim corner at its vertex, and the face takes the lowest-numbered rim
    // face's section and smoothing group.
    FaceRebuild build(work, FaceRebuild::Start::Empty);
    std::vector<u8> keep(into.size(), 0);
    for (u32 v = 0; v < into.size(); ++v) {
        keep[v] = into[v] == v && !topology.isDeleted(VertexId(v)) ? 1 : 0;
    }
    const std::vector<u32> newId = build.addVertices(keep);
    std::vector<FaceRebuild::Corner> corners;
    u32 at = 0;
    for (u32 f = 0; f < candidate.faces.faceCount(); ++f) {
        corners.clear();
        for (u32 i = 0; i < candidate.faces.faceValence[f]; ++i, ++at) {
            corners.push_back(
                {newId[candidate.faces.cornerVertex[at]], candidate.sourceCorner[at]});
        }
        build.addFace(corners, candidate.sourceFace[f]);
    }
    // The boundary loop runs the other way from the faces beside it, so the
    // cap takes it as it is and faces outward with them.
    corners.clear();
    for (std::size_t i = 0; i < loop.size(); ++i) {
        corners.push_back({newId[loop[i]], build.ordinal(rim[i])});
    }
    const u32 slot = build.addFace(corners, *std::min_element(rimFaces.begin(), rimFaces.end()));
    if (!build.commit(work)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    // The rim is an edge the cap bent: the crease rule and the re-shade (X10,
    // CAP-1) read it.
    const Topology& built = std::as_const(work).topology();
    for (std::size_t i = 0; i < loop.size(); ++i) {
        const HalfedgeId h = built.findHalfedge(VertexId(newId[loop[i]]),
                                                VertexId(newId[loop[(i + 1) % loop.size()]]));
        if (h.valid()) {
            plan.touchedEdges.push_back(Topology::edge(h).value());
        }
    }
    plan.touchedEdges = sortedUnique(std::move(plan.touchedEdges));
    plan.changed = 1;
    plan.changedFaces.push_back(slot); // its row is the finish's to materialise
    plan.selection.faces.push_back(slot);
    tool.commit() = std::move(work);
    return tool.done();
}

ModelPlan PlanCreatePolygon(Mesh& handed, const std::vector<u32>& loop) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& mesh = tool.mesh();
    if (loop.size() < 3) {
        return tool.refuse(ModelRefusal::CapTooShort);
    }
    if (sortedUnique(loop).size() != loop.size()) {
        return tool.refuse(ModelRefusal::WouldRepeatVertex);
    }
    const Topology& topology = std::as_const(mesh).topology();
    for (const u32 v : loop) {
        if (v >= topology.vertexCount() || topology.isDeleted(VertexId(v))) {
            return tool.refuse(ModelRefusal::EmptySelection);
        }
    }
    // Every edge of the new face is either new, or a border edge used against
    // its own direction: that is what gives it a second face wound the same way
    // as the first (§3.16).
    std::vector<u32> rim(loop.size(), kInvalidId); // the face beside each vertex, for its corner
    for (std::size_t i = 0; i < loop.size(); ++i) {
        const u32 a = loop[i];
        const u32 b = loop[(i + 1) % loop.size()];
        const HalfedgeId forward = topology.findHalfedge(VertexId(a), VertexId(b));
        if (!forward.valid()) {
            continue; // a new edge: nothing to agree with
        }
        if (topology.face(forward).valid()) {
            // A face already runs this edge the way the new one would: it would
            // be the second on that side, wound alike.
            plan.refusal = topology.isBoundary(Topology::edge(forward))
                               ? ModelRefusal::WindingDisagrees
                               : ModelRefusal::WouldPinch;
            return tool.done();
        }
        // The hole's own halfedge: the new face fills it, and takes its corners
        // from the face on the other side.
        if (const FaceId face = topology.face(Topology::opposite(forward)); face.valid()) {
            rim[i] = face.value();
        }
    }
    {
        const std::span<const Vector3f> at = positionsOf(mesh);
        std::vector<Vector3f> shape;
        for (const u32 v : loop) {
            shape.push_back(at[v]);
        }
        if (foldsOver(shape)) {
            return tool.refuse(ModelRefusal::WouldFold);
        }
    }
    if (faceExists(mesh, loop)) {
        return tool.refuse(ModelRefusal::WouldDuplicateFace);
    }
    FaceRebuild build(mesh);
    const std::vector<HalfedgeId> beside = cornersFromBeside(topology, loop, rim);
    std::vector<FaceRebuild::Corner> corners;
    for (std::size_t i = 0; i < loop.size(); ++i) {
        corners.push_back({loop[i], build.ordinal(beside[i])});
    }
    const u32 lowest = lowestOf(rim);
    const u32 slot = build.addFace(corners, lowest == kInvalidId ? 0u : lowest);
    if (!build.commit(tool.arm())) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    plan.changed = 1;
    plan.selection.faces.push_back(slot);
    plan.changedFaces.push_back(slot);
    touchFaces(mesh, plan);
    return tool.done();
}

ModelPlan PlanCreatePolygon(Mesh& handed, std::span<const PolygonCorner> given,
                            const Vector3f& facing) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    if (given.size() < 3) {
        return tool.refuse(ModelRefusal::CapTooShort);
    }
    const Topology& topology = tool.topology();
    std::vector<PolygonCorner> corners(given.begin(), given.end());
    std::vector<u32> named;
    bool sourced = false;
    for (const PolygonCorner& c : corners) {
        if (c.vertex != kInvalidId) {
            if (c.vertex >= topology.vertexCount() || topology.isDeleted(VertexId(c.vertex))) {
                return tool.refuse(ModelRefusal::EmptySelection);
            }
            named.push_back(c.vertex);
            sourced = true;
        } else if (c.face != kInvalidId) {
            if (c.face >= topology.faceCount() || topology.isDeleted(FaceId(c.face))) {
                return tool.refuse(ModelRefusal::EmptySelection);
            }
            sourced = true;
        }
    }
    if (!sourced) {
        return tool.refuse(ModelRefusal::NoSourceSide);
    }
    if (sortedUnique(named).size() != named.size()) {
        return tool.refuse(ModelRefusal::WouldRepeatVertex);
    }
    // The border edges it runs along vote for its winding: each must be used
    // against its own direction (§3.16). With none to vote, it faces the eye.
    u32 forward = 0;
    u32 backward = 0;
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const u32 a = corners[i].vertex;
        const u32 b = corners[(i + 1) % corners.size()].vertex;
        if (a == kInvalidId || b == kInvalidId) {
            continue;
        }
        const HalfedgeId h = topology.findHalfedge(VertexId(a), VertexId(b));
        if (!h.valid()) {
            continue;
        }
        const bool here = topology.face(h).valid();
        const bool there = topology.face(Topology::opposite(h)).valid();
        if (here && there) {
            return tool.refuse(ModelRefusal::WouldPinch);
        }
        backward += here ? 1u : 0u;
        forward += there ? 1u : 0u;
    }
    if (forward != 0 && backward != 0) {
        return tool.refuse(ModelRefusal::WindingDisagrees);
    }
    const std::span<const Vector3f> places = positionsOf(tool.mesh());
    const auto placeOf = [&](const PolygonCorner& c) {
        return c.vertex != kInvalidId && c.vertex < places.size() ? places[c.vertex] : c.at;
    };
    bool reverse = backward != 0;
    if (forward == 0 && backward == 0) {
        std::vector<Vector3f> shape;
        for (const PolygonCorner& c : corners) {
            shape.push_back(placeOf(c));
        }
        reverse = dotOf(newellUnit(shape), toDouble(facing)) < 0.0;
    }
    if (reverse) {
        std::reverse(corners.begin(), corners.end());
    }
    if (named.size() == corners.size()) {
        std::vector<u32> loop;
        for (const PolygonCorner& c : corners) {
            loop.push_back(c.vertex);
        }
        return PlanCreatePolygon(tool.commit(), loop); // that run's scope keeps its promise
    }
    ModelPlan& plan = tool.plan();
    {
        std::vector<Vector3f> shape;
        for (const PolygonCorner& c : corners) {
            shape.push_back(placeOf(c));
        }
        if (foldsOver(shape)) {
            return tool.refuse(ModelRefusal::WouldFold);
        }
    }
    Mesh& mesh = tool.arm();
    const std::size_t n = corners.size();
    FaceRebuild build(mesh);
    std::vector<u32> rim(n, kInvalidId);
    for (std::size_t i = 0; i < n; ++i) {
        const u32 a = corners[i].vertex;
        const u32 b = corners[(i + 1) % n].vertex;
        if (a == kInvalidId || b == kInvalidId) {
            continue;
        }
        if (const HalfedgeId h = topology.findHalfedge(VertexId(a), VertexId(b)); h.valid()) {
            if (const FaceId face = topology.face(Topology::opposite(h)); face.valid()) {
                rim[i] = face.value();
            }
        }
    }
    std::vector<u32> ids(n, kInvalidId);
    for (std::size_t i = 0; i < n; ++i) {
        ids[i] = corners[i].vertex;
    }
    const std::vector<HalfedgeId> beside = cornersFromBeside(topology, ids, rim);
    std::vector<u32> sources(n, kInvalidId);
    std::vector<u32> made;
    u32 section = lowestOf(rim);
    for (std::size_t i = 0; i < n; ++i) {
        const PolygonCorner& c = corners[i];
        if (c.vertex != kInvalidId) {
            sources[i] = build.ordinal(beside[i]);
            continue;
        }
        u32 from = kInvalidId;
        if (c.face != kInvalidId) {
            const HalfedgeId first = topology.halfedge(FaceId(c.face));
            from = topology.from(first).value();
            sources[i] = build.ordinal(first); // a stand-in: sampled once it exists
        }
        ids[i] = build.addVertex(from);
        made.push_back(ids[i]);
    }
    // A new corner in space copies its nearest neighbour round the polygon that
    // has a source, vertex and corner alike.
    for (std::size_t i = 0; i < n; ++i) {
        if (corners[i].vertex != kInvalidId || corners[i].face != kInvalidId) {
            continue;
        }
        for (std::size_t step = 1; step < n; ++step) {
            for (const std::size_t j : {(i + step) % n, (i + n - step) % n}) {
                if (build.vertexSource(ids[i]) != kInvalidId) {
                    break;
                }
                if (corners[j].vertex != kInvalidId || corners[j].face != kInvalidId) {
                    build.setVertexSource(ids[i], build.vertexSource(ids[j]));
                    sources[i] = sources[j];
                }
            }
        }
    }
    for (const PolygonCorner& c : corners) {
        if (section == kInvalidId && c.vertex == kInvalidId && c.face != kInvalidId) {
            section = c.face;
        }
    }
    for (std::size_t i = 0; i < n && section == kInvalidId; ++i) {
        if (corners[i].vertex != kInvalidId &&
            topology.outgoing(VertexId(corners[i].vertex)).valid()) {
            for (const HalfedgeId h : topology.voh(VertexId(corners[i].vertex))) {
                if (section == kInvalidId && topology.face(h).valid()) {
                    section = topology.face(h).value();
                }
            }
        }
    }
    // Each new corner on a face samples it where it lands, once it exists.
    std::vector<std::optional<SourcePolygon>> sampled(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (corners[i].vertex == kInvalidId && corners[i].face != kInvalidId) {
            sampled[i] = CapturePolygon(mesh, FaceId(corners[i].face));
        }
    }
    std::vector<FaceRebuild::Corner> ring;
    for (std::size_t i = 0; i < n; ++i) {
        ring.push_back({ids[i], sources[i]});
    }
    const u32 slot = build.addFace(ring, section == kInvalidId ? 0u : section);
    build.allowZeroArea(); // the new vertices sit on their sources until placed
    if (!build.commit(mesh)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    freshGroups(mesh, made);
    {
        const std::span<Vector3f> positions =
            mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
        for (std::size_t i = 0; i < n; ++i) {
            if (corners[i].vertex == kInvalidId && ids[i] < positions.size()) {
                positions[ids[i]] = corners[i].at;
            }
        }
    }
    // Sampled once, where it stands: nothing moves it after.
    std::vector<Resample> resamples;
    const Topology& built = std::as_const(mesh).topology();
    for (const HalfedgeId h : built.fh(FaceId(slot))) {
        const u32 v = built.from(h).value();
        for (std::size_t i = 0; i < n; ++i) {
            if (ids[i] == v && sampled[i]) {
                resamples.push_back(Resample{v, {h}, std::move(*sampled[i])});
            }
        }
    }
    applyResamples(mesh, resamples);
    plan.changed = 1;
    plan.reshade = ids;
    plan.selection.faces.push_back(slot);
    plan.changedFaces.push_back(slot);
    touchFaces(mesh, plan);
    return tool.done();
}

namespace {

/// One face of a bridge's band: its corners as (rim, edge) -- rim 0 / 2 the
/// start / end of the first loop's edge, 1 / 3 of the second's. A loop that
/// crosses a crack ends one edge on a twin of where the next starts (BRG-3).
using BandFace = std::vector<std::pair<u32, u32>>;

/// The band between two loops (§3.10), wound against both, @p there matched
/// the other way round and `twist` stepping its start. Equal counts: a quad per
/// edge pair from the pair whose rungs are shortest in sum. Different counts
/// (Q14, as Max and Blender build them): the rungs fall where the two loops
/// have run the same share of their length, with a triangle wherever one loop
/// steps on and the other does not.
std::vector<BandFace> bandBetween(std::span<const Vector3f> at, const std::vector<u32>& here,
                                  const std::vector<u32>& there, i32 twist) {
    const std::size_t n = here.size();
    const std::size_t m = there.size();
    std::size_t best = 0;
    f32 shortest = FLT_MAX;
    for (std::size_t offset = 0; offset < m; ++offset) {
        f32 sum = 0.0f;
        if (n == m) {
            for (std::size_t i = 0; i < n; ++i) {
                sum += (at[there[(offset + n - i) % n]] - at[here[i]]).length();
            }
        } else {
            sum = (at[there[offset]] - at[here[0]]).length();
        }
        if (sum < shortest) {
            shortest = sum;
            best = offset;
        }
    }
    best =
        (best + static_cast<std::size_t>((twist % static_cast<i32>(m)) + static_cast<i32>(m))) % m;
    const auto onThere = [&](std::size_t j) { return static_cast<u32>((best + m - j % m) % m); };
    std::vector<BandFace> band;
    // The second loop's edge between T(j + 1) and T(j), from the first.
    const auto thereEdge = [&](std::size_t j) { return onThere(j + 1); };
    if (n == m) {
        for (std::size_t i = 0; i < n; ++i) {
            band.push_back({{0u, static_cast<u32>(i)},
                            {2u, static_cast<u32>(i)},
                            {1u, thereEdge(i)},
                            {3u, thereEdge(i)}});
        }
        return band;
    }
    // Each loop's corners by the share of its length run to reach them.
    const auto shares = [&](std::size_t count, const auto& vertexAt) {
        std::vector<f64> out(count + 1, 0.0);
        for (std::size_t k = 0; k < count; ++k) {
            out[k + 1] = out[k] + lengthOf(at[vertexAt((k + 1) % count)] - at[vertexAt(k)]);
        }
        for (f64& s : out) {
            s = out[count] > 0.0 ? s / out[count] : 0.0;
        }
        return out;
    };
    const std::vector<f64> a = shares(n, [&](std::size_t k) { return here[k]; });
    const std::vector<f64> b = shares(m, [&](std::size_t k) { return there[onThere(k)]; });
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < n || j < m) {
        const f64 nextA = i < n ? a[i + 1] : 2.0;
        const f64 nextB = j < m ? b[j + 1] : 2.0;
        const u32 hi = static_cast<u32>(i % n);
        if (i < n && j < m && std::abs(nextA - nextB) <= kTie) {
            band.push_back({{0u, hi}, {2u, hi}, {1u, thereEdge(j)}, {3u, thereEdge(j)}});
            ++i;
            ++j;
        } else if (nextA < nextB) {
            band.push_back({{0u, hi}, {2u, hi}, {1u, onThere(j)}});
            ++i;
        } else {
            band.push_back({{0u, hi}, {1u, thereEdge(j)}, {3u, thereEdge(j)}});
            ++j;
        }
    }
    return band;
}

/// Whether the two loops share a point -- a vertex, or two coincident ones
/// the point table joins: a rung there has no length (MTX-10).
bool loopsTouch(const PointTable& points, const std::vector<u32>& here,
                const std::vector<u32>& there) {
    for (const u32 v : here) {
        for (const u32 w : there) {
            if (v == w || pointOf(points, v) == pointOf(points, w)) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

ModelPlan PlanBridge(Mesh& handed, const PointTable& points, EdgeId first, EdgeId second,
                     const BridgeParams& params) {
    ToolScope tool(handed);
    if (params.segments != 1) {
        return tool.refuse(ModelRefusal::NotBuiltYet);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& mesh = tool.mesh();
    const Topology& topology = tool.topology();
    // The rim over points (Q5): Cap's loop, so a rim that crosses a crack is
    // one loop (BRG-3).
    const auto loopOfEdge = [&](EdgeId edge, std::vector<u32>& vertices, std::vector<u32>& ends,
                                std::vector<HalfedgeId>& rim) {
        if (edge.value() >= topology.edgeCount() || topology.isDeleted(edge) ||
            !topology.isBoundary(edge)) {
            return false;
        }
        const std::vector<HalfedgeId> run = borderLoop(mesh, points, edge);
        for (const HalfedgeId walk : run) {
            vertices.push_back(topology.from(walk).value());
            ends.push_back(topology.to(walk).value());
            rim.push_back(Topology::opposite(walk));
        }
        return run.size() >= 3;
    };
    std::vector<u32> here;
    std::vector<u32> there;
    std::vector<u32> hereEnd;
    std::vector<u32> thereEnd;
    std::vector<HalfedgeId> hereRim;
    std::vector<HalfedgeId> thereRim;
    if (!loopOfEdge(first, here, hereEnd, hereRim) ||
        !loopOfEdge(second, there, thereEnd, thereRim)) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    if (loopsTouch(points, here, there)) {
        return tool.refuse(ModelRefusal::SameLoop);
    }
    // The loops are matched the other way round, as a bridge that does not
    // twist needs (`bandBetween`).
    const std::vector<BandFace> band = bandBetween(positionsOf(mesh), here, there, params.twist);
    FaceRebuild build(mesh);
    const auto cornerOf = [&](HalfedgeId rim, u32 vertex) {
        // The rim face's corner at that vertex, as Extrude's walls take theirs.
        if (!rim.valid() || !topology.face(rim).valid()) {
            return kInvalidId;
        }
        const HalfedgeId h = cornerAt(topology, topology.face(rim), vertex);
        return h.valid() ? build.ordinal(h) : kInvalidId;
    };
    std::vector<FaceRebuild::Corner> corners;
    for (const BandFace& face : band) {
        // Each corner from its own rim's face, as Extrude's walls take theirs.
        corners.clear();
        for (const auto& [rim, k] : face) {
            const u32 vertex = rim == 0   ? here[k]
                               : rim == 1 ? there[k]
                               : rim == 2 ? hereEnd[k]
                                          : thereEnd[k];
            corners.push_back({vertex, cornerOf(rim % 2 == 0 ? hereRim[k] : thereRim[k], vertex)});
        }
        const HalfedgeId wearing = hereRim[face.front().second];
        const u32 slot = build.addFace(
            corners, topology.face(wearing).valid() ? topology.face(wearing).value() : 0u);
        plan.selection.faces.push_back(slot);
        plan.changedFaces.push_back(slot);
    }
    if (!build.commit(tool.arm())) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    plan.changed = static_cast<u32>(band.size());
    touchFaces(mesh, plan);
    return tool.done();
}

ModelPlan PlanBridgeFaces(Mesh& handed, const PointTable& points, FaceId first, FaceId second,
                          const BridgeParams& params) {
    ToolScope tool(handed);
    if (params.segments != 1) {
        return tool.refuse(ModelRefusal::NotBuiltYet);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& mesh = tool.mesh();
    const Topology& topology = tool.topology();
    if (first == second) {
        return tool.refuse(ModelRefusal::SameLoop);
    }
    // Each face's loop the way the border its removal would leave runs, which is
    // the face's OWN direction: the face and its neighbour cross their shared
    // edge opposite ways, so the boundary halfedge left behind -- the neighbour's
    // twin -- runs the way the face did. The pairing below is `PlanBridge`'s,
    // written for border loops, and this is what makes the two forms one rule.
    //
    // Reversing here instead builds the band wound the other way round. Two
    // loose shells bridged like that are still a manifold, just inside out, so
    // nothing catches it; on a surface with neighbours every rim vertex ends up
    // with two fans and the repair splits all of them.
    const auto loopOfFace = [&](FaceId face, std::vector<u32>& vertices,
                                std::vector<HalfedgeId>& rim) {
        if (face.value() >= topology.faceCount() || topology.isDeleted(face)) {
            return false;
        }
        for (const HalfedgeId h : topology.fh(face)) {
            vertices.push_back(topology.from(h).value());
            rim.push_back(h); // the face's own corner at that vertex
        }
        return vertices.size() >= 3;
    };
    std::vector<u32> here;
    std::vector<u32> there;
    std::vector<HalfedgeId> hereRim;
    std::vector<HalfedgeId> thereRim;
    if (!loopOfFace(first, here, hereRim) || !loopOfFace(second, there, thereRim)) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    if (loopsTouch(points, here, there)) {
        return tool.refuse(ModelRefusal::SameLoop);
    }
    // The loops matched the other way round, `twist` stepping the start round.
    const std::vector<BandFace> band = bandBetween(positionsOf(mesh), here, there, params.twist);
    // Every face but those two, and then the band. The two go without a delete
    // of their own -- they are simply not rebuilt -- and their vertices stay,
    // because the band is what uses them now.
    std::vector<u8> kept(topology.vertexCount(), 0);
    for (const u32 v : here) {
        kept[v] = 1;
    }
    for (const u32 v : there) {
        kept[v] = 1;
    }
    FaceRebuild build(mesh, FaceRebuild::Start::Empty);
    const auto isKept = [&](FaceId face) {
        return !topology.isDeleted(face) && face != first && face != second;
    };
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        if (isKept(FaceId(f))) {
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                kept[topology.from(h).value()] = 1;
            }
        }
    }
    const std::vector<u32> newId = build.addVertices(kept);
    std::vector<FaceRebuild::Corner> corners;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        if (!isKept(FaceId(f))) {
            continue;
        }
        corners.clear();
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            corners.push_back({newId[topology.from(h).value()], build.ordinal(h)});
        }
        build.addFace(corners, f);
    }
    for (const BandFace& face : band) {
        corners.clear();
        for (const auto& [rim, k] : face) {
            // A face's loop has no crack in it: an edge's end is the next one's
            // start, and its corner there is the face's own.
            const std::vector<u32>& loop = rim % 2 == 0 ? here : there;
            const std::vector<HalfedgeId>& rimCorners = rim % 2 == 0 ? hereRim : thereRim;
            const u32 at = rim < 2 ? k : static_cast<u32>((k + 1) % loop.size());
            corners.push_back({newId[loop[at]], build.ordinal(rimCorners[at])});
        }
        // The band wears the face it grew out of, which is what carries its
        // section: a bridge that landed in another draw would be a bridge you
        // then had to go and fix.
        const u32 slot = build.addFace(corners, first.value());
        plan.selection.faces.push_back(slot);
        plan.changedFaces.push_back(slot);
    }
    if (!build.commit(tool.arm())) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    plan.changed = static_cast<u32>(band.size());
    touchFaces(mesh, plan);
    return tool.done();
}

namespace {

/// A corner parts a run (`FindBridgeRuns`) when it turns this far, or this many
/// times further than any other corner of it.
constexpr f32 kPartingTurn = 60.0f;
constexpr f32 kPartingRatio = 2.0f;

/// How far @p a then @p b, two border halfedges in a row, turn into the hole on
/// their left, in degrees: negative where they turn away round their surface.
f32 turnInto(const Mesh& mesh, HalfedgeId a, HalfedgeId b) {
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> at = positionsOf(mesh);
    const Vector3f along = at[topology.to(a).value()] - at[topology.from(a).value()];
    const Vector3f then = at[topology.to(b).value()] - at[topology.from(b).value()];
    const Vector3f across = cross(along, then);
    const Vector3f surface =
        unitOr(faceArea(mesh, topology.face(Topology::opposite(a))), Vector3f{0.0f, 0.0f, 0.0f}) +
        unitOr(faceArea(mesh, topology.face(Topology::opposite(b))), Vector3f{0.0f, 0.0f, 0.0f});
    const f32 turn =
        static_cast<f32>(angleBetween(toDouble(along), toDouble(then))) / kRadiansPerDegree;
    // Square to the surface is into the hole: a box's open top at its corner.
    return across.dot(surface) < -0.5f * across.length() * surface.length() ? -turn : turn;
}

/// One run as the band is built from it: its points in order, after the crack
/// twins it steps across are one vertex, and per edge the rim face's corners.
struct BandSide {
    std::vector<u32> vertices;
    std::vector<HalfedgeId> from; ///< Per edge, the rim corner where it starts.
    std::vector<HalfedgeId> to;   ///< And where it ends.
};

/// The steps of an open band (`PlanBridgeEdges`) from the corner pair (0, 0) to
/// (@p first's last, @p second's last), each side's corners given by their
/// place: 1 and 1 is a quad, or a triangle from a shared start; one alone is a
/// triangle. @p twist steps the second side on first and the first side last.
std::vector<std::array<u8, 2>> openBand(std::span<const Vector3f> first,
                                        std::span<const Vector3f> second, bool shared, i32 twist) {
    std::vector<std::array<u8, 2>> steps;
    std::size_t i = 0;
    std::size_t j = 0;
    std::size_t n = first.size() - 1;
    std::size_t m = second.size() - 1;
    if (shared) {
        steps.push_back({1, 1});
        i = j = 1;
    }
    const i32 most = static_cast<i32>(std::min(n - i, m - j));
    const i32 k = std::clamp(twist, -most, most);
    const std::size_t slid = static_cast<std::size_t>(std::abs(k));
    const std::array<u8, 2> leading{static_cast<u8>(k < 0), static_cast<u8>(k > 0)};
    const std::array<u8, 2> trailing{leading[1], leading[0]};
    steps.insert(steps.end(), slid, leading);
    i += slid * leading[0];
    j += slid * leading[1];
    n -= slid * trailing[0];
    m -= slid * trailing[1];
    if (n - i == m - j) {
        steps.insert(steps.end(), n - i, {1, 1});
    } else {
        // Each side's corners by the share of what is left of its length.
        const auto shares = [](std::span<const Vector3f> at, std::size_t begin, std::size_t end) {
            std::vector<f64> out(at.size(), 0.0);
            for (std::size_t c = begin; c < end; ++c) {
                out[c + 1] = out[c] + lengthOf(at[c + 1] - at[c]);
            }
            const f64 whole = out[end];
            for (f64& s : out) {
                s = whole > 0.0 ? s / whole : 0.0;
            }
            return out;
        };
        const std::vector<f64> a = shares(first, i, n);
        const std::vector<f64> b = shares(second, j, m);
        while (i < n || j < m) {
            const f64 nextA = i < n ? a[i + 1] : 2.0;
            const f64 nextB = j < m ? b[j + 1] : 2.0;
            const bool both = i < n && j < m && std::abs(nextA - nextB) <= kTie;
            const std::array<u8, 2> step{static_cast<u8>(both || nextA < nextB),
                                         static_cast<u8>(both || nextA >= nextB)};
            steps.push_back(step);
            i += step[0];
            j += step[1];
        }
    }
    steps.insert(steps.end(), slid, trailing);
    return steps;
}

} // namespace

BridgeRuns FindBridgeRuns(const Mesh& mesh, const PointTable& points, std::span<const u32> edges) {
    BridgeRuns out;
    const auto refuse = [&](ModelRefusal why) {
        out.first.clear();
        out.second.clear();
        out.refusal = why;
        return out;
    };
    if (!mesh.hasConnectivity()) {
        return refuse(ModelRefusal::NoConnectivity);
    }
    const Topology& topology = mesh.topology();
    const std::vector<u32> chosen =
        liveEdges(topology, sortedUnique(std::vector<u32>(edges.begin(), edges.end())));
    if (chosen.empty()) {
        return refuse(ModelRefusal::EmptySelection);
    }
    const Twins twins(mesh, points);
    std::vector<HalfedgeId> border;
    for (const u32 e : chosen) {
        if (topology.isBoundary(EdgeId(e)) && twins.of(e).empty()) {
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            border.push_back(topology.isBoundary(h) ? h : Topology::opposite(h));
        }
    }
    const bool leftOut = border.size() != chosen.size();
    if (border.empty()) {
        return refuse(ModelRefusal::InteriorEdges);
    }
    // Each halfedge's next: the one leaving the vertex it arrives at, else one
    // leaving another vertex of that point, each taken once.
    const std::size_t count = border.size();
    std::vector<std::size_t> next(count, count);
    std::vector<u8> led(count, 0);
    for (const bool overPoints : {false, true}) {
        for (std::size_t i = 0; i < count; ++i) {
            const u32 end = topology.to(border[i]).value();
            for (std::size_t j = 0; j < count && next[i] == count; ++j) {
                const u32 start = topology.from(border[j]).value();
                const bool meets =
                    overPoints ? pointOf(points, start) == pointOf(points, end) : start == end;
                if (j != i && led[j] == 0 && meets) {
                    next[i] = j;
                    led[j] = 1;
                }
            }
        }
    }
    std::vector<std::vector<HalfedgeId>> runs;
    u32 closed = 0;
    std::vector<u8> taken(count, 0);
    for (const bool round : {false, true}) {
        for (std::size_t i = 0; i < count; ++i) {
            if (taken[i] != 0 || (!round && led[i] != 0)) {
                continue;
            }
            std::vector<HalfedgeId>& run = runs.emplace_back();
            for (std::size_t at = i; at < count && taken[at] == 0; at = next[at]) {
                taken[at] = 1;
                run.push_back(border[at]);
            }
            closed += round ? 1u : 0u;
        }
    }
    out.count = static_cast<u32>(runs.size());
    out.loops = closed != 0 && closed == runs.size();
    const ModelRefusal notTwo = leftOut ? ModelRefusal::InteriorEdges : ModelRefusal::NeedsTwoRuns;
    if (runs.size() == 2 && (closed == 0 || closed == 2)) {
        out.first = std::move(runs[0]);
        out.second = std::move(runs[1]);
        return out;
    }
    if (runs.size() != 1 || closed != 0 || runs[0].size() < 2) {
        return refuse(notTwo);
    }
    const std::vector<HalfedgeId>& run = runs[0];
    std::vector<f32> turns;
    for (std::size_t i = 1; i < run.size(); ++i) {
        turns.push_back(turnInto(mesh, run[i - 1], run[i]));
    }
    const std::size_t corner =
        static_cast<std::size_t>(std::max_element(turns.begin(), turns.end()) - turns.begin());
    const f32 sharpest = turns[corner];
    f32 other = 0.0f;
    for (std::size_t i = 0; i < turns.size(); ++i) {
        other = i == corner ? other : std::max(other, std::abs(turns[i]));
    }
    out.turn = sharpest;
    if (sharpest < 0.0f) {
        return refuse(ModelRefusal::WouldFold); // it only turns away, round its surface
    }
    if (sharpest < 1.0f || (sharpest < kPartingTurn && sharpest < kPartingRatio * other)) {
        return refuse(notTwo);
    }
    out.parted = true;
    out.first.assign(run.begin(), run.begin() + static_cast<std::ptrdiff_t>(corner) + 1);
    out.second.assign(run.begin() + static_cast<std::ptrdiff_t>(corner) + 1, run.end());
    return out;
}

ModelPlan PlanBridgeEdges(Mesh& handed, const PointTable& points, std::span<const u32> edges,
                          const BridgeParams& params, BandRungs* rungs) {
    if (rungs) {
        *rungs = {};
    }
    ToolScope tool(handed);
    if (params.segments != 1) {
        return tool.refuse(ModelRefusal::NotBuiltYet);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& mesh = tool.mesh();
    const Topology& topology = tool.topology();
    BridgeRuns runs = FindBridgeRuns(mesh, points, edges);
    if (runs.refusal != ModelRefusal::None) {
        return tool.refuse(runs.refusal);
    }
    if (runs.loops) {
        return PlanBridge(tool.commit(), points, Topology::edge(runs.first.front()),
                          Topology::edge(runs.second.front()), params);
    }
    const auto startOf = [&](const std::vector<HalfedgeId>& run) {
        return topology.from(run.front()).value();
    };
    const auto endOf = [&](const std::vector<HalfedgeId>& run) {
        return topology.to(run.back()).value();
    };
    const auto touch = [&](u32 a, u32 b) { return pointOf(points, a) == pointOf(points, b); };
    // Runs that meet do so where one ends and the other starts. The band starts
    // there: the second run is walked back from its end.
    if (touch(endOf(runs.first), startOf(runs.second))) {
        std::swap(runs.first, runs.second);
    }
    const bool shared = touch(startOf(runs.first), endOf(runs.second));
    // Where a run steps from one twin to another, and where the two meet on
    // twins, the band needs one vertex.
    DisjointSet into(topology.vertexCount());
    for (const std::vector<HalfedgeId>* run : {&runs.first, &runs.second}) {
        for (std::size_t i = 1; i < run->size(); ++i) {
            into.unite(topology.to((*run)[i - 1]).value(), topology.from((*run)[i]).value());
        }
    }
    if (shared) {
        into.unite(startOf(runs.first), endOf(runs.second));
    }
    const auto sideOf = [&](const std::vector<HalfedgeId>& run) {
        BandSide side;
        side.vertices.push_back(into.find(startOf(run)));
        for (const HalfedgeId h : run) {
            // Inside the rim face the edge runs the other way.
            const HalfedgeId inside = Topology::opposite(h);
            side.vertices.push_back(into.find(topology.to(h).value()));
            side.from.push_back(topology.next(inside));
            side.to.push_back(inside);
        }
        return side;
    };
    const BandSide here = sideOf(runs.first);
    BandSide there = sideOf(runs.second);
    std::reverse(there.vertices.begin(), there.vertices.end());
    std::reverse(there.from.begin(), there.from.end());
    std::reverse(there.to.begin(), there.to.end());
    const std::size_t n = here.vertices.size() - 1;
    const std::size_t m = there.vertices.size() - 1;
    for (std::size_t i = 0; i <= n; ++i) {
        for (std::size_t j = 0; j <= m; ++j) {
            if (!touch(here.vertices[i], there.vertices[j]) || (shared && i == 0 && j == 0)) {
                continue;
            }
            const bool ends = (i == 0 && j == m) || (i == n && j == 0);
            return tool.refuse(ends ? ModelRefusal::RunsCross : ModelRefusal::WouldRepeatVertex);
        }
    }
    const std::span<const Vector3f> places = positionsOf(mesh);
    const std::vector<Vector3f> hereAt = placesOf(places, here.vertices);
    const std::vector<Vector3f> thereAt = placesOf(places, there.vertices);
    const std::vector<std::array<u8, 2>> steps = openBand(hereAt, thereAt, shared, params.twist);
    // The runs run the same way when joining them crosswise is the shorter.
    const bool crossed =
        !shared &&
        lengthOf(hereAt.front() - thereAt.back()) + lengthOf(hereAt.back() - thereAt.front()) <
            lengthOf(hereAt.front() - thereAt.front()) + lengthOf(hereAt.back() - thereAt.back());
    const auto faceBeside = [&](u32 from, u32 to) {
        const HalfedgeId h = topology.findHalfedge(VertexId(from), VertexId(to));
        return h.valid() && topology.face(h).valid();
    };
    FaceRebuild build(mesh);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        const u32 root = into.find(v);
        if (root == v) {
            continue;
        }
        for (const HalfedgeId h : topology.voh(VertexId(v))) {
            if (topology.face(h).valid()) {
                build.setCorner(build.ordinal(h), root);
            }
        }
        plan.loose.push_back(v);
        plan.reshade.push_back(root);
    }
    std::vector<FaceRebuild::Corner> corners;
    std::vector<u32> face;
    std::size_t i = 0;
    std::size_t j = 0;
    for (std::size_t s = 0; s < steps.size(); ++s) {
        const auto [a, b] = steps[s];
        // Each corner from its own run's face, as the loops' band takes them.
        corners.clear();
        corners.push_back({here.vertices[i], build.ordinal(i < n ? here.from[i] : here.to[n - 1])});
        if (a != 0) {
            corners.push_back({here.vertices[i + 1], build.ordinal(here.to[i])});
        }
        if (b != 0) {
            corners.push_back({there.vertices[j + 1], build.ordinal(there.from[j])});
        }
        if (!shared || j != 0) {
            corners.push_back(
                {there.vertices[j], build.ordinal(j < m ? there.to[j] : there.from[m - 1])});
        }
        const HalfedgeId wearing = here.to[std::min(i, n - 1)];
        i += a;
        j += b;
        face.clear();
        for (const FaceRebuild::Corner& corner : corners) {
            face.push_back(corner.vertex);
        }
        const std::vector<Vector3f> shape = placesOf(places, face);
        f64 round = 0.0;
        for (std::size_t c = 0; c < shape.size(); ++c) {
            round += lengthOf(shape[(c + 1) % shape.size()] - shape[c]);
        }
        const bool flat = lengthOf(newell(shape)) <= kFlatRatio64 * round * round;
        if (flat || foldsOver(shape)) {
            return tool.refuse(crossed ? ModelRefusal::RunsCross : ModelRefusal::WouldFold);
        }
        // A rung is new, or at the band's two ends a border edge's open side.
        const bool last = s + 1 == steps.size();
        if (faceBeside(here.vertices[i], there.vertices[j]) ||
            (!last && faceBeside(there.vertices[j], here.vertices[i])) ||
            (s == 0 && !shared && faceBeside(there.vertices[0], here.vertices[0]))) {
            return tool.refuse(ModelRefusal::WouldPinch);
        }
        if (steps.size() == 1 && faceExists(mesh, face)) {
            return tool.refuse(ModelRefusal::WouldDuplicateFace);
        }
        const u32 slot = build.addFace(corners, topology.face(wearing).value());
        plan.selection.faces.push_back(slot);
        plan.changedFaces.push_back(slot);
    }
    if (!build.commit(tool.arm())) {
        return tool.refuse(ModelRefusal::WouldPinch);
    }
    plan.changed = static_cast<u32>(steps.size());
    touchFaces(mesh, plan);
    if (rungs) {
        *rungs = {true,
                  {here.vertices.front(), there.vertices.front()},
                  {here.vertices.back(), there.vertices.back()}};
    }
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
