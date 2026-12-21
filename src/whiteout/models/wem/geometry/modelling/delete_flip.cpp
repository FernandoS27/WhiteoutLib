// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/delete_flip.h>

#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/interpolate.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/modelling/selection.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/repair.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>
#include <whiteout/models/wem/skinning/points.h>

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
using modellingdetail::drawnOf;
using modellingdetail::liveEdges;
using modellingdetail::maskOf;
using modellingdetail::pairKey;
using modellingdetail::positionsOf;
using modellingdetail::sortedUnique;
using modellingdetail::ToolScope;

} // namespace

ModelPlan PlanDelete(Mesh& handed, const ElementSet& asked) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& mesh = tool.mesh();
    // A crack's twins are one vertex (Q5): a vertex or edge there takes the
    // faces on both sides.
    const ElementSet selection = asked.vertices.empty() && asked.edges.empty()
                                     ? asked
                                     : PointClosed(mesh, skinning::BuildPointTable(mesh), asked);
    const Topology& topology = tool.topology();
    std::vector<u8> gone(topology.faceCount(), 0);
    for (const u32 f : selection.faces) {
        if (f < gone.size()) {
            gone[f] = 1;
        }
    }
    for (const u32 e : liveEdges(topology, selection.edges)) {
        for (u32 side = 0; side < 2; ++side) {
            const FaceId f = topology.face(Topology::halfedge(EdgeId(e), side));
            if (f.valid() && f.value() < gone.size()) {
                gone[f.value()] = 1;
            }
        }
    }
    std::vector<u8> at(topology.vertexCount(), 0);
    for (const u32 v : selection.vertices) {
        if (v < at.size()) {
            at[v] = 1;
        }
    }
    u32 chosen = 0, live = 0;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        if (topology.isDeleted(FaceId(f))) {
            gone[f] = 0;
            continue;
        }
        ++live;
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            gone[f] |= at[topology.from(h).value()];
        }
        chosen += gone[f];
    }
    if (chosen == 0) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    if (chosen == live) {
        return tool.refuse(ModelRefusal::AllFaces); // a mesh needs a polygon
    }
    // The face set without them, through the rebuild: the repair splits every
    // vertex the deletion pinched, one per fan, and the twins keep the
    // original's `mergeGroup` (§3.7).
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    std::vector<u8> kept(topology.vertexCount(), 0);
    std::vector<u8> rim(topology.vertexCount(), 0); // the corners of the faces that go
    std::vector<std::vector<u32>> loops;
    std::vector<std::vector<u32>> corners;
    std::vector<u32> sourceFace;
    u32 corner = 0;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        const FaceId face(f);
        if (topology.isDeleted(face)) {
            continue;
        }
        std::vector<u32> loop;
        std::vector<u32> mine;
        for (const HalfedgeId h : topology.fh(face)) {
            loop.push_back(topology.from(h).value());
            mine.push_back(corner++);
        }
        if (gone[f] != 0) {
            for (const u32 v : loop) {
                rim[v] = 1;
            }
            continue;
        }
        for (const u32 v : loop) {
            kept[v] = 1;
        }
        loops.push_back(std::move(loop));
        corners.push_back(std::move(mine));
        sourceFace.push_back(f);
    }
    detail::RebuildMapping mapping;
    std::vector<u32> newId(kept.size(), kInvalidId);
    for (u32 v = 0; v < kept.size(); ++v) {
        if (kept[v] != 0) {
            newId[v] = static_cast<u32>(mapping.vertexSource.size());
            mapping.vertexSource.push_back(v);
        }
    }
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    for (std::size_t i = 0; i < loops.size(); ++i) {
        mapping.faces.faceValence.push_back(static_cast<u32>(loops[i].size()));
        for (const u32 v : loops[i]) {
            mapping.faces.cornerVertex.push_back(newId[v]);
        }
        mapping.cornerSource.insert(mapping.cornerSource.end(), corners[i].begin(),
                                    corners[i].end());
    }
    mapping.faceSource = std::move(sourceFace);
    const detail::RebuildResult result = detail::rebuild(tool.arm(), std::move(mapping), snapshot);
    if (!result.ok) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    // The faces left round the hole are shaded afresh (X10), the repair's
    // splits of a pinched vertex with them.
    for (u32 v = 0; v < rim.size(); ++v) {
        if (rim[v] != 0 && newId[v] != kInvalidId) {
            plan.reshade.push_back(newId[v]);
        }
    }
    for (const VertexSplit& split : result.repair.log.splits) {
        plan.reshade.push_back(split.created);
    }
    plan.changed = chosen;
    return tool.done();
}

ModelPlan PlanFlip(Mesh& handed, const ElementSet& faces) {
    ToolScope tool(handed);
    const std::vector<u32> chosen = tool.faces(faces.faces);
    if (tool.refused()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& mesh = tool.mesh();
    const Topology& topology = tool.topology();
    const std::vector<u8> flipped = maskOf(chosen, topology.faceCount());
    // Every border vertex of the region is duplicated once per fan of flipped
    // faces, so the region detaches cleanly rather than being shattered by the
    // repair (§3.10). A vertex every one of whose faces flips stays one.
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    detail::RebuildMapping mapping;
    std::vector<u32> newId(topology.vertexCount(), kInvalidId);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (!topology.isDeleted(VertexId(v))) {
            newId[v] = static_cast<u32>(mapping.vertexSource.size());
            mapping.vertexSource.push_back(v);
        }
    }
    const u32 fresh = FreshMergeGroup(mesh);
    std::vector<u32> freshOf; // per new vertex past the originals: its group
    std::vector<u32> parted;  // the originals that gave copies, as the rebuild numbers them
    std::unordered_map<u64, u32> copyOfFan;
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (topology.isDeleted(VertexId(v)) || !topology.outgoing(VertexId(v)).valid()) {
            continue;
        }
        // The fan in order, from the face after the hole on a border vertex:
        // a run of flipped faces never runs across the hole (FLP-1).
        HalfedgeId first = topology.outgoing(VertexId(v));
        for (const HalfedgeId h : topology.voh(VertexId(v))) {
            if (!topology.isBoundary(h) && topology.isBoundary(Topology::opposite(h))) {
                first = h;
            }
        }
        std::vector<u32> around;
        bool border = false;
        bool open = false;
        HalfedgeId h = first;
        do {
            if (topology.isBoundary(h)) {
                open = true;
                break;
            }
            const u32 f = topology.face(h).value();
            around.push_back(f);
            border = border || flipped[f] == 0;
            h = Topology::opposite(topology.prev(h));
        } while (h.valid() && h != first && around.size() <= topology.halfedgeCount());
        open = open || topology.isBoundary(h);
        // A vertex every one of whose faces flips stays one vertex, on the
        // mesh's own border or not: there is nothing to detach it from.
        if (!border || around.empty()) {
            continue;
        }
        // The fan's runs, a closed fan's rotated so none wraps: the first run
        // left as it was keeps the vertex and every other run takes a copy, so
        // the region detaches along its border and no vertex is left with two
        // fans (FLP-4: two flipped faces touching at a corner).
        std::size_t start = 0;
        for (std::size_t i = 0; i < around.size() && !open; ++i) {
            if (flipped[around[i]] != flipped[around[(i + around.size() - 1) % around.size()]]) {
                start = i;
                break;
            }
        }
        u32 current = kInvalidId;
        bool kept = false;
        u8 state = 2;
        for (std::size_t i = 0; i < around.size(); ++i) {
            const u32 f = around[(start + i) % around.size()];
            if (flipped[f] != state) {
                state = flipped[f];
                current = kInvalidId;
                if (state != 0 || kept) {
                    current = static_cast<u32>(mapping.vertexSource.size());
                    mapping.vertexSource.push_back(v);
                    parted.push_back(newId[v]);
                    if (state != 0) {
                        freshOf.push_back(current);
                    }
                }
                kept = kept || state == 0;
            }
            if (current != kInvalidId) {
                copyOfFan[pairKey(v, f)] = current;
            }
        }
    }
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    std::vector<std::pair<u32, std::vector<u32>>> rows;
    u32 corner = 0;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        const FaceId face(f);
        if (topology.isDeleted(face)) {
            continue;
        }
        std::vector<u32> loop;
        std::vector<u32> mine;
        for (const HalfedgeId h : topology.fh(face)) {
            loop.push_back(topology.from(h).value());
            mine.push_back(corner++);
        }
        const u32 slot = static_cast<u32>(mapping.faces.faceValence.size());
        mapping.faces.faceValence.push_back(static_cast<u32>(loop.size()));
        mapping.faceSource.push_back(f);
        const auto nameOf = [&](u32 v) {
            const auto at = copyOfFan.find(pairKey(v, f));
            return at != copyOfFan.end() ? at->second : newId[v];
        };
        if (flipped[f] == 0) {
            for (std::size_t i = 0; i < loop.size(); ++i) {
                mapping.faces.cornerVertex.push_back(nameOf(loop[i]));
                mapping.cornerSource.push_back(mine[i]);
            }
            continue;
        }
        for (std::size_t i = loop.size(); i-- > 0;) {
            mapping.faces.cornerVertex.push_back(nameOf(loop[i]));
            mapping.cornerSource.push_back(mine[i]);
        }
        // Its drawn triangles, renamed and reversed (§3.10): the stored row,
        // or the cut it is drawn with now, so the reversed face draws the same
        // triangles rather than re-cutting the other way (FLP-5).
        if (loop.size() > 3) {
            const std::vector<u32> drawn = drawnOf(mesh, face);
            std::vector<u32> made;
            for (std::size_t t = 0; t + 2 < drawn.size(); t += 3) {
                made.push_back(nameOf(drawn[t + 2]));
                made.push_back(nameOf(drawn[t + 1]));
                made.push_back(nameOf(drawn[t]));
            }
            rows.emplace_back(slot, std::move(made));
        }
        plan.changedFaces.push_back(slot);
    }
    const u32 slotCount = static_cast<u32>(mapping.faces.faceValence.size());
    // A region the repair would shatter is refused with the mesh as it was
    // (FLP-3).
    Mesh& work = tool.arm();
    const detail::RebuildResult result = detail::rebuild(work, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold); // the region would not detach
    }
    // The copies are their own GPU vertices: a fresh `mergeGroup` each. They
    // stay one point with their sources, as a flipped face stays attached in
    // Max and Blender (a split the kernel needs, like a crack's, not a copy).
    if (!freshOf.empty()) {
        const std::span<u32> groups = MergeGroupsOf(work);
        u32 next = fresh;
        for (const u32 v : freshOf) {
            if (v < groups.size()) {
                groups[v] = next++;
            }
        }
    }
    // The flipped corners: their normals and their tangents' `w` negated, so
    // the bitangent `w * cross(n, t)` is kept. Face order stood.
    {
        const Topology& now = std::as_const(work).topology();
        const std::span<Vector3f> normals =
            work.attributes.get<Vector3f>(names::kNormal, Domain::Halfedge);
        const std::span<Vector4f> tangents =
            work.attributes.get<Vector4f>(names::kTangent, Domain::Halfedge);
        for (const u32 f : plan.changedFaces) {
            if (f >= now.faceCount() || now.isDeleted(FaceId(f))) {
                continue;
            }
            for (const HalfedgeId h : now.fh(FaceId(f))) {
                const u32 c = static_cast<u32>(h.index());
                if (c < normals.size()) {
                    normals[c] = {-normals[c].x, -normals[c].y, -normals[c].z};
                }
                if (c < tangents.size()) {
                    tangents[c].w = -tangents[c].w;
                }
                plan.reshade.push_back(now.from(h).value());
            }
        }
    }
    for (const auto& entry : rows) {
        work.triangulation.setRow(entry.first, entry.second, slotCount);
    }
    plan.changed = static_cast<u32>(chosen.size());
    plan.selection.faces = sortedUnique(plan.changedFaces);
    // The faces left beside the border it opened shade afresh too.
    plan.reshade.insert(plan.reshade.end(), parted.begin(), parted.end());
    plan.reshade = sortedUnique(std::move(plan.reshade));
    return tool.done();
}

ModelPlan PlanSharpen(Mesh& handed, const ElementSet& edges, bool hard) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    if (edges.edges.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    ModelPlan& plan = tool.plan();
    const std::span<u8> sharp =
        tool.commit().attributes.getOrCreate<u8>(names::kSharp, Domain::Edge, AttrType::Bool);
    const Topology& topology = tool.topology();
    const std::span<const Vector3f> places = positionsOf(tool.mesh());
    for (const u32 e : liveEdges(topology, edges.edges)) {
        if (e >= sharp.size() || (sharp[e] != 0) == hard) {
            continue;
        }
        sharp[e] = hard ? 1 : 0;
        ++plan.changed;
        // Named as motions rather than touched edges: the finish's crease rule
        // would harden a soft edge again (§3.12). What is wanted here is its
        // re-shade, which motions ask for too.
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        for (const u32 v : {topology.from(h).value(), topology.to(h).value()}) {
            VertexMotion motion;
            motion.vertex = v;
            motion.base = v < places.size() ? places[v] : Vector3f{0, 0, 0};
            plan.motions.push_back(motion);
        }
    }
    plan.renumbers = false; // nothing moved but the flag
    plan.selection.edges = sortedUnique(edges.edges);
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
