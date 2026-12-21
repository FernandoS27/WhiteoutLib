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

#include "../modelling_common.h"
#include "../rebuild.h"
#include "../weld.h"
#include "kit.h"
#include "regions.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using detail::RebuildMapping;
using namespace welddetail;
using modellingdetail::cornerAt;
using modellingdetail::cornerOrdinals;
using modellingdetail::dotOf;
using modellingdetail::foldsOver;
using modellingdetail::freshGroups;
using modellingdetail::joinLanded;
using modellingdetail::kTie;
using modellingdetail::lengthOf;
using modellingdetail::membersOfPoint;
using modellingdetail::newellUnit;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::sortedUnique;
using modellingdetail::toDouble;
using modellingdetail::ToolScope;
using modellingdetail::touchFaces;
using modellingdetail::Twins;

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
    // The hole's loop over points (Q5): a border edge whose twin runs back the
    // other way between the same two points is a crack, not the hole's, and
    // the walk steps over it to the twin side, which is zipped where it does.
    const auto cracked = [&](HalfedgeId h) {
        const u32 a = topology.from(h).value();
        const u32 b = topology.to(h).value();
        for (const u32 b2 : membersOfPoint(work, *points, b)) {
            for (const u32 a2 : membersOfPoint(work, *points, a)) {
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
    std::vector<HalfedgeId> run;
    {
        bool crossed = false;
        HalfedgeId walk = start;
        do {
            run.push_back(walk);
            HalfedgeId next = topology.next(walk);
            if (!cracked(start) && cracked(next)) {
                // The next border edge of the point that is not a crack's.
                HalfedgeId found;
                u32 count = 0;
                for (const u32 m : membersOfPoint(work, *points, topology.to(walk).value())) {
                    for (const HalfedgeId h : topology.voh(VertexId(m))) {
                        if (topology.isBoundary(h) && !cracked(h)) {
                            found = h;
                            ++count;
                        }
                    }
                }
                if (count == 1) {
                    next = found;
                    crossed = true;
                }
            }
            walk = next;
        } while (walk.valid() && walk != start && run.size() <= topology.halfedgeCount());
        if (crossed && walk != start) {
            run.clear(); // the crossing did not come round: the loop as built
            walk = start;
            do {
                run.push_back(walk);
                walk = topology.next(walk);
            } while (walk.valid() && walk != start && run.size() <= topology.halfedgeCount());
        }
    }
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
    std::vector<u32> rim;
    std::vector<u32> rimFaces;
    for (const HalfedgeId walk : run) {
        const u32 v = into[topology.from(walk).value()];
        if (!loop.empty() && (loop.back() == v || loop.front() == v)) {
            continue; // a twin the join took in: one corner
        }
        loop.push_back(v);
        // The rim corner at that vertex: the halfedge leaving it inside the
        // face beside the border edge.
        rim.push_back(static_cast<u32>(topology.next(Topology::opposite(walk)).index()));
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
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(work);
    std::unordered_map<u32, u32> cornerOfHalfedge;
    for (u32 c = 0; c < snapshot.size(); ++c) {
        cornerOfHalfedge[snapshot[c]] = c;
    }
    detail::RebuildMapping mapping;
    std::vector<u32> newId(into.size(), kInvalidId);
    for (u32 v = 0; v < into.size(); ++v) {
        if (into[v] == v && !topology.isDeleted(VertexId(v))) {
            newId[v] = static_cast<u32>(mapping.vertexSource.size());
            mapping.vertexSource.push_back(v);
        }
    }
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    mapping.faces.faceValence = candidate.faces.faceValence;
    for (const u32 v : candidate.faces.cornerVertex) {
        mapping.faces.cornerVertex.push_back(newId[v]);
    }
    mapping.cornerSource = candidate.sourceCorner;
    mapping.faceSource = candidate.sourceFace;
    // The boundary loop runs the other way from the faces beside it, so the
    // cap takes it as it is and faces outward with them.
    mapping.faces.faceValence.push_back(static_cast<u32>(loop.size()));
    for (std::size_t i = 0; i < loop.size(); ++i) {
        mapping.faces.cornerVertex.push_back(newId[loop[i]]);
        const auto at = cornerOfHalfedge.find(rim[i]);
        mapping.cornerSource.push_back(at == cornerOfHalfedge.end() ? kInvalidId : at->second);
    }
    mapping.faceSource.push_back(*std::min_element(rimFaces.begin(), rimFaces.end()));
    const u32 slot = static_cast<u32>(mapping.faces.faceValence.size() - 1);
    const detail::RebuildResult result = detail::rebuild(work, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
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

ModelPlan PlanCreatePolygon(Mesh& handed, const PointTable& points, const std::vector<u32>& loop) {
    (void)points;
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
    // Its corners copy the face beside each vertex, as Cap's do.
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    const std::unordered_map<u32, u32> ordinalOf = cornerOrdinals(snapshot);
    detail::RebuildMapping mapping = detail::identityMapping(mesh);
    mapping.faces.faceValence.push_back(static_cast<u32>(loop.size()));
    u32 lowest = kInvalidId;
    for (std::size_t i = 0; i < loop.size(); ++i) {
        mapping.faces.cornerVertex.push_back(loop[i]);
        u32 source = kInvalidId;
        // A corner whose own edge is new reads the face beside the edge it
        // arrives on, which holds it too, else any face round it (CP-2).
        u32 beside = rim[i] != kInvalidId ? rim[i] : rim[(i + loop.size() - 1) % loop.size()];
        if (beside == kInvalidId && topology.outgoing(VertexId(loop[i])).valid()) {
            for (const HalfedgeId h : topology.voh(VertexId(loop[i]))) {
                if (topology.face(h).valid() && beside == kInvalidId) {
                    beside = topology.face(h).value();
                }
            }
        }
        if (beside != kInvalidId) {
            if (rim[i] != kInvalidId) {
                lowest = std::min(lowest, rim[i]);
            }
            for (const HalfedgeId h : topology.fh(FaceId(beside))) {
                if (topology.from(h).value() == loop[i]) {
                    const auto ordinal = ordinalOf.find(static_cast<u32>(h.index()));
                    source = ordinal == ordinalOf.end() ? kInvalidId : ordinal->second;
                }
            }
        }
        mapping.cornerSource.push_back(source);
    }
    mapping.faceSource.push_back(lowest == kInvalidId ? 0u : lowest);
    const u32 slot = static_cast<u32>(mapping.faces.faceValence.size() - 1);
    const detail::RebuildResult result = detail::rebuild(tool.arm(), std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    plan.changed = 1;
    plan.selection.faces.push_back(slot);
    plan.changedFaces.push_back(slot);
    touchFaces(mesh, plan);
    return tool.done();
}

ModelPlan PlanCreatePolygon(Mesh& handed, const PointTable& points,
                            std::span<const PolygonCorner> given, const Vector3f& facing) {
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
        return PlanCreatePolygon(tool.commit(), points, loop); // that run's scope keeps its promise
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
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    const std::unordered_map<u32, u32> ordinalOf = cornerOrdinals(snapshot);
    const auto ordinal = [&](HalfedgeId h) {
        const auto found = ordinalOf.find(static_cast<u32>(h.index()));
        return found == ordinalOf.end() ? kInvalidId : found->second;
    };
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
    detail::RebuildMapping mapping = detail::identityMapping(mesh);
    std::vector<u32> ids(n, kInvalidId);
    std::vector<u32> sources(n, kInvalidId);
    std::vector<u32> made;
    u32 section = kInvalidId;
    for (std::size_t i = 0; i < n; ++i) {
        const PolygonCorner& c = corners[i];
        if (c.vertex != kInvalidId) {
            ids[i] = c.vertex;
            u32 beside = rim[i] != kInvalidId ? rim[i] : rim[(i + n - 1) % n];
            if (rim[i] != kInvalidId) {
                section = std::min(section, rim[i]);
            }
            if (beside == kInvalidId && topology.outgoing(VertexId(c.vertex)).valid()) {
                for (const HalfedgeId h : topology.voh(VertexId(c.vertex))) {
                    if (beside == kInvalidId && topology.face(h).valid()) {
                        beside = topology.face(h).value();
                    }
                }
            }
            if (beside != kInvalidId) {
                sources[i] = ordinal(cornerAt(topology, FaceId(beside), c.vertex));
            }
            continue;
        }
        ids[i] = static_cast<u32>(mapping.vertexSource.size());
        made.push_back(ids[i]);
        u32 from = kInvalidId;
        if (c.face != kInvalidId) {
            const HalfedgeId first = topology.halfedge(FaceId(c.face));
            from = topology.from(first).value();
            sources[i] = ordinal(first); // a stand-in: sampled once it exists
        }
        mapping.vertexSource.push_back(from);
    }
    // A new corner in space copies its nearest neighbour round the polygon that
    // has a source, vertex and corner alike.
    for (std::size_t i = 0; i < n; ++i) {
        if (corners[i].vertex != kInvalidId || corners[i].face != kInvalidId) {
            continue;
        }
        for (std::size_t step = 1; step < n; ++step) {
            for (const std::size_t j : {(i + step) % n, (i + n - step) % n}) {
                if (mapping.vertexSource[ids[i]] != kInvalidId) {
                    break;
                }
                if (corners[j].vertex != kInvalidId || corners[j].face != kInvalidId) {
                    mapping.vertexSource[ids[i]] = mapping.vertexSource[ids[j]];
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
    mapping.faces.faceValence.push_back(static_cast<u32>(n));
    for (std::size_t i = 0; i < n; ++i) {
        mapping.faces.cornerVertex.push_back(ids[i]);
        mapping.cornerSource.push_back(sources[i]);
    }
    mapping.faceSource.push_back(section == kInvalidId ? 0u : section);
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    mapping.mayHaveZeroArea = true; // the new vertices sit on their sources until placed
    const u32 slot = static_cast<u32>(mapping.faces.faceValence.size() - 1);
    const detail::RebuildResult result = detail::rebuild(mesh, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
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
    const Topology& built = std::as_const(mesh).topology();
    for (const HalfedgeId h : built.fh(FaceId(slot))) {
        const u32 v = built.from(h).value();
        for (std::size_t i = 0; i < n; ++i) {
            if (ids[i] != v || !sampled[i]) {
                continue;
            }
            std::vector<f32> weights(sampled[i]->cornerCount());
            SampleWeights(sampled[i]->positions, sampled[i]->cut, corners[i].at, weights);
            const HalfedgeId target[1] = {h};
            BlendCorners(mesh, *sampled[i], weights, target);
            if (!mesh.skin.empty() && v < mesh.skin.vertexCount()) {
                mesh.skin.assignVertex(v, BlendInfluences(*sampled[i], weights));
            }
        }
    }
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
    (void)points;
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
    // The rim over points (Q5): where the next border edge is a crack's, the
    // walk steps across to the twin side's border and on, as Cap's does, so a
    // rim that crosses a crack is one loop (BRG-3).
    const Twins twins(mesh, points);
    const auto cracked = [&](HalfedgeId h) { return !twins.of(Topology::edge(h).value()).empty(); };
    const auto loopOfEdge = [&](EdgeId edge, std::vector<u32>& vertices, std::vector<u32>& ends,
                                std::vector<HalfedgeId>& rim) {
        if (edge.value() >= topology.edgeCount() || topology.isDeleted(edge) ||
            !topology.isBoundary(edge)) {
            return false;
        }
        HalfedgeId start = Topology::halfedge(edge, 0);
        if (!topology.isBoundary(start)) {
            start = Topology::opposite(start);
        }
        HalfedgeId walk = start;
        do {
            vertices.push_back(topology.from(walk).value());
            ends.push_back(topology.to(walk).value());
            rim.push_back(Topology::opposite(walk));
            HalfedgeId next = topology.next(walk);
            if (!cracked(start) && cracked(next)) {
                HalfedgeId found;
                u32 count = 0;
                for (const u32 member : membersOfPoint(mesh, points, topology.to(walk).value())) {
                    for (const HalfedgeId h : topology.voh(VertexId(member))) {
                        if (topology.isBoundary(h) && !topology.face(h).valid() && !cracked(h)) {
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
        } while (walk.valid() && walk != start && vertices.size() <= topology.halfedgeCount());
        return walk == start && vertices.size() >= 3;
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
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    const std::unordered_map<u32, u32> ordinalOf = cornerOrdinals(snapshot);
    detail::RebuildMapping mapping = detail::identityMapping(mesh);
    const auto cornerOf = [&](HalfedgeId rim, u32 vertex) {
        // The rim face's corner at that vertex, as Extrude's walls take theirs.
        if (!rim.valid() || !topology.face(rim).valid()) {
            return kInvalidId;
        }
        const HalfedgeId h = cornerAt(topology, topology.face(rim), vertex);
        if (!h.valid()) {
            return kInvalidId;
        }
        const auto ordinal = ordinalOf.find(static_cast<u32>(h.index()));
        return ordinal == ordinalOf.end() ? kInvalidId : ordinal->second;
    };
    for (const BandFace& face : band) {
        // Each corner from its own rim's face, as Extrude's walls take theirs.
        mapping.faces.faceValence.push_back(static_cast<u32>(face.size()));
        for (const auto& [rim, k] : face) {
            const u32 vertex = rim == 0   ? here[k]
                               : rim == 1 ? there[k]
                               : rim == 2 ? hereEnd[k]
                                          : thereEnd[k];
            mapping.faces.cornerVertex.push_back(vertex);
            mapping.cornerSource.push_back(
                cornerOf(rim % 2 == 0 ? hereRim[k] : thereRim[k], vertex));
        }
        const HalfedgeId wearing = hereRim[face.front().second];
        mapping.faceSource.push_back(topology.face(wearing).valid() ? topology.face(wearing).value()
                                                                    : 0u);
        plan.selection.faces.push_back(static_cast<u32>(mapping.faces.faceValence.size() - 1));
        plan.changedFaces.push_back(plan.selection.faces.back());
    }
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    const detail::RebuildResult result = detail::rebuild(tool.arm(), std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    plan.changed = static_cast<u32>(band.size());
    touchFaces(mesh, plan);
    return tool.done();
}

ModelPlan PlanBridgeFaces(Mesh& handed, const PointTable& points, FaceId first, FaceId second,
                          const BridgeParams& params) {
    (void)points;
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
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    const std::unordered_map<u32, u32> ordinalOf = cornerOrdinals(snapshot);
    const auto ordinal = [&](HalfedgeId h) {
        const auto found = ordinalOf.find(static_cast<u32>(h.index()));
        return found == ordinalOf.end() ? kInvalidId : found->second;
    };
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
    std::vector<std::vector<u32>> loops;
    std::vector<std::vector<u32>> corners;
    std::vector<u32> sourceFace;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        const FaceId face(f);
        if (topology.isDeleted(face) || face == first || face == second) {
            continue;
        }
        std::vector<u32> loop;
        std::vector<u32> mine;
        for (const HalfedgeId h : topology.fh(face)) {
            loop.push_back(topology.from(h).value());
            mine.push_back(ordinal(h));
            kept[topology.from(h).value()] = 1;
        }
        loops.push_back(std::move(loop));
        corners.push_back(std::move(mine));
        sourceFace.push_back(f);
    }
    detail::RebuildMapping mapping;
    std::vector<u32> newId(kept.size(), kInvalidId);
    for (u32 v = 0; v < kept.size(); ++v) {
        if (kept[v] != 0 && !topology.isDeleted(VertexId(v))) {
            newId[v] = static_cast<u32>(mapping.vertexSource.size());
            mapping.vertexSource.push_back(v);
        }
    }
    for (std::size_t i = 0; i < loops.size(); ++i) {
        mapping.faces.faceValence.push_back(static_cast<u32>(loops[i].size()));
        for (const u32 v : loops[i]) {
            mapping.faces.cornerVertex.push_back(newId[v]);
        }
        mapping.cornerSource.insert(mapping.cornerSource.end(), corners[i].begin(),
                                    corners[i].end());
        mapping.faceSource.push_back(sourceFace[i]);
    }
    for (const BandFace& face : band) {
        mapping.faces.faceValence.push_back(static_cast<u32>(face.size()));
        for (const auto& [rim, k] : face) {
            // A face's loop has no crack in it: an edge's end is the next one's
            // start, and its corner there is the face's own.
            const std::vector<u32>& loop = rim % 2 == 0 ? here : there;
            const std::vector<HalfedgeId>& rimCorners = rim % 2 == 0 ? hereRim : thereRim;
            const u32 at = rim < 2 ? k : static_cast<u32>((k + 1) % loop.size());
            mapping.faces.cornerVertex.push_back(newId[loop[at]]);
            mapping.cornerSource.push_back(ordinal(rimCorners[at]));
        }
        // The band wears the face it grew out of, which is what carries its
        // section: a bridge that landed in another draw would be a bridge you
        // then had to go and fix.
        mapping.faceSource.push_back(first.value());
        plan.selection.faces.push_back(static_cast<u32>(mapping.faces.faceValence.size() - 1));
        plan.changedFaces.push_back(plan.selection.faces.back());
    }
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    const detail::RebuildResult result = detail::rebuild(tool.arm(), std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    plan.changed = static_cast<u32>(band.size());
    touchFaces(mesh, plan);
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
