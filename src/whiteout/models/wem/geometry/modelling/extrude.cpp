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
using modellingdetail::kFlatRatio;
using modellingdetail::kGivenDirection;
using modellingdetail::kMaxSegments;
using modellingdetail::kNegligible;
using modellingdetail::kRadiansPerDegree;
using modellingdetail::liveEdges;
using modellingdetail::maskOf;
using modellingdetail::membersOfPoint;
using modellingdetail::Motions;
using modellingdetail::outwardOf;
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
using modellingdetail::Twins;
using modellingdetail::unitOr;

/// Whether a vertex lies on @p hinge's line: it cannot move, since its copy
/// would stay on top of it or turn on the spot, a wall of no area (FUZ-11,
/// MTX-12).
auto onHingeLine(const Mesh& mesh, const HingeAxis& hinge) {
    const std::span<const Vector3f> places = positionsOf(mesh);
    const f32 tolerance = CoincidenceTolerance(mesh);
    return [places, hinge, tolerance](u32 v) {
        return v < places.size() &&
               cross(places[v] - hinge.origin, hinge.axis).length() <= tolerance;
    };
}

} // namespace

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
    const auto onLine = onHingeLine(mesh, hinge);
    for (const u32 f : chosen) {
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            if (const u32 v = topology.from(h).value(); onLine(v)) {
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

namespace modellingdetail {

Vector3f outwardOf(const Mesh& mesh, HalfedgeId inside) {
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> placed = positionsOf(mesh);
    const FaceId face = topology.face(inside);
    const u32 from = topology.to(inside).value();
    const u32 to = topology.from(inside).value();
    // A face with no area (corners in line) has no plane of its own: it takes
    // its neighbours', never a world axis, so the strip turns with the mesh
    // (EXB-3, P15).
    Vector3f area = faceArea(mesh, face);
    const Vector3f span = placed[to] - placed[from];
    if (!(area.length() > kFlatRatio * span.dot(span))) {
        for (const HalfedgeId c : topology.fh(face)) {
            if (const FaceId beside = topology.face(Topology::opposite(c));
                beside.valid() && beside != face) {
                area = area + faceArea(mesh, beside);
            }
        }
    }
    const Vector3f normal = unitOr(area, Vector3f{0.0f, 0.0f, 1.0f});
    // In the face's plane, so a bowed n-gon's strip still lies in the surface,
    // and square to the edge, so a run of triangles grows a strip and not a
    // sawtooth: the left of the border halfedge, which runs against its face.
    // Taken from the face's centre instead (until 2026-11-12), a concave face's
    // centre could lie on the edge's line and the aim was rounding (MTX-11,
    // EXB-3).
    const Vector3f along = unitOr(span, Vector3f{0.0f, 0.0f, 0.0f});
    return unitOr(cross(normal, along), normal);
}

} // namespace modellingdetail

namespace {

/// The edges a strip grows from: the border halfedges asked for, each the side
/// with no face; and, for Extrude Edges, the interior edges asked for, with
/// the halfedges leaving each of their ends.
struct StripEdges {
    std::vector<HalfedgeId> border;
    std::vector<HalfedgeId> inner;
    std::unordered_map<u32, std::vector<HalfedgeId>> outgoing;
};

/// @p edges sorted into a strip's. A crack's edge is no border: its twins are
/// one edge (Q5), inside the surface, and dropped as an interior edge is
/// (EXB-1, EXB-4) -- or, with @p interiors, taken once as one.
StripEdges stripEdges(const Topology& topology, const Twins& twins, const ElementSet& edges,
                      bool interiors) {
    StripEdges asked;
    std::vector<u8> taken(topology.edgeCount(), 0);
    for (const u32 e : liveEdges(topology, edges.edges)) {
        if (taken[e]) {
            continue;
        }
        HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        if (!topology.isBoundary(EdgeId(e)) || !twins.of(e).empty()) {
            if (interiors) {
                for (const u32 twin : twins.of(e)) {
                    taken[twin] = 1;
                }
                asked.inner.push_back(h);
                asked.outgoing[topology.from(h).value()].push_back(h);
                asked.outgoing[topology.to(h).value()].push_back(Topology::opposite(h));
            }
            continue;
        }
        if (topology.face(h).valid()) {
            h = Topology::opposite(h);
        }
        asked.border.push_back(h);
    }
    return asked;
}

/// Extrude Edges' walls on interior edges: a halfedge has only two sides, so
/// both source faces stay and a separate strip is attached through coincident
/// base points in the same merge groups. Each run is walked in order so
/// neighbouring walls share their upright; branches start runs of their own,
/// and a closed loop has no end. Returns each top vertex's lift, summed over
/// the walls at it.
std::unordered_map<u32, Vector3f> growInnerWalls(Mesh& mesh, const StripEdges& asked,
                                                 FaceRebuild& build, ModelPlan& plan) {
    const Topology& topology = std::as_const(mesh).topology();
    const auto& outgoing = asked.outgoing;
    std::unordered_map<u32, Vector3f> lift;
    // Made now, so each base copy keeps its vertex's group through the rebuild.
    MergeGroupsOf(mesh);
    std::vector<u8> taken(topology.edgeCount(), 0);
    const auto walk = [&](HalfedgeId h) {
        const u32 start = topology.from(h).value();
        const auto pair = [&](u32 v) {
            const u32 base = build.addVertex(v);
            build.addVertex(v);
            lift.emplace(base + 1, Vector3f{0, 0, 0});
            return base;
        };
        const u32 first = pair(start);
        u32 a = first;
        while (!taken[Topology::edge(h).value()]) {
            taken[Topology::edge(h).value()] = 1;
            const u32 v = topology.to(h).value();
            const u32 b = v == start ? first : pair(v);
            const HalfedgeId reverse = Topology::opposite(h);
            const bool forward = topology.face(h).valid();
            const HalfedgeId src = forward ? h : reverse;
            const FaceId face = topology.face(src);
            const HalfedgeId ca = forward ? src : topology.next(src);
            const HalfedgeId cb = forward ? topology.next(src) : src;
            const u32 loop[4] = {a, b, b + 1, a + 1};
            const HalfedgeId sources[4] = {ca, cb, cb, ca};
            plan.changedFaces.push_back(build.addWall(loop, sources, face.value()));
            const Vector3f normal = unitOr(faceArea(mesh, face), Vector3f{0, 0, 1});
            Vector3f aim = normal;
            if (const FaceId other = topology.face(reverse); forward && other.valid()) {
                aim = unitOr(normal + unitOr(faceArea(mesh, other), normal), normal);
            }
            lift[a + 1] = lift[a + 1] + aim;
            lift[b + 1] = lift[b + 1] + aim;
            const auto& next = outgoing.at(v);
            if (next.size() != 2 || v == start) {
                break;
            }
            a = b;
            h = next[0] == reverse ? next[1] : next[0];
        }
    };
    for (const HalfedgeId edge : asked.inner) {
        for (const HalfedgeId h : {edge, Topology::opposite(edge)}) {
            if (!taken[Topology::edge(h).value()] &&
                outgoing.at(topology.from(h).value()).size() != 2) {
                walk(h);
            }
        }
    }
    for (const HalfedgeId h : asked.inner) {
        if (!taken[Topology::edge(h).value()]) {
            walk(h);
        }
    }
    return lift;
}

/// The strip both border tools grow (§3.8): one quad per border edge in
/// @p edges on copies of the run's vertices, aimed outward in the surface.
/// @p pinned (sorted) are the vertices a hinge keeps in place -- each its own
/// copy, so the walls at it are triangles and it takes no motion. With
/// @p interiors (Extrude Edges) an interior edge grows a wall too.
ModelPlan planBorderStrip(ToolScope& tool, const PointTable& points, const ElementSet& edges,
                          const std::vector<u32>& pinned, bool interiors = false) {
    const auto isPinned = [&](u32 v) {
        return std::binary_search(pinned.begin(), pinned.end(), v);
    };
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Topology& topology = tool.topology();
    const StripEdges asked = stripEdges(topology, Twins(tool.mesh(), points), edges, interiors);
    if (asked.border.empty() && asked.inner.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    Mesh& mesh = tool.arm();
    // One copy per border vertex, aimed along the mean of its border edges'
    // OUTWARD directions: for each edge, away from the face behind it, square
    // to the edge in that face's plane.
    //
    // Along the face's normal instead -- which this did until 2026-09-24 --
    // the strip stands up off the surface as a collar, and a plane extruded at
    // its border grows a wall rather than getting wider. Outward, it CONTINUES
    // the surface, which is what extruding a border is for: a plane gets
    // wider, a tube's rim runs on along the tube (the face behind that rim is
    // behind it in exactly that sense), and a hole's border closes inward.
    FaceRebuild build(mesh);
    std::unordered_map<u32, u32> copyOf;
    std::unordered_map<u32, Vector3f> aimOf;
    for (const HalfedgeId h : asked.border) {
        const u32 from = topology.from(h).value();
        const u32 to = topology.to(h).value();
        const Vector3f outward = outwardOf(mesh, Topology::opposite(h));
        for (const u32 v : {from, to}) {
            if (isPinned(v)) {
                continue; // the hinge: its own copy, and it goes nowhere
            }
            if (copyOf.find(v) == copyOf.end()) {
                copyOf[v] = build.addVertex(v);
                aimOf[v] = Vector3f{0.0f, 0.0f, 0.0f};
            }
            aimOf[v] = aimOf[v] + outward;
        }
    }
    const auto copyOrSelf = [&](u32 v) { return isPinned(v) ? v : copyOf[v]; };
    for (const HalfedgeId h : asked.border) {
        const HalfedgeId inside = Topology::opposite(h);
        const u32 f = topology.face(inside).value();
        const u32 from = topology.from(h).value();
        const u32 to = topology.to(h).value();
        // The border halfedge runs against the face beside it, so the strip's
        // quad takes its ends the way the border does and faces outward with
        // that face. At a pinned end it is a triangle.
        const u32 loop[4] = {from, to, copyOrSelf(to), copyOrSelf(from)};
        const HalfedgeId sources[4] = {topology.next(inside), inside, inside,
                                       topology.next(inside)};
        const u32 quad = build.addWall(loop, sources, f);
        if (quad != kInvalidId) {
            plan.changedFaces.push_back(quad);
        }
    }
    // A crack's twins are one point (§2.2), so they take one aim between them
    // and the strip grows without parting them. Summed now: past the rebuild
    // the point table no longer matches the mesh (EXB-1).
    std::unordered_map<u32, Vector3f> aimOfPoint;
    for (const auto& [vertex, copy] : copyOf) {
        (void)copy;
        Vector3f aim{0.0f, 0.0f, 0.0f};
        for (const u32 member : membersOfPoint(mesh, points, vertex)) {
            const auto found = aimOf.find(member);
            if (found != aimOf.end()) {
                aim = aim + found->second;
            }
        }
        aimOfPoint[vertex] = aim;
    }
    // Extrude Edges' interior edges: a wall each, lifted off the surface.
    const std::unordered_map<u32, Vector3f> lift = asked.inner.empty()
                                                       ? std::unordered_map<u32, Vector3f>{}
                                                       : growInnerWalls(mesh, asked, build, plan);
    build.allowZeroArea(); // the strip has none until the amount grows it
    if (!build.commit(mesh)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    std::vector<u32> grew;
    for (const auto& [copy, aim] : lift) {
        grew.push_back(copy);
    }
    for (const auto& [vertex, copy] : copyOf) {
        grew.push_back(copy);
    }
    const std::vector<u32> copies = sortedUnique(std::move(grew));
    freshGroups(mesh, copies); // the strip's far side is its own point
    Motions motions(mesh);
    for (const auto& [vertex, copy] : copyOf) {
        motions.add(copy, unitOr(aimOfPoint[vertex], Vector3f{0.0f, 0.0f, 1.0f}));
    }
    for (const auto& [copy, aim] : lift) {
        motions.add(copy, unitOr(aim, Vector3f{0.0f, 0.0f, 1.0f}));
    }
    motions.into(plan);
    const Topology& built = std::as_const(mesh).topology();
    const auto isCopy = [&](VertexId v) {
        return std::binary_search(copies.begin(), copies.end(), v.value());
    };
    const auto onFarSide = [&](VertexId v) { return isCopy(v) || isPinned(v.value()); };
    for (const u32 f : plan.changedFaces) {
        if (f >= built.faceCount() || built.isDeleted(FaceId(f))) {
            continue;
        }
        for (const HalfedgeId h : built.fh(FaceId(f))) {
            plan.touchedEdges.push_back(Topology::edge(h).value());
            // The strip's far side -- the copies of the edges it grew from, a
            // quad's one edge with a copy at both ends, or a triangle's from
            // its copy to the pinned hinge -- is the selection after Apply
            // (§3.8): the gizmo's, and what the next extrude continues. NOT
            // the side edges at an open run's two ends, border though they
            // are: selected, the next extrude would grow flaps sideways off
            // the strip rather than run it on. (The whole rim, ends included,
            // until 2026-09-24.)
            if (onFarSide(built.from(h)) && onFarSide(built.to(h)) &&
                (isCopy(built.from(h)) || isCopy(built.to(h)))) {
                plan.selection.edges.push_back(Topology::edge(h).value());
            }
        }
    }
    plan.touchedEdges = sortedUnique(std::move(plan.touchedEdges));
    plan.changedFaces = sortedUnique(std::move(plan.changedFaces));
    plan.selection.normalise();
    plan.changed = static_cast<u32>(asked.border.size() + asked.inner.size());
    // Below 0 the strip lies back over the faces it grew from (EXB-2): it
    // stops at 0, as Q4 has Inset and Chamfer do. A hinge drops the bound.
    if (!asked.border.empty()) {
        plan.amountMin = 0.0f;
    }
    AmountRange(mesh, plan);
    return tool.done();
}

} // namespace

ModelPlan PlanExtrudeBorder(Mesh& handed, const PointTable& points, const ElementSet& edges) {
    ToolScope tool(handed);
    return planBorderStrip(tool, points, edges, {});
}

ModelPlan PlanExtrudeEdges(Mesh& handed, const PointTable& points, const ElementSet& edges) {
    ToolScope tool(handed);
    return planBorderStrip(tool, points, edges, {}, true);
}

ModelPlan PlanHingeBorder(Mesh& handed, const PointTable& points, const ElementSet& edges,
                          u32 hingeVertex, const Vector3f& axis) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    const Mesh& mesh = tool.mesh();
    // The hinge must be an end of one of the border edges given, checked
    // before the strip is grown: a refusal leaves the mesh as it came.
    const Topology& topology = tool.topology();
    std::vector<u32> run; // the border edges given
    for (const u32 e : liveEdges(topology, edges.edges)) {
        if (topology.isBoundary(EdgeId(e))) {
            run.push_back(e);
        }
    }
    bool onRun = false;
    for (const u32 e : run) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        onRun = onRun || topology.from(h).value() == hingeVertex ||
                topology.to(h).value() == hingeVertex;
    }
    if (!onRun) {
        return tool.refuse(ModelRefusal::HingeNotOnBoundary);
    }
    HingeAxis hinge;
    {
        const std::span<const Vector3f> was = positionsOf(mesh);
        hinge.origin = hingeVertex < was.size() ? was[hingeVertex] : Vector3f{0.0f, 0.0f, 0.0f};
    }
    hinge.axis = unitOr(axis, Vector3f{0.0f, 0.0f, 1.0f});
    // Every border vertex on the hinge's line stays, as the hinge vertex does.
    std::vector<u32> pinned{hingeVertex};
    const auto onLine = onHingeLine(mesh, hinge);
    for (const u32 e : run) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        for (const u32 v : {topology.from(h).value(), topology.to(h).value()}) {
            if (onLine(v)) {
                pinned.push_back(v);
            }
        }
    }
    pinned = sortedUnique(pinned);
    bool turns = false;
    for (const u32 e : run) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        turns = turns ||
                !std::binary_search(pinned.begin(), pinned.end(), topology.from(h).value()) ||
                !std::binary_search(pinned.begin(), pinned.end(), topology.to(h).value());
    }
    if (!turns) {
        return tool.refuse(ModelRefusal::ZeroAmount); // every edge lies on the hinge: nothing turns
    }
    ModelPlan plan = planBorderStrip(tool, points, edges, pinned);
    if (plan.refused()) {
        return plan;
    }
    // The strip's aims are the extrude's; a hinge turns instead, about the
    // pinned vertices along the axis the caller chose, and is unbounded.
    for (VertexMotion& motion : plan.motions) {
        motion.direction = Vector3f{0.0f, 0.0f, 0.0f};
    }
    plan.hinge = hinge;
    plan.amountMin = -FLT_MAX;
    plan.amountMax = FLT_MAX;
    return plan;
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
