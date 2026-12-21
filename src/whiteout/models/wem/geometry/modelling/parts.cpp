// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/parts.h>

#include <algorithm>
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
using modellingdetail::everyFace;
using modellingdetail::faceArea;
using modellingdetail::freshGroups;
using modellingdetail::Grown;
using modellingdetail::growRegion;
using modellingdetail::kNegligible;
using modellingdetail::maskOf;
using modellingdetail::positionsOf;
using modellingdetail::ToolScope;
using modellingdetail::touchFaces;
using modellingdetail::Twins;
using modellingdetail::unitOr;
using modellingdetail::useAt;

} // namespace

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
    // vertex do not make a pinch (DUP-2). A corner is its halfedge leaving the
    // vertex; corners across a chosen edge are one fan.
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    detail::RebuildMapping mapping = detail::identityMapping(mesh);
    const std::unordered_map<u32, u32> ordinalOf = cornerOrdinals(snapshot);
    std::vector<u8> isChosen(topology.faceCount(), 0);
    for (const u32 f : chosen) {
        isChosen[f] = 1;
    }
    std::unordered_map<u32, u32> fanOf; // corner -> its fan's first corner
    const auto fan = [&](u32 h) {
        while (fanOf.count(h) != 0 && fanOf[h] != h) {
            h = fanOf[h];
        }
        return h;
    };
    for (const u32 f : chosen) {
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            fanOf.emplace(h.value(), h.value());
        }
    }
    for (const u32 f : chosen) {
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            const HalfedgeId o = Topology::opposite(h);
            const FaceId g = topology.face(o);
            if (!g.valid() || isChosen[g.index()] == 0) {
                continue;
            }
            // o runs back along h: the other face's corner at from(h) is next(o).
            const u32 a = fan(h.value());
            const u32 b = fan(topology.next(o).value());
            if (a != b) {
                fanOf[std::max(a, b)] = std::min(a, b);
            }
        }
    }
    std::unordered_map<u32, u32> copyOf; // fan -> its copy
    std::vector<u32> made;
    for (const u32 f : chosen) {
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            const u32 at = fan(h.value());
            if (copyOf.find(at) == copyOf.end()) {
                copyOf[at] = static_cast<u32>(mapping.vertexSource.size());
                mapping.vertexSource.push_back(topology.from(h).value());
                made.push_back(copyOf[at]);
            }
        }
    }
    for (const u32 f : chosen) {
        u32 valence = 0;
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            mapping.faces.cornerVertex.push_back(copyOf[fan(h.value())]);
            const auto ordinal = ordinalOf.find(static_cast<u32>(h.index()));
            mapping.cornerSource.push_back(ordinal == ordinalOf.end() ? kInvalidId
                                                                      : ordinal->second);
            ++valence;
        }
        mapping.faces.faceValence.push_back(valence);
        mapping.faceSource.push_back(f);
        plan.selection.faces.push_back(static_cast<u32>(mapping.faces.faceValence.size() - 1));
        plan.changedFaces.push_back(plan.selection.faces.back());
    }
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    const detail::RebuildResult result = detail::rebuild(mesh, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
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
    std::vector<u32> regionOf(topology.faceCount(), kInvalidId);
    for (const u32 f : chosen) {
        regionOf[f] = 0;
    }
    const Twins twins(mesh, skinning::BuildPointTable(mesh));
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    detail::RebuildMapping mapping = detail::identityMapping(mesh);
    const std::vector<u32> base = cornerBases(mapping.faces);
    const std::vector<u8> nothingPinned;
    const Grown grown = growRegion(mesh, twins, chosen, regionOf, 0, mapping, nothingPinned, true);
    for (const u32 f : chosen) {
        u32 corner = base[f];
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            mapping.faces.cornerVertex[corner++] = useAt(grown, topology.from(h).value(), f);
        }
        plan.selection.faces.push_back(f);
        plan.changedFaces.push_back(f);
    }
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    // Both sides of the border it opens are shaded afresh (X10, FUZ-6).
    for (const u32 copy : grown.copies) {
        plan.reshade.push_back(copy);
        if (copy < mapping.vertexSource.size()) {
            plan.reshade.push_back(mapping.vertexSource[copy]);
        }
    }
    const detail::RebuildResult result = detail::rebuild(mesh, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    freshGroups(mesh, grown.copies);
    plan.changed = static_cast<u32>(chosen.size());
    touchFaces(mesh, plan);
    return tool.done();
}

ModelPlan PlanPoke(Mesh& handed, const PointTable& points, const ElementSet& faces) {
    (void)points;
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
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    const std::unordered_map<u32, u32> ordinalOf = cornerOrdinals(snapshot);
    const auto ordinal = [&](HalfedgeId h) {
        const auto found = ordinalOf.find(static_cast<u32>(h.index()));
        return found == ordinalOf.end() ? kInvalidId : found->second;
    };
    // Every face but the poked ones as it was, then each poked one's fan.
    detail::RebuildMapping mapping;
    std::vector<u32> newId(topology.vertexCount(), kInvalidId);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (!topology.isDeleted(VertexId(v))) {
            newId[v] = static_cast<u32>(mapping.vertexSource.size());
            mapping.vertexSource.push_back(v);
        }
    }
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        if (topology.isDeleted(FaceId(f)) || poked[f] != 0) {
            continue;
        }
        u32 valence = 0;
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            mapping.faces.cornerVertex.push_back(newId[topology.from(h).value()]);
            mapping.cornerSource.push_back(ordinal(h));
            ++valence;
        }
        mapping.faces.faceValence.push_back(valence);
        mapping.faceSource.push_back(f);
    }
    struct Centre {
        u32 vertex = kInvalidId; ///< New id.
        Vector3f at{0.0f, 0.0f, 0.0f};
        Vector3f normal{0.0f, 0.0f, 1.0f};
        SourcePolygon source;
        std::vector<u32> fan; ///< The triangles' slots.
    };
    std::vector<Centre> centres;
    for (const u32 f : chosen) {
        std::vector<HalfedgeId> loop;
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            loop.push_back(h);
        }
        const auto place = [&](HalfedgeId h) {
            const u32 v = topology.from(h).value();
            return v < places.size() ? places[v] : Vector3f{0.0f, 0.0f, 0.0f};
        };
        // The area-weighted centroid, from a fan about the corners' mean; the
        // mean itself where that would fall outside a concave face.
        Vector3f mean{0.0f, 0.0f, 0.0f};
        for (const HalfedgeId h : loop) {
            mean = mean + place(h);
        }
        mean = mean * (1.0f / static_cast<f32>(loop.size()));
        Centre centre;
        centre.normal = unitOr(faceArea(mesh, FaceId(f)), Vector3f{0.0f, 0.0f, 1.0f});
        Vector3f weighted{0.0f, 0.0f, 0.0f};
        f32 total = 0.0f;
        for (std::size_t i = 0; i < loop.size(); ++i) {
            const Vector3f a = place(loop[i]);
            const Vector3f b = place(loop[(i + 1) % loop.size()]);
            const f32 size = cross(a - mean, b - mean).dot(centre.normal);
            weighted = weighted + (mean + a + b) * (size / 3.0f);
            total += size;
        }
        centre.at = total > kNegligible ? weighted * (1.0f / total) : mean;
        for (std::size_t i = 0; i < loop.size(); ++i) {
            const Vector3f a = place(loop[i]);
            const Vector3f b = place(loop[(i + 1) % loop.size()]);
            if (cross(a - centre.at, b - centre.at).dot(centre.normal) <= 0.0f) {
                centre.at = mean;
                break;
            }
        }
        centre.source = CapturePolygon(mesh, FaceId(f));
        centre.vertex = static_cast<u32>(mapping.vertexSource.size());
        mapping.vertexSource.push_back(topology.from(loop.front()).value());
        for (std::size_t i = 0; i < loop.size(); ++i) {
            const HalfedgeId a = loop[i];
            const HalfedgeId b = loop[(i + 1) % loop.size()];
            centre.fan.push_back(static_cast<u32>(mapping.faces.faceValence.size()));
            mapping.faces.faceValence.push_back(3);
            mapping.faces.cornerVertex.push_back(centre.vertex);
            mapping.cornerSource.push_back(ordinal(loop.front())); // a stand-in: re-sampled below
            mapping.faces.cornerVertex.push_back(newId[topology.from(a).value()]);
            mapping.cornerSource.push_back(ordinal(a));
            mapping.faces.cornerVertex.push_back(newId[topology.from(b).value()]);
            mapping.cornerSource.push_back(ordinal(b));
            mapping.faceSource.push_back(f);
        }
        centres.push_back(std::move(centre));
    }
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    mapping.mayHaveZeroArea = true; // each centre sits on a corner until placed
    const detail::RebuildResult result = detail::rebuild(mesh, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    std::vector<u32> made;
    const Topology& built = std::as_const(mesh).topology();
    for (Centre& centre : centres) {
        made.push_back(centre.vertex);
        Resample resample;
        resample.targetVertex = centre.vertex;
        for (const u32 t : centre.fan) {
            for (const HalfedgeId h : built.fh(FaceId(t))) {
                if (built.from(h).value() == centre.vertex) {
                    resample.targetCorners.push_back(h);
                }
            }
            plan.selection.faces.push_back(t);
            plan.changedFaces.push_back(t);
        }
        resample.source = std::move(centre.source);
        plan.resamples.push_back(std::move(resample));
        plan.motions.push_back({centre.vertex, centre.at, centre.normal});
    }
    freshGroups(mesh, made);
    plan.changed = static_cast<u32>(chosen.size());
    touchFaces(mesh, plan);
    ApplyAmount(mesh, plan, 0.0f);
    AmountRange(mesh, plan);
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
