// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/parts.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/interpolate.h>
#include <whiteout/models/wem/geometry/modelling/delete_flip.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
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

using modellingdetail::everyFace;
using modellingdetail::faceArea;
using modellingdetail::FaceRebuild;
using modellingdetail::Fans;
using modellingdetail::fansAt;
using modellingdetail::freshGroups;
using modellingdetail::Grown;
using modellingdetail::kMaxSegments;
using modellingdetail::kNegligible;
using modellingdetail::kRadiansPerDegree;
using modellingdetail::maskOf;
using modellingdetail::pairKey;
using modellingdetail::positionsOf;
using modellingdetail::RegionBuild;
using modellingdetail::ToolScope;
using modellingdetail::touchFaces;
using modellingdetail::turned;
using modellingdetail::unitOr;
using modellingdetail::useAt;

/// A poked face's corners where they stand, from `halfedge(face)` round.
std::vector<Vector3f> cornersOf(const Topology& topology, std::span<const Vector3f> places,
                                FaceId face) {
    std::vector<Vector3f> loop;
    for (const HalfedgeId h : topology.fh(face)) {
        const u32 v = topology.from(h).value();
        loop.push_back(v < places.size() ? places[v] : Vector3f{0.0f, 0.0f, 0.0f});
    }
    return loop;
}

/// Whether every triangle of a fan about @p tip over @p loop faces @p normal's
/// way: the tip sees every edge, so the fan does not fold.
bool fanFaces(std::span<const Vector3f> loop, const Vector3f& normal, const Vector3f& tip) {
    for (std::size_t i = 0; i < loop.size(); ++i) {
        if (cross(loop[i] - tip, loop[(i + 1) % loop.size()] - tip).dot(normal) <= 0.0f) {
            return false;
        }
    }
    return true;
}

/// `PokeCentre` over a face's corners and unit normal.
Vector3f centreOf(std::span<const Vector3f> loop, const Vector3f& normal) {
    // The area-weighted centroid, from a fan about the corners' mean; the
    // mean itself where that would fall outside a concave face.
    Vector3f mean{0.0f, 0.0f, 0.0f};
    for (const Vector3f& p : loop) {
        mean = mean + p;
    }
    mean = mean * (1.0f / static_cast<f32>(std::max<std::size_t>(loop.size(), 1)));
    Vector3f weighted{0.0f, 0.0f, 0.0f};
    f32 total = 0.0f;
    for (std::size_t i = 0; i < loop.size(); ++i) {
        const Vector3f& a = loop[i];
        const Vector3f& b = loop[(i + 1) % loop.size()];
        const f32 size = cross(a - mean, b - mean).dot(normal);
        weighted = weighted + (mean + a + b) * (size / 3.0f);
        total += size;
    }
    const Vector3f centroid = total > kNegligible ? weighted * (1.0f / total) : mean;
    return fanFaces(loop, normal, centroid) ? centroid : mean;
}

/// `PokePoint` over a face's corners and unit normal.
Vector3f pointOf(std::span<const Vector3f> loop, const Vector3f& normal, const Vector3f& offset) {
    const Vector3f centre = centreOf(loop, normal);
    const Vector3f along = offset - normal * offset.dot(normal);
    // A face so concave its centre folds the fan takes no offset at all.
    if (!fanFaces(loop, normal, centre)) {
        return centre;
    }
    if (fanFaces(loop, normal, centre + along)) {
        return centre + along;
    }
    // What a tip sees is convex, so the way out of it is one crossing: found
    // by halving, and stopped a tenth short of it.
    f32 in = 0.0f;
    f32 out = 1.0f;
    for (int i = 0; i < 24; ++i) {
        const f32 mid = (in + out) * 0.5f;
        (fanFaces(loop, normal, centre + along * mid) ? in : out) = mid;
    }
    return centre + along * (in * 0.9f);
}

} // namespace

Vector3f PokeCentre(const Mesh& mesh, FaceId face) {
    const Topology& topology = mesh.topology();
    if (!face.valid() || face.value() >= topology.faceCount() || topology.isDeleted(face)) {
        return {0.0f, 0.0f, 0.0f};
    }
    return centreOf(cornersOf(topology, positionsOf(mesh), face),
                    unitOr(faceArea(mesh, face), Vector3f{0.0f, 0.0f, 1.0f}));
}

Vector3f PokePoint(const Mesh& mesh, FaceId face, const Vector3f& offset) {
    const Topology& topology = mesh.topology();
    if (!face.valid() || face.value() >= topology.faceCount() || topology.isDeleted(face)) {
        return {0.0f, 0.0f, 0.0f};
    }
    return pointOf(cornersOf(topology, positionsOf(mesh), face),
                   unitOr(faceArea(mesh, face), Vector3f{0.0f, 0.0f, 1.0f}), offset);
}

ModelPlan PlanDuplicate(Mesh& handed, const ElementSet& faces) {
    ToolScope tool(handed);
    const std::vector<u32> chosen = tool.faces(faces.faces);
    if (tool.refused()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    const Topology& topology = tool.topology();
    // The copies are a shell of their own: every vertex they use is copied,
    // once per fan of chosen faces round it, so faces that met only at a
    // vertex do not make a pinch (DUP-2). Faces across a chosen edge are one
    // fan.
    FaceRebuild build(mesh);
    const std::vector<u8> isChosen = maskOf(chosen, topology.faceCount());
    const auto bothChosen = [&](HalfedgeId h) {
        return isChosen[topology.face(h).value()] != 0 &&
               isChosen[topology.face(Topology::opposite(h)).value()] != 0;
    };
    std::unordered_map<u32, Fans> fansOf;
    std::unordered_map<u64, u32> copyOf; // pairKey(vertex, fan) -> its copy
    std::vector<u32> made;
    const auto copyAt = [&](u32 v, u32 f) {
        auto fans = fansOf.find(v);
        if (fans == fansOf.end()) {
            fans = fansOf.emplace(v, fansAt(topology, v, bothChosen)).first;
        }
        const auto [copy, fresh] = copyOf.try_emplace(pairKey(v, fans->second.of(f)), kInvalidId);
        if (fresh) {
            copy->second = build.addVertex(v);
            made.push_back(copy->second);
        }
        return copy->second;
    };
    std::vector<FaceRebuild::Corner> corners;
    for (const u32 f : chosen) {
        corners.clear();
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            corners.push_back({copyAt(topology.from(h).value(), f), build.ordinal(h)});
        }
        const u32 slot = build.addFace(corners, f);
        plan.selection.faces.push_back(slot);
        plan.changedFaces.push_back(slot);
    }
    if (!build.commit(mesh)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    freshGroups(mesh, made);
    plan.changed = static_cast<u32>(chosen.size());
    touchFaces(mesh, plan);
    return tool.done();
}

ModelPlan PlanDetach(Mesh& handed, const ElementSet& faces, Mesh& made, bool keep) {
    ToolScope tool(handed);
    const std::vector<u32> chosen = tool.faces(faces.faces);
    if (tool.refused()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& mesh = tool.mesh();
    const Topology& topology = tool.topology();
    if (everyFace(topology, chosen)) {
        if (!keep) {
            return tool.refuse(ModelRefusal::AllFaces); // a whole mesh moves at the Mesh level
        }
        made = mesh; // a clone of every face is the whole mesh again (DET-1)
        plan.changed = static_cast<u32>(chosen.size());
        return tool.done();
    }
    // The new mesh is this one with everything else gone: Delete's own rebuild
    // carries the faces' vertices, their skin and every layer with them, and
    // copies a vertex the faces left behind still use (§3.7). It is handed
    // over only once nothing can refuse, so a refusal leaves `made` alone.
    ElementSet others;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        if (!topology.isDeleted(FaceId(f)) &&
            !std::binary_search(chosen.begin(), chosen.end(), f)) {
            others.faces.push_back(f);
        }
    }
    Mesh piece = mesh;
    ModelPlan lifted = PlanDelete(piece, others);
    if (lifted.refused()) {
        plan.refusal = lifted.refusal;
        return tool.done();
    }
    FinishTool(piece, lifted);
    if (keep) {
        made = std::move(piece);
        plan.changed = static_cast<u32>(chosen.size());
        return tool.done(); // a clone: the source keeps them
    }
    ElementSet gone;
    gone.faces = chosen;
    ModelPlan dropped = PlanDelete(tool.arm(), gone);
    if (dropped.refused()) {
        plan.refusal = dropped.refusal;
        return tool.done();
    }
    made = std::move(piece);
    plan.changed = static_cast<u32>(chosen.size());
    plan.changedFaces = std::move(dropped.changedFaces);
    plan.touchedEdges = std::move(dropped.touchedEdges);
    plan.reshade = std::move(dropped.reshade);
    return tool.done();
}

ModelPlan PlanDetachToElement(Mesh& handed, const ElementSet& faces) {
    ToolScope tool(handed);
    const std::vector<u32> chosen = tool.faces(faces.faces);
    if (tool.refused()) {
        return tool.done();
    }
    const Topology& topology = tool.topology();
    if (everyFace(topology, chosen)) {
        return tool.refuse(ModelRefusal::AllFaces); // the whole mesh is already its own shell
    }
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    // Flip's first step without the reversal: a copy per fan of chosen faces at
    // every border vertex of the region, and the region takes the copies.
    const PointTable table = skinning::BuildPointTable(mesh);
    RegionBuild region(mesh, table, chosen);
    FaceRebuild& build = region.build;
    const Grown grown = region.grow(0, {}, true);
    for (const u32 f : chosen) {
        u32 corner = build.firstCorner(f);
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            build.setCorner(corner++, useAt(grown, topology.from(h).value(), f));
        }
        plan.selection.faces.push_back(f);
        plan.changedFaces.push_back(f);
    }
    // Both sides of the border it opens are shaded afresh (X10, FUZ-6).
    for (const u32 copy : grown.copies) {
        plan.reshade.push_back(copy);
        if (copy < build.vertexCount()) {
            plan.reshade.push_back(build.vertexSource(copy));
        }
    }
    if (!build.commit(mesh)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    freshGroups(mesh, grown.copies);
    plan.changed = static_cast<u32>(chosen.size());
    touchFaces(mesh, plan);
    return tool.done();
}

ModelPlan PlanPoke(Mesh& handed, const ElementSet& faces, const PokeParams& params) {
    const u32 segments = std::clamp(params.segments, 1u, kMaxSegments);
    const f32 taper = std::max(params.taper, -0.95f);
    const f32 twist = params.twist * kRadiansPerDegree;
    const f32 bend = params.bend * kRadiansPerDegree;
    ToolScope tool(handed);
    const std::vector<u32> chosen = tool.faces(faces.faces);
    if (tool.refused()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    const Topology& topology = tool.topology();
    const std::vector<u8> poked = maskOf(chosen, topology.faceCount());
    const std::span<const Vector3f> places = positionsOf(mesh);
    // Every face but the poked ones as it was, then each poked one's fan.
    FaceRebuild build(mesh, FaceRebuild::Start::Empty);
    std::vector<u32> newId(topology.vertexCount(), kInvalidId);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (!topology.isDeleted(VertexId(v))) {
            newId[v] = build.addVertex(v);
        }
    }
    std::vector<FaceRebuild::Corner> corners;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        if (topology.isDeleted(FaceId(f)) || poked[f] != 0) {
            continue;
        }
        corners.clear();
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            corners.push_back({newId[topology.from(h).value()], build.ordinal(h)});
        }
        build.addFace(corners, f);
    }
    // One per poked face: its rings' and its tip's ways per unit of height,
    // ring by ring and the tip last, and the faces they make.
    struct Spike {
        std::vector<VertexMotion> made;
        SourcePolygon source;
        std::vector<u32> faces;
    };
    std::vector<Spike> spikes;
    std::vector<HalfedgeId> loop;
    std::vector<FaceRebuild::Corner> wall;
    for (const u32 f : chosen) {
        loop.clear();
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            loop.push_back(h);
        }
        const std::vector<Vector3f> at = cornersOf(topology, places, FaceId(f));
        const Vector3f normal = unitOr(faceArea(mesh, FaceId(f)), Vector3f{0.0f, 0.0f, 1.0f});
        const Vector3f tip = pointOf(at, normal, params.offset);
        // Extrude's frame (extrude.cpp), about the tip: ring k of n turned by
        // k/n of the twist, sized by the profile and carried k/n along the arc.
        const Vector3f across = params.bendToward - normal * params.bendToward.dot(normal);
        const Vector3f toward =
            bend != 0.0f ? unitOr(across, Vector3f{0.0f, 0.0f, 0.0f}) : Vector3f{0.0f, 0.0f, 0.0f};
        const bool bends = toward.length() > 0.5f;
        const Vector3f axis = cross(normal, toward);
        const auto motionOf = [&](u32 vertex, const Vector3f& from, f32 t) {
            Vector3f offset = from - tip;
            if (twist != 0.0f) {
                offset = turned(offset, normal, twist * t);
            }
            offset = offset * ((1.0f - t) * (1.0f + taper * t));
            Vector3f path = normal * t;
            if (bends) {
                const f32 angle = bend * t;
                offset = turned(offset, axis, angle);
                path =
                    (normal * std::sin(angle) + toward * (1.0f - std::cos(angle))) * (1.0f / bend);
            }
            return VertexMotion{vertex, tip + offset, path};
        };
        Spike spike;
        spike.source = CapturePolygon(mesh, FaceId(f));
        // Ring 0 is the face's own corners. Each ring after it copies them and
        // the tip copies the first, their corners standing in until re-sampled.
        std::vector<u32> outer(loop.size());
        for (std::size_t i = 0; i < loop.size(); ++i) {
            outer[i] = newId[topology.from(loop[i]).value()];
        }
        for (u32 k = 1; k <= segments; ++k) {
            const f32 t = static_cast<f32>(k) / static_cast<f32>(segments);
            const bool last = k == segments;
            std::vector<u32> inner(last ? 1 : loop.size());
            for (std::size_t i = 0; i < inner.size(); ++i) {
                inner[i] = build.addVertex(topology.from(loop[i]).value());
                spike.made.push_back(motionOf(inner[i], last ? tip : at[i], t));
            }
            for (std::size_t i = 0; i < loop.size(); ++i) {
                const std::size_t j = (i + 1) % loop.size();
                if (last) {
                    const FaceRebuild::Corner fan[3] = {{inner[0], build.ordinal(loop.front())},
                                                        {outer[i], build.ordinal(loop[i])},
                                                        {outer[j], build.ordinal(loop[j])}};
                    spike.faces.push_back(build.addFace(fan, f));
                } else {
                    wall = {{outer[i], build.ordinal(loop[i])},
                            {outer[j], build.ordinal(loop[j])},
                            {inner[j], build.ordinal(loop[j])},
                            {inner[i], build.ordinal(loop[i])}};
                    spike.faces.push_back(build.addFace(wall, f));
                }
            }
            outer = std::move(inner);
        }
        spikes.push_back(std::move(spike));
    }
    build.allowZeroArea(); // each ring and tip sits on a corner until placed
    if (!build.commit(mesh)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    std::vector<u32> made;
    const Topology& built = std::as_const(mesh).topology();
    for (Spike& spike : spikes) {
        std::unordered_map<u32, std::size_t> resampleOf;
        for (const VertexMotion& motion : spike.made) {
            made.push_back(motion.vertex);
            resampleOf.emplace(motion.vertex, plan.resamples.size());
            Resample resample;
            resample.targetVertex = motion.vertex;
            resample.source = spike.source;
            plan.resamples.push_back(std::move(resample));
            plan.motions.push_back(motion);
        }
        for (const u32 t : spike.faces) {
            for (const HalfedgeId h : built.fh(FaceId(t))) {
                const auto found = resampleOf.find(built.from(h).value());
                if (found != resampleOf.end()) {
                    plan.resamples[found->second].targetCorners.push_back(h);
                }
            }
            plan.selection.faces.push_back(t);
            plan.changedFaces.push_back(t);
        }
    }
    freshGroups(mesh, made);
    plan.changed = static_cast<u32>(chosen.size());
    touchFaces(mesh, plan);
    ApplyAmount(mesh, plan, 0.0f);
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
