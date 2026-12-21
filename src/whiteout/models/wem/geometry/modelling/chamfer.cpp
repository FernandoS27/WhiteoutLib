// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/chamfer.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/interpolate.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/modelling/selection.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../modelling_common.h"
#include "../rebuild.h"
#include "kit.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using detail::RebuildMapping;
using modellingdetail::cornerAt;
using modellingdetail::cornerOrdinals;
using modellingdetail::dotOf;
using modellingdetail::faceArea;
using modellingdetail::freshGroups;
using modellingdetail::kMaxSegments;
using modellingdetail::kShortOfCollapse;
using modellingdetail::kSineOfOneDegree;
using modellingdetail::liveEdges;
using modellingdetail::liveVertices;
using modellingdetail::membersOfPoint;
using modellingdetail::miterOf;
using modellingdetail::newell;
using modellingdetail::pairKey;
using modellingdetail::positionsOf;
using modellingdetail::resamplesAt;
using modellingdetail::sortedUnique;
using modellingdetail::toDouble;
using modellingdetail::ToolScope;
using modellingdetail::touchFaces;
using modellingdetail::unitOr;
using modellingdetail::unorderedKey;

/// The fan of outgoing halfedges at @p vertex, in order, starting after the
/// hole at a border vertex. `face(out[i])` lies between `edge(out[i])` and
/// `edge(out[i + 1])`.
std::vector<HalfedgeId> fanOf(const Topology& topology, VertexId vertex, bool& border) {
    std::vector<HalfedgeId> out;
    border = false;
    HalfedgeId start;
    for (const HalfedgeId h : topology.voh(vertex)) {
        if (topology.isBoundary(h)) {
            border = true;
        }
        if (!start.valid()) {
            start = h;
        }
        if (topology.isBoundary(Topology::opposite(h))) {
            start = h; // the first edge after the hole
        }
    }
    if (!start.valid()) {
        return out;
    }
    HalfedgeId h = start;
    do {
        out.push_back(h);
        if (topology.isBoundary(h)) {
            break; // the fan ends on the hole
        }
        h = Topology::opposite(topology.prev(h));
    } while (h.valid() && h != start && out.size() <= topology.halfedgeCount());
    return out;
}

/// A strip end's interior points, per unit of amount, from @p from to @p to:
/// the superellipse whose middle's height squared is @p profile, inside the
/// parallelogram the two directions span with the old vertex at its corner,
/// spaced evenly along the curve.
std::vector<Vector3f> profileOf(const Vector3f& from, const Vector3f& to, u32 segments,
                                f32 profile) {
    // x = cos^k, y = sin^k: k = 1 a quarter circle, 2 the straight line.
    const f32 power = -std::log2(std::clamp(profile, 0.05f, 0.95f));
    const auto point = [&](f32 theta) {
        const f32 x = std::pow(std::max(0.0f, std::cos(theta)), power);
        const f32 y = std::pow(std::max(0.0f, std::sin(theta)), power);
        return from * (1.0f - y) + to * (1.0f - x);
    };
    const u32 samples = 32 * segments;
    std::vector<Vector3f> curve(samples + 1);
    std::vector<f32> length(samples + 1, 0.0f);
    for (u32 s = 0; s <= samples; ++s) {
        curve[s] = point(1.5707963f * static_cast<f32>(s) / static_cast<f32>(samples));
        if (s > 0) {
            length[s] = length[s - 1] + (curve[s] - curve[s - 1]).length();
        }
    }
    std::vector<Vector3f> out;
    u32 s = 1;
    for (u32 k = 1; k < segments; ++k) {
        const f32 wanted = length[samples] * static_cast<f32>(k) / static_cast<f32>(segments);
        while (s < samples && length[s] < wanted) {
            ++s;
        }
        const f32 span = length[s] - length[s - 1];
        const f32 t = span > 0.0f ? std::clamp((wanted - length[s - 1]) / span, 0.0f, 1.0f) : 0.0f;
        out.push_back(curve[s - 1] + (curve[s] - curve[s - 1]) * t);
    }
    return out;
}

/// One point the chamfer places: where it starts, how fast it leaves, and the
/// vertex it became.
struct Placed {
    u32 from = kInvalidId; ///< The vertex it replaces.
    Vector3f direction{0.0f, 0.0f, 0.0f};
    u32 id = kInvalidId;
};

ModelPlan chamferAt(ToolScope& tool, const PointTable& points, const std::vector<u8>& chosen,
                    const std::vector<u8>& touched, u32 count, const ChamferParams& params);

/// Q5: every member of a cut vertex's point is cut too, so a crack keeps a twin
/// for every vertex the chamfer makes (CHF-4). A loose member has no edge to
/// put a point on and stays.
void touchPointMembers(const Mesh& mesh, const PointTable& points, std::vector<u8>& touched) {
    const Topology& topology = mesh.topology();
    for (u32 v = 0; v < touched.size(); ++v) {
        if (touched[v] == 0) {
            continue;
        }
        for (const u32 m : membersOfPoint(mesh, points, v)) {
            for (const HalfedgeId h : topology.voh(VertexId(m))) {
                touched[m] = touched[m] != 0 || topology.face(h).valid() ? 1 : 0;
            }
        }
    }
}

} // namespace

ModelPlan PlanChamferEdges(Mesh& handed, const PointTable& points, const ElementSet& edges,
                           const ChamferParams& params) {
    ToolScope tool(handed);
    if (params.open) {
        return tool.refuse(ModelRefusal::NotBuiltYet);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    const Mesh& mesh = tool.mesh();
    const Topology& topology = tool.topology();
    std::vector<u8> chosen(topology.edgeCount(), 0);
    u32 count = 0;
    u32 borders = 0;
    for (const u32 e : liveEdges(topology, PointClosed(mesh, points, edges).edges)) {
        if (topology.isBoundary(EdgeId(e))) {
            // The rules below want a face on each side (§3.9); `open` is what
            // would chamfer a border edge, and it is not built. The rest go
            // ahead and it is counted as left (Q2, CHF-6).
            ++borders;
            continue;
        }
        chosen[e] = 1;
        ++count;
    }
    if (count == 0) {
        return tool.refuse(borders != 0 ? ModelRefusal::BorderEdgeChamfer
                                        : ModelRefusal::EmptySelection);
    }
    std::vector<u8> touched(topology.vertexCount(), 0);
    for (u32 e = 0; e < topology.edgeCount(); ++e) {
        if (chosen[e] == 0) {
            continue;
        }
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        touched[topology.from(h).value()] = 1;
        touched[topology.to(h).value()] = 1;
    }
    touchPointMembers(mesh, points, touched);
    ModelPlan plan = chamferAt(tool, points, chosen, touched, count, params);
    if (!plan.refused() && borders != 0) {
        plan.kept += borders;
        plan.keptBecause = ModelRefusal::BorderEdgeChamfer;
    }
    return plan;
}

ModelPlan PlanChamferVertices(Mesh& handed, const PointTable& points, const ElementSet& vertices,
                              const ChamferParams& params) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    const Mesh& mesh = tool.mesh();
    const Topology& topology = tool.topology();
    // A crack's twins each cut their own side, and the two cuts meet on it.
    std::vector<u8> touched(topology.vertexCount(), 0);
    u32 count = 0;
    for (const u32 v : liveVertices(topology, vertices.vertices)) {
        bool inFace = false;
        for (const HalfedgeId h : topology.voh(VertexId(v))) {
            inFace = inFace || topology.face(h).valid();
        }
        if (!inFace) {
            continue; // a loose vertex has no edge to put a point on
        }
        touched[v] = 1;
        ++count;
    }
    if (count == 0) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    touchPointMembers(mesh, points, touched);
    return chamferAt(tool, points, std::vector<u8>(topology.edgeCount(), 0), touched, count,
                     params);
}

namespace {

/// Chamfer itself (§3.9): every vertex @p touched marks cut off, with the edges
/// @p chosen marks replaced by strips -- none at all for the Vertex level's.
ModelPlan chamferAt(ToolScope& tool, const PointTable& points, const std::vector<u8>& chosen,
                    const std::vector<u8>& touched, u32 count, const ChamferParams& params) {
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    const u32 segments = std::clamp(params.segments, 1u, kMaxSegments);
    const Topology& topology = std::as_const(mesh).topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    const auto at = [&](u32 v) {
        return v < places.size() ? places[v] : Vector3f{0.0f, 0.0f, 0.0f};
    };
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    const std::unordered_map<u32, u32> ordinalOf = cornerOrdinals(snapshot);
    detail::RebuildMapping mapping;
    std::vector<Placed> placed;
    // Per (vertex, edge) and (vertex, face): the point each put there, and the
    // ring around each vertex in fan order.
    std::unordered_map<u64, u32> pointOfEdge; // pairKey(vertex, edge)
    std::unordered_map<u64, u32> pointInFace; // pairKey(vertex, face): a miter or face point
    std::unordered_map<u32, std::vector<u32>> ringOfVertex;
    // Past one segment: the profile's interior points between two points of
    // one ring, keyed by `unorderedKey` and stored from low to high.
    std::unordered_map<u64, std::vector<u32>> chainOf;
    const auto chainBetween = [&](u32 from, u32 to) {
        std::vector<u32> out;
        const auto found = chainOf.find(unorderedKey(from, to));
        if (found != chainOf.end()) {
            out = found->second;
            if (from > to) {
                std::reverse(out.begin(), out.end());
            }
        }
        return out;
    };
    // A touched vertex disappears: every one of its edges now ends at a point
    // (§3.9), so it is left out of the rebuild rather than left behind with no
    // face of its own.
    std::vector<u32> newId(topology.vertexCount(), kInvalidId);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (!topology.isDeleted(VertexId(v)) && touched[v] == 0) {
            newId[v] = static_cast<u32>(mapping.vertexSource.size());
            mapping.vertexSource.push_back(v);
        }
    }
    const u32 firstPlaced = static_cast<u32>(mapping.vertexSource.size());
    const auto place = [&](u32 vertex, const Vector3f& direction) {
        Placed made;
        made.from = vertex;
        made.direction = direction;
        made.id = static_cast<u32>(mapping.vertexSource.size());
        mapping.vertexSource.push_back(vertex);
        placed.push_back(made);
        return made.id;
    };
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (touched[v] == 0 || topology.isDeleted(VertexId(v))) {
            continue;
        }
        bool border = false;
        const std::vector<HalfedgeId> fan = fanOf(topology, VertexId(v), border);
        if (fan.empty()) {
            continue;
        }
        const std::size_t n = fan.size();
        // The angle at v inside face `fan[i]` between its two edges, and each
        // edge's unit direction away from v.
        std::vector<Vector3f> along(n);
        for (std::size_t i = 0; i < n; ++i) {
            along[i] = unitOr(at(topology.to(fan[i]).value()) - at(v), Vector3f{1.0f, 0.0f, 0.0f});
        }
        const auto edgeAt = [&](std::size_t i) { return Topology::edge(fan[i]).value(); };
        const auto faceAt = [&](std::size_t i) { return topology.face(fan[i]); };
        const std::vector<u32> mates = membersOfPoint(mesh, points, v);
        // An unselected edge's point: `amount / sin` of the sharpest offset any
        // face beside it asks for, and plain `amount` when none does.
        for (std::size_t i = 0; i < n; ++i) {
            const u32 e = edgeAt(i);
            if (chosen[e] != 0) {
                continue; // a selected edge puts no point of its own
            }
            f32 reach = 0.0f;
            const auto ask = [&](const Vector3f& selected) {
                const f32 cosine = std::clamp(along[i].dot(selected), -1.0f, 1.0f);
                const f32 sine = std::sqrt(std::max(0.0f, 1.0f - cosine * cosine));
                if (sine < kSineOfOneDegree) {
                    return; // outside [1, 179] degrees: the face gives a point instead
                }
                // The nearer offset line wins, so two of them never put their
                // points past each other.
                const f32 asked = 1.0f / sine;
                reach = reach == 0.0f ? asked : std::min(reach, asked);
            };
            for (const std::size_t f : {i, (i + n - 1) % n}) {
                // The two faces beside this edge: the one after it in the fan
                // and the one before it. A border vertex has only one of them.
                if (!faceAt(f).valid()) {
                    continue;
                }
                const std::size_t other = f == i ? (i + 1) % n : f;
                if (chosen[edgeAt(other)] != 0) {
                    ask(along[other]); // this face holds a selected edge at v
                }
            }
            // A crack: the faces beside the edge's twins, in the other members'
            // fans, ask too, so both copies of the point land together (CHF-4).
            const std::vector<u32> ends =
                mates.size() > 1 ? membersOfPoint(mesh, points, topology.to(fan[i]).value())
                                 : std::vector<u32>{};
            for (const u32 mate : mates) {
                for (const u32 end : mate == v ? std::vector<u32>{} : ends) {
                    const HalfedgeId twin = topology.findHalfedge(VertexId(mate), VertexId(end));
                    if (!twin.valid()) {
                        continue;
                    }
                    for (const HalfedgeId inFace : {twin, Topology::opposite(twin)}) {
                        if (!topology.face(inFace).valid()) {
                            continue;
                        }
                        // The face's other edge at `mate`: arriving before the
                        // twin, or leaving after its opposite.
                        const bool leaves = inFace == twin;
                        const HalfedgeId side =
                            leaves ? topology.prev(inFace) : topology.next(inFace);
                        if (chosen[Topology::edge(side).value()] != 0) {
                            const u32 far =
                                leaves ? topology.from(side).value() : topology.to(side).value();
                            ask(unitOr(at(far) - at(mate), along[i]));
                        }
                    }
                }
            }
            if (reach == 0.0f) {
                reach = 1.0f; // no face asked: plain `amount` along the edge
            }
            pointOfEdge[pairKey(v, e)] = place(v, along[i] * reach);
        }
        // Each face's own point: the miter where both its edges are selected,
        // and a face point where one is and the corner is too straight or
        // reflex for an offset along the other.
        for (std::size_t i = 0; i < n; ++i) {
            const FaceId face = faceAt(i);
            if (!face.valid() || topology.isDeleted(face)) {
                continue;
            }
            const std::size_t next = (i + 1) % n;
            const bool first = chosen[edgeAt(i)] != 0;
            const bool second = chosen[edgeAt(next)] != 0;
            if (!first && !second) {
                continue;
            }
            const Vector3f normal = unitOr(faceArea(mesh, face), Vector3f{0.0f, 0.0f, 1.0f});
            // Inward perpendicular to each edge, inside this face: the face is
            // to the left of the halfedge leaving v, and to the right of the
            // one arriving.
            const Vector3f fromFirst = unitOr(cross(normal, along[i]), Vector3f{0.0f, 0.0f, 0.0f});
            const Vector3f fromSecond =
                unitOr(cross(normal, along[next]) * -1.0f, Vector3f{0.0f, 0.0f, 0.0f});
            if (first && second) {
                pointInFace[pairKey(v, face.value())] =
                    place(v, miterOf(fromFirst, fromSecond, 1e-4f)
                                 .value_or(fromFirst)); // parallel: one line
                continue;
            }
            const f32 cosine = std::clamp(along[i].dot(along[next]), -1.0f, 1.0f);
            const f32 sine = std::sqrt(std::max(0.0f, 1.0f - cosine * cosine));
            const bool straight = sine < kSineOfOneDegree;
            const bool reflex = cross(along[i], along[next]).dot(normal) < 0.0f;
            if (straight || reflex) {
                pointInFace[pairKey(v, face.value())] = place(v, first ? fromFirst : fromSecond);
            }
        }
        // Each selected edge's strip end, past one segment: a chain from what
        // the face before it put to what the face after it did.
        for (std::size_t i = 0; segments > 1 && i < n; ++i) {
            if (chosen[edgeAt(i)] == 0) {
                continue;
            }
            const auto beside = [&](std::size_t face, std::size_t otherEdge) {
                if (const FaceId f = faceAt(face); f.valid()) {
                    if (const auto inner = pointInFace.find(pairKey(v, f.value()));
                        inner != pointInFace.end()) {
                        return inner->second;
                    }
                }
                const auto edgePoint = pointOfEdge.find(pairKey(v, edgeAt(otherEdge)));
                return edgePoint == pointOfEdge.end() ? kInvalidId : edgePoint->second;
            };
            const u32 before = beside((i + n - 1) % n, (i + n - 1) % n);
            const u32 after = beside(i, (i + 1) % n);
            if (before == kInvalidId || after == kInvalidId || before == after) {
                continue; // the strip below refuses
            }
            const u32 low = std::min(before, after);
            const u32 high = std::max(before, after);
            const u64 pair = pairKey(low, high);
            if (chainOf.count(pair) != 0) {
                continue; // a strip meeting this one put it
            }
            const std::vector<Vector3f> profile =
                profileOf(placed[low - firstPlaced].direction, placed[high - firstPlaced].direction,
                          segments, params.profile);
            std::vector<u32> chain;
            for (const Vector3f& direction : profile) {
                chain.push_back(place(v, direction));
            }
            chainOf[pair] = std::move(chain);
        }
        // The ring: the points round v in fan order, each edge's then the face
        // after it.
        std::vector<u32> ring;
        for (std::size_t i = 0; i < n; ++i) {
            const auto edgePoint = pointOfEdge.find(pairKey(v, edgeAt(i)));
            if (edgePoint != pointOfEdge.end()) {
                ring.push_back(edgePoint->second);
            }
            if (const FaceId face = faceAt(i); face.valid() && !topology.isDeleted(face)) {
                const auto inner = pointInFace.find(pairKey(v, face.value()));
                if (inner != pointInFace.end()) {
                    ring.push_back(inner->second);
                }
            }
        }
        ringOfVertex[v] = std::move(ring);
    }
    // Two cut vertices on one edge each put a point on it, and the two run at
    // each other: they meet before either reaches the far end, which no face's
    // area says while the face between them is still convex. Measured here, on
    // the edges as they were.
    f32 meets = FLT_MAX;
    for (const auto& [key, id] : pointOfEdge) {
        const u32 v = static_cast<u32>(key >> 32);
        const u32 e = static_cast<u32>(key & 0xffffffffu);
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        const u32 w =
            topology.from(h).value() == v ? topology.to(h).value() : topology.from(h).value();
        const auto other = pointOfEdge.find(pairKey(w, e));
        if (w < v || other == pointOfEdge.end()) {
            continue; // each pair once, and only a pair
        }
        const Vector3f along = at(w) - at(v);
        const f32 closing =
            (placed[other->second - firstPlaced].direction - placed[id - firstPlaced].direction)
                .dot(along);
        if (closing < 0.0f) {
            meets = std::min(meets, -along.dot(along) / closing);
        }
    }
    // Every face's touched corners, replaced in loop order.
    std::vector<u32> cornerVertex;
    std::vector<u32> cornerSource;
    std::vector<u32> faceValence;
    std::vector<u32> faceSource;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        if (topology.isDeleted(FaceId(f))) {
            continue;
        }
        u32 valence = 0;
        bool reshaped = false;
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            const u32 v = topology.from(h).value();
            const auto ordinal = ordinalOf.find(static_cast<u32>(h.index()));
            const u32 source = ordinal == ordinalOf.end() ? kInvalidId : ordinal->second;
            if (touched[v] == 0) {
                cornerVertex.push_back(newId[v]);
                cornerSource.push_back(source);
                ++valence;
                continue;
            }
            reshaped = true;
            // In this face's loop the corner at v sits between the edge it
            // arrives on and the one it leaves on: the arriving edge's point,
            // then the face's own, then the leaving edge's.
            const u32 leaving = Topology::edge(h).value();
            const u32 arriving = Topology::edge(topology.prev(h)).value();
            const auto inner = pointInFace.find(pairKey(v, f));
            const auto fromArriving = pointOfEdge.find(pairKey(v, arriving));
            const auto fromLeaving = pointOfEdge.find(pairKey(v, leaving));
            const bool both = chosen[leaving] != 0 && chosen[arriving] != 0;
            u32 held[3];
            u32 heldCount = 0;
            if (both) {
                if (inner != pointInFace.end()) {
                    held[heldCount++] = inner->second;
                }
            } else {
                if (fromArriving != pointOfEdge.end()) {
                    held[heldCount++] = fromArriving->second;
                }
                if (inner != pointInFace.end()) {
                    held[heldCount++] = inner->second;
                }
                if (fromLeaving != pointOfEdge.end()) {
                    held[heldCount++] = fromLeaving->second;
                }
            }
            const auto take = [&](u32 id) {
                cornerVertex.push_back(id);
                cornerSource.push_back(source);
                ++valence;
            };
            for (u32 j = 0; j < heldCount; ++j) {
                take(held[j]);
                // Two of a strip end's points in one face: the end's chain is
                // this face's border between them.
                if (j + 1 < heldCount) {
                    for (const u32 id : chainBetween(held[j], held[j + 1])) {
                        take(id);
                    }
                }
            }
        }
        if (valence < 3) {
            return tool.refuse(ModelRefusal::WouldFold); // nothing left of the face
        }
        faceValence.push_back(valence);
        faceSource.push_back(f);
        if (reshaped) {
            // Only what the tool reshaped is re-cut and re-shaded: §3.12's
            // crease rule must not run over a mesh it never touched.
            plan.changedFaces.push_back(static_cast<u32>(faceValence.size() - 1));
        }
    }
    // One strip per selected edge: the points its two side faces put at each
    // end, wound against both of them.
    const std::span<const u8> seams = mesh.attributes.get<const u8>(names::kSeam, Domain::Edge);
    std::vector<u32> strips;
    struct SeamStrip {
        u32 strip;              ///< The strip's slot.
        u32 source;             ///< The face all four of its corners read.
        std::vector<u32> moved; ///< Its corners off the seam's near side.
    };
    std::vector<SeamStrip> seamStrips;
    for (u32 e = 0; e < topology.edgeCount(); ++e) {
        if (chosen[e] == 0) {
            continue;
        }
        const HalfedgeId left = Topology::halfedge(EdgeId(e), 0);
        const HalfedgeId right = Topology::opposite(left);
        const u32 v = topology.from(left).value();
        const u32 w = topology.to(left).value();
        const u32 leftFace = topology.face(left).value();
        const u32 rightFace = topology.face(right).value();
        const auto put = [&](u32 vertex, u32 face, HalfedgeId here) {
            // What `face` put beside the chamfered edge at `vertex`: its own
            // point when it has one — a face point sits between the selected
            // edge and the other one, and a miter stands for both — else the
            // point on its other edge there.
            if (const auto inner = pointInFace.find(pairKey(vertex, face));
                inner != pointInFace.end()) {
                return inner->second;
            }
            const u32 other = topology.from(here).value() == vertex
                                  ? Topology::edge(topology.prev(here)).value()
                                  : Topology::edge(topology.next(here)).value();
            const auto edgePoint = pointOfEdge.find(pairKey(vertex, other));
            return edgePoint == pointOfEdge.end() ? kInvalidId : edgePoint->second;
        };
        const u32 loop[4] = {put(w, leftFace, left), put(v, leftFace, left),
                             put(v, rightFace, right), put(w, rightFace, right)};
        for (u32 i = 0; i < 4; ++i) {
            if (loop[i] == kInvalidId) {
                return tool.refuse(ModelRefusal::WouldFold); // a side put no point there
            }
        }
        // Each end from the left side to the right, through its chain past one
        // segment; the strip is cut across into one quad per segment.
        std::vector<u32> atW{loop[0]};
        std::vector<u32> atV{loop[1]};
        for (const u32 id : chainBetween(loop[0], loop[3])) {
            atW.push_back(id);
        }
        for (const u32 id : chainBetween(loop[1], loop[2])) {
            atV.push_back(id);
        }
        atW.push_back(loop[3]);
        atV.push_back(loop[2]);
        if (atW.size() != segments + 1 || atV.size() != segments + 1) {
            return tool.refuse(ModelRefusal::WouldFold); // an end put no chain
        }
        // A seam's strip samples one face on both sides, so the seam ends up on
        // its far long edge and stays crisp (§3.9). Its other corners are not in
        // that face's fan, so they are re-sampled from it by hand below.
        // That face is the lower-numbered side, for the corners copied here and
        // the ones re-sampled below alike (CHF-2).
        const bool seam = e < seams.size() && seams[e] != 0;
        const auto sourceAt = [&](u32 j, bool atEndW) {
            const bool leftSide = seam ? leftFace <= rightFace : j * 2 <= segments;
            // `left` runs v to w and `right` w to v; a corner sits at its
            // halfedge's `from`.
            const HalfedgeId h = leftSide ? (atEndW ? topology.next(left) : left)
                                          : (atEndW ? right : topology.next(right));
            const auto ordinal = ordinalOf.find(static_cast<u32>(h.index()));
            return ordinal == ordinalOf.end() ? kInvalidId : ordinal->second;
        };
        for (u32 k = 0; k < segments; ++k) {
            if (seam) {
                // Every corner but the two the reading side put itself.
                const u32 own = leftFace <= rightFace ? 0u : segments;
                SeamStrip strip{
                    static_cast<u32>(faceValence.size()), std::min(leftFace, rightFace), {}};
                for (const u32 j : {k, k + 1}) {
                    if (j != own) {
                        strip.moved.push_back(atV[j]);
                        strip.moved.push_back(atW[j]);
                    }
                }
                seamStrips.push_back(std::move(strip));
            }
            faceValence.push_back(4);
            const u32 quad[4] = {atW[k], atV[k], atV[k + 1], atW[k + 1]};
            const u32 sources[4] = {sourceAt(k, true), sourceAt(k, false), sourceAt(k + 1, false),
                                    sourceAt(k + 1, true)};
            for (u32 i = 0; i < 4; ++i) {
                cornerVertex.push_back(quad[i]);
                cornerSource.push_back(sources[i]);
            }
            faceSource.push_back(std::min(leftFace, rightFace));
            strips.push_back(static_cast<u32>(faceValence.size() - 1));
            plan.changedFaces.push_back(strips.back());
        }
    }
    // One patch per ring of three or more, wound with the faces around it --
    // unless the vertices are to leave holes.
    std::vector<u32> ringed;
    for (const auto& entry : ringOfVertex) {
        ringed.push_back(entry.first);
    }
    std::sort(ringed.begin(), ringed.end());
    std::vector<u32> patches;
    std::vector<std::pair<u32, u32>> seamPatches; // (patch slot, the face it reads)
    for (const u32 vertex : params.open ? std::vector<u32>{} : ringed) {
        const std::vector<u32>& ring = ringOfVertex[vertex];
        if (ring.size() < 3) {
            continue;
        }
        bool border = false;
        const std::vector<HalfedgeId> fan = fanOf(topology, VertexId(vertex), border);
        Vector3f outward{0.0f, 0.0f, 0.0f};
        u32 lowest = kInvalidId;
        for (const HalfedgeId h : fan) {
            if (const FaceId face = topology.face(h); face.valid() && !topology.isDeleted(face)) {
                outward = outward + faceArea(mesh, face);
                lowest = std::min(lowest, face.value());
            }
        }
        // The ring with each strip end's chain between its two points.
        std::vector<u32> loop;
        for (std::size_t i = 0; i < ring.size(); ++i) {
            loop.push_back(ring[i]);
            for (const u32 id : chainBetween(ring[i], ring[(i + 1) % ring.size()])) {
                loop.push_back(id);
            }
        }
        // The loop's own places, at the amount the plan is sampled at: at 0
        // they all sit on the vertex and say nothing about which way round it
        // goes.
        std::vector<Vector3f> shape;
        for (const u32 id : loop) {
            const Placed& point = placed[id - firstPlaced];
            shape.push_back(at(point.from) + point.direction);
        }
        if (dotOf(newell(shape), toDouble(outward)) < 0.0) {
            std::reverse(loop.begin(), loop.end());
        }
        // The patch samples the lowest-numbered face around the vertex,
        // extrapolated where it must (§3.9).
        u32 source = kInvalidId;
        if (const HalfedgeId h =
                lowest != kInvalidId ? cornerAt(topology, FaceId(lowest), vertex) : HalfedgeId();
            h.valid()) {
            const auto ordinal = ordinalOf.find(static_cast<u32>(h.index()));
            source = ordinal == ordinalOf.end() ? kInvalidId : ordinal->second;
        }
        // A seam through the vertex: the patch's corners are read from that one
        // face below, so it lies on its island whole (CHF-5).
        bool seamed = false;
        for (const HalfedgeId h : fan) {
            seamed = seamed || SeamBetween(mesh, h);
        }
        const auto patch = [&](const std::vector<u32>& corners) {
            faceValence.push_back(static_cast<u32>(corners.size()));
            for (const u32 id : corners) {
                cornerVertex.push_back(id);
                cornerSource.push_back(source);
            }
            faceSource.push_back(lowest == kInvalidId ? 0u : lowest);
            plan.changedFaces.push_back(static_cast<u32>(faceValence.size() - 1));
            patches.push_back(plan.changedFaces.back());
            if (seamed && lowest != kInvalidId) {
                seamPatches.emplace_back(patches.back(), lowest);
            }
        };
        if (loop.size() == ring.size()) {
            patch(loop);
            continue;
        }
        // Chains in it: a fan round the loop's mean, since a flat profile lines
        // its points up along each side and no single face cuts that cleanly.
        Vector3f middle{0.0f, 0.0f, 0.0f};
        for (const u32 id : loop) {
            middle = middle + placed[id - firstPlaced].direction;
        }
        const u32 centre = place(vertex, middle * (1.0f / static_cast<f32>(loop.size())));
        for (std::size_t i = 0; i < loop.size(); ++i) {
            patch({loop[i], loop[(i + 1) % loop.size()], centre});
        }
    }
    mapping.faces.faceValence = std::move(faceValence);
    mapping.faces.cornerVertex = std::move(cornerVertex);
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    mapping.cornerSource = std::move(cornerSource);
    mapping.faceSource = std::move(faceSource);
    mapping.mayHaveZeroArea = true; // the strips and patches open with the amount
    const detail::RebuildResult result = detail::rebuild(mesh, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    std::vector<u32> made;
    for (const Placed& point : placed) {
        made.push_back(point.id);
    }
    freshGroups(mesh, sortedUnique(std::move(made))); // each placed point is its own
    const std::span<const Vector3f> now = positionsOf(mesh);
    for (const Placed& point : placed) {
        VertexMotion motion;
        motion.vertex = point.id;
        motion.base = point.id < now.size() ? now[point.id] : Vector3f{0.0f, 0.0f, 0.0f};
        motion.direction = point.direction;
        plan.motions.push_back(motion);
    }
    std::sort(plan.motions.begin(), plan.motions.end(),
              [](const VertexMotion& a, const VertexMotion& b) { return a.vertex < b.vertex; });
    // The strips; or at vertices, which have none, the points and patches made.
    plan.selection.faces = strips.empty() ? patches : strips;
    if (strips.empty()) {
        for (const Placed& point : placed) {
            plan.selection.vertices.push_back(point.id);
        }
        plan.selection.normalise();
    }
    const Topology& built = std::as_const(mesh).topology();
    touchFaces(mesh, plan);
    plan.changed = count;
    plan.amountMin = 0.0f; // Q4: a negative chamfer turns the strip inside out; Max stops at 0
    AmountRange(mesh, plan);
    plan.amountMax = std::min(plan.amountMax, meets * kShortOfCollapse);
    plan.unchangedAtZero = tool.before(); // Q3: at 0 a chamfer changes nothing
    // §2.4 for every point that moves: its corners and its skin come from the
    // face its new place lands in.
    const f32 sample =
        plan.amountMax > 0.0f && plan.amountMax < FLT_MAX ? plan.amountMax * 0.5f : 1.0f;
    std::unordered_map<u32, SourcePolygon> captured;
    for (const VertexMotion& motion : plan.motions) {
        std::vector<Resample> resamples = resamplesAt(
            mesh, VertexId(motion.vertex), motion.base + motion.direction * sample, captured);
        std::move(resamples.begin(), resamples.end(), std::back_inserter(plan.resamples));
    }
    // And the seam strips' far corners, from the one face the whole strip
    // reads: after the others, so they are the ones that land.
    for (const SeamStrip& seam : seamStrips) {
        if (seam.strip >= built.faceCount() || built.isDeleted(FaceId(seam.strip)) ||
            seam.source >= built.faceCount()) {
            continue;
        }
        Resample resample;
        resample.source = CapturePolygon(mesh, FaceId(seam.source));
        for (const HalfedgeId h : built.fh(FaceId(seam.strip))) {
            const u32 vertex = built.from(h).value();
            if (std::find(seam.moved.begin(), seam.moved.end(), vertex) != seam.moved.end()) {
                resample.targetCorners.push_back(h);
            }
        }
        if (!resample.targetCorners.empty()) {
            plan.resamples.push_back(std::move(resample)); // its skin stays its point's
        }
    }
    for (const auto& [slot, read] : seamPatches) {
        if (slot >= built.faceCount() || built.isDeleted(FaceId(slot)) ||
            read >= built.faceCount()) {
            continue;
        }
        Resample resample;
        resample.source = CapturePolygon(mesh, FaceId(read));
        for (const HalfedgeId h : built.fh(FaceId(slot))) {
            resample.targetCorners.push_back(h);
        }
        plan.resamples.push_back(std::move(resample));
    }
    return tool.done();
}

} // namespace

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
