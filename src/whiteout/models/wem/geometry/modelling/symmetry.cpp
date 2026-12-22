// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/symmetry.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/cut_slice.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../modelling_common.h"
#include "../rebuild.h"
#include "face_rebuild.h"
#include "kit.h"
#include "regions.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using modellingdetail::deleteFaces;
using modellingdetail::everyFace;
using modellingdetail::FaceRebuild;
using modellingdetail::freshGroups;
using modellingdetail::kNegligible;
using modellingdetail::maskOf;
using modellingdetail::Plane;
using modellingdetail::positionsOf;
using modellingdetail::reflectFrames;
using modellingdetail::sliceFaces;
using modellingdetail::sortedUnique;
using modellingdetail::ToolScope;

/// @p bone's mirror through @p boneMirror; one with none keeps itself and is
/// counted in @p kept.
u32 mirrorBone(std::span<const u32> boneMirror, u32 bone, u32& kept) {
    if (bone < boneMirror.size() && boneMirror[bone] != kInvalidId) {
        return boneMirror[bone];
    }
    ++kept;
    return bone;
}

/// Every influence of @p vertex through `mirrorBone`.
void mirrorBones(SkinBinding& skin, u32 vertex, std::span<const u32> boneMirror, u32& kept) {
    const std::span<const Influence> was = skin.forVertex(vertex);
    if (was.empty()) {
        return;
    }
    std::vector<Influence> now(was.begin(), was.end());
    for (Influence& one : now) {
        one.bone = mirrorBone(boneMirror, one.bone, kept);
    }
    skin.assignVertex(vertex, now);
}

/// The shading frames on @p faces' corners and on @p vertices: each normal
/// through @p normal, each binormal and tangent through @p along, and each
/// tangent's `w` negated, as a mirrored island's is.
template <class Normal, class Along>
void turnFrames(Mesh& mesh, std::span<const u32> faces, std::span<const u32> vertices,
                Normal normal, Along along) {
    const Topology& topology = std::as_const(mesh).topology();
    std::vector<u32> corners;
    for (const u32 f : faces) {
        if (f < topology.faceCount() && !topology.isDeleted(FaceId(f))) {
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                corners.push_back(static_cast<u32>(h.index()));
            }
        }
    }
    for (const auto& [domain, at] : {std::pair{Domain::Halfedge, std::span<const u32>(corners)},
                                     std::pair{Domain::Vertex, vertices}}) {
        const std::span<Vector3f> normals = mesh.attributes.get<Vector3f>(names::kNormal, domain);
        const std::span<Vector3f> binormals =
            mesh.attributes.get<Vector3f>(names::kBinormal, domain);
        const std::span<Vector4f> tangents = mesh.attributes.get<Vector4f>(names::kTangent, domain);
        for (const u32 i : at) {
            if (i < normals.size()) {
                normals[i] = normal(normals[i]);
            }
            if (i < binormals.size()) {
                binormals[i] = along(binormals[i]);
            }
            if (i < tangents.size()) {
                const Vector3f t = along(Vector3f{tangents[i].x, tangents[i].y, tangents[i].z});
                tangents[i] = {t.x, t.y, t.z, -tangents[i].w};
            }
        }
    }
}

} // namespace

namespace modellingdetail {

/// The frames of @p faces' corners and of @p vertices reflected through
/// @p plane.
void reflectFrames(Mesh& mesh, std::span<const u32> faces, std::span<const u32> vertices,
                   const Plane& plane) {
    const auto reflect = [&](const Vector3f& d) { return plane.reflectDirection(d); };
    turnFrames(mesh, faces, vertices, reflect, reflect);
}

/// The frames of @p faces' corners and of @p vertices on faces reversed in
/// place: the normals turn round, and with `w` negated the bitangent
/// `w * cross(n, t)` is kept.
void reverseFrames(Mesh& mesh, std::span<const u32> faces, std::span<const u32> vertices) {
    turnFrames(
        mesh, faces, vertices, [](const Vector3f& n) { return Vector3f{-n.x, -n.y, -n.z}; },
        [](const Vector3f& d) { return d; });
}

} // namespace modellingdetail

namespace {

/// The faces Symmetrize drops: those on the far side, and a face lying in the
/// plane, since the halves meet across it and it would be inside (SYM-1).
std::vector<u32> farSide(const Mesh& mesh, const Plane& plane) {
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    const f32 flat = CoincidenceTolerance(mesh);
    std::vector<u32> gone;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        if (topology.isDeleted(FaceId(f))) {
            continue;
        }
        f32 sum = 0.0f;
        f32 farthest = 0.0f;
        u32 corners = 0;
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            const f32 d = plane.distance(places[topology.from(h).value()]);
            sum += d;
            farthest = std::max(farthest, std::abs(d));
            ++corners;
        }
        if (corners != 0 && (sum / static_cast<f32>(corners) < 0.0f || farthest <= flat)) {
            gone.push_back(f);
        }
    }
    return gone;
}

/// The seam welded (§3.15 step 3): a border vertex within @p weld of the
/// mesh's size from the plane, and not on it already, is put on it, so the
/// halves share it (3ds Max's Weld Seam).
void weldSeam(Mesh& mesh, const Plane& plane, f32 tolerance, f32 weld, ModelPlan& plan) {
    const Topology& topology = std::as_const(mesh).topology();
    const std::span<Vector3f> places =
        mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
    Extent box;
    ResetExtent(box);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (!topology.isDeleted(VertexId(v))) {
            GrowExtent(box, places[v]);
        }
    }
    const f32 reach = weld * (box.maximum - box.minimum).length();
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (topology.isDeleted(VertexId(v)) || !topology.isBoundary(VertexId(v))) {
            continue;
        }
        const f32 d = plane.distance(places[v]);
        if (std::abs(d) > tolerance && std::abs(d) <= reach) {
            places[v] = plane.snap(places[v]);
            plan.reshade.push_back(v);
        }
    }
}

/// The reflected copy: every vertex off the plane gets one, and every face a
/// reversed twin. A vertex on the plane is shared, which is the seam, where a
/// border edge of it runs in the plane; one that touches the plane alone
/// keeps a copy of its own, as two fans cannot meet at one vertex (SYM-11).
/// The copy's skin goes through @p boneMirror. False when it would fold.
bool reflectCopy(Mesh& mesh, const Plane& plane, f32 tolerance, std::span<const u32> boneMirror,
                 ModelPlan& plan) {
    const Topology& topology = std::as_const(mesh).topology();
    const std::span<const Vector3f> at = positionsOf(mesh);
    std::vector<u8> onPlane(topology.vertexCount(), 0);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        onPlane[v] =
            !topology.isDeleted(VertexId(v)) && std::abs(plane.distance(at[v])) <= tolerance ? 1
                                                                                             : 0;
    }
    const auto shared = [&](u32 v) {
        if (onPlane[v] == 0) {
            return false;
        }
        for (const HalfedgeId h : topology.voh(VertexId(v))) {
            if (topology.isBoundary(Topology::edge(h)) && onPlane[topology.to(h).value()] != 0) {
                return true;
            }
        }
        return false;
    };
    FaceRebuild build(mesh);
    std::vector<u32> mirrorOf(topology.vertexCount(), kInvalidId);
    std::vector<u32> made;
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (topology.isDeleted(VertexId(v))) {
            continue;
        }
        if (shared(v)) {
            mirrorOf[v] = v; // on the plane: the halves share it
            continue;
        }
        mirrorOf[v] = build.addVertex(v);
        made.push_back(mirrorOf[v]);
    }
    const u32 faces = topology.faceCount();
    std::vector<FaceRebuild::Corner> corners;
    for (u32 f = 0; f < faces; ++f) {
        if (topology.isDeleted(FaceId(f))) {
            continue;
        }
        corners.clear();
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            corners.push_back({mirrorOf[topology.from(h).value()], build.ordinal(h)});
        }
        // Reversed: a reflection turns the winding round, and the corners come
        // with their own vertices.
        std::reverse(corners.begin(), corners.end());
        plan.changedFaces.push_back(build.addFace(corners, f));
        ++plan.changed;
    }
    if (!build.commit(mesh)) {
        return false;
    }
    // The copy's own places, and the attributes a reflection turns round.
    {
        const std::span<Vector3f> places =
            mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
        for (const u32 v : made) {
            if (v < places.size()) {
                places[v] = plane.reflectPoint(places[v]);
            }
        }
    }
    freshGroups(mesh, made); // across the plane, so the halves are not one point
    // The seam's vertices serve both halves, so their own frames stay.
    reflectFrames(mesh, plan.changedFaces, made, plane);
    // The copy's skin through the bone map: a bone with no mirror keeps itself,
    // and those are what `kept` counts.
    if (!boneMirror.empty() && !mesh.skin.empty()) {
        for (const u32 v : made) {
            mirrorBones(mesh.skin, v, boneMirror, plan.kept);
        }
    }
    // The crease rule and the re-shade run on the seam alone, at the caller's
    // angle: the copy's other edges keep their sources' flags (SYM-8, X8).
    const Topology& built = std::as_const(mesh).topology();
    const auto sharedAt = [&](u32 v) { return v < mirrorOf.size() && mirrorOf[v] == v; };
    for (u32 e = 0; e < built.edgeCount(); ++e) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        if (!built.isDeleted(EdgeId(e)) && sharedAt(built.from(h).value()) &&
            sharedAt(built.to(h).value())) {
            plan.touchedEdges.push_back(e);
        }
    }
    return true;
}

} // namespace

ModelPlan PlanSymmetrize(Mesh& handed, const SymmetrizeParams& params,
                         std::span<const u32> boneMirror) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    // The plane, as one point and one direction: an axis plane through the
    // origin unless the caller named its own. Every test below is then one dot
    // product, and for an axis normal through the origin it is the component
    // the axis names -- which is what this read before it could be asked for a
    // plane that is not one of the three.
    const bool placed = params.normal.length() > kNegligible;
    const Vector3f cardinal = Plane::fromAxis(std::min(2u, params.axis)).normal;
    // The normal points AT the source side, so the sign carries `fromPositive`.
    const Plane plane{placed ? params.origin : Vector3f{0.0f, 0.0f, 0.0f},
                      (placed ? params.normal.normalized() : cardinal) *
                          (params.fromPositive ? 1.0f : -1.0f)};
    Mesh& mesh = tool.arm();
    // The steps finish with no crease rule: it runs once, on the seam, at the
    // caller's angle (SYM-8).
    constexpr f32 kNoCrease = 3.14159265358979f;
    // The far side goes first, and a vertex on the plane is snapped onto it so
    // the two halves meet exactly (§3.14's own rule).
    {
        SliceParams cut;
        cut.origin = plane.origin;
        cut.normal = plane.normal;
        cut.mode = SliceMode::Cut;
        ModelPlan sliced;
        const ModelRefusal why = sliceFaces(mesh, ElementSet{}, cut, sliced);
        if (why == ModelRefusal::NothingToSlice) {
            mesh = *tool.before(); // the snaps of a slice that cut nothing go
        } else if (why != ModelRefusal::None) {
            return tool.refuse(why);
        } else {
            FinishTool(mesh, sliced, kNoCrease);
        }
    }
    // And the far side goes, whether the plane had to cut anything or ran along
    // edges that were already there: Slice refuses the second case, and the
    // half still has to go.
    {
        mesh.ensureConnectivity();
        const std::vector<u32> gone = farSide(mesh, plane);
        if (!gone.empty()) {
            const Topology& topology = std::as_const(mesh).topology();
            if (everyFace(topology, gone)) {
                return tool.refuse(ModelRefusal::NoSourceSide); // a mesh needs a polygon
            }
            ModelPlan dropped;
            if (!deleteFaces(mesh, maskOf(gone, topology.faceCount()), dropped.reshade)) {
                return tool.refuse(ModelRefusal::WouldFold);
            }
            FinishTool(mesh, dropped, kNoCrease);
        }
    }
    const f32 tolerance = CoincidenceTolerance(mesh);
    weldSeam(mesh, plane, tolerance, params.weld, plan);
    {
        const Topology& topology = std::as_const(mesh).topology();
        bool any = false;
        for (u32 f = 0; f < topology.faceCount() && !any; ++f) {
            any = !topology.isDeleted(FaceId(f));
        }
        if (!any) {
            return tool.refuse(ModelRefusal::NoSourceSide);
        }
    }
    // A rigid section whose bone has a mirror is spelled out per vertex, so the
    // copy's skin goes through the bone map (SYM-5).
    if (!boneMirror.empty()) {
        for (u32 s = 0; s < mesh.sections.size(); ++s) {
            const std::optional<u32>& node = mesh.sections[s].rigidNode;
            if (node && *node < boneMirror.size() && boneMirror[*node] != kInvalidId &&
                boneMirror[*node] != *node) {
                BakeRigidNode(mesh, s);
            }
        }
    }
    if (!reflectCopy(mesh, plane, tolerance, boneMirror, plan)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    plan.changedFaces = sortedUnique(std::move(plan.changedFaces));
    plan.selection.normalise();
    mesh.recomputeBounds();
    return tool.done();
}

ModelPlan PlanMirror(Mesh& handed, const MirrorParams& params, std::span<const u32> boneMirror) {
    ToolScope tool(handed);
    if (!(params.normal.length() > kNegligible)) {
        return tool.refuse(ModelRefusal::ZeroAmount);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    const Plane plane{params.origin, params.normal.normalized()};
    // Every face reversed, its corners with it, and nothing renumbered: the
    // same vertices and faces, wound the other way.
    FaceRebuild build(mesh);
    for (u32 f = 0; f < build.faceCount(); ++f) {
        build.reverseFace(f);
        plan.changedFaces.push_back(f);
    }
    if (!build.commit(mesh)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    for (Vector3f& place : mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex)) {
        place = plane.reflectPoint(place);
    }
    std::vector<u32> everyVertex(std::as_const(mesh).topology().vertexCount());
    std::iota(everyVertex.begin(), everyVertex.end(), 0u);
    reflectFrames(mesh, plan.changedFaces, everyVertex, plane);
    if (!boneMirror.empty()) {
        for (u32 v = 0; v < mesh.skin.vertexCount(); ++v) {
            mirrorBones(mesh.skin, v, boneMirror, plan.kept);
        }
        for (auto& section : mesh.sections) {
            if (section.rigidNode) {
                section.rigidNode = mirrorBone(boneMirror, *section.rigidNode, plan.kept);
            }
        }
    }
    plan.changed = static_cast<u32>(plan.changedFaces.size());
    mesh.recomputeBounds();
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
