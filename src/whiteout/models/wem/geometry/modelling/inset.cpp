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
#include "kit.h"
#include "regions.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using detail::RebuildMapping;
using modellingdetail::copiesOf;
using modellingdetail::cornerAngle;
using modellingdetail::cornerBases;
using modellingdetail::cornerOrdinals;
using modellingdetail::faceArea;
using modellingdetail::freshGroups;
using modellingdetail::Grown;
using modellingdetail::growRings;
using modellingdetail::joined;
using modellingdetail::kMaxCornerSegments;
using modellingdetail::membersOfPoint;
using modellingdetail::miterOf;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::regionsOf;
using modellingdetail::resamplesAt;
using modellingdetail::shellFactor;
using modellingdetail::sortedUnique;
using modellingdetail::tableFor;
using modellingdetail::ToolScope;
using modellingdetail::touchFaces;
using modellingdetail::Twins;
using modellingdetail::unitOr;
using modellingdetail::useAt;

} // namespace

/// How far an inset corner may reach per unit of amount: past this the two
/// edges have folded back on each other and the miter is meaningless.
constexpr f32 kInsetReach = 50.0f;

ModelPlan PlanInset(Mesh& mesh, const PointTable& points, const ElementSet& faces, InsetType type) {
    InsetParams params;
    params.type = type;
    return PlanInset(mesh, points, faces, params);
}

ModelPlan PlanInset(Mesh& handed, const PointTable& points, const ElementSet& faces,
                    const InsetParams& params) {
    const bool outset = params.outset;
    const bool borders = params.borders && !outset; // past a hole there is nothing to give way
    const u32 rounding = outset ? 0u : std::min(params.cornerSegments, kMaxCornerSegments);
    const bool lifted = params.depth != 0.0f;
    const Vector3f zero{0.0f, 0.0f, 0.0f};
    ToolScope tool(handed);
    const std::vector<u32> chosen = tool.faces(faces.faces);
    if (tool.refused()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    const Topology& topology = tool.topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    const Twins twins(mesh, points);
    const std::vector<std::vector<u32>> regions =
        regionsOf(mesh, twins, chosen, params.type == InsetType::ByPolygon && !outset);
    std::vector<u32> regionOf(topology.faceCount(), kInvalidId);
    for (u32 r = 0; r < regions.size(); ++r) {
        for (const u32 f : regions[r]) {
            regionOf[f] = r;
        }
    }
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(mesh);
    const std::unordered_map<u32, u32> ordinalOf = cornerOrdinals(snapshot);
    detail::RebuildMapping mapping = detail::identityMapping(mesh);
    const std::vector<u32> base = cornerBases(mapping.faces);
    const std::vector<u8> nothingPinned;
    const std::vector<Grown> rings = growRings(mesh, twins, regions, regionOf, ordinalOf, base,
                                               mapping, plan, nothingPinned, 1, borders);
    // Read after the rebuild too, for the old vertices, whose ids it keeps.
    const PointTable& table = tableFor(points, topology.vertexCount());
    // Each copy is one inner vertex: its fan's normal, the two boundary edges
    // that end the fan, the angle the fan turns through, and where its faces
    // lie, which is the side it moves to.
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
    std::unordered_map<u32, Corner> corners;
    const auto at = [&](u32 vertex) {
        return vertex < places.size() ? places[vertex] : Vector3f{0.0f, 0.0f, 0.0f};
    };
    for (u32 r = 0; r < regions.size(); ++r) {
        const Grown& grown = rings[r];
        for (const u32 f : regions[r]) {
            const Vector3f area = faceArea(mesh, FaceId(f));
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                const u32 v = topology.from(h).value();
                const u32 copy = useAt(grown, v, f);
                if (copy == v) {
                    continue; // inside the region: it stays where it is
                }
                Corner& corner = corners[copy];
                corner.from = v;
                corner.region = r;
                corner.normal = corner.normal + area;
                ++corner.fan;
            }
        }
        for (const HalfedgeId h : grown.boundary) {
            const u32 f = topology.face(h).value();
            const u32 from = topology.from(h).value();
            const u32 to = topology.to(h).value();
            // The edge as its halfedge runs inside the region: both of its ends
            // record the same vector, so the miter below has the face's own
            // sense of which side the material is on.
            const Vector3f along = at(to) - at(from);
            for (const u32 vertex : {from, to}) {
                const auto found = corners.find(useAt(grown, vertex, f));
                if (found == corners.end()) {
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
            const u32 f = topology.face(h).value();
            const u32 ends[2] = {topology.from(h).value(), topology.to(h).value()};
            for (u32 e = 0; e < 2; ++e) {
                const auto found = corners.find(useAt(grown, ends[e], f));
                if (found != corners.end() && found->second.slides++ == 0) {
                    found->second.slide = at(ends[1 - e]) - at(ends[e]);
                }
            }
        }
    }
    // A crack's twins are one point (Q5): their copies are one corner of the
    // ring, each twin bringing the boundary edge on its own side, so both move
    // to the one miter (INS-1).
    {
        std::map<std::pair<u32, u32>, std::vector<u32>> byPoint; // (region, point) -> copies
        for (const auto& [copy, corner] : corners) {
            byPoint[{corner.region, pointOf(table, corner.from)}].push_back(copy);
        }
        for (const auto& [key, copies] : byPoint) {
            if (copies.size() < 2) {
                continue;
            }
            Corner joined;
            for (const u32 copy : copies) {
                const Corner& one = corners[copy];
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
                Corner& one = corners[copy];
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
    // A corner's way per unit of amount: the miter of its two ring edges, or
    // along the hole edge it keeps to. An outset (@p side -1) reads the ring's
    // edges from the faces beyond it.
    const auto aimOf = [&](const Corner& corner, f32 side) -> std::optional<Vector3f> {
        const Vector3f normal = unitOr(corner.normal, Vector3f{0.0f, 0.0f, 1.0f});
        if (corner.edges >= 2) {
            // Each boundary edge's inward normal, in the fan's plane: the material
            // is to the left of a halfedge inside the region.
            const Vector3f first = unitOr(cross(normal, corner.first * side), zero);
            const Vector3f second = unitOr(cross(normal, corner.second * side), zero);
            Vector3f direction;
            if (params.even) {
                // Blender's even offset is the miter of the two: (n1 + n2) / (1 + n1.n2)
                // lands exactly `amount` from both edges, which is 1 / sin(half the
                // corner) as fast, and it turns the right way at a reflex corner
                // without being told which way that is.
                const std::optional<Vector3f> miter = miterOf(first, second, 1e-6f);
                direction = miter ? *miter
                                  : unitOr(first + second, cross(normal, corner.first * side)) *
                                        kInsetReach;
                if (direction.length() > kInsetReach) {
                    // Two edges that fold right back on each other would send their
                    // corner to infinity: a needle reaches far, not for ever.
                    direction = unitOr(direction, zero) * kInsetReach;
                }
            } else {
                direction = unitOr(first + second, first);
            }
            return params.relative
                       ? direction * ((corner.first.length() + corner.second.length()) * 0.5f)
                       : direction;
        }
        if (corner.edges == 1 && corner.slides != 0) {
            // Along the kept edge, even: as fast as keeps it the amount off the
            // ring edge.
            const Vector3f inward = unitOr(cross(normal, corner.first * side), zero);
            const Vector3f along = unitOr(corner.slide, zero);
            const f32 across = along.dot(inward);
            const f32 speed = !params.even                  ? 1.0f
                              : across > 1.0f / kInsetReach ? 1.0f / across
                                                            : kInsetReach;
            return params.relative
                       ? along * (speed * (corner.first.length() + corner.slide.length()) * 0.5f)
                       : along * speed;
        }
        return std::nullopt; // a fan the boundary did not close: nothing to offset
    };
    // Rounded corners: a convex corner of one face, both its edges on the
    // ring, becomes an arc of the amount's radius about the point 2m in from
    // it, m its miter: T_k = v + amount (2m - slerp(nIn, nOut, k/S)). T_0 is
    // the copy, the face runs through T_0..T_S, the wall leaving the corner
    // ends at T_S, and a fan of triangles fills between them and the corner.
    struct Arc {
        u32 copy = kInvalidId;
        u32 face = kInvalidId;
        u32 wall = kInvalidId;
        std::vector<u32> made;            ///< T_1 .. T_S.
        std::vector<Vector3f> directions; ///< T_0 .. T_S.
    };
    std::vector<Arc> arcs;
    for (u32 r = 0; r < regions.size() && rounding > 0; ++r) {
        const Grown& grown = rings[r];
        std::unordered_map<u32, u32> wallOn; // ring halfedge -> its wall
        for (std::size_t i = 0; i < grown.boundary.size() && i < grown.walls.size(); ++i) {
            wallOn[grown.boundary[i].value()] = grown.walls[i];
        }
        for (const u32 f : regions[r]) {
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                const u32 v = topology.from(h).value();
                const auto found = corners.find(useAt(grown, v, f));
                if (found == corners.end()) {
                    continue;
                }
                Corner& corner = found->second;
                const HalfedgeId in = topology.prev(h);
                const auto wall = wallOn.find(h.value());
                if (corner.fan != 1 || corner.edges != 2 || corner.slides != 0 || corner.joined ||
                    wall == wallOn.end() || wall->second == kInvalidId ||
                    !wallOn.count(in.value())) {
                    continue;
                }
                const Vector3f normal = unitOr(corner.normal, Vector3f{0.0f, 0.0f, 1.0f});
                const Vector3f alongIn = at(v) - at(topology.from(in).value());
                const Vector3f alongOut = at(topology.to(h).value()) - at(v);
                const Vector3f nIn = unitOr(cross(normal, alongIn), zero);
                const Vector3f nOut = unitOr(cross(normal, alongOut), zero);
                const f32 turn = nIn.dot(nOut);
                if (cross(alongIn, alongOut).dot(normal) <= 0.0f || turn > 0.9998f ||
                    turn < -0.999f) {
                    continue; // reflex, straight on, or a needle
                }
                const Vector3f miter = miterOf(nIn, nOut, 0.0f).value_or(zero); // turn > -0.999
                if (miter.length() * 2.0f > kInsetReach) {
                    continue;
                }
                const f32 sweep = std::acos(std::clamp(turn, -1.0f, 1.0f));
                const f32 scale =
                    params.relative ? (alongIn.length() + alongOut.length()) * 0.5f : 1.0f;
                Arc arc;
                arc.copy = found->first;
                arc.face = f;
                arc.wall = wall->second;
                for (u32 k = 0; k <= rounding; ++k) {
                    const f32 s = static_cast<f32>(k) / static_cast<f32>(rounding);
                    const Vector3f swing =
                        (nIn * std::sin((1.0f - s) * sweep) + nOut * std::sin(s * sweep)) *
                        (1.0f / std::sin(sweep));
                    arc.directions.push_back((miter * 2.0f - swing) * scale);
                    if (k > 0) {
                        arc.made.push_back(static_cast<u32>(mapping.vertexSource.size()));
                        mapping.vertexSource.push_back(v);
                    }
                }
                corner.arc = static_cast<u32>(arcs.size());
                arcs.push_back(std::move(arc));
            }
        }
    }
    if (!arcs.empty()) {
        std::vector<std::vector<std::pair<u32, u32>>> loops(
            mapping.faces.faceCount()); // (vertex, source)
        std::size_t c = 0;
        for (std::size_t f = 0; f < loops.size(); ++f) {
            for (u32 k = 0; k < mapping.faces.faceValence[f]; ++k, ++c) {
                loops[f].push_back({mapping.faces.cornerVertex[c], mapping.cornerSource[c]});
            }
        }
        for (const Arc& arc : arcs) {
            std::vector<std::pair<u32, u32>>& loop = loops[arc.face];
            const auto slot =
                std::find_if(loop.begin(), loop.end(),
                             [&](const std::pair<u32, u32>& one) { return one.first == arc.copy; });
            if (slot == loop.end()) {
                continue;
            }
            const u32 source = slot->second;
            std::vector<std::pair<u32, u32>> run;
            for (const u32 t : arc.made) {
                run.push_back({t, source});
            }
            loop.insert(slot + 1, run.begin(), run.end());
            for (std::pair<u32, u32>& one : loops[arc.wall]) {
                if (one.first == arc.copy) {
                    one.first = arc.made.back();
                }
            }
            const u32 vertex = mapping.vertexSource[arc.copy];
            u32 previous = arc.copy;
            for (const u32 t : arc.made) {
                plan.changedFaces.push_back(static_cast<u32>(loops.size()));
                loops.push_back({{vertex, source}, {t, source}, {previous, source}});
                mapping.faceSource.push_back(arc.face);
                previous = t;
            }
        }
        mapping.faces.faceValence.clear();
        mapping.faces.cornerVertex.clear();
        mapping.cornerSource.clear();
        for (const std::vector<std::pair<u32, u32>>& loop : loops) {
            mapping.faces.faceValence.push_back(static_cast<u32>(loop.size()));
            for (const auto& [vertex, source] : loop) {
                mapping.faces.cornerVertex.push_back(vertex);
                mapping.cornerSource.push_back(source);
            }
        }
    }
    // Depth: the inner faces raised along the mean of the region's normals at
    // each point, by the shell factor when even, so each stands the depth off
    // its old plane.
    std::map<std::pair<u32, u32>, Vector3f> liftAt; // (region, point) -> its lift
    if (lifted) {
        std::map<std::pair<u32, u32>, std::vector<std::pair<Vector3f, f32>>> shells;
        for (u32 r = 0; r < regions.size(); ++r) {
            for (const u32 f : regions[r]) {
                const Vector3f area = faceArea(mesh, FaceId(f));
                const Vector3f unit = unitOr(area, zero);
                for (const HalfedgeId h : topology.fh(FaceId(f))) {
                    const std::pair<u32, u32> key{r, pointOf(table, topology.from(h).value())};
                    liftAt[key] = liftAt[key] + area;
                    if (params.even) {
                        shells[key].push_back({unit, cornerAngle(topology, places, h)});
                    }
                }
            }
        }
        for (auto& [key, lift] : liftAt) {
            const Vector3f normal = unitOr(lift, zero);
            const auto shell = shells.find(key);
            lift = normal * (params.depth *
                             (shell == shells.end() ? 1.0f : shellFactor(normal, shell->second)));
        }
    }
    const auto liftOf = [&](u32 region, u32 vertex) {
        const auto found = liftAt.find({region, pointOf(table, vertex)});
        return found == liftAt.end() ? zero : found->second;
    };
    // Outset: the old ring moves instead, out over the faces beyond it, every
    // vertex of each of its points with it; the copies keep the faces' size.
    struct Outward {
        Corner corner;
        std::vector<u32> movers;
    };
    std::map<u32, Outward> outward; // point -> its ring corner, seen from beyond
    if (outset) {
        std::vector<u32> inside;
        for (const Grown& grown : rings) {
            inside.insert(inside.end(), grown.inside.begin(), grown.inside.end());
        }
        inside = sortedUnique(std::move(inside));
        for (const Grown& grown : rings) {
            for (const HalfedgeId h : grown.boundary) {
                const u32 from = topology.from(h).value();
                const u32 to = topology.to(h).value();
                const Vector3f along = at(to) - at(from);
                for (const u32 vertex : {from, to}) {
                    Corner& corner = outward[pointOf(table, vertex)].corner;
                    corner.from = vertex;
                    (corner.edges++ == 0 ? corner.first : corner.second) = along;
                }
            }
        }
        for (auto& [point, beyond] : outward) {
            Corner& corner = beyond.corner;
            for (const u32 u : membersOfPoint(mesh, points, corner.from)) {
                if (!std::binary_search(inside.begin(), inside.end(), u)) {
                    beyond.movers.push_back(u);
                }
                for (const HalfedgeId h : topology.voh(VertexId(u))) {
                    const FaceId g = topology.face(h);
                    if (g.valid() && regionOf[g.value()] == kInvalidId) {
                        corner.normal = corner.normal + faceArea(mesh, g);
                    }
                    const EdgeId e = Topology::edge(h);
                    if (!topology.isBoundary(e) || !twins.of(e.value()).empty()) {
                        continue;
                    }
                    const FaceId side = g.valid() ? g : topology.face(Topology::opposite(h));
                    if (side.valid() && regionOf[side.value()] == kInvalidId &&
                        corner.slides++ == 0) {
                        corner.slide = at(topology.to(h).value()) - at(u);
                    }
                }
            }
        }
    }
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    mapping.mayHaveZeroArea = true; // the ring has none until the amount opens it
    const detail::RebuildResult result = detail::rebuild(mesh, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    std::vector<u32> made = copiesOf(rings); // the ring's inner vertices are their own points
    for (const Arc& arc : arcs) {
        made.insert(made.end(), arc.made.begin(), arc.made.end());
    }
    freshGroups(mesh, made);
    const std::span<const Vector3f> now = positionsOf(mesh);
    std::unordered_map<u32, Vector3f> raisedBy; // for the resample, which reads the surface below
    const auto push = [&](u32 vertex, const Vector3f& direction, const Vector3f& lift) {
        VertexMotion motion;
        motion.vertex = vertex;
        motion.base = vertex < now.size() ? now[vertex] : zero;
        if (lifted) {
            motion.base = motion.base + lift;
            raisedBy[vertex] = lift;
        }
        motion.direction = direction;
        plan.motions.push_back(motion);
    };
    for (const auto& [copy, corner] : corners) {
        const Vector3f lift = lifted ? liftOf(corner.region, corner.from) : zero;
        if (corner.arc != kInvalidId) {
            const Arc& arc = arcs[corner.arc];
            push(copy, arc.directions[0], lift);
            for (std::size_t k = 0; k < arc.made.size(); ++k) {
                push(arc.made[k], arc.directions[k + 1], lift);
            }
            continue;
        }
        const std::optional<Vector3f> aim = outset ? std::nullopt : aimOf(corner, 1.0f);
        if (aim || lifted) {
            push(copy, aim.value_or(zero), lift);
        }
    }
    for (const auto& [point, beyond] : outward) {
        const std::optional<Vector3f> aim =
            beyond.corner.edges <= 2 ? aimOf(beyond.corner, -1.0f) : std::nullopt;
        if (!aim) {
            continue; // pinched between two regions, or no edge to run along
        }
        for (const u32 u : beyond.movers) {
            push(u, *aim, zero);
        }
    }
    if (lifted) {
        for (u32 r = 0; r < rings.size(); ++r) {
            for (const u32 v : rings[r].inside) {
                push(v, zero, liftOf(r, v));
            }
        }
    }
    std::sort(plan.motions.begin(), plan.motions.end(),
              [](const VertexMotion& a, const VertexMotion& b) { return a.vertex < b.vertex; });
    touchFaces(mesh, plan);
    // A region with no border (a whole closed mesh) has nothing to inset from:
    // it is counted as left, not as done (INS-5).
    for (u32 r = 0; r < regions.size(); ++r) {
        (rings[r].boundary.empty() ? plan.kept : plan.changed) +=
            static_cast<u32>(regions[r].size());
    }
    plan.amountMin = 0.0f; // Q4: below 0 the ring folds over its neighbours; Max stops there too
    AmountRange(mesh, plan);
    // §2.4: each inner vertex's corners and skin are re-sampled from the face
    // its new place lands in, so the texture and the binding stay on the
    // surface. The place the plan samples at is half of what it allows.
    const f32 sample =
        plan.amountMax > 0.0f && plan.amountMax < FLT_MAX ? plan.amountMax * 0.5f : 1.0f;
    if (!params.clamp) {
        plan.amountMax = FLT_MAX;
    }
    std::unordered_map<u32, SourcePolygon> captured;
    for (const VertexMotion& motion : plan.motions) {
        if (motion.direction.x == 0.0f && motion.direction.y == 0.0f &&
            motion.direction.z == 0.0f) {
            continue; // only raised: it keeps its own corners
        }
        Vector3f from = motion.base;
        if (lifted) {
            from = from - raisedBy[motion.vertex];
        }
        std::vector<Resample> resampled =
            resamplesAt(mesh, VertexId(motion.vertex), from + motion.direction * sample, captured);
        std::move(resampled.begin(), resampled.end(), std::back_inserter(plan.resamples));
    }
    if (lifted) {
        ApplyAmount(mesh, plan, 0.0f); // the bases are off the old surface
    }
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
