// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/symmetry.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/cut_slice.h>
#include <whiteout/models/wem/geometry/modelling/delete_flip.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../modelling_common.h"
#include "../rebuild.h"
#include "kit.h"
#include "regions.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using detail::RebuildMapping;
using modellingdetail::cornerBases;
using modellingdetail::cornerOrdinals;
using modellingdetail::freshGroups;
using modellingdetail::kNegligible;
using modellingdetail::positionsOf;
using modellingdetail::sortedUnique;
using modellingdetail::ToolScope;
using modellingdetail::turned;

} // namespace

ModelPlan PlanSymmetrize(Mesh& handed, const PointTable& points, const SymmetrizeParams& params,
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
    const u32 axis = std::min(2u, params.axis);
    Vector3f cardinal{0.0f, 0.0f, 0.0f};
    (&cardinal.x)[axis] = 1.0f;
    const bool placed = params.normal.length() > kNegligible;
    // The normal points AT the source side, so the sign carries `fromPositive`.
    const Vector3f normal =
        (placed ? params.normal.normalized() : cardinal) * (params.fromPositive ? 1.0f : -1.0f);
    const Vector3f seam = placed ? params.origin : Vector3f{0.0f, 0.0f, 0.0f};
    // A reflection about it, for a point and for a direction: the direction's
    // is the same with the offset left out.
    const auto reflectPoint = [&](const Vector3f& p) {
        return p - normal * (2.0f * (p - seam).dot(normal));
    };
    const auto reflectDirection = [&](const Vector3f& d) {
        return d - normal * (2.0f * d.dot(normal));
    };
    Mesh& mesh = tool.arm();
    // The far side goes first, and a vertex on the plane is snapped onto it so
    // the two halves meet exactly (§3.14's own rule).
    SliceParams cut;
    cut.origin = seam;
    cut.normal = normal;
    cut.mode = SliceMode::Cut;
    ModelPlan sliced = PlanSlice(mesh, points, ElementSet{}, cut);
    if (sliced.refused() && sliced.refusal != ModelRefusal::NothingToSlice) {
        plan.refusal = sliced.refusal;
        return tool.done();
    }
    // The steps finish with no crease rule: it runs once, on the seam, at the
    // caller's angle (SYM-8).
    constexpr f32 kNoCrease = 3.14159265358979f;
    if (!sliced.refused()) {
        FinishTool(mesh, sliced, kNoCrease);
    }
    // And the far side goes, whether the plane had to cut anything or ran along
    // edges that were already there: Slice refuses the second case, and the
    // half still has to go. So does a face lying in the plane: the halves meet
    // across it, so it would be inside (SYM-1).
    {
        mesh.ensureConnectivity();
        const Topology& before = std::as_const(mesh).topology();
        const std::span<const Vector3f> places = positionsOf(mesh);
        const f32 flat = CoincidenceTolerance(mesh);
        ElementSet gone;
        for (u32 f = 0; f < before.faceCount(); ++f) {
            if (before.isDeleted(FaceId(f))) {
                continue;
            }
            f32 sum = 0.0f;
            f32 farthest = 0.0f;
            u32 corners = 0;
            for (const HalfedgeId h : before.fh(FaceId(f))) {
                const f32 d = (places[before.from(h).value()] - seam).dot(normal);
                sum += d;
                farthest = std::max(farthest, std::abs(d));
                ++corners;
            }
            if (corners != 0 && (sum / static_cast<f32>(corners) < 0.0f || farthest <= flat)) {
                gone.faces.push_back(f);
            }
        }
        if (!gone.faces.empty()) {
            ModelPlan dropped = PlanDelete(mesh, gone);
            if (dropped.refused()) {
                plan.refusal = dropped.refusal == ModelRefusal::AllFaces
                                   ? ModelRefusal::NoSourceSide
                                   : dropped.refusal;
                return tool.done();
            }
            FinishTool(mesh, dropped, kNoCrease);
        }
    }
    const f32 tolerance = CoincidenceTolerance(mesh);
    const Topology& topology = std::as_const(mesh).topology();
    // The seam is welded (§3.15 step 3): a border vertex within `weld` of the
    // plane is put on it, so the halves share it (3ds Max's Weld Seam).
    {
        const std::span<Vector3f> places =
            mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
        Extent box;
        ResetExtent(box);
        for (u32 v = 0; v < topology.vertexCount(); ++v) {
            if (!topology.isDeleted(VertexId(v))) {
                GrowExtent(box, places[v]);
            }
        }
        const f32 weld = params.weld * (box.maximum - box.minimum).length();
        for (u32 v = 0; v < topology.vertexCount(); ++v) {
            if (topology.isDeleted(VertexId(v)) || !topology.isBoundary(VertexId(v))) {
                continue;
            }
            const f32 d = (places[v] - seam).dot(normal);
            if (std::abs(d) > tolerance && std::abs(d) <= weld) {
                places[v] = places[v] - normal * d;
                plan.reshade.push_back(v);
            }
        }
    }
    const std::span<const Vector3f> at = positionsOf(mesh);
    bool any = false;
    for (u32 f = 0; f < topology.faceCount() && !any; ++f) {
        any = !topology.isDeleted(FaceId(f));
    }
    if (!any) {
        return tool.refuse(ModelRefusal::NoSourceSide);
    }
    // A rigid section whose bone has a mirror is spelled out per vertex, so the
    // copy's skin goes through the bone map below (SYM-5).
    if (!boneMirror.empty()) {
        for (u32 s = 0; s < mesh.sections.size(); ++s) {
            const std::optional<u32>& node = mesh.sections[s].rigidNode;
            if (node && *node < boneMirror.size() && boneMirror[*node] != kInvalidId &&
                boneMirror[*node] != *node) {
                BakeRigidNode(mesh, s);
            }
        }
    }
    // The reflected copy: every vertex off the plane gets one, and every face a
    // reversed twin. A vertex on the plane is shared, which is the seam, where a
    // border edge of it runs in the plane; one that touches the plane alone keeps
    // a copy of its own, as two fans cannot meet at one vertex (SYM-11).
    std::vector<u8> onPlane(topology.vertexCount(), 0);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        onPlane[v] =
            !topology.isDeleted(VertexId(v)) && std::abs((at[v] - seam).dot(normal)) <= tolerance
                ? 1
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
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    const std::unordered_map<u32, u32> ordinalOf = cornerOrdinals(snapshot);
    detail::RebuildMapping mapping = detail::identityMapping(mesh);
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
        mirrorOf[v] = static_cast<u32>(mapping.vertexSource.size());
        mapping.vertexSource.push_back(v);
        made.push_back(mirrorOf[v]);
    }
    const u32 faces = topology.faceCount();
    for (u32 f = 0; f < faces; ++f) {
        if (topology.isDeleted(FaceId(f))) {
            continue;
        }
        std::vector<u32> loop;
        std::vector<HalfedgeId> corners;
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            loop.push_back(mirrorOf[topology.from(h).value()]);
            corners.push_back(h);
        }
        // Reversed: a reflection turns the winding round, and the corners come
        // with their own vertices.
        std::reverse(loop.begin(), loop.end());
        std::reverse(corners.begin(), corners.end());
        mapping.faces.faceValence.push_back(static_cast<u32>(loop.size()));
        for (std::size_t i = 0; i < loop.size(); ++i) {
            mapping.faces.cornerVertex.push_back(loop[i]);
            const auto ordinal = ordinalOf.find(static_cast<u32>(corners[i].index()));
            mapping.cornerSource.push_back(ordinal == ordinalOf.end() ? kInvalidId
                                                                      : ordinal->second);
        }
        mapping.faceSource.push_back(f);
        plan.changedFaces.push_back(static_cast<u32>(mapping.faces.faceValence.size() - 1));
        ++plan.changed;
    }
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    const detail::RebuildResult result = detail::rebuild(mesh, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    // The copy's own places, and the attributes a reflection turns round.
    {
        const std::span<Vector3f> places =
            mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
        for (const u32 v : made) {
            if (v < places.size()) {
                places[v] = reflectPoint(places[v]);
            }
        }
    }
    freshGroups(mesh, made); // across the plane, so the halves are not one point
    {
        const Topology& built = std::as_const(mesh).topology();
        const std::span<Vector3f> normals =
            mesh.attributes.get<Vector3f>(names::kNormal, Domain::Halfedge);
        const std::span<Vector4f> tangents =
            mesh.attributes.get<Vector4f>(names::kTangent, Domain::Halfedge);
        for (const u32 f : plan.changedFaces) {
            if (f >= built.faceCount() || built.isDeleted(FaceId(f))) {
                continue;
            }
            for (const HalfedgeId h : built.fh(FaceId(f))) {
                const u32 c = static_cast<u32>(h.index());
                if (c < normals.size()) {
                    normals[c] = reflectDirection(normals[c]);
                }
                if (c < tangents.size()) {
                    const Vector3f turned =
                        reflectDirection(Vector3f{tangents[c].x, tangents[c].y, tangents[c].z});
                    tangents[c] = {turned.x, turned.y, turned.z,
                                   -tangents[c].w}; // a mirrored island
                }
            }
        }
    }
    // The copy's skin through the bone map: a bone with no mirror keeps itself,
    // and those are what `kept` counts.
    if (!boneMirror.empty() && !mesh.skin.empty()) {
        for (const u32 v : made) {
            const std::span<const Influence> was = mesh.skin.forVertex(v);
            if (was.empty()) {
                continue;
            }
            std::vector<Influence> now(was.begin(), was.end());
            for (Influence& one : now) {
                if (one.bone < boneMirror.size() && boneMirror[one.bone] != kInvalidId) {
                    one.bone = boneMirror[one.bone];
                } else {
                    ++plan.kept;
                }
            }
            mesh.skin.assignVertex(v, now);
        }
    }
    // The crease rule and the re-shade run on the seam alone, at the caller's
    // angle: the copy's other edges keep their sources' flags (SYM-8, X8).
    {
        const Topology& built = std::as_const(mesh).topology();
        const auto sharedAt = [&](u32 v) { return v < mirrorOf.size() && mirrorOf[v] == v; };
        for (u32 e = 0; e < built.edgeCount(); ++e) {
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            if (!built.isDeleted(EdgeId(e)) && sharedAt(built.from(h).value()) &&
                sharedAt(built.to(h).value())) {
                plan.touchedEdges.push_back(e);
            }
        }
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
    const Vector3f normal = params.normal.normalized();
    const auto reflectDirection = [&](const Vector3f& d) {
        return d - normal * (2.0f * d.dot(normal));
    };
    // Every face reversed, its corners with it, and nothing renumbered: the
    // same vertices and faces, wound the other way.
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    detail::RebuildMapping mapping = detail::identityMapping(mesh);
    const std::vector<u32> bases = cornerBases(mapping.faces);
    for (std::size_t f = 0; f < mapping.faces.faceCount(); ++f) {
        std::reverse(mapping.faces.cornerVertex.begin() + bases[f],
                     mapping.faces.cornerVertex.begin() + bases[f + 1]);
        std::reverse(mapping.cornerSource.begin() + bases[f],
                     mapping.cornerSource.begin() + bases[f + 1]);
        plan.changedFaces.push_back(static_cast<u32>(f));
    }
    const detail::RebuildResult result = detail::rebuild(mesh, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    for (Vector3f& place : mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex))
        place = place - normal * (2.0f * (place - params.origin).dot(normal));
    for (const Domain domain : {Domain::Halfedge, Domain::Vertex}) {
        for (Vector3f& n : mesh.attributes.get<Vector3f>(names::kNormal, domain))
            n = reflectDirection(n);
        for (Vector3f& b : mesh.attributes.get<Vector3f>(names::kBinormal, domain))
            b = reflectDirection(b);
        for (Vector4f& t : mesh.attributes.get<Vector4f>(names::kTangent, domain)) {
            const Vector3f turned = reflectDirection(Vector3f{t.x, t.y, t.z});
            t = {turned.x, turned.y, turned.z, -t.w}; // a mirrored island
        }
    }
    if (!boneMirror.empty()) {
        const auto mirrored = [&](u32 bone) {
            if (bone < boneMirror.size() && boneMirror[bone] != kInvalidId)
                return boneMirror[bone];
            ++plan.kept;
            return bone;
        };
        for (u32 v = 0; v < mesh.skin.vertexCount(); ++v) {
            const std::span<const Influence> was = mesh.skin.forVertex(v);
            if (was.empty())
                continue;
            std::vector<Influence> now(was.begin(), was.end());
            for (Influence& one : now)
                one.bone = mirrored(one.bone);
            mesh.skin.assignVertex(v, now);
        }
        for (auto& section : mesh.sections)
            if (section.rigidNode)
                section.rigidNode = mirrored(*section.rigidNode);
    }
    plan.changed = static_cast<u32>(plan.changedFaces.size());
    mesh.recomputeBounds();
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
