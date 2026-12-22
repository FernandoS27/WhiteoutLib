// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/plan.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <iterator>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/interpolate.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../modelling_common.h"
#include "kit.h"
#include "wall_uv.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using modellingdetail::angleBetween;
using modellingdetail::applyResamples;
using modellingdetail::dotOf;
using modellingdetail::facesAround;
using modellingdetail::kNegligible;
using modellingdetail::kNegligible64;
using modellingdetail::kRadiansPerDegree;
using modellingdetail::kShortOfCollapse;
using modellingdetail::layWalls;
using modellingdetail::lengthOf;
using modellingdetail::loopOf;
using modellingdetail::newell;
using modellingdetail::newellUnit;
using modellingdetail::placesOf;
using modellingdetail::positionsOf;
using modellingdetail::resamplesAt;
using modellingdetail::sortedUnique;
using modellingdetail::toDouble;
using modellingdetail::turned;

} // namespace

const char* ToString(ModelRefusal refusal) {
    switch (refusal) {
    case ModelRefusal::None:
        return "None";
    case ModelRefusal::EmptySelection:
        return "EmptySelection";
    case ModelRefusal::DifferentMeshes:
        return "DifferentMeshes";
    case ModelRefusal::WouldPinch:
        return "WouldPinch";
    case ModelRefusal::CrackNeedsWeld:
        return "CrackNeedsWeld";
    case ModelRefusal::NotAdjacent:
        return "NotAdjacent";
    case ModelRefusal::BorderEdgeRemove:
        return "BorderEdgeRemove";
    case ModelRefusal::BorderEdgeChamfer:
        return "BorderEdgeChamfer";
    case ModelRefusal::WouldRepeatVertex:
        return "WouldRepeatVertex";
    case ModelRefusal::WouldDuplicateFace:
        return "WouldDuplicateFace";
    case ModelRefusal::WouldFold:
        return "WouldFold";
    case ModelRefusal::CollapseIllegal:
        return "CollapseIllegal";
    case ModelRefusal::TargetCollapseIllegal:
        return "TargetCollapseIllegal";
    case ModelRefusal::AllFaces:
        return "AllFaces";
    case ModelRefusal::ZeroAmount:
        return "ZeroAmount";
    case ModelRefusal::ConcaveTurn:
        return "ConcaveTurn";
    case ModelRefusal::DiagonalOutside:
        return "DiagonalOutside";
    case ModelRefusal::AdjacentCorners:
        return "AdjacentCorners";
    case ModelRefusal::NotOneFace:
        return "NotOneFace";
    case ModelRefusal::DiagonalExists:
        return "DiagonalExists";
    case ModelRefusal::CapTooShort:
        return "CapTooShort";
    case ModelRefusal::CrossesSection:
        return "CrossesSection";
    case ModelRefusal::DissolveVertexIllegal:
        return "DissolveVertexIllegal";
    case ModelRefusal::NothingToSlice:
        return "NothingToSlice";
    case ModelRefusal::NoSourceSide:
        return "NoSourceSide";
    case ModelRefusal::WindingDisagrees:
        return "WindingDisagrees";
    case ModelRefusal::LoopCountsDiffer:
        return "LoopCountsDiffer";
    case ModelRefusal::SameLoop:
        return "SameLoop";
    case ModelRefusal::HingeNotOnBoundary:
        return "HingeNotOnBoundary";
    case ModelRefusal::NotBuiltYet:
        return "NotBuiltYet";
    case ModelRefusal::NoPlane:
        return "NoPlane";
    case ModelRefusal::PinnedBorders:
        return "PinnedBorders";
    case ModelRefusal::NoConnectivity:
        return "NoConnectivity";
    case ModelRefusal::InteriorEdges:
        return "InteriorEdges";
    case ModelRefusal::NeedsTwoRuns:
        return "NeedsTwoRuns";
    case ModelRefusal::RunsCross:
        return "RunsCross";
    }
    return "Unknown";
}

namespace modellingdetail {

/// @p loop's Newell vector: twice its area, along the normal it winds about;
/// zero for a line. The one area and normal every tool reads (Q5).
Vector3d newell(std::span<const Vector3f> loop) {
    Vector3d n{0.0, 0.0, 0.0};
    for (std::size_t i = 0; i < loop.size(); ++i) {
        const Vector3f& a = loop[i];
        const Vector3f& b = loop[(i + 1) % loop.size()];
        n.x += (static_cast<f64>(a.y) - b.y) * (static_cast<f64>(a.z) + b.z);
        n.y += (static_cast<f64>(a.z) - b.z) * (static_cast<f64>(a.x) + b.x);
        n.z += (static_cast<f64>(a.x) - b.x) * (static_cast<f64>(a.y) + b.y);
    }
    return n;
}

/// The Newell normal of @p loop, unit length, or zero for a line.
Vector3d newellUnit(std::span<const Vector3f> loop) {
    const Vector3d n = newell(loop);
    const f64 length = lengthOf(n);
    return length > 0.0 ? dividedBy(n, length) : n;
}

/// Face @p face's loop from its first halfedge, as vertex ids.
std::vector<u32> loopOf(const Topology& topology, FaceId face) {
    std::vector<u32> out;
    for (const HalfedgeId h : topology.fh(face)) {
        out.push_back(topology.from(h).value());
    }
    return out;
}

std::vector<Vector3f> placesOf(std::span<const Vector3f> positions, std::span<const u32> loop) {
    std::vector<Vector3f> out;
    out.reserve(loop.size());
    for (const u32 v : loop) {
        out.push_back(v < positions.size() ? positions[v] : Vector3f{0.0f, 0.0f, 0.0f});
    }
    return out;
}

/// Face @p face as it is drawn, vertex ids, three per triangle.
std::vector<u32> drawnOf(const Mesh& mesh, FaceId face) {
    const std::vector<u32> loop = loopOf(mesh.topology(), face);
    const std::span<const u32> row = mesh.triangulation.row(face.value());
    std::vector<u32> cut;
    TriangulateFace(loop, positionsOf(mesh), row, cut);
    for (u32& corner : cut) {
        corner = loop[corner];
    }
    return cut;
}

/// Whether every Halfedge layer holds the same bytes at corners @p a and @p b.
bool sameCorner(const Mesh& mesh, HalfedgeId a, HalfedgeId b) {
    for (const AttrLayer& layer : mesh.attributes.layers()) {
        if (layer.domain != Domain::Halfedge) {
            continue;
        }
        // A pin says "hold this corner where it is", which is a thing about one
        // corner and never a reason to keep two apart: two corners that agree in
        // everything else are one corner, pinned or not
        // (EDIT_MODE_UV_DESIGN.md §3). A custom-normal mark is the same.
        if (names::IsCornerMark(layer.name)) {
            continue;
        }
        const std::size_t stride = AttrTypeSize(layer.type);
        const std::size_t at = stride * a.index();
        const std::size_t bt = stride * b.index();
        if (at + stride > layer.data.size() || bt + stride > layer.data.size()) {
            continue;
        }
        if (std::memcmp(layer.data.data() + at, layer.data.data() + bt, stride) != 0) {
            return false;
        }
    }
    return true;
}

/// `ResamplesAt` over captures a tool shares between all its points: each is
/// of the mesh as Plan left it, so one per face serves every corner of it. A
/// whole-mesh press took most of its time capturing each face four times.
std::vector<Resample> resamplesAt(const Mesh& mesh, VertexId vertex, const Vector3f& to,
                                  std::unordered_map<u32, SourcePolygon>& captured) {
    std::vector<Resample> out;
    if (!mesh.hasConnectivity()) {
        return out;
    }
    const Topology& topology = mesh.topology();
    if (vertex.index() >= topology.vertexCount() || topology.isDeleted(vertex) ||
        !topology.outgoing(vertex).valid()) {
        return out;
    }
    std::vector<HalfedgeId> fan;
    for (const HalfedgeId h : topology.voh(vertex)) {
        if (topology.face(h).valid()) {
            fan.push_back(h);
        }
    }
    if (fan.empty()) {
        return out;
    }
    std::unordered_map<u32, bool> holding;
    const auto captureOf = [&](FaceId f) -> const SourcePolygon& {
        auto found = captured.find(f.value());
        if (found == captured.end()) {
            found = captured.emplace(f.value(), CapturePolygon(mesh, f)).first;
        }
        return found->second;
    };
    // A face a tool made with no area yet (a strip or wall at amount 0) holds
    // nothing and is read by no class that has another face: it would hand
    // every point its nearest corner (AMT-2).
    const auto hasArea = [&](FaceId f) {
        const Vector3d n = newellUnit(captureOf(f).positions);
        return dotOf(n, n) > 0.5;
    };
    const auto holds = [&](FaceId f) {
        const auto found = holding.find(f.value());
        if (found != holding.end()) {
            return found->second;
        }
        const SourcePolygon& polygon = captureOf(f);
        std::vector<f32> weights(polygon.cornerCount());
        const bool inside =
            hasArea(f) && SampleWeights(polygon.positions, polygon.cut, to, weights);
        holding.emplace(f.value(), inside);
        return inside;
    };
    FaceId vertexSource = topology.face(fan[0]);
    for (const HalfedgeId h : fan) {
        if (hasArea(topology.face(h))) {
            vertexSource = topology.face(h);
            break;
        }
    }
    for (const HalfedgeId h : fan) {
        if (holds(topology.face(h))) {
            vertexSource = topology.face(h);
            break;
        }
    }
    // Classes: bit-equal corners, in fan order of first appearance.
    std::vector<std::vector<HalfedgeId>> classes;
    for (const HalfedgeId h : fan) {
        bool placed = false;
        for (std::vector<HalfedgeId>& group : classes) {
            if (sameCorner(mesh, group[0], h)) {
                group.push_back(h);
                placed = true;
                break;
            }
        }
        if (!placed) {
            classes.push_back({h});
        }
    }
    for (const std::vector<HalfedgeId>& group : classes) {
        FaceId source = topology.face(group[0]);
        bool carriesVertex = false;
        for (const HalfedgeId h : group) {
            carriesVertex = carriesVertex || topology.face(h) == vertexSource;
        }
        if (carriesVertex) {
            source = vertexSource;
        } else {
            bool found = false;
            for (const HalfedgeId h : group) {
                if (holds(topology.face(h))) {
                    source = topology.face(h);
                    found = true;
                    break;
                }
            }
            for (const HalfedgeId h : group) {
                if (!found && hasArea(topology.face(h))) {
                    source = topology.face(h);
                    found = true;
                }
            }
            if (!found) {
                source = vertexSource;
            }
        }
        Resample resample;
        resample.targetVertex = carriesVertex ? vertex.value() : kInvalidId;
        resample.targetCorners = group;
        resample.source = captureOf(source);
        out.push_back(std::move(resample));
    }
    return out;
}

/// §2.4 for every vertex @p plan moves: its corners and its skin from the face
/// its place at half the amount the plan allows lands in, or at the whole
/// amount when nothing bounds it. A motion with no direction keeps its own
/// unless @p still asks; one @p raisedBy lifts is read from the surface below
/// it.
void resampleAtHalf(const Mesh& mesh, ModelPlan& plan,
                    const std::unordered_map<u32, Vector3f>& raisedBy, StillMotions still) {
    const f32 sample =
        plan.amountMax > 0.0f && plan.amountMax < FLT_MAX ? plan.amountMax * 0.5f : 1.0f;
    std::unordered_map<u32, SourcePolygon> captured;
    for (const VertexMotion& motion : plan.motions) {
        if (still == StillMotions::Skip && motion.direction.x == 0.0f &&
            motion.direction.y == 0.0f && motion.direction.z == 0.0f) {
            continue;
        }
        Vector3f from = motion.base;
        if (const auto raised = raisedBy.find(motion.vertex); raised != raisedBy.end()) {
            from = from - raised->second;
        }
        std::vector<Resample> resampled =
            resamplesAt(mesh, VertexId(motion.vertex), from + motion.direction * sample, captured);
        std::move(resampled.begin(), resampled.end(), std::back_inserter(plan.resamples));
    }
}

/// Each of @p resamples written: its corners blended from its source where
/// their vertex is now, and the skin with them when it names that vertex.
void applyResamples(Mesh& mesh, std::span<const Resample> resamples) {
    const std::span<const Vector3f> positions = positionsOf(mesh);
    std::vector<HalfedgeId> corners;
    for (const Resample& resample : resamples) {
        // Each vertex the class's corners sit at reads its own place: a seam
        // strip's far corners are two vertices (EXT-8).
        std::vector<u32> at;
        for (const HalfedgeId h : resample.targetCorners) {
            at.push_back(mesh.topology().from(h).value());
        }
        at = sortedUnique(std::move(at));
        for (const u32 vertex : at) {
            if (vertex >= positions.size()) {
                continue;
            }
            corners.clear();
            for (const HalfedgeId h : resample.targetCorners) {
                if (mesh.topology().from(h).value() == vertex) {
                    corners.push_back(h);
                }
            }
            std::vector<f32> weights(resample.source.cornerCount());
            SampleWeights(resample.source.positions, resample.source.cut, positions[vertex],
                          weights);
            BlendCorners(mesh, resample.source, weights, corners);
            if (resample.targetVertex == vertex && !mesh.skin.empty() &&
                vertex < mesh.skin.vertexCount()) {
                const std::vector<Influence> blended = BlendInfluences(resample.source, weights);
                mesh.skin.assignVertex(vertex, blended);
            }
        }
    }
}

/// The live faces around @p vertices, ascending, each once.
std::vector<u32> facesAround(const Mesh& mesh, std::span<const u32> vertices) {
    std::vector<u32> out;
    const Topology& topology = mesh.topology();
    for (const u32 v : vertices) {
        if (v >= topology.vertexCount() || topology.isDeleted(VertexId(v)) ||
            !topology.outgoing(VertexId(v)).valid()) {
            continue;
        }
        for (const HalfedgeId h : topology.voh(VertexId(v))) {
            const FaceId f = topology.face(h);
            if (f.valid() && !topology.isDeleted(f)) {
                out.push_back(f.value());
            }
        }
    }
    return sortedUnique(std::move(out));
}

/// The live faces either side of @p edges, ascending, each once.
std::vector<u32> facesBeside(const Mesh& mesh, std::span<const u32> edges) {
    std::vector<u32> out;
    const Topology& topology = mesh.topology();
    for (const u32 e : edges) {
        for (u32 side = 0; side < 2; ++side) {
            const FaceId f = topology.face(Topology::halfedge(EdgeId(e), side));
            if (f.valid() && !topology.isDeleted(f)) {
                out.push_back(f.value());
            }
        }
    }
    return sortedUnique(std::move(out));
}

} // namespace modellingdetail

std::vector<Resample> ResamplesAt(const Mesh& mesh, VertexId vertex, const Vector3f& to) {
    std::unordered_map<u32, SourcePolygon> captured;
    return resamplesAt(mesh, vertex, to, captured);
}

namespace {

/// A custom normal turns with its face: each one @p plan's motions reach is
/// put back as it began and turned from the motions' bases to where the
/// vertices are now.
void turnCustomNormals(Mesh& mesh, const ModelPlan& plan, const std::vector<u32>& faces) {
    const std::span<const u8> custom =
        std::as_const(mesh).attributes.get<const u8>(names::kNormalCustom, Domain::Halfedge);
    const std::span<Vector3f> normals =
        mesh.attributes.get<Vector3f>(names::kNormal, Domain::Halfedge);
    if (custom.empty() || normals.empty() || faces.empty()) {
        return;
    }
    const Topology& topology = std::as_const(mesh).topology();
    if (!plan.customNormalsHeld) {
        plan.customNormalsHeld = true;
        for (const u32 f : faces) {
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                if (h.index() < custom.size() && custom[h.index()] != 0 &&
                    h.index() < normals.size()) {
                    plan.customNormals.emplace_back(h.value(), normals[h.index()]);
                }
            }
        }
    }
    if (plan.customNormals.empty()) {
        return;
    }
    for (const auto& [h, normal] : plan.customNormals) {
        if (h < normals.size()) {
            normals[h] = normal;
        }
    }
    const std::span<const Vector3f> now = positionsOf(mesh);
    std::vector<Vector3f> before(now.begin(), now.end());
    for (const VertexMotion& m : plan.motions) {
        if (m.vertex < before.size()) {
            before[m.vertex] = m.base;
        }
    }
    std::vector<FaceId> ids;
    ids.reserve(faces.size());
    for (const u32 f : faces) {
        ids.push_back(FaceId(f));
    }
    shading::TurnCustomNormals(mesh, ids, before);
}

void reshade(Mesh& mesh, const std::vector<u32>& faces) {
    if (faces.empty()) {
        return;
    }
    std::vector<FaceId> ids;
    ids.reserve(faces.size());
    for (const u32 f : faces) {
        ids.push_back(FaceId(f));
    }
    if (mesh.attributes.has(names::kNormal, Domain::Halfedge)) {
        RecomputeNormals(mesh, ids, ShadingAngle(mesh));
    }
    if (mesh.attributes.has(names::kTangent, Domain::Halfedge)) {
        RecomputeTangents(mesh, ids, 0);
    }
}

/// The edges of @p edges the mesh still has.
std::vector<u32> liveOf(const Topology& topology, const std::vector<u32>& edges) {
    std::vector<u32> out;
    for (const u32 e : edges) {
        if (e < topology.edgeCount() && !topology.isDeleted(EdgeId(e))) {
            out.push_back(e);
        }
    }
    return out;
}

/// §3.12's crease rule: the edges of @p edges it hardens where the mesh stands.
/// Q7: the rule acts on what the tool made or bent. Where the motions began, a
/// made face has no area yet; an edge whose two faces both had area there and
/// already met over the angle existed so, and keeps its own flag (a soft
/// upright inside an extruded region, EXT-3).
std::vector<u32> hardOf(const Mesh& mesh, const ModelPlan& plan, const std::vector<u32>& edges,
                        f32 creaseAngle) {
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> positions = positionsOf(mesh);
    std::vector<Vector3f> base;
    if (!plan.touchedAreNew && !plan.motions.empty()) {
        base.assign(positions.begin(), positions.end());
        for (const VertexMotion& m : plan.motions) {
            if (m.vertex < base.size()) {
                base[m.vertex] = m.base;
            }
        }
    }
    const auto facing = [](std::span<const Vector3f> loop) {
        f64 longest = 0.0;
        for (std::size_t i = 0; i < loop.size(); ++i) {
            const Vector3d side = toDouble(loop[i]) - toDouble(loop[(i + 1) % loop.size()]);
            longest = std::max(longest, dotOf(side, side));
        }
        return lengthOf(newell(loop)) > 1e-9 * longest;
    };
    // A face's normal now, and where the motions began if it had area there.
    // Each worked out once, with nothing allocated: a preview asks for every
    // edge of a tool's at every frame.
    struct Facing {
        Vector3d now, before;
        bool known = false;
        bool had = false;
    };
    std::vector<Facing> held(topology.faceCount());
    std::vector<Vector3f> places;
    const auto place = [&](std::span<const Vector3f> from, FaceId face) {
        places.clear();
        for (const HalfedgeId h : topology.fh(face)) {
            places.push_back(from[topology.from(h).index()]);
        }
    };
    const auto facingOf = [&](FaceId face) -> const Facing& {
        Facing& entry = held[face.index()];
        if (!entry.known) {
            entry.known = true;
            place(positions, face);
            entry.now = newellUnit(places);
            if (!base.empty()) {
                place(base, face);
                entry.had = facing(places);
                entry.before = newellUnit(places);
            }
        }
        return entry;
    };
    std::vector<u32> hard;
    for (const u32 e : edges) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        const FaceId a = topology.face(h);
        const FaceId b = topology.face(Topology::opposite(h));
        if (!a.valid() || !b.valid()) {
            continue;
        }
        const Facing& fa = facingOf(a);
        const Facing& fb = facingOf(b);
        const bool existed =
            fa.had && fb.had && angleBetween(fa.before, fb.before) > creaseAngle;
        if (!existed && angleBetween(fa.now, fb.now) > creaseAngle) {
            hard.push_back(e);
        }
    }
    return hard;
}

/// What `PreviewCreases` wrote, taken back.
void releaseSharp(Mesh& mesh, ModelPlan& plan) {
    if (!plan.sharpHeld) {
        return;
    }
    if (plan.sharpMade) {
        mesh.attributes.remove(names::kSharp, Domain::Edge);
    } else {
        const std::span<u8> sharp = mesh.attributes.get<u8>(names::kSharp, Domain::Edge);
        for (std::size_t i = 0; i < plan.touchedEdges.size(); ++i) {
            if (plan.touchedEdges[i] < sharp.size()) {
                sharp[plan.touchedEdges[i]] = plan.heldSharp[i];
            }
        }
    }
    plan.heldSharp.clear();
    plan.sharpHeld = false;
}

std::vector<u32> remapList(const std::vector<u32>& list, const std::vector<u32>& table) {
    if (table.empty()) {
        return list;
    }
    std::vector<u32> out;
    for (const u32 v : list) {
        if (v < table.size() && table[v] != kInvalidId) {
            out.push_back(table[v]);
        }
    }
    return sortedUnique(std::move(out));
}

} // namespace

void AmountRange(const Mesh& mesh, ModelPlan& plan) {
    if (plan.motions.empty() || !mesh.hasConnectivity() || plan.hinge) {
        return; // a hinge's points are not linear in the amount: unbounded
    }
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> positions = positionsOf(mesh);
    std::unordered_map<u32, const VertexMotion*> moving;
    std::vector<u32> movers;
    for (const VertexMotion& motion : plan.motions) {
        moving[motion.vertex] = &motion;
        movers.push_back(motion.vertex);
    }
    const auto at = [&](u32 v, f64 t) {
        const auto found = moving.find(v);
        if (found == moving.end()) {
            return toDouble(positions[v]);
        }
        const VertexMotion& m = *found->second;
        return Vector3d{m.base.x + t * m.direction.x, m.base.y + t * m.direction.y,
                        m.base.z + t * m.direction.z};
    };
    for (const u32 f : facesAround(mesh, movers)) {
        const std::vector<u32> loop = loopOf(topology, FaceId(f));
        std::vector<Vector3f> base;
        for (const u32 v : loop) {
            const Vector3d p = at(v, 0.0);
            base.push_back(
                Vector3f{static_cast<f32>(p.x), static_cast<f32>(p.y), static_cast<f32>(p.z)});
        }
        Vector3d n = newellUnit(base);
        // A face the tool made (§3.8's walls and ring) has no area at 0 yet, so
        // it is measured from the side the amount opens it on: its normal is
        // taken just off zero, where it is still opening whatever it does
        // later, and the root at 0 is its own beginning, not a fold.
        const bool opening = dotOf(n, n) <= 1e-24;
        if (opening) {
            std::vector<Vector3f> open;
            for (const u32 v : loop) {
                const Vector3d p = at(v, 1e-3);
                open.push_back(
                    Vector3f{static_cast<f32>(p.x), static_cast<f32>(p.y), static_cast<f32>(p.z)});
            }
            n = newellUnit(open);
        }
        std::vector<u32> cut;
        TriangulateFace(loop, positions, mesh.triangulation.row(f), cut);
        if (opening && loop.size() == 4) {
            // A face with no area yet has no cut worth the name: its corners
            // are on top of each other, so which diagonal comes back is a coin
            // toss. Both are tested, and a quad that twists the other way (an
            // inset corner running past the edge beside it) is caught either
            // way round.
            cut = {0, 1, 2, 0, 2, 3, 0, 1, 3, 1, 2, 3};
        }
        for (std::size_t k = 0; k + 2 < cut.size(); k += 3) {
            const auto area = [&](f64 t) {
                const Vector3d a = at(loop[cut[k]], t);
                const Vector3d b = at(loop[cut[k + 1]], t);
                const Vector3d c = at(loop[cut[k + 2]], t);
                return dotOf(n, cross(b - a, c - a));
            };
            const f64 c0 = area(0.0);
            if (!opening && !(c0 > 0.0)) {
                continue;
            }
            const f64 plus = area(1.0);
            const f64 minus = area(-1.0);
            const f64 c1 = (plus - minus) * 0.5;
            const f64 c2 = (plus + minus) * 0.5 - c0;
            std::vector<f64> roots;
            if (std::abs(c2) <= kNegligible64 * (std::abs(c1) + std::abs(c0))) {
                if (c1 != 0.0) {
                    roots.push_back(-c0 / c1);
                }
            } else {
                const f64 disc = c1 * c1 - 4.0 * c2 * c0;
                if (disc >= 0.0) {
                    const f64 root = std::sqrt(disc);
                    // The stable pair: no cancellation in either root.
                    const f64 q = -0.5 * (c1 + (c1 >= 0.0 ? root : -root));
                    if (q != 0.0) {
                        roots.push_back(q / c2);
                        roots.push_back(c0 / q);
                    }
                }
            }
            for (const f64 r : roots) {
                if (opening && std::abs(r) <= 1e-9) {
                    continue; // where it opened from, not where it folds
                }
                if (r > 0.0) {
                    plan.amountMax =
                        std::min(plan.amountMax, static_cast<f32>(r) * kShortOfCollapse);
                } else if (r < 0.0) {
                    plan.amountMin =
                        std::max(plan.amountMin, static_cast<f32>(r) * kShortOfCollapse);
                }
            }
        }
    }
}

void ApplyAmount(Mesh& mesh, const ModelPlan& plan, f32 amount) {
    if (plan.refused() || plan.motions.empty()) {
        return;
    }
    amount = std::clamp(amount, plan.amountMin, plan.amountMax);
    {
        const std::span<Vector3f> positions =
            mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
        if (plan.hinge) {
            // An angle, in degrees (§3.8): every motion turned about the hinge
            // by Rodrigues' formula. At exactly 0 the base goes back untouched,
            // so a hinge that was never swung leaves no rounding behind it and
            // a drag that went nowhere reads as nowhere.
            const f32 radians = amount * kRadiansPerDegree;
            const f32 c = std::cos(radians);
            const f32 s = std::sin(radians);
            Vector3f k = plan.hinge->axis;
            const f32 length = k.length();
            k = length > kNegligible ? k * (1.0f / length) : Vector3f{0.0f, 0.0f, 1.0f};
            for (const VertexMotion& m : plan.motions) {
                if (m.vertex >= positions.size()) {
                    continue;
                }
                if (amount == 0.0f) {
                    positions[m.vertex] = m.base;
                    continue;
                }
                positions[m.vertex] =
                    plan.hinge->origin + turned(m.base - plan.hinge->origin, k, c, s);
            }
        } else {
            for (const VertexMotion& m : plan.motions) {
                if (m.vertex < positions.size()) {
                    positions[m.vertex] = Vector3f{m.base.x + amount * m.direction.x,
                                                   m.base.y + amount * m.direction.y,
                                                   m.base.z + amount * m.direction.z};
                }
            }
        }
    }
    if (!mesh.hasConnectivity()) {
        return;
    }
    applyResamples(mesh, plan.resamples);
    if (plan.walls) {
        layWalls(mesh, *plan.walls);
    }
    std::vector<u32> movers;
    for (const VertexMotion& m : plan.motions) {
        movers.push_back(m.vertex);
    }
    const std::vector<u32> around = facesAround(mesh, movers);
    turnCustomNormals(mesh, plan, around);
    reshade(mesh, around);
}

void PreviewCreases(Mesh& mesh, const ModelPlan& plan, f32 creaseAngle) {
    if (plan.refused() || !mesh.hasConnectivity()) {
        return;
    }
    const Topology& topology = std::as_const(mesh).topology();
    const std::vector<u32> hard =
        hardOf(mesh, plan, liveOf(topology, plan.touchedEdges), creaseAngle);
    if (hard.empty() && !plan.sharpHeld) {
        return;
    }
    if (!plan.sharpHeld) {
        plan.sharpHeld = true;
        plan.sharpMade = !mesh.attributes.has(names::kSharp, Domain::Edge);
        const std::span<const u8> sharp =
            mesh.attributes.getOrCreate<u8>(names::kSharp, Domain::Edge, AttrType::Bool);
        for (const u32 e : plan.touchedEdges) {
            plan.heldSharp.push_back(e < sharp.size() ? sharp[e] : u8{0});
        }
    }
    const std::span<u8> sharp = mesh.attributes.get<u8>(names::kSharp, Domain::Edge);
    std::size_t next = 0; // `hard` is in the order of `touchedEdges`
    std::vector<u32> around;
    for (std::size_t i = 0; i < plan.touchedEdges.size(); ++i) {
        const u32 e = plan.touchedEdges[i];
        if (e >= sharp.size() || topology.isDeleted(EdgeId(e))) {
            continue;
        }
        const bool over = next < hard.size() && hard[next] == e;
        next += over ? 1 : 0;
        const u8 now = over ? u8{1} : plan.heldSharp[i];
        if (now != sharp[e]) {
            sharp[e] = now;
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            around.push_back(topology.from(h).value());
            around.push_back(topology.to(h).value());
        }
    }
    reshade(mesh, facesAround(mesh, sortedUnique(std::move(around))));
}

void FinishTool(Mesh& mesh, ModelPlan& plan, f32 creaseAngle) {
    if (plan.refused()) {
        return;
    }
    if (plan.unchangedAtZero && !plan.motions.empty()) {
        const std::span<const Vector3f> positions = positionsOf(mesh);
        bool moved = false;
        for (const VertexMotion& m : plan.motions) {
            moved = moved || (m.vertex < positions.size() && !(positions[m.vertex] == m.base));
        }
        if (!moved) {
            mesh = *plan.unchangedAtZero;
            plan.refusal = ModelRefusal::ZeroAmount;
            plan.selection = {}; // it named the elements just put back
            return;
        }
    }
    if (mesh.hasConnectivity()) {
        const Topology& topology = std::as_const(mesh).topology();
        releaseSharp(mesh, plan);
        const std::vector<u32> live = liveOf(topology, plan.touchedEdges);
        if (!live.empty()) {
            // The crease rule, then the seam derivation (§3.12).
            const std::vector<u32> hard = hardOf(mesh, plan, live, creaseAngle);
            std::vector<std::pair<u32, u8>> seams;
            for (const u32 e : live) {
                seams.push_back(
                    {e, SeamBetween(mesh, Topology::halfedge(EdgeId(e), 0)) ? u8{1} : u8{0}});
            }
            if (!hard.empty()) {
                const std::span<u8> sharp =
                    mesh.attributes.getOrCreate<u8>(names::kSharp, Domain::Edge, AttrType::Bool);
                for (const u32 e : hard) {
                    sharp[e] = 1;
                }
            }
            bool anySeam = mesh.attributes.has(names::kSeam, Domain::Edge);
            for (const auto& entry : seams) {
                anySeam = anySeam || entry.second != 0;
            }
            if (anySeam) {
                // Added where the corners now split, never cleared: a seam marked
                // by hand ahead of an unwrap has no split to derive it from.
                const std::span<u8> seam =
                    mesh.attributes.getOrCreate<u8>(names::kSeam, Domain::Edge, AttrType::Bool);
                for (const auto& [e, value] : seams) {
                    seam[e] = seam[e] != 0 || value != 0 ? 1 : 0;
                }
            }
        }
        std::vector<u32> around;
        for (const u32 e : live) {
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            around.push_back(topology.from(h).value());
            around.push_back(topology.to(h).value());
        }
        for (const VertexMotion& m : plan.motions) {
            around.push_back(m.vertex);
        }
        around.insert(around.end(), plan.reshade.begin(), plan.reshade.end());
        reshade(mesh, facesAround(mesh, sortedUnique(std::move(around))));
        for (const u32 v : plan.loose) {
            if (v < topology.vertexCount() && !topology.isDeleted(VertexId(v)) &&
                !topology.outgoing(VertexId(v)).valid()) {
                mesh.topology().deleteVertex(VertexId(v));
            }
        }
    }
    plan.loose.clear();
    const CanonicalRemap remap = Canonicalize(mesh);
    plan.walls.reset(); // in the ids Canonicalize just renumbered
    if (!remap.identity()) {
        plan.selection.vertices = remapList(plan.selection.vertices, remap.vertices);
        plan.selection.edges = remapList(plan.selection.edges, remap.edges);
        plan.selection.faces = remapList(plan.selection.faces, remap.faces);
        plan.touchedEdges = remapList(plan.touchedEdges, remap.edges);
        plan.changedFaces = remapList(plan.changedFaces, remap.faces);
    }
    MaterialiseRows(mesh);
    mesh.recomputeBounds();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
