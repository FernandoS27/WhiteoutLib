// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/extrude.h>

#include <algorithm>
#include <cmath>
#include <memory>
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
#include "wall_uv.h"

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
using modellingdetail::kCosineOfOneDegree;
using modellingdetail::kGivenDirection;
using modellingdetail::kMaxSegments;
using modellingdetail::kNegligible;
using modellingdetail::kRadiansPerDegree;
using modellingdetail::maskOf;
using modellingdetail::Motions;
using modellingdetail::onHingeLine;
using modellingdetail::planWalls;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::RegionBuild;
using modellingdetail::shellFactor;
using modellingdetail::sortedUnique;
using modellingdetail::tableFor;
using modellingdetail::ToolScope;
using modellingdetail::touchFaces;
using modellingdetail::turned;
using modellingdetail::unitOr;

} // namespace

namespace modellingdetail {

std::vector<u8> onHingeLine(const Mesh& mesh, const HingeAxis& hinge) {
    const std::span<const Vector3f> places = positionsOf(mesh);
    const f32 tolerance = CoincidenceTolerance(mesh);
    std::vector<u8> on(places.size(), 0);
    for (std::size_t v = 0; v < places.size(); ++v) {
        on[v] = cross(places[v] - hinge.origin, hinge.axis).length() <= tolerance ? 1 : 0;
    }
    return on;
}

} // namespace modellingdetail

ModelPlan PlanExtrudeFaces(Mesh& handed, const PointTable& points, const ElementSet& faces,
                           const ExtrudeParams& params) {
    const ExtrudeType type = params.type;
    const u32 segments = std::clamp(params.segments, 1u, kMaxSegments);
    const f32 taper = std::max(params.taper, -0.95f);
    const f32 twist = params.twist * kRadiansPerDegree;
    const f32 bend = params.bend * kRadiansPerDegree;
    const bool picked = params.direction.length() > kGivenDirection;
    // A shaped extrude turns each row about its region's frame; a plain one
    // moves every point straight from where it is, exactly as it always has.
    const bool shaped = taper != 0.0f || twist != 0.0f || bend != 0.0f;
    ToolScope tool(handed);
    const std::vector<u32> chosen = tool.faces(faces.faces);
    if (tool.refused()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    const Topology& topology = tool.topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    RegionBuild region(mesh, points, chosen, type == ExtrudeType::ByPolygon);
    const std::vector<Grown> rings = region.growRings(plan, {}, segments);
    std::shared_ptr<WallLayout> walls;
    if (params.wallUv != WallUv::Preserve) {
        walls = planWalls(region, rings, segments, params.wallUv, params.projectAxis);
    }
    // A point's way per unit of height, the share of it its row climbs, and
    // the region whose frame turns it.
    struct Move {
        u32 vertex = kInvalidId; ///< New id.
        Vector3f direction{0.0f, 0.0f, 0.0f};
        f32 share = 1.0f;
        u32 region = 0;
    };
    std::vector<Move> moves;
    // Each region's centre and aim, which a shaped extrude turns its rows about.
    struct Frame {
        Vector3f centre{0.0f, 0.0f, 0.0f};
        Vector3f aim{0.0f, 0.0f, 1.0f};
        Vector3f toward{0.0f, 0.0f, 0.0f}; ///< Unit, square to `aim`; zero for no bend.
    };
    std::vector<Frame> frames(region.regions.size());
    for (u32 r = 0; r < region.regions.size(); ++r) {
        const std::vector<u32>& members = region.regions[r];
        const Grown& grown = rings[r];
        // The region's own direction, and Group's two fallbacks (§3.8).
        Vector3f area{0.0f, 0.0f, 0.0f};
        f32 total = 0.0f;
        for (const u32 f : members) {
            const Vector3f weighted = faceArea(mesh, FaceId(f));
            area = area + weighted;
            total += weighted.length();
        }
        const Vector3f mean =
            total > kNegligible ? area * (1.0f / total) : Vector3f{0.0f, 0.0f, 0.0f};
        // A direction of the caller's own has no fallback: every point takes it.
        bool group = type != ExtrudeType::LocalNormal || picked;
        if (group && !picked && mean.length() < 0.1f) {
            group = false;
            plan.fellBack = true;
        }
        if (group && !picked) {
            const Vector3f aim = unitOr(mean, Vector3f{0.0f, 0.0f, 1.0f});
            for (const HalfedgeId h : grown.boundary) {
                const u32 a = topology.from(h).value();
                const u32 b = topology.to(h).value();
                if (a >= places.size() || b >= places.size()) {
                    continue;
                }
                const Vector3f along = unitOr(places[b] - places[a], Vector3f{0.0f, 0.0f, 0.0f});
                if (std::abs(along.dot(aim)) >
                    kCosineOfOneDegree) { // within a degree: a wall of no area
                    group = false;
                    plan.fellBack = true;
                    break;
                }
            }
        }
        const Vector3f aim = picked ? unitOr(params.direction, Vector3f{0.0f, 0.0f, 1.0f})
                                    : unitOr(mean, Vector3f{0.0f, 0.0f, 1.0f});
        // Local Normal within this region: its own faces' normals summed per
        // point, so a crack's twins move as one, and a shell that only touches
        // the region at a point (another region) never bends it (EXT-4).
        std::unordered_map<u32, Vector3f> localSum;
        // Even thickness's faces per point: each one's normal and its angle there.
        std::unordered_map<u32, std::vector<std::pair<Vector3f, f32>>> shells;
        const PointTable& table = tableFor(points, topology.vertexCount());
        if (!group) {
            for (const u32 f : members) {
                const Vector3f normal =
                    unitOr(faceArea(mesh, FaceId(f)), Vector3f{0.0f, 0.0f, 0.0f});
                for (const HalfedgeId h : topology.fh(FaceId(f))) {
                    const u32 point = pointOf(table, topology.from(h).value());
                    Vector3f& sum = localSum[point];
                    sum = sum + normal;
                    if (params.evenThickness) {
                        shells[point].push_back({normal, cornerAngle(topology, places, h)});
                    }
                }
            }
        }
        const auto directionOf = [&](u32 vertex) {
            if (group) {
                return aim;
            }
            const u32 point = pointOf(table, vertex);
            const auto found = localSum.find(point);
            if (found == localSum.end()) {
                return aim;
            }
            const Vector3f normal = unitOr(found->second, aim);
            const auto shell = shells.find(point);
            return shell == shells.end() ? normal : normal * shellFactor(normal, shell->second);
        };
        if (shaped) {
            // The centroid of the region's faces, each by its area: the middle
            // of what is extruded, whatever its tessellation.
            Frame& frame = frames[r];
            Vector3f weighted{0.0f, 0.0f, 0.0f};
            Vector3f plain{0.0f, 0.0f, 0.0f};
            f32 weight = 0.0f;
            u32 corners = 0;
            for (const u32 f : members) {
                Vector3f centroid{0.0f, 0.0f, 0.0f};
                u32 valence = 0;
                for (const HalfedgeId h : topology.fh(FaceId(f))) {
                    const u32 v = topology.from(h).value();
                    if (v < places.size()) {
                        centroid = centroid + places[v];
                        ++valence;
                    }
                }
                if (valence == 0) {
                    continue;
                }
                plain = plain + centroid;
                corners += valence;
                const f32 size = faceArea(mesh, FaceId(f)).length();
                weighted = weighted + centroid * (size / static_cast<f32>(valence));
                weight += size;
            }
            frame.centre = weight > kNegligible
                               ? weighted * (1.0f / weight)
                               : plain * (1.0f / static_cast<f32>(std::max(corners, 1u)));
            frame.aim = aim;
            const Vector3f across = params.bendToward - aim * params.bendToward.dot(aim);
            frame.toward = bend != 0.0f ? unitOr(across, Vector3f{0.0f, 0.0f, 0.0f})
                                        : Vector3f{0.0f, 0.0f, 0.0f};
        }
        for (const u32 v : grown.inside) {
            moves.push_back({v, directionOf(v), 1.0f, r});
        }
        for (std::size_t i = 0; i < grown.copies.size(); ++i) {
            const Vector3f direction = directionOf(grown.copiedFrom[i]);
            moves.push_back({grown.copies[i], direction, 1.0f, r});
            if (i < grown.rungs.size()) {
                for (u32 k = 0; k < grown.rungs[i].size(); ++k) {
                    moves.push_back({grown.rungs[i][k], direction,
                                     static_cast<f32>(k + 1) / static_cast<f32>(segments), r});
                }
            }
        }
    }
    region.build.allowZeroArea(); // the walls have none until the amount lifts them
    if (!region.build.commit(mesh)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    // A copy carries its source's `mergeGroup` across the rebuild, and the
    // amount then lifts it off that vertex: without a group of its own the two
    // would still be one point, so the walls would draw as one vertex and a
    // move of the lifted face would drag the ground with it.
    freshGroups(mesh, copiesOf(rings));
    plan.walls = std::move(walls);
    const std::span<const Vector3f> now = positionsOf(mesh);
    for (const Move& move : moves) {
        VertexMotion motion;
        motion.vertex = move.vertex;
        const Vector3f at =
            move.vertex < now.size() ? now[move.vertex] : Vector3f{0.0f, 0.0f, 0.0f};
        if (!shaped) {
            motion.base = at;
            motion.direction = move.direction * move.share;
        } else {
            // Its row's turn, size and place on the path, about its region's
            // centre: positions linear in the height, which stays the amount.
            const Frame& frame = frames[move.region];
            const f32 t = move.share;
            Vector3f offset = at - frame.centre;
            if (twist != 0.0f) {
                offset = turned(offset, frame.aim, twist * t);
            }
            offset = offset * (1.0f + taper * t);
            Vector3f path = frame.aim * t;
            Vector3f lean = move.direction - frame.aim; // Local Normal's way off the aim
            if (frame.toward.length() > 0.5f) {
                // An arc the height long, turning toward `toward`, the row
                // square to it: a horn.
                const f32 angle = bend * t;
                const Vector3f axis = cross(frame.aim, frame.toward);
                offset = turned(offset, axis, angle);
                lean = turned(lean, axis, angle);
                path = (frame.aim * std::sin(angle) + frame.toward * (1.0f - std::cos(angle))) *
                       (1.0f / bend);
            }
            motion.base = frame.centre + offset;
            motion.direction = path + lean * t;
        }
        plan.motions.push_back(motion);
    }
    // Every edge of a wall is new or re-shaped, and so is every edge of the
    // faces that moved: §3.12 hardens the ones that turned a corner.
    touchFaces(mesh, plan);
    plan.changed = static_cast<u32>(chosen.size());
    if (shaped) {
        // Its walls cross themselves near 0 by design, so no fold bounds it;
        // and the bases are off the old surface, so the mesh is put at 0.
        ApplyAmount(mesh, plan, 0.0f);
    } else {
        AmountRange(mesh, plan);
    }
    return tool.done();
}

ModelPlan PlanHingeFaces(Mesh& handed, const PointTable& points, const ElementSet& faces,
                         u32 hingeEdge) {
    ToolScope tool(handed);
    const std::vector<u32> chosen = tool.faces(faces.faces);
    if (tool.refused()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& mesh = tool.mesh();
    const Topology& topology = tool.topology();
    const std::vector<u8> inRegion = maskOf(chosen, topology.faceCount());
    // The hinge: a live edge with exactly one side in the selection. The
    // halfedge on that side runs the way the region face is wound, so it is
    // the axis, and a positive angle lifts the region along its own normal.
    if (hingeEdge >= topology.edgeCount() || topology.isDeleted(EdgeId(hingeEdge))) {
        return tool.refuse(ModelRefusal::HingeNotOnBoundary);
    }
    const auto chosenFace = [&](HalfedgeId h) {
        const FaceId f = topology.face(h);
        return f.valid() && f.value() < inRegion.size() && inRegion[f.value()] != 0;
    };
    HalfedgeId along = Topology::halfedge(EdgeId(hingeEdge), 0);
    const bool sideA = chosenFace(along);
    const bool sideB = chosenFace(Topology::opposite(along));
    if (sideA == sideB) {
        return tool.refuse(ModelRefusal::HingeNotOnBoundary);
    }
    // Extrude's regions (Group: the selection as one). A crack's edge whose
    // twin's face is selected too is inside the selection, however its own
    // other side looks (Q5, HNG-1).
    RegionBuild region(mesh, points, chosen, false);
    for (const u32 other : region.twins.of(hingeEdge)) {
        for (u32 side = 0; side < 2; ++side) {
            if (chosenFace(Topology::halfedge(EdgeId(other), side))) {
                return tool.refuse(ModelRefusal::HingeNotOnBoundary);
            }
        }
    }
    if (!sideA) {
        along = Topology::opposite(along);
    }
    const u32 hingeFrom = topology.from(along).value();
    const u32 hingeTo = topology.to(along).value();
    const std::span<const Vector3f> places = positionsOf(mesh);
    if (hingeFrom >= places.size() || hingeTo >= places.size()) {
        return tool.refuse(ModelRefusal::HingeNotOnBoundary);
    }
    HingeAxis hinge;
    hinge.origin = places[hingeFrom];
    hinge.axis = unitOr(places[hingeTo] - places[hingeFrom], Vector3f{0.0f, 0.0f, 1.0f});
    std::vector<u8> pinned(topology.vertexCount(), 0);
    pinned[hingeFrom] = 1;
    pinned[hingeTo] = 1;
    // Any other vertex of the selection on the hinge's line cannot move either.
    const std::vector<u8> onLine = onHingeLine(mesh, hinge);
    for (const u32 f : chosen) {
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            if (const u32 v = topology.from(h).value(); v < onLine.size() && onLine[v] != 0) {
                pinned[v] = 1;
            }
        }
    }
    // Extrude's copies and walls, with the hinge's vertices pinned -- the wall
    // on the hinge edge is then nothing and its neighbours are triangles
    // (`addWall`).
    const std::vector<Grown> rings = region.growRings(plan, pinned);
    std::vector<u32> movers;
    for (const Grown& grown : rings) {
        movers.insert(movers.end(), grown.inside.begin(), grown.inside.end());
        movers.insert(movers.end(), grown.copies.begin(), grown.copies.end());
    }
    region.build.allowZeroArea(); // the walls have none until the angle opens them
    if (!region.build.commit(tool.arm())) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    freshGroups(tool.arm(), copiesOf(rings));
    Motions motions(mesh);
    for (const u32 v : sortedUnique(std::move(movers))) {
        motions.add(v); // no direction: the hinge turns it
    }
    motions.into(plan);
    plan.hinge = hinge;
    touchFaces(mesh, plan);
    plan.changed = static_cast<u32>(chosen.size());
    return tool.done(); // unbounded: `AmountRange` leaves a hinge alone
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
