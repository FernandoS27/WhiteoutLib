// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/inset.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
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
#include "face_rebuild.h"
#include "kit.h"
#include "regions.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using modellingdetail::copiesOf;
using modellingdetail::cornerAngle;
using modellingdetail::faceArea;
using modellingdetail::FaceRebuild;
using modellingdetail::freshGroups;
using modellingdetail::Grown;
using modellingdetail::kMaxCornerSegments;
using modellingdetail::membersOfPoint;
using modellingdetail::miterOf;
using modellingdetail::Motions;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::RegionBuild;
using modellingdetail::resampleAtHalf;
using modellingdetail::shellFactor;
using modellingdetail::sortedUnique;
using modellingdetail::tableFor;
using modellingdetail::ToolScope;
using modellingdetail::touchFaces;
using modellingdetail::unitOr;
using modellingdetail::useAt;

/// How far an inset corner may reach per unit of amount: past this the two
/// edges have folded back on each other and the miter is meaningless.
constexpr f32 kInsetReach = 50.0f;

/// Inset's stages (§3.8) and what they share: the regions' rings, and one
/// corner per copy -- an inner vertex of a ring -- that its motion is aimed
/// from.
class InsetBuild {
public:
    InsetBuild(Mesh& mesh, const PointTable& points, const std::vector<u32>& chosen,
               const InsetParams& params, ModelPlan& plan);

    /// Each copy's corner: its fan, the two ring edges that end it, and a hole
    /// edge it keeps to.
    void gatherCorners();
    /// A crack's twins are one point (Q5): their copies are one corner of the
    /// ring, each twin bringing the ring edge on its own side, so both move to
    /// the one miter (INS-1).
    void mergeCrackTwins();
    /// Rounded corners: each arc's points, grown into its face and wall.
    void roundCorners(ModelPlan& plan);
    /// Depth: each point's lift.
    void liftPoints();
    /// Outset: each point of the old ring, seen from the faces beyond it.
    void gatherOutward();
    /// The rebuild, then each new point's merge group and every motion. False
    /// when the rebuild fails.
    bool commit(ModelPlan& plan);
    /// The regions inset, and the ones left (INS-5).
    void count(ModelPlan& plan) const;
    /// How far each lifted vertex was raised, for the resample.
    const std::unordered_map<u32, Vector3f>& raisedBy() const {
        return raisedBy_;
    }

private:
    /// One inner vertex: its fan's normal, the two boundary edges that end the
    /// fan, and where its faces lie, which is the side it moves to.
    struct Corner {
        Vector3f normal{0.0f, 0.0f, 0.0f}; ///< The fan's, area weighted.
        Vector3f first{0.0f, 0.0f, 0.0f};  ///< Its two boundary edges, as their
        Vector3f second{0.0f, 0.0f, 0.0f}; ///< halfedges run inside the region.
        u32 edges = 0;
        u32 from = kInvalidId;
        u32 region = kInvalidId;
        Vector3f slide{0.0f, 0.0f, 0.0f}; ///< A kept hole edge, away from the corner.
        u32 slides = 0;
        u32 fan = 0;          ///< Region faces round it.
        bool joined = false;  ///< A crack's twins share it.
        u32 arc = kInvalidId; ///< Its rounded corner, if it has one.
    };
    /// A convex corner of one face, both its edges on the ring, becomes an arc
    /// of the amount's radius about the point 2m in from it, m its miter:
    /// T_k = v + amount (2m - slerp(nIn, nOut, k/S)). T_0 is the copy, the face
    /// runs through T_0..T_S, the wall leaving the corner ends at T_S, and a fan
    /// of triangles fills between them and the corner.
    struct Arc {
        u32 copy = kInvalidId;
        u32 face = kInvalidId;
        u32 wall = kInvalidId;
        std::vector<u32> made;            ///< T_1 .. T_S.
        std::vector<Vector3f> directions; ///< T_0 .. T_S.
    };
    /// Outset: a point of the old ring, which moves instead, out over the faces
    /// beyond it, with every vertex of it; the copies keep the faces' size.
    struct Outward {
        Corner corner;
        std::vector<u32> movers;
    };

    Vector3f at(u32 vertex) const {
        return vertex < places_.size() ? places_[vertex] : Vector3f{0.0f, 0.0f, 0.0f};
    }
    std::optional<Vector3f> aim(const Corner& corner, f32 side) const;
    std::optional<Arc> arcAt(u32 face, HalfedgeId h, const Corner& corner, u32 wall);
    Vector3f liftOf(u32 region, u32 vertex) const;

    Mesh& mesh_;
    const PointTable& points_;
    const InsetParams& params_;
    const bool outset_;
    const bool lifted_;
    const u32 rounding_;
    const Topology& topology_; ///< The mesh as it was, until `commit`.
    const std::span<const Vector3f> places_;
    RegionBuild region_;
    /// Read after the rebuild too, for the old vertices, whose ids it keeps.
    const PointTable& table_;
    const std::vector<Grown> rings_;
    std::unordered_map<u32, Corner> corners_; ///< Keyed by copy.
    std::vector<Arc> arcs_;
    std::map<std::pair<u32, u32>, Vector3f> liftAt_; ///< (region, point) -> its lift
    std::map<u32, Outward> outward_;                 ///< By point.
    std::unordered_map<u32, Vector3f> raisedBy_;
};

InsetBuild::InsetBuild(Mesh& mesh, const PointTable& points, const std::vector<u32>& chosen,
                       const InsetParams& params, ModelPlan& plan)
    : mesh_(mesh), points_(points), params_(params), outset_(params.outset),
      lifted_(params.depth != 0.0f),
      rounding_(params.outset ? 0u : std::min(params.cornerSegments, kMaxCornerSegments)),
      topology_(std::as_const(mesh).topology()), places_(positionsOf(mesh)),
      region_(mesh, points, chosen, params.type == InsetType::ByPolygon && !outset_),
      table_(tableFor(points, topology_.vertexCount())),
      // Past a hole there is nothing for an outset to give way to.
      rings_(region_.growRings(plan, {}, 1, params.borders && !outset_)) {}

void InsetBuild::gatherCorners() {
    for (u32 r = 0; r < region_.regions.size(); ++r) {
        const Grown& grown = rings_[r];
        for (const u32 f : region_.regions[r]) {
            const Vector3f area = faceArea(mesh_, FaceId(f));
            for (const HalfedgeId h : topology_.fh(FaceId(f))) {
                const u32 v = topology_.from(h).value();
                const u32 copy = useAt(grown, v, f);
                if (copy == v) {
                    continue; // inside the region: it stays where it is
                }
                Corner& corner = corners_[copy];
                corner.from = v;
                corner.region = r;
                corner.normal = corner.normal + area;
                ++corner.fan;
            }
        }
        for (const HalfedgeId h : grown.boundary) {
            const u32 f = topology_.face(h).value();
            const u32 from = topology_.from(h).value();
            const u32 to = topology_.to(h).value();
            // The edge as its halfedge runs inside the region: both of its ends
            // record the same vector, so the miter has the face's own sense of
            // which side the material is on.
            const Vector3f along = at(to) - at(from);
            for (const u32 vertex : {from, to}) {
                const auto found = corners_.find(useAt(grown, vertex, f));
                if (found == corners_.end()) {
                    continue;
                }
                if (found->second.edges++ == 0) {
                    found->second.first = along;
                } else {
                    found->second.second = along;
                }
            }
        }
        for (const HalfedgeId h : grown.holes) {
            const u32 f = topology_.face(h).value();
            const u32 ends[2] = {topology_.from(h).value(), topology_.to(h).value()};
            for (u32 e = 0; e < 2; ++e) {
                const auto found = corners_.find(useAt(grown, ends[e], f));
                if (found != corners_.end() && found->second.slides++ == 0) {
                    found->second.slide = at(ends[1 - e]) - at(ends[e]);
                }
            }
        }
    }
}

void InsetBuild::mergeCrackTwins() {
    std::map<std::pair<u32, u32>, std::vector<u32>> byPoint; // (region, point) -> copies
    for (const auto& [copy, corner] : corners_) {
        byPoint[{corner.region, pointOf(table_, corner.from)}].push_back(copy);
    }
    for (const auto& [key, copies] : byPoint) {
        if (copies.size() < 2) {
            continue;
        }
        Corner joined;
        for (const u32 copy : copies) {
            const Corner& one = corners_[copy];
            joined.normal = joined.normal + one.normal;
            for (u32 k = 0; k < one.edges && k < 2; ++k) {
                const Vector3f along = k == 0 ? one.first : one.second;
                (joined.edges++ == 0 ? joined.first : joined.second) = along;
            }
            if (one.slides != 0 && joined.slides == 0) {
                joined.slide = one.slide;
            }
            joined.slides += one.slides;
        }
        for (const u32 copy : copies) {
            Corner& one = corners_[copy];
            one.normal = joined.normal;
            one.first = joined.first;
            one.second = joined.second;
            one.edges = joined.edges;
            one.slide = joined.slide;
            one.slides = joined.slides;
            one.joined = true;
        }
    }
}

/// A corner's way per unit of amount: the miter of its two ring edges, or
/// along the hole edge it keeps to. An outset (@p side -1) reads the ring's
/// edges from the faces beyond it.
std::optional<Vector3f> InsetBuild::aim(const Corner& corner, f32 side) const {
    const Vector3f zero{0.0f, 0.0f, 0.0f};
    const Vector3f normal = unitOr(corner.normal, Vector3f{0.0f, 0.0f, 1.0f});
    if (corner.edges >= 2) {
        // Each boundary edge's inward normal, in the fan's plane: the material
        // is to the left of a halfedge inside the region.
        const Vector3f first = unitOr(cross(normal, corner.first * side), zero);
        const Vector3f second = unitOr(cross(normal, corner.second * side), zero);
        Vector3f direction;
        if (params_.even) {
            // Blender's even offset is the miter of the two: (n1 + n2) / (1 + n1.n2)
            // lands exactly `amount` from both edges, which is 1 / sin(half the
            // corner) as fast, and it turns the right way at a reflex corner
            // without being told which way that is.
            const std::optional<Vector3f> miter = miterOf(first, second, 1e-6f);
            direction =
                miter ? *miter
                      : unitOr(first + second, cross(normal, corner.first * side)) * kInsetReach;
            if (direction.length() > kInsetReach) {
                // Two edges that fold right back on each other would send their
                // corner to infinity: a needle reaches far, not for ever.
                direction = unitOr(direction, zero) * kInsetReach;
            }
        } else {
            direction = unitOr(first + second, first);
        }
        return params_.relative
                   ? direction * ((corner.first.length() + corner.second.length()) * 0.5f)
                   : direction;
    }
    if (corner.edges == 1 && corner.slides != 0) {
        // Along the kept edge, even: as fast as keeps it the amount off the
        // ring edge.
        const Vector3f inward = unitOr(cross(normal, corner.first * side), zero);
        const Vector3f along = unitOr(corner.slide, zero);
        const f32 across = along.dot(inward);
        const f32 speed = !params_.even                 ? 1.0f
                          : across > 1.0f / kInsetReach ? 1.0f / across
                                                        : kInsetReach;
        return params_.relative
                   ? along * (speed * (corner.first.length() + corner.slide.length()) * 0.5f)
                   : along * speed;
    }
    return std::nullopt; // a fan the boundary did not close: nothing to offset
}

void InsetBuild::roundCorners(ModelPlan& plan) {
    for (u32 r = 0; r < region_.regions.size() && rounding_ > 0; ++r) {
        const Grown& grown = rings_[r];
        std::unordered_map<u32, u32> wallOn; // ring halfedge -> its wall
        for (std::size_t i = 0; i < grown.boundary.size() && i < grown.walls.size(); ++i) {
            wallOn[grown.boundary[i].value()] = grown.walls[i];
        }
        for (const u32 f : region_.regions[r]) {
            for (const HalfedgeId h : topology_.fh(FaceId(f))) {
                const auto found = corners_.find(useAt(grown, topology_.from(h).value(), f));
                if (found == corners_.end()) {
                    continue;
                }
                Corner& corner = found->second;
                const auto wall = wallOn.find(h.value());
                if (corner.fan != 1 || corner.edges != 2 || corner.slides != 0 || corner.joined ||
                    wall == wallOn.end() || wall->second == kInvalidId ||
                    !wallOn.count(topology_.prev(h).value())) {
                    continue;
                }
                std::optional<Arc> arc = arcAt(f, h, corner, wall->second);
                if (!arc) {
                    continue;
                }
                arc->copy = found->first;
                corner.arc = static_cast<u32>(arcs_.size());
                arcs_.push_back(std::move(*arc));
            }
        }
    }
    if (arcs_.empty()) {
        return;
    }
    std::vector<FaceRebuild::Loop> loops = region_.build.unpack();
    std::vector<u32> sources; // of the triangles past them
    for (const Arc& arc : arcs_) {
        FaceRebuild::Loop& loop = loops[arc.face];
        const auto slot =
            std::find_if(loop.begin(), loop.end(),
                         [&](const FaceRebuild::Corner& one) { return one.vertex == arc.copy; });
        if (slot == loop.end()) {
            continue;
        }
        const u32 source = slot->source;
        FaceRebuild::Loop run;
        for (const u32 t : arc.made) {
            run.push_back({t, source});
        }
        loop.insert(slot + 1, run.begin(), run.end());
        for (FaceRebuild::Corner& one : loops[arc.wall]) {
            if (one.vertex == arc.copy) {
                one.vertex = arc.made.back();
            }
        }
        const u32 vertex = region_.build.vertexSource(arc.copy);
        u32 previous = arc.copy;
        for (const u32 t : arc.made) {
            plan.changedFaces.push_back(static_cast<u32>(loops.size()));
            loops.push_back({{vertex, source}, {t, source}, {previous, source}});
            sources.push_back(arc.face);
            previous = t;
        }
    }
    region_.build.repack(loops, sources);
}

/// The arc of @p corner, where @p face's halfedge @p h leaves it onto the
/// ring and its @p wall; none at a reflex corner, straight on, or a needle.
std::optional<InsetBuild::Arc> InsetBuild::arcAt(u32 face, HalfedgeId h, const Corner& corner,
                                                 u32 wall) {
    const Vector3f zero{0.0f, 0.0f, 0.0f};
    const u32 v = topology_.from(h).value();
    const Vector3f normal = unitOr(corner.normal, Vector3f{0.0f, 0.0f, 1.0f});
    const Vector3f alongIn = at(v) - at(topology_.from(topology_.prev(h)).value());
    const Vector3f alongOut = at(topology_.to(h).value()) - at(v);
    const Vector3f nIn = unitOr(cross(normal, alongIn), zero);
    const Vector3f nOut = unitOr(cross(normal, alongOut), zero);
    const f32 turn = nIn.dot(nOut);
    if (cross(alongIn, alongOut).dot(normal) <= 0.0f || turn > 0.9998f || turn < -0.999f) {
        return std::nullopt;
    }
    const Vector3f miter = miterOf(nIn, nOut, 0.0f).value_or(zero); // turn > -0.999
    if (miter.length() * 2.0f > kInsetReach) {
        return std::nullopt;
    }
    const f32 sweep = std::acos(std::clamp(turn, -1.0f, 1.0f));
    const f32 scale = params_.relative ? (alongIn.length() + alongOut.length()) * 0.5f : 1.0f;
    Arc arc;
    arc.face = face;
    arc.wall = wall;
    for (u32 k = 0; k <= rounding_; ++k) {
        const f32 s = static_cast<f32>(k) / static_cast<f32>(rounding_);
        const Vector3f swing = (nIn * std::sin((1.0f - s) * sweep) + nOut * std::sin(s * sweep)) *
                               (1.0f / std::sin(sweep));
        arc.directions.push_back((miter * 2.0f - swing) * scale);
        if (k > 0) {
            arc.made.push_back(region_.build.addVertex(v));
        }
    }
    return arc;
}

/// The inner faces raised along the mean of the region's normals at each
/// point, by the shell factor when even, so each stands the depth off its old
/// plane.
void InsetBuild::liftPoints() {
    if (!lifted_) {
        return;
    }
    const Vector3f zero{0.0f, 0.0f, 0.0f};
    std::map<std::pair<u32, u32>, std::vector<std::pair<Vector3f, f32>>> shells;
    for (u32 r = 0; r < region_.regions.size(); ++r) {
        for (const u32 f : region_.regions[r]) {
            const Vector3f area = faceArea(mesh_, FaceId(f));
            const Vector3f unit = unitOr(area, zero);
            for (const HalfedgeId h : topology_.fh(FaceId(f))) {
                const std::pair<u32, u32> key{r, pointOf(table_, topology_.from(h).value())};
                liftAt_[key] = liftAt_[key] + area;
                if (params_.even) {
                    shells[key].push_back({unit, cornerAngle(topology_, places_, h)});
                }
            }
        }
    }
    for (auto& [key, lift] : liftAt_) {
        const Vector3f normal = unitOr(lift, zero);
        const auto shell = shells.find(key);
        lift = normal * (params_.depth *
                         (shell == shells.end() ? 1.0f : shellFactor(normal, shell->second)));
    }
}

Vector3f InsetBuild::liftOf(u32 region, u32 vertex) const {
    const auto found = liftAt_.find({region, pointOf(table_, vertex)});
    return found == liftAt_.end() ? Vector3f{0.0f, 0.0f, 0.0f} : found->second;
}

void InsetBuild::gatherOutward() {
    if (!outset_) {
        return;
    }
    std::vector<u32> inside;
    for (const Grown& grown : rings_) {
        inside.insert(inside.end(), grown.inside.begin(), grown.inside.end());
    }
    inside = sortedUnique(std::move(inside));
    for (const Grown& grown : rings_) {
        for (const HalfedgeId h : grown.boundary) {
            const u32 from = topology_.from(h).value();
            const u32 to = topology_.to(h).value();
            const Vector3f along = at(to) - at(from);
            for (const u32 vertex : {from, to}) {
                Corner& corner = outward_[pointOf(table_, vertex)].corner;
                corner.from = vertex;
                (corner.edges++ == 0 ? corner.first : corner.second) = along;
            }
        }
    }
    for (auto& [point, beyond] : outward_) {
        Corner& corner = beyond.corner;
        for (const u32 u : membersOfPoint(mesh_, points_, corner.from)) {
            if (!std::binary_search(inside.begin(), inside.end(), u)) {
                beyond.movers.push_back(u);
            }
            for (const HalfedgeId h : topology_.voh(VertexId(u))) {
                const FaceId g = topology_.face(h);
                if (g.valid() && region_.regionOf[g.value()] == kInvalidId) {
                    corner.normal = corner.normal + faceArea(mesh_, g);
                }
                const EdgeId e = Topology::edge(h);
                if (!topology_.isBoundary(e) || !region_.twins.of(e.value()).empty()) {
                    continue;
                }
                const FaceId side = g.valid() ? g : topology_.face(Topology::opposite(h));
                if (side.valid() && region_.regionOf[side.value()] == kInvalidId &&
                    corner.slides++ == 0) {
                    corner.slide = at(topology_.to(h).value()) - at(u);
                }
            }
        }
    }
}

bool InsetBuild::commit(ModelPlan& plan) {
    region_.build.allowZeroArea(); // the ring has none until the amount opens it
    if (!region_.build.commit(mesh_)) {
        return false;
    }
    const Vector3f zero{0.0f, 0.0f, 0.0f};
    std::vector<u32> made = copiesOf(rings_); // the ring's inner vertices are their own points
    for (const Arc& arc : arcs_) {
        made.insert(made.end(), arc.made.begin(), arc.made.end());
    }
    freshGroups(mesh_, made);
    Motions motions(mesh_);
    // A lifted motion's base is off the surface; the resample, which reads the
    // surface below, is told by how much.
    const auto push = [&](u32 vertex, const Vector3f& direction, const Vector3f& lift) {
        if (!lifted_) {
            motions.add(vertex, direction);
            return;
        }
        motions.addFrom(vertex, motions.placeOf(vertex) + lift, direction);
        raisedBy_[vertex] = lift;
    };
    for (const auto& [copy, corner] : corners_) {
        const Vector3f lift = lifted_ ? liftOf(corner.region, corner.from) : zero;
        if (corner.arc != kInvalidId) {
            const Arc& arc = arcs_[corner.arc];
            push(copy, arc.directions[0], lift);
            for (std::size_t k = 0; k < arc.made.size(); ++k) {
                push(arc.made[k], arc.directions[k + 1], lift);
            }
            continue;
        }
        const std::optional<Vector3f> way = outset_ ? std::nullopt : aim(corner, 1.0f);
        if (way || lifted_) {
            push(copy, way.value_or(zero), lift);
        }
    }
    for (const auto& [point, beyond] : outward_) {
        const std::optional<Vector3f> way =
            beyond.corner.edges <= 2 ? aim(beyond.corner, -1.0f) : std::nullopt;
        if (!way) {
            continue; // pinched between two regions, or no edge to run along
        }
        for (const u32 u : beyond.movers) {
            push(u, *way, zero);
        }
    }
    if (lifted_) {
        for (u32 r = 0; r < rings_.size(); ++r) {
            for (const u32 v : rings_[r].inside) {
                push(v, zero, liftOf(r, v));
            }
        }
    }
    motions.into(plan);
    return true;
}

/// A region with no border (a whole closed mesh) has nothing to inset from:
/// it is counted as left, not as done (INS-5).
void InsetBuild::count(ModelPlan& plan) const {
    for (u32 r = 0; r < region_.regions.size(); ++r) {
        (rings_[r].boundary.empty() ? plan.kept : plan.changed) +=
            static_cast<u32>(region_.regions[r].size());
    }
}

} // namespace

ModelPlan PlanInset(Mesh& handed, const PointTable& points, const ElementSet& faces,
                    const InsetParams& params) {
    ToolScope tool(handed);
    const std::vector<u32> chosen = tool.faces(faces.faces);
    if (tool.refused()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    InsetBuild inset(mesh, points, chosen, params, plan);
    inset.gatherCorners();
    inset.mergeCrackTwins();
    inset.roundCorners(plan);
    inset.liftPoints();
    inset.gatherOutward();
    if (!inset.commit(plan)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    touchFaces(mesh, plan);
    inset.count(plan);
    plan.amountMin = 0.0f; // Q4: below 0 the ring folds over its neighbours; Max stops there too
    AmountRange(mesh, plan);
    // The texture and the binding stay on the surface, sampled where the
    // clamped range would end.
    resampleAtHalf(mesh, plan, inset.raisedBy());
    if (!params.clamp) {
        plan.amountMax = FLT_MAX;
    }
    if (params.depth != 0.0f) {
        ApplyAmount(mesh, plan, 0.0f); // the bases are off the old surface
    }
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
