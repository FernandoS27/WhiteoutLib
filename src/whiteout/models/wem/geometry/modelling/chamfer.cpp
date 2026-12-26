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
#include "face_rebuild.h"
#include "kit.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using modellingdetail::cornerAt;
using modellingdetail::dotOf;
using modellingdetail::faceArea;
using modellingdetail::FaceRebuild;
using modellingdetail::freshGroups;
using modellingdetail::kMaxSegments;
using modellingdetail::kShortOfCollapse;
using modellingdetail::kSineOfOneDegree;
using modellingdetail::liveEdges;
using modellingdetail::liveVertices;
using modellingdetail::membersOfPoint;
using modellingdetail::miterOf;
using modellingdetail::Motions;
using modellingdetail::newell;
using modellingdetail::pairKey;
using modellingdetail::positionsOf;
using modellingdetail::resampleAtHalf;
using modellingdetail::sortedUnique;
using modellingdetail::StillMotions;
using modellingdetail::toDouble;
using modellingdetail::ToolScope;
using modellingdetail::touchFaces;
using modellingdetail::unitOr;
using modellingdetail::unorderedKey;

/// The fan of outgoing halfedges at @p vertex, in order, starting after the
/// hole at a border vertex. `face(out[i])` lies between `edge(out[i])` and
/// `edge(out[i + 1])`.
std::vector<HalfedgeId> fanOf(const Topology& topology, VertexId vertex) {
    std::vector<HalfedgeId> out;
    HalfedgeId start;
    for (const HalfedgeId h : topology.voh(vertex)) {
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

ModelPlan chamferAt(ToolScope& tool, const PointTable& points, const std::vector<u8>& chosen,
                    const std::vector<u8>& touched, u32 count, const ChamferParams& params,
                    bool patched);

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
    ModelPlan plan = chamferAt(tool, points, chosen, touched, count, params, true);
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
    // `open` leaves a hole where each vertex was: its ring gets no patch.
    return chamferAt(tool, points, std::vector<u8>(topology.edgeCount(), 0), touched, count, params,
                     !params.open);
}

namespace {

/// One point the chamfer places: where it starts, how fast it leaves, and the
/// vertex it became.
struct Placed {
    u32 from = kInvalidId; ///< The vertex it replaces.
    Vector3f direction{0.0f, 0.0f, 0.0f};
    u32 id = kInvalidId;
};

/// A strip or patch on a seam: its slot, the one face it reads (CHF-2,
/// CHF-5), and the vertices of the corners re-sampled from that face.
struct SeamRead {
    u32 slot = kInvalidId;
    u32 source = kInvalidId;
    std::vector<u32> moved;
};

/// Chamfer's stages (§3.9) and what they share: the points placed round each
/// cut vertex, keyed by the edge or face that put them, and the faces rebuilt
/// from them. Every vertex `touched` marks is cut off, and the edges `chosen`
/// marks are replaced by strips -- none at all for the Vertex level's.
class ChamferBuild {
public:
    ChamferBuild(Mesh& mesh, const PointTable& points, const std::vector<u8>& chosen,
                 const std::vector<u8>& touched, const ChamferParams& params);

    /// Every cut vertex's points, chains and ring.
    void placePoints();
    /// The amount at which two points on one edge meet; FLT_MAX when none do.
    f32 meetingAmount() const;
    /// Every face with its cut corners replaced. False when a face is left
    /// with fewer than three corners.
    bool rebuildFaces(ModelPlan& plan);
    /// One strip per selected edge. False when a side put no point.
    bool buildStrips(ModelPlan& plan);
    /// One patch per ring of three or more, wound with the faces around it.
    void buildPatches(ModelPlan& plan);
    /// The rebuild, then each placed point's merge group, motion and selection.
    bool commit(ModelPlan& plan);
    /// The seam strips' and patches' resamples: after the others, so they are
    /// the ones that land.
    void readSeams(ModelPlan& plan) const;

private:
    Vector3f at(u32 v) const {
        return v < places_.size() ? places_[v] : Vector3f{0.0f, 0.0f, 0.0f};
    }
    u32 place(u32 vertex, const Vector3f& direction);
    /// The chain of a strip end between two points of one ring, from @p from.
    std::vector<u32> chainBetween(u32 from, u32 to) const;
    void placeEdgePoints(u32 v, const std::vector<HalfedgeId>& fan,
                         const std::vector<Vector3f>& along);
    std::vector<Vector3f> askedByTwins(u32 v, const std::vector<u32>& mates, u32 end,
                                       const Vector3f& fallback) const;
    void placeFacePoints(u32 v, const std::vector<HalfedgeId>& fan,
                         const std::vector<Vector3f>& along);
    void placeChains(u32 v, const std::vector<HalfedgeId>& fan);
    std::vector<u32> ringOf(u32 v, const std::vector<HalfedgeId>& fan) const;

    Mesh& mesh_;
    const PointTable& points_;
    const std::vector<u8>& chosen_;
    const std::vector<u8>& touched_;
    const u32 segments_;
    const f32 profile_;
    const Topology& topology_; ///< The mesh as it was, until `commit`.
    const std::span<const Vector3f> places_;
    FaceRebuild build_;
    /// Per old vertex its new id; `kInvalidId` for a cut one, which every
    /// edge now leaves from a point instead.
    std::vector<u32> newId_;
    u32 firstPlaced_ = 0;
    std::vector<Placed> placed_;
    std::unordered_map<u64, u32> pointOfEdge_; ///< pairKey(vertex, edge)
    std::unordered_map<u64, u32> pointInFace_; ///< pairKey(vertex, face): a miter or face point
    std::unordered_map<u32, std::vector<u32>> ringOfVertex_; ///< The points round it in fan order.
    /// Past one segment: the profile's interior points between two points of
    /// one ring, keyed by `unorderedKey` and stored from low to high.
    std::unordered_map<u64, std::vector<u32>> chainOf_;
    std::vector<u32> strips_;
    std::vector<u32> patches_;
    std::vector<SeamRead> seams_;
};

ChamferBuild::ChamferBuild(Mesh& mesh, const PointTable& points, const std::vector<u8>& chosen,
                           const std::vector<u8>& touched, const ChamferParams& params)
    : mesh_(mesh), points_(points), chosen_(chosen), touched_(touched),
      segments_(std::clamp(params.segments, 1u, kMaxSegments)), profile_(params.profile),
      topology_(std::as_const(mesh).topology()), places_(positionsOf(mesh)),
      build_(mesh, FaceRebuild::Start::Empty) {
    // A touched vertex disappears: every one of its edges now ends at a point
    // (§3.9), so it is left out of the rebuild rather than left behind with no
    // face of its own.
    newId_.assign(topology_.vertexCount(), kInvalidId);
    for (u32 v = 0; v < topology_.vertexCount(); ++v) {
        if (!topology_.isDeleted(VertexId(v)) && touched_[v] == 0) {
            newId_[v] = build_.addVertex(v);
        }
    }
    firstPlaced_ = build_.vertexCount();
}

u32 ChamferBuild::place(u32 vertex, const Vector3f& direction) {
    Placed made;
    made.from = vertex;
    made.direction = direction;
    made.id = build_.addVertex(vertex);
    placed_.push_back(made);
    return made.id;
}

std::vector<u32> ChamferBuild::chainBetween(u32 from, u32 to) const {
    std::vector<u32> out;
    const auto found = chainOf_.find(unorderedKey(from, to));
    if (found != chainOf_.end()) {
        out = found->second;
        if (from > to) {
            std::reverse(out.begin(), out.end());
        }
    }
    return out;
}

void ChamferBuild::placePoints() {
    for (u32 v = 0; v < topology_.vertexCount(); ++v) {
        if (touched_[v] == 0 || topology_.isDeleted(VertexId(v))) {
            continue;
        }
        const std::vector<HalfedgeId> fan = fanOf(topology_, VertexId(v));
        if (fan.empty()) {
            continue;
        }
        // Each edge's unit direction away from v.
        std::vector<Vector3f> along(fan.size());
        for (std::size_t i = 0; i < fan.size(); ++i) {
            along[i] = unitOr(at(topology_.to(fan[i]).value()) - at(v), Vector3f{1.0f, 0.0f, 0.0f});
        }
        placeEdgePoints(v, fan, along);
        placeFacePoints(v, fan, along);
        if (segments_ > 1) {
            placeChains(v, fan);
        }
        ringOfVertex_[v] = ringOf(v, fan);
    }
}

/// An unselected edge's point: `amount / sin` of the sharpest offset any face
/// beside it asks for, and plain `amount` when none does.
void ChamferBuild::placeEdgePoints(u32 v, const std::vector<HalfedgeId>& fan,
                                   const std::vector<Vector3f>& along) {
    const std::size_t n = fan.size();
    const auto edgeAt = [&](std::size_t i) { return Topology::edge(fan[i]).value(); };
    const std::vector<u32> mates = membersOfPoint(mesh_, points_, v);
    for (std::size_t i = 0; i < n; ++i) {
        const u32 e = edgeAt(i);
        if (chosen_[e] != 0) {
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
            // The two faces beside this edge: the one after it in the fan and
            // the one before it. A border vertex has only one of them.
            if (!topology_.face(fan[f]).valid()) {
                continue;
            }
            const std::size_t other = f == i ? (i + 1) % n : f;
            if (chosen_[edgeAt(other)] != 0) {
                ask(along[other]); // this face holds a selected edge at v
            }
        }
        for (const Vector3f& selected :
             askedByTwins(v, mates, topology_.to(fan[i]).value(), along[i])) {
            ask(selected);
        }
        if (reach == 0.0f) {
            reach = 1.0f; // no face asked: plain `amount` along the edge
        }
        pointOfEdge_[pairKey(v, e)] = place(v, along[i] * reach);
    }
}

/// A crack: the faces beside the twins of v's edge to @p end, in the fans of
/// v's other @p mates, ask too, so both copies of the point land together
/// (CHF-4). Each asks with its selected edge's direction.
std::vector<Vector3f> ChamferBuild::askedByTwins(u32 v, const std::vector<u32>& mates, u32 end,
                                                 const Vector3f& fallback) const {
    std::vector<Vector3f> asked;
    if (mates.size() < 2) {
        return asked;
    }
    const std::vector<u32> ends = membersOfPoint(mesh_, points_, end);
    for (const u32 mate : mates) {
        for (const u32 other : mate == v ? std::vector<u32>{} : ends) {
            const HalfedgeId twin = topology_.findHalfedge(VertexId(mate), VertexId(other));
            if (!twin.valid()) {
                continue;
            }
            for (const HalfedgeId inFace : {twin, Topology::opposite(twin)}) {
                if (!topology_.face(inFace).valid()) {
                    continue;
                }
                // The face's other edge at `mate`: arriving before the twin,
                // or leaving after its opposite.
                const bool leaves = inFace == twin;
                const HalfedgeId side = leaves ? topology_.prev(inFace) : topology_.next(inFace);
                if (chosen_[Topology::edge(side).value()] != 0) {
                    const u32 far =
                        leaves ? topology_.from(side).value() : topology_.to(side).value();
                    asked.push_back(unitOr(at(far) - at(mate), fallback));
                }
            }
        }
    }
    return asked;
}

/// Each face's own point: the miter where both its edges are selected, and a
/// face point where one is and the corner is too straight or reflex for an
/// offset along the other.
void ChamferBuild::placeFacePoints(u32 v, const std::vector<HalfedgeId>& fan,
                                   const std::vector<Vector3f>& along) {
    const std::size_t n = fan.size();
    for (std::size_t i = 0; i < n; ++i) {
        const FaceId face = topology_.face(fan[i]);
        if (!face.valid() || topology_.isDeleted(face)) {
            continue;
        }
        const std::size_t next = (i + 1) % n;
        const bool first = chosen_[Topology::edge(fan[i]).value()] != 0;
        const bool second = chosen_[Topology::edge(fan[next]).value()] != 0;
        if (!first && !second) {
            continue;
        }
        const Vector3f normal = unitOr(faceArea(mesh_, face), Vector3f{0.0f, 0.0f, 1.0f});
        // Inward perpendicular to each edge, inside this face: the face is to
        // the left of the halfedge leaving v, and to the right of the one
        // arriving.
        const Vector3f fromFirst = unitOr(cross(normal, along[i]), Vector3f{0.0f, 0.0f, 0.0f});
        const Vector3f fromSecond =
            unitOr(cross(normal, along[next]) * -1.0f, Vector3f{0.0f, 0.0f, 0.0f});
        if (first && second) {
            pointInFace_[pairKey(v, face.value())] = place(
                v, miterOf(fromFirst, fromSecond, 1e-4f).value_or(fromFirst)); // parallel: one line
            continue;
        }
        const f32 cosine = std::clamp(along[i].dot(along[next]), -1.0f, 1.0f);
        const f32 sine = std::sqrt(std::max(0.0f, 1.0f - cosine * cosine));
        const bool straight = sine < kSineOfOneDegree;
        const bool reflex = cross(along[i], along[next]).dot(normal) < 0.0f;
        if (straight || reflex) {
            pointInFace_[pairKey(v, face.value())] = place(v, first ? fromFirst : fromSecond);
        }
    }
}

/// Each selected edge's strip end, past one segment: a chain from what the
/// face before it put to what the face after it did.
void ChamferBuild::placeChains(u32 v, const std::vector<HalfedgeId>& fan) {
    const std::size_t n = fan.size();
    const auto edgeAt = [&](std::size_t i) { return Topology::edge(fan[i]).value(); };
    const auto beside = [&](std::size_t face, std::size_t otherEdge) {
        if (const FaceId f = topology_.face(fan[face]); f.valid()) {
            if (const auto inner = pointInFace_.find(pairKey(v, f.value()));
                inner != pointInFace_.end()) {
                return inner->second;
            }
        }
        const auto edgePoint = pointOfEdge_.find(pairKey(v, edgeAt(otherEdge)));
        return edgePoint == pointOfEdge_.end() ? kInvalidId : edgePoint->second;
    };
    for (std::size_t i = 0; i < n; ++i) {
        if (chosen_[edgeAt(i)] == 0) {
            continue;
        }
        const u32 before = beside((i + n - 1) % n, (i + n - 1) % n);
        const u32 after = beside(i, (i + 1) % n);
        if (before == kInvalidId || after == kInvalidId || before == after) {
            continue; // the strip below refuses
        }
        const u32 low = std::min(before, after);
        const u32 high = std::max(before, after);
        const u64 pair = pairKey(low, high);
        if (chainOf_.count(pair) != 0) {
            continue; // a strip meeting this one put it
        }
        const std::vector<Vector3f> profile =
            profileOf(placed_[low - firstPlaced_].direction, placed_[high - firstPlaced_].direction,
                      segments_, profile_);
        std::vector<u32> chain;
        for (const Vector3f& direction : profile) {
            chain.push_back(place(v, direction));
        }
        chainOf_[pair] = std::move(chain);
    }
}

/// The points round v in fan order: each edge's, then the face after it.
std::vector<u32> ChamferBuild::ringOf(u32 v, const std::vector<HalfedgeId>& fan) const {
    std::vector<u32> ring;
    for (const HalfedgeId h : fan) {
        const auto edgePoint = pointOfEdge_.find(pairKey(v, Topology::edge(h).value()));
        if (edgePoint != pointOfEdge_.end()) {
            ring.push_back(edgePoint->second);
        }
        if (const FaceId face = topology_.face(h); face.valid() && !topology_.isDeleted(face)) {
            const auto inner = pointInFace_.find(pairKey(v, face.value()));
            if (inner != pointInFace_.end()) {
                ring.push_back(inner->second);
            }
        }
    }
    return ring;
}

/// Two cut vertices on one edge each put a point on it, and the two run at
/// each other: they meet before either reaches the far end, which no face's
/// area says while the face between them is still convex. Measured on the
/// edges as they were.
f32 ChamferBuild::meetingAmount() const {
    f32 meets = FLT_MAX;
    for (const auto& [key, id] : pointOfEdge_) {
        const u32 v = static_cast<u32>(key >> 32);
        const u32 e = static_cast<u32>(key & 0xffffffffu);
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        const u32 w =
            topology_.from(h).value() == v ? topology_.to(h).value() : topology_.from(h).value();
        const auto other = pointOfEdge_.find(pairKey(w, e));
        if (w < v || other == pointOfEdge_.end()) {
            continue; // each pair once, and only a pair
        }
        const Vector3f along = at(w) - at(v);
        const f32 closing =
            (placed_[other->second - firstPlaced_].direction - placed_[id - firstPlaced_].direction)
                .dot(along);
        if (closing < 0.0f) {
            meets = std::min(meets, -along.dot(along) / closing);
        }
    }
    return meets;
}

/// A cut corner becomes the points beside it, in loop order.
bool ChamferBuild::rebuildFaces(ModelPlan& plan) {
    std::vector<FaceRebuild::Corner> corners;
    for (u32 f = 0; f < topology_.faceCount(); ++f) {
        if (topology_.isDeleted(FaceId(f))) {
            continue;
        }
        corners.clear();
        bool reshaped = false;
        for (const HalfedgeId h : topology_.fh(FaceId(f))) {
            const u32 v = topology_.from(h).value();
            const u32 source = build_.ordinal(h);
            if (touched_[v] == 0) {
                corners.push_back({newId_[v], source});
                continue;
            }
            reshaped = true;
            // In this face's loop the corner at v sits between the edge it
            // arrives on and the one it leaves on: the arriving edge's point,
            // then the face's own, then the leaving edge's.
            const u32 leaving = Topology::edge(h).value();
            const u32 arriving = Topology::edge(topology_.prev(h)).value();
            const auto inner = pointInFace_.find(pairKey(v, f));
            const auto fromArriving = pointOfEdge_.find(pairKey(v, arriving));
            const auto fromLeaving = pointOfEdge_.find(pairKey(v, leaving));
            const bool both = chosen_[leaving] != 0 && chosen_[arriving] != 0;
            u32 held[3];
            u32 heldCount = 0;
            if (both) {
                if (inner != pointInFace_.end()) {
                    held[heldCount++] = inner->second;
                }
            } else {
                if (fromArriving != pointOfEdge_.end()) {
                    held[heldCount++] = fromArriving->second;
                }
                if (inner != pointInFace_.end()) {
                    held[heldCount++] = inner->second;
                }
                if (fromLeaving != pointOfEdge_.end()) {
                    held[heldCount++] = fromLeaving->second;
                }
            }
            const auto take = [&](u32 id) { corners.push_back({id, source}); };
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
        if (corners.size() < 3) {
            return false; // nothing left of the face
        }
        const u32 slot = build_.addFace(corners, f);
        if (reshaped) {
            // Only what the tool reshaped is re-cut and re-shaded: §3.12's
            // crease rule must not run over a mesh it never touched.
            plan.changedFaces.push_back(slot);
        }
    }
    return true;
}

/// A strip's corners are the points its two side faces put at each end, wound
/// against both of them.
bool ChamferBuild::buildStrips(ModelPlan& plan) {
    const std::span<const u8> seams = mesh_.attributes.get<const u8>(names::kSeam, Domain::Edge);
    for (u32 e = 0; e < topology_.edgeCount(); ++e) {
        if (chosen_[e] == 0) {
            continue;
        }
        const HalfedgeId left = Topology::halfedge(EdgeId(e), 0);
        const HalfedgeId right = Topology::opposite(left);
        const u32 v = topology_.from(left).value();
        const u32 w = topology_.to(left).value();
        const u32 leftFace = topology_.face(left).value();
        const u32 rightFace = topology_.face(right).value();
        const auto put = [&](u32 vertex, u32 face, HalfedgeId here) {
            // What `face` put beside the chamfered edge at `vertex`: its own
            // point when it has one — a face point sits between the selected
            // edge and the other one, and a miter stands for both — else the
            // point on its other edge there.
            if (const auto inner = pointInFace_.find(pairKey(vertex, face));
                inner != pointInFace_.end()) {
                return inner->second;
            }
            const u32 other = topology_.from(here).value() == vertex
                                  ? Topology::edge(topology_.prev(here)).value()
                                  : Topology::edge(topology_.next(here)).value();
            const auto edgePoint = pointOfEdge_.find(pairKey(vertex, other));
            return edgePoint == pointOfEdge_.end() ? kInvalidId : edgePoint->second;
        };
        const u32 loop[4] = {put(w, leftFace, left), put(v, leftFace, left),
                             put(v, rightFace, right), put(w, rightFace, right)};
        for (u32 i = 0; i < 4; ++i) {
            if (loop[i] == kInvalidId) {
                return false; // a side put no point there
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
        if (atW.size() != segments_ + 1 || atV.size() != segments_ + 1) {
            return false; // an end put no chain
        }
        // A seam's strip samples one face on both sides, so the seam ends up on
        // its far long edge and stays crisp (§3.9). Its other corners are not in
        // that face's fan, so they are re-sampled from it by hand (`readSeams`).
        // That face is the lower-numbered side, for the corners copied here and
        // the ones re-sampled alike (CHF-2).
        const bool seam = e < seams.size() && seams[e] != 0;
        const auto sourceAt = [&](u32 j, bool atEndW) {
            const bool leftSide = seam ? leftFace <= rightFace : j * 2 <= segments_;
            // `left` runs v to w and `right` w to v; a corner sits at its
            // halfedge's `from`.
            const HalfedgeId h = leftSide ? (atEndW ? topology_.next(left) : left)
                                          : (atEndW ? right : topology_.next(right));
            return build_.ordinal(h);
        };
        for (u32 k = 0; k < segments_; ++k) {
            if (seam) {
                // Every corner but the two the reading side put itself.
                const u32 own = leftFace <= rightFace ? 0u : segments_;
                SeamRead strip{build_.faceCount(), std::min(leftFace, rightFace), {}};
                for (const u32 j : {k, k + 1}) {
                    if (j != own) {
                        strip.moved.push_back(atV[j]);
                        strip.moved.push_back(atW[j]);
                    }
                }
                seams_.push_back(std::move(strip));
            }
            const FaceRebuild::Corner quad[4] = {{atW[k], sourceAt(k, true)},
                                                 {atV[k], sourceAt(k, false)},
                                                 {atV[k + 1], sourceAt(k + 1, false)},
                                                 {atW[k + 1], sourceAt(k + 1, true)}};
            strips_.push_back(build_.addFace(quad, std::min(leftFace, rightFace)));
            plan.changedFaces.push_back(strips_.back());
        }
    }
    return true;
}

void ChamferBuild::buildPatches(ModelPlan& plan) {
    std::vector<u32> ringed;
    for (const auto& entry : ringOfVertex_) {
        ringed.push_back(entry.first);
    }
    std::sort(ringed.begin(), ringed.end());
    std::vector<FaceRebuild::Corner> corners;
    for (const u32 vertex : ringed) {
        const std::vector<u32>& ring = ringOfVertex_[vertex];
        if (ring.size() < 3) {
            continue;
        }
        const std::vector<HalfedgeId> fan = fanOf(topology_, VertexId(vertex));
        Vector3f outward{0.0f, 0.0f, 0.0f};
        u32 lowest = kInvalidId;
        for (const HalfedgeId h : fan) {
            if (const FaceId face = topology_.face(h); face.valid() && !topology_.isDeleted(face)) {
                outward = outward + faceArea(mesh_, face);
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
            const Placed& point = placed_[id - firstPlaced_];
            shape.push_back(at(point.from) + point.direction);
        }
        if (dotOf(newell(shape), toDouble(outward)) < 0.0) {
            std::reverse(loop.begin(), loop.end());
        }
        // The patch samples the lowest-numbered face around the vertex,
        // extrapolated where it must (§3.9).
        u32 source = kInvalidId;
        if (const HalfedgeId h =
                lowest != kInvalidId ? cornerAt(topology_, FaceId(lowest), vertex) : HalfedgeId();
            h.valid()) {
            source = build_.ordinal(h);
        }
        // A seam through the vertex: the patch's corners are read from that one
        // face, so it lies on its island whole (CHF-5).
        bool seamed = false;
        for (const HalfedgeId h : fan) {
            seamed = seamed || SeamBetween(mesh_, h);
        }
        const auto patch = [&](const std::vector<u32>& ids) {
            corners.clear();
            for (const u32 id : ids) {
                corners.push_back({id, source});
            }
            plan.changedFaces.push_back(
                build_.addFace(corners, lowest == kInvalidId ? 0u : lowest));
            patches_.push_back(plan.changedFaces.back());
            if (seamed && lowest != kInvalidId) {
                seams_.push_back({patches_.back(), lowest, ids});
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
            middle = middle + placed_[id - firstPlaced_].direction;
        }
        const u32 centre = place(vertex, middle * (1.0f / static_cast<f32>(loop.size())));
        for (std::size_t i = 0; i < loop.size(); ++i) {
            patch({loop[i], loop[(i + 1) % loop.size()], centre});
        }
    }
}

bool ChamferBuild::commit(ModelPlan& plan) {
    build_.allowZeroArea(); // the strips and patches open with the amount
    if (!build_.commit(mesh_)) {
        return false;
    }
    std::vector<u32> made;
    for (const Placed& point : placed_) {
        made.push_back(point.id);
    }
    freshGroups(mesh_, sortedUnique(std::move(made))); // each placed point is its own
    Motions motions(mesh_);
    for (const Placed& point : placed_) {
        motions.add(point.id, point.direction);
    }
    motions.into(plan);
    // The strips; or at vertices, which have none, the points and patches made.
    plan.selection.faces = strips_.empty() ? patches_ : strips_;
    if (strips_.empty()) {
        for (const Placed& point : placed_) {
            plan.selection.vertices.push_back(point.id);
        }
        plan.selection.normalise();
    }
    return true;
}

void ChamferBuild::readSeams(ModelPlan& plan) const {
    const Topology& built = std::as_const(mesh_).topology();
    for (const SeamRead& seam : seams_) {
        if (seam.slot >= built.faceCount() || built.isDeleted(FaceId(seam.slot)) ||
            seam.source >= built.faceCount()) {
            continue;
        }
        Resample resample;
        resample.source = CapturePolygon(mesh_, FaceId(seam.source));
        for (const HalfedgeId h : built.fh(FaceId(seam.slot))) {
            const u32 vertex = built.from(h).value();
            if (std::find(seam.moved.begin(), seam.moved.end(), vertex) != seam.moved.end()) {
                resample.targetCorners.push_back(h);
            }
        }
        if (!resample.targetCorners.empty()) {
            plan.resamples.push_back(std::move(resample)); // its skin stays its point's
        }
    }
}

/// Chamfer itself (§3.9), stage by stage; with @p patched off each cut vertex
/// leaves a hole.
ModelPlan chamferAt(ToolScope& tool, const PointTable& points, const std::vector<u8>& chosen,
                    const std::vector<u8>& touched, u32 count, const ChamferParams& params,
                    bool patched) {
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    ChamferBuild chamfer(mesh, points, chosen, touched, params);
    chamfer.placePoints();
    const f32 meets = chamfer.meetingAmount();
    if (!chamfer.rebuildFaces(plan) || !chamfer.buildStrips(plan)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    if (patched) {
        chamfer.buildPatches(plan);
    }
    if (!chamfer.commit(plan)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    touchFaces(mesh, plan);
    plan.changed = count;
    plan.amountMin = 0.0f; // Q4: a negative chamfer turns the strip inside out; Max stops at 0
    AmountRange(mesh, plan);
    plan.amountMax = std::min(plan.amountMax, meets * kShortOfCollapse);
    plan.unchangedAtZero = tool.before(); // Q3: at 0 a chamfer changes nothing
    resampleAtHalf(mesh, plan, {}, StillMotions::Resample);
    chamfer.readSeams(plan);
    return tool.done();
}

} // namespace

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
