// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/delete_flip.h>

#include <algorithm>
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
using modellingdetail::deleteFaces;
using modellingdetail::drawnOf;
using modellingdetail::FaceRebuild;
using modellingdetail::Fans;
using modellingdetail::fansAt;
using modellingdetail::liveEdges;
using modellingdetail::maskOf;
using modellingdetail::pairKey;
using modellingdetail::positionsOf;
using modellingdetail::reverseFrames;
using modellingdetail::sortedUnique;
using modellingdetail::ToolScope;

} // namespace

namespace modellingdetail {

/// Delete's step (§3.7): @p mesh without the faces @p gone marks, through the
/// rebuild. The repair splits every vertex the deletion pinched, one per fan,
/// and the twins keep the original's `mergeGroup`. The corners left round the
/// hole and the repair's splits go to @p reshade. False when it would fold.
bool deleteFaces(Mesh& mesh, const std::vector<u8>& gone, std::vector<u32>& reshade) {
    const Topology& topology = std::as_const(mesh).topology();
    FaceRebuild build(mesh, FaceRebuild::Start::Empty);
    std::vector<u8> kept(topology.vertexCount(), 0);
    std::vector<u8> rim(topology.vertexCount(), 0); // the corners of the faces that go
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        const FaceId face(f);
        if (topology.isDeleted(face)) {
            continue;
        }
        for (const HalfedgeId h : topology.fh(face)) {
            (gone[f] != 0 ? rim : kept)[topology.from(h).value()] = 1;
        }
    }
    const std::vector<u32> newId = build.addVertices(kept);
    std::vector<FaceRebuild::Corner> corners;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        const FaceId face(f);
        if (topology.isDeleted(face) || gone[f] != 0) {
            continue;
        }
        corners.clear();
        for (const HalfedgeId h : topology.fh(face)) {
            corners.push_back({newId[topology.from(h).value()], build.ordinal(h)});
        }
        build.addFace(corners, f);
    }
    build.acceptRepair(); // the repair's splits of a pinched vertex are wanted (X10)
    if (!build.commit(mesh)) {
        return false;
    }
    // The faces left round the hole are shaded afresh (X10), the repair's
    // splits of a pinched vertex with them.
    for (u32 v = 0; v < rim.size(); ++v) {
        if (rim[v] != 0 && newId[v] != kInvalidId) {
            reshade.push_back(newId[v]);
        }
    }
    for (const VertexSplit& split : build.result().repair.log.splits) {
        reshade.push_back(split.created);
    }
    return true;
}

} // namespace modellingdetail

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
    if (!deleteFaces(tool.arm(), gone, plan.reshade)) {
        return tool.refuse(ModelRefusal::WouldFold);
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
    FaceRebuild build(mesh, FaceRebuild::Start::Empty);
    std::vector<u32> newId(topology.vertexCount(), kInvalidId);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (!topology.isDeleted(VertexId(v))) {
            newId[v] = build.addVertex(v);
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
        // The fans of faces that flip alike, never across a hole (FLP-1): the
        // first left as it was keeps the vertex and every other takes a copy,
        // so the region detaches along its border and no vertex is left with
        // two fans (FLP-4: two flipped faces touching at a corner).
        const Fans fans = fansAt(topology, v, [&](HalfedgeId h) {
            return flipped[topology.face(h).value()] ==
                   flipped[topology.face(Topology::opposite(h)).value()];
        });
        const std::size_t n = fans.faces.size();
        u32 keeper = kInvalidId;
        for (std::size_t k = 0; k < n && keeper == kInvalidId; ++k) {
            const std::size_t i = (fans.start + k) % n;
            if (flipped[fans.faces[i]] == 0) {
                keeper = fans.fanOf[i];
            }
        }
        // A vertex every one of whose faces flips stays one vertex, on the
        // mesh's own border or not: there is nothing to detach it from.
        if (keeper == kInvalidId) {
            continue;
        }
        std::vector<u32> copyOf(fans.count, kInvalidId);
        for (std::size_t k = 0; k < n; ++k) {
            const std::size_t i = (fans.start + k) % n;
            const u32 f = fans.faces[i];
            if (fans.fanOf[i] == keeper) {
                continue;
            }
            u32& copy = copyOf[fans.fanOf[i]];
            if (copy == kInvalidId) {
                copy = build.addVertex(v);
                parted.push_back(newId[v]);
                if (flipped[f] != 0) {
                    freshOf.push_back(copy);
                }
            }
            copyOfFan[pairKey(v, f)] = copy;
        }
    }
    std::vector<std::pair<u32, std::vector<u32>>> rows;
    std::vector<FaceRebuild::Corner> corners;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        const FaceId face(f);
        if (topology.isDeleted(face)) {
            continue;
        }
        const auto nameOf = [&](u32 v) {
            const auto at = copyOfFan.find(pairKey(v, f));
            return at != copyOfFan.end() ? at->second : newId[v];
        };
        corners.clear();
        for (const HalfedgeId h : topology.fh(face)) {
            corners.push_back({nameOf(topology.from(h).value()), build.ordinal(h)});
        }
        if (flipped[f] != 0) {
            std::reverse(corners.begin(), corners.end());
        }
        const u32 slot = build.addFace(corners, f);
        if (flipped[f] == 0) {
            continue;
        }
        // Its drawn triangles, renamed and reversed (§3.10): the stored row,
        // or the cut it is drawn with now, so the reversed face draws the same
        // triangles rather than re-cutting the other way (FLP-5).
        if (corners.size() > 3) {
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
    const u32 slotCount = build.faceCount();
    // A region the repair would shatter is refused with the mesh as it was
    // (FLP-3).
    Mesh& work = tool.arm();
    if (!build.commit(work)) {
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
    // The flipped faces' frames turn round, on their corners and on their
    // vertices, which after the copies no unflipped face uses. Face order
    // stood.
    {
        const Topology& now = std::as_const(work).topology();
        for (const u32 f : plan.changedFaces) {
            if (f < now.faceCount() && !now.isDeleted(FaceId(f))) {
                for (const HalfedgeId h : now.fh(FaceId(f))) {
                    plan.reshade.push_back(now.from(h).value());
                }
            }
        }
    }
    plan.reshade = sortedUnique(std::move(plan.reshade));
    reverseFrames(work, plan.changedFaces, plan.reshade);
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
