// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/extrude.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/interpolate.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../disjoint_set.h"
#include "../modelling_common.h"
#include "face_rebuild.h"
#include "kit.h"
#include "regions.h"
#include "tool_scope.h"
#include "wall_uv.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace modellingdetail {

EdgeSurface surfaceAt(const Mesh& mesh, HalfedgeId inside) {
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
    return {unitOr(cross(normal, along), normal), normal};
}

} // namespace modellingdetail

namespace {

using modellingdetail::EdgeSurface;
using modellingdetail::EdgeWall;
using modellingdetail::faceArea;
using modellingdetail::FaceRebuild;
using modellingdetail::foldsOver;
using modellingdetail::freshGroups;
using modellingdetail::kCosineOfOneDegree;
using modellingdetail::kGivenDirection;
using modellingdetail::kMaxSegments;
using modellingdetail::kNegligible;
using modellingdetail::kRadiansPerDegree;
using modellingdetail::liveEdges;
using modellingdetail::membersOfPoint;
using modellingdetail::Motions;
using modellingdetail::onHingeLine;
using modellingdetail::planEdgeWalls;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::shellFactor;
using modellingdetail::sortedUnique;
using modellingdetail::surfaceAt;
using modellingdetail::tableFor;
using modellingdetail::ToolScope;
using modellingdetail::turned;
using modellingdetail::Twins;
using modellingdetail::unitOr;

constexpr Vector3f kNoWay{0.0f, 0.0f, 0.0f};
constexpr Vector3f kUp{0.0f, 0.0f, 1.0f};
/// Ways whose mean is shorter than this cancel: it is no direction of theirs.
constexpr f32 kCancelled = 0.1f;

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

/// One vertex the strip rises from, and the vertices above it up to the far
/// side. A border's rises from the mesh's own vertex; an interior edge's from a
/// copy in the same merge group, since both faces beside the edge stay.
struct Column {
    u32 source = kInvalidId;
    std::vector<u32> ids; ///< Foot first, far side last: one more than the rows.
    u32 run = 0;
    bool interior = false;
    bool pinned = false;     ///< A hinge's: it is its own copy and goes nowhere.
    Vector3f ahead = kNoWay; ///< Its way per unit of distance.
    Vector3f aside = kNoWay; ///< The way it curls: square to `ahead` and as long as its curl needs.
};

/// One edge's wall.
struct Wall {
    HalfedgeId inside; ///< The edge's halfedge along the face behind it.
    HalfedgeId from;   ///< That face's corners at the wall's two ends.
    HalfedgeId to;
    u32 face = kInvalidId; ///< The face behind.
    std::array<u32, 2> columns{};
    u32 run = 0;
    f32 length = 0.0f;
    Vector3f middle = kNoWay;
    Vector3f normal = kUp;   ///< The surface's.
    Vector3f ahead = kNoWay; ///< The edge's own way, unit.
    Vector3f aside = kNoWay; ///< The way it curls: unit, square to `ahead`.
};

/// Edges that share points, or one edge with `ByEdge`, and the frame a shaped
/// strip turns about.
struct Run {
    std::vector<u32> walls;
    std::vector<u32> columns;
    Vector3f centre = kNoWay;
    Vector3f aim = kUp;
    Vector3f toward = kNoWay; ///< Unit, square to `aim`; zero for no bend.
    Vector3f aside = kNoWay;  ///< The way it curls as one: unit, or zero.
    bool grouped = false;     ///< Every column goes along `aim`.
};

/// The strip both border tools grow (§3.8), in three steps: `lay` reads the
/// edges into walls, columns and runs; `build` makes the faces; `move` says
/// where each vertex goes per unit of distance.
class EdgeStrip {
public:
    EdgeStrip(ToolScope& tool, const PointTable& points, const EdgeExtrudeParams& params,
              const std::vector<u32>& pinned)
        : tool_(tool), points_(points), params_(params), pinned_(pinned),
          rows_(std::clamp(params.segments, 1u, kMaxSegments)),
          curl_(params.curl * kRadiansPerDegree), taper_(std::max(params.taper, -0.95f)),
          twist_(params.twist * kRadiansPerDegree), bend_(params.bend * kRadiansPerDegree),
          given_(params.direction.length() > kGivenDirection),
          ends_(params.end == EdgeExtrudeEnd::Point) {}

    ModelPlan plan(const ElementSet& edges, bool interiors);

private:
    /// Whether the strip is more than its columns drawn out straight.
    bool shaped() const {
        return curl_ != 0.0f || taper_ != 0.0f || twist_ != 0.0f || bend_ != 0.0f ||
               params_.levelEnd || ends_;
    }
    bool isPinned(u32 v) const {
        return std::binary_search(pinned_.begin(), pinned_.end(), v);
    }

    void layBorder(const Mesh& mesh, const std::vector<HalfedgeId>& border);
    void layInner(const Mesh& mesh, const StripEdges& asked);
    void addWall(const Mesh& mesh, HalfedgeId inside, bool forward, u32 a, u32 b,
                 const Vector3f& normal, const Vector3f& first, const Vector3f& second);
    void gatherRuns(const Mesh& mesh);
    void aimRun(const Mesh& mesh, Run& run);
    void aimColumns(const Mesh& mesh);
    void addVertices(FaceRebuild& build);
    std::vector<WallLayout::Cap> addCaps(const Mesh& mesh, FaceRebuild& build);
    void select(const Mesh& mesh);
    void moveStraight(const Mesh& mesh);
    void moveShaped(const Mesh& mesh);
    void blendTips(Mesh& mesh);

    ToolScope& tool_;
    const PointTable& points_;
    const EdgeExtrudeParams& params_;
    const std::vector<u32>& pinned_;
    const u32 rows_;
    const f32 curl_;
    const f32 taper_;
    const f32 twist_;
    const f32 bend_;
    const bool given_; ///< The caller's direction, not the edges' own.
    const bool ends_;  ///< Each run ends in one vertex.
    std::vector<Column> columns_;
    std::vector<Wall> walls_;
    std::vector<std::vector<u32>> rowsOf_; ///< Per wall, its row faces, foot first.
    std::vector<Run> runs_;
};

/// The wall on @p inside's edge from column @p a to @p b. At an angle of 0 it
/// goes along @p first and curls toward @p second; the angle turns both.
void EdgeStrip::addWall(const Mesh& mesh, HalfedgeId inside, bool forward, u32 a, u32 b,
                        const Vector3f& normal, const Vector3f& first, const Vector3f& second) {
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    Wall wall;
    wall.inside = inside;
    wall.from = forward ? inside : topology.next(inside);
    wall.to = forward ? topology.next(inside) : inside;
    wall.face = topology.face(inside).value();
    wall.columns = {a, b};
    const Vector3f& from = places[columns_[a].source];
    const Vector3f& to = places[columns_[b].source];
    wall.length = (to - from).length();
    wall.middle = (from + to) * 0.5f;
    wall.normal = normal;
    if (given_) {
        wall.ahead = unitOr(params_.direction, kUp);
        const auto square = [&](const Vector3f& v) { return v - wall.ahead * v.dot(wall.ahead); };
        const Vector3f aside = square(second);
        wall.aside = unitOr(aside.length() > kCancelled ? aside : square(first * -1.0f), kNoWay);
    } else if (params_.angle != 0.0f) {
        const f32 c = std::cos(params_.angle * kRadiansPerDegree);
        const f32 s = std::sin(params_.angle * kRadiansPerDegree);
        wall.ahead = first * c + second * s;
        wall.aside = second * c - first * s;
    } else {
        wall.ahead = first;
        wall.aside = second;
    }
    walls_.push_back(wall);
}

/// A wall per border edge, its columns shared along the border unless each edge
/// is on its own.
///
/// Along the face's normal instead -- which this did until 2026-09-24 -- the
/// strip stands up off the surface as a collar, and a plane extruded at its
/// border grows a wall rather than getting wider. Outward, it CONTINUES the
/// surface, which is what extruding a border is for: a plane gets wider, a
/// tube's rim runs on along the tube (the face behind that rim is behind it in
/// exactly that sense), and a hole's border closes inward.
void EdgeStrip::layBorder(const Mesh& mesh, const std::vector<HalfedgeId>& border) {
    const Topology& topology = mesh.topology();
    std::unordered_map<u32, u32> columnOf;
    const auto columnAt = [&](u32 v) {
        const auto found = columnOf.find(v);
        if (found != columnOf.end() && params_.type != EdgeExtrudeType::ByEdge) {
            return found->second;
        }
        Column column;
        column.source = v;
        column.pinned = isPinned(v);
        columns_.push_back(std::move(column));
        const u32 index = static_cast<u32>(columns_.size() - 1);
        columnOf[v] = index;
        return index;
    };
    for (const HalfedgeId h : border) {
        // The border halfedge runs against the face beside it, so the strip's
        // quad takes its ends the way the border does and faces outward with
        // that face.
        const u32 a = columnAt(topology.from(h).value());
        const u32 b = columnAt(topology.to(h).value());
        const EdgeSurface surface = surfaceAt(mesh, Topology::opposite(h));
        addWall(mesh, Topology::opposite(h), false, a, b, surface.normal, surface.outward,
                surface.normal);
    }
}

/// Extrude Edges' walls on interior edges: a halfedge has only two sides, so
/// both source faces stay and a separate strip is attached through coincident
/// base points in the same merge groups. Each run is walked in order so
/// neighbouring walls share their upright and lean one way; branches start runs
/// of their own, and a closed loop has no end.
void EdgeStrip::layInner(const Mesh& mesh, const StripEdges& asked) {
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    const auto& outgoing = asked.outgoing;
    const bool apart = params_.type == EdgeExtrudeType::ByEdge;
    std::vector<u8> taken(topology.edgeCount(), 0);
    const auto columnAt = [&](u32 v) {
        Column column;
        column.source = v;
        column.interior = true;
        columns_.push_back(std::move(column));
        return static_cast<u32>(columns_.size() - 1);
    };
    const auto walk = [&](HalfedgeId h) {
        const u32 start = topology.from(h).value();
        const u32 first = columnAt(start);
        u32 a = first;
        while (!taken[Topology::edge(h).value()]) {
            taken[Topology::edge(h).value()] = 1;
            const u32 v = topology.to(h).value();
            const u32 b = v == start ? first : columnAt(v);
            const HalfedgeId reverse = Topology::opposite(h);
            const bool forward = topology.face(h).valid();
            const HalfedgeId inside = forward ? h : reverse;
            Vector3f normal = unitOr(faceArea(mesh, topology.face(inside)), kUp);
            if (const FaceId other = topology.face(reverse); forward && other.valid()) {
                normal = unitOr(normal + unitOr(faceArea(mesh, other), normal), normal);
            }
            const Vector3f along = unitOr(places[v] - places[topology.from(h).value()], kNoWay);
            addWall(mesh, inside, forward, a, b, normal, normal,
                    unitOr(cross(normal, along), kNoWay));
            const auto& next = outgoing.at(v);
            if (next.size() != 2 || v == start || apart) {
                break;
            }
            a = b;
            h = next[0] == reverse ? next[1] : next[0];
        }
    };
    for (const HalfedgeId edge : asked.inner) {
        for (const HalfedgeId h : {edge, Topology::opposite(edge)}) {
            if (!taken[Topology::edge(h).value()] &&
                (apart || outgoing.at(topology.from(h).value()).size() != 2)) {
                walk(h);
            }
        }
    }
    for (const HalfedgeId h : asked.inner) {
        if (!taken[Topology::edge(h).value()]) {
            walk(h);
        }
    }
}

/// The walls joined into runs over the points they share, border and interior
/// apart; each edge its own with `ByEdge`.
void EdgeStrip::gatherRuns(const Mesh& mesh) {
    const PointTable& table = tableFor(points_, mesh.topology().vertexCount());
    DisjointSet sets(walls_.size());
    if (params_.type != EdgeExtrudeType::ByEdge) {
        std::unordered_map<u64, u32> firstAt;
        for (u32 w = 0; w < walls_.size(); ++w) {
            for (const u32 c : walls_[w].columns) {
                const u64 key = modellingdetail::pairKey(pointOf(table, columns_[c].source),
                                                         columns_[c].interior ? 1u : 0u);
                sets.unite(w, firstAt.emplace(key, w).first->second);
            }
        }
    }
    std::vector<u32> runOf(walls_.size(), kInvalidId);
    std::vector<u8> seen(columns_.size(), 0);
    for (u32 w = 0; w < walls_.size(); ++w) {
        u32& run = runOf[sets.find(w)];
        if (run == kInvalidId) {
            run = static_cast<u32>(runs_.size());
            runs_.emplace_back();
        }
        walls_[w].run = run;
        runs_[run].walls.push_back(w);
        for (const u32 c : walls_[w].columns) {
            if (!seen[c]) {
                seen[c] = 1;
                columns_[c].run = run;
                runs_[run].columns.push_back(c);
            }
        }
    }
}

/// @p run's frame, and whether its columns all go along the one aim.
void EdgeStrip::aimRun(const Mesh& mesh, Run& run) {
    const std::span<const Vector3f> places = positionsOf(mesh);
    Vector3f ahead = kNoWay;
    Vector3f aside = kNoWay;
    Vector3f normal = kNoWay;
    Vector3f middle = kNoWay;
    Vector3f plain = kNoWay;
    f32 total = 0.0f;
    for (const u32 w : run.walls) {
        const Wall& wall = walls_[w];
        ahead = ahead + wall.ahead * wall.length;
        aside = aside + wall.aside * wall.length;
        normal = normal + wall.normal * wall.length;
        middle = middle + wall.middle * wall.length;
        plain = plain + wall.middle;
        total += wall.length;
    }
    run.centre = total > kNegligible ? middle * (1.0f / total)
                                     : plain * (1.0f / static_cast<f32>(run.walls.size()));
    // Round a plane's border the ways cancel and round a tube the normals do
    // too, which leaves the plane the loop itself lies in.
    const f32 least = kCancelled * total;
    const bool cancels = !(ahead.length() > least);
    if (!cancels) {
        run.aim = unitOr(ahead, kUp);
    } else if (normal.length() > least) {
        run.aim = unitOr(normal, kUp);
    } else {
        Vector3f ring = kNoWay;
        for (const u32 w : run.walls) {
            ring = ring + cross(places[columns_[walls_[w].columns[0]].source] - run.centre,
                                places[columns_[walls_[w].columns[1]].source] - run.centre);
        }
        run.aim = unitOr(ring, kUp);
    }
    run.aside = aside - run.aim * aside.dot(run.aim);
    run.aside = run.aside.length() > least ? unitOr(run.aside, kNoWay) : kNoWay;
    if (bend_ != 0.0f) {
        run.toward = unitOr(params_.bendToward - run.aim * params_.bendToward.dot(run.aim), kNoWay);
    }
    run.grouped = given_ || ends_;
    if (params_.type == EdgeExtrudeType::Group && !run.grouped) {
        run.grouped = !cancels;
        for (const u32 w : run.walls) { // within a degree of the aim: a wall of no area
            const Vector3f along = unitOr(places[columns_[walls_[w].columns[1]].source] -
                                              places[columns_[walls_[w].columns[0]].source],
                                          kNoWay);
            run.grouped = run.grouped && std::abs(along.dot(run.aim)) <= kCosineOfOneDegree;
        }
        tool_.plan().fellBack = tool_.plan().fellBack || !run.grouped;
    }
}

/// Each column's way and curl: its run's when they go as one, else the mean of
/// its own edges', each as long as `evenWidth` needs it.
void EdgeStrip::aimColumns(const Mesh& mesh) {
    std::vector<Vector3f> ahead(columns_.size(), kNoWay);
    std::vector<Vector3f> aside(columns_.size(), kNoWay);
    std::vector<std::vector<u32>> wallsAt(columns_.size());
    for (u32 w = 0; w < walls_.size(); ++w) {
        for (const u32 c : walls_[w].columns) {
            ahead[c] = ahead[c] + walls_[w].ahead;
            aside[c] = aside[c] + walls_[w].aside;
            wallsAt[c].push_back(w);
        }
    }
    // A crack's twins are one point (§2.2), so they take one aim between them
    // and the strip grows without parting them (EXB-1).
    std::unordered_map<u32, u32> borderAt; // vertex -> its column
    if (params_.type != EdgeExtrudeType::ByEdge) {
        for (u32 c = 0; c < columns_.size(); ++c) {
            if (!columns_[c].interior) {
                borderAt.emplace(columns_[c].source, c);
            }
        }
    }
    const bool even = params_.evenWidth && !given_;
    for (u32 c = 0; c < columns_.size(); ++c) {
        Column& column = columns_[c];
        const Run& run = runs_[column.run];
        if (run.grouped) {
            column.ahead = run.aim;
            column.aside = run.aside;
            continue;
        }
        std::vector<u32> together{c};
        if (!column.interior && params_.type != EdgeExtrudeType::ByEdge) {
            together.clear();
            for (const u32 member : membersOfPoint(mesh, points_, column.source)) {
                if (const auto found = borderAt.find(member); found != borderAt.end()) {
                    together.push_back(found->second);
                }
            }
        }
        Vector3f way = kNoWay;
        Vector3f side = kNoWay;
        for (const u32 other : together) {
            way = way + ahead[other];
            side = side + aside[other];
        }
        column.ahead = unitOr(way, kUp);
        column.aside = unitOr(side - column.ahead * side.dot(column.ahead), kNoWay);
        if (even) {
            std::vector<std::pair<Vector3f, f32>> aheads;
            std::vector<std::pair<Vector3f, f32>> asides;
            for (const u32 other : together) {
                for (const u32 w : wallsAt[other]) {
                    aheads.emplace_back(walls_[w].ahead, 1.0f);
                    asides.emplace_back(walls_[w].aside, 1.0f);
                }
            }
            column.ahead = column.ahead * shellFactor(column.ahead, aheads);
            column.aside = column.aside * shellFactor(column.aside, asides);
        }
    }
}

/// Each column's vertices, in the order the columns were laid: with `Point` a
/// run's columns end in the one vertex, made at its first.
void EdgeStrip::addVertices(FaceRebuild& build) {
    std::vector<u32> tipOf(runs_.size(), kInvalidId);
    for (Column& column : columns_) {
        if (column.pinned) {
            column.ids.assign(rows_ + 1, column.source);
            continue;
        }
        column.ids.push_back(column.interior ? build.addVertex(column.source) : column.source);
        for (u32 k = 1; k <= rows_; ++k) {
            if (k < rows_ || !ends_) {
                column.ids.push_back(build.addVertex(column.source));
                continue;
            }
            u32& tip = tipOf[column.run];
            if (tip == kInvalidId) {
                tip = build.addVertex(column.source);
            }
            column.ids.push_back(tip);
        }
    }
}

/// `Cap`: one polygon over each closed loop of a run's far side, wound to close
/// what the walls open. A loop with no polygon to make is counted in `kept`.
std::vector<WallLayout::Cap> EdgeStrip::addCaps(const Mesh& mesh, FaceRebuild& build) {
    std::vector<WallLayout::Cap> caps;
    if (params_.end != EdgeExtrudeEnd::Cap) {
        return caps;
    }
    ModelPlan& plan = tool_.plan();
    const std::span<const Vector3f> places = positionsOf(mesh);
    const auto leave = [&](ModelRefusal why) {
        if (plan.kept++ == 0) {
            plan.keptBecause = why;
        }
    };
    std::vector<u32> leaving(columns_.size(), kInvalidId); // column -> the wall it starts
    std::vector<u8> twice(columns_.size(), 0);
    for (u32 w = 0; w < walls_.size(); ++w) {
        u32& at = leaving[walls_[w].columns[0]];
        twice[walls_[w].columns[0]] = at != kInvalidId;
        at = w;
    }
    std::vector<u8> taken(walls_.size(), 0);
    for (u32 first = 0; first < walls_.size(); ++first) {
        std::vector<u32> loop;
        bool simple = true;
        for (u32 w = first; w != kInvalidId && !taken[w]; w = leaving[walls_[w].columns[1]]) {
            taken[w] = 1;
            loop.push_back(w);
            simple = simple && twice[walls_[w].columns[0]] == 0;
        }
        if (loop.empty() || walls_[loop.back()].columns[1] != walls_[loop.front()].columns[0]) {
            continue; // an open run has no loop to close
        }
        if (loop.size() < 3) {
            leave(ModelRefusal::CapTooShort);
            continue;
        }
        std::vector<Vector3f> shape;
        std::vector<FaceRebuild::Corner> corners;
        WallLayout::Cap cap;
        u32 face = kInvalidId;
        for (const u32 w : loop) {
            const Column& column = columns_[walls_[w].columns[0]];
            shape.push_back(places[column.source]);
            corners.push_back({column.ids.back(), build.ordinal(walls_[w].from)});
            cap.corners.push_back(column.ids.back());
            face = std::min(face, walls_[w].face);
        }
        if (!simple || foldsOver(shape)) {
            leave(ModelRefusal::WouldFold);
            continue;
        }
        cap.face = build.addFace(corners, face);
        cap.wall = loop.front();
        plan.changedFaces.push_back(cap.face);
        caps.push_back(std::move(cap));
    }
    return caps;
}

/// The strip's edges for the shading, and its far side for the selection: the
/// copies of the edges it grew from, which is the gizmo's after Apply (§3.8) and
/// what the next extrude continues. NOT the side edges at an open run's two
/// ends, border though they are: selected, the next extrude would grow flaps
/// sideways off the strip rather than run it on. (The whole rim, ends included,
/// until 2026-09-24.)
void EdgeStrip::select(const Mesh& mesh) {
    ModelPlan& plan = tool_.plan();
    const Topology& built = mesh.topology();
    if (ends_) {
        for (const Column& column : columns_) {
            plan.selection.vertices.push_back(column.ids.back());
        }
    } else {
        for (const Wall& wall : walls_) {
            const u32 a = columns_[wall.columns[0]].ids.back();
            const u32 b = columns_[wall.columns[1]].ids.back();
            if (const HalfedgeId h = built.findHalfedge(VertexId(a), VertexId(b));
                h.valid() &&
                !(columns_[wall.columns[0]].pinned && columns_[wall.columns[1]].pinned)) {
                plan.selection.edges.push_back(Topology::edge(h).value());
            }
        }
    }
    modellingdetail::touchFaces(mesh, plan);
}

/// Every vertex straight from where it is, each row its share of the way.
void EdgeStrip::moveStraight(const Mesh& mesh) {
    Motions motions(mesh);
    for (const Column& column : columns_) {
        for (u32 k = 1; k <= rows_ && !column.pinned; ++k) {
            const Vector3f way =
                k == rows_ ? column.ahead
                           : column.ahead * (static_cast<f32>(k) / static_cast<f32>(rows_));
            motions.add(column.ids[k], way);
        }
    }
    motions.into(tool_.plan());
}

/// The rows turned, sized and carried about each run's frame. What a run's
/// columns have in common is the path the frame takes; what each has of its own
/// is where it lies across that path, and turns with its row.
void EdgeStrip::moveShaped(const Mesh& mesh) {
    const std::span<const Vector3f> places = positionsOf(mesh);
    Motions motions(mesh);
    std::vector<u8> placed(mesh.topology().vertexCount(), 0);
    // A column's way to the row at share t: straight, or round its curl.
    const auto wayTo = [&](const Column& column, f32 t) {
        if (curl_ == 0.0f || !(column.aside.length() > kGivenDirection)) {
            return column.ahead * t;
        }
        return (column.ahead * std::sin(curl_ * t) + column.aside * (1.0f - std::cos(curl_ * t))) *
               (1.0f / curl_);
    };
    for (const Run& run : runs_) {
        const bool levels = params_.levelEnd && !ends_;
        f32 reach = -FLT_MAX;
        for (const u32 c : run.columns) {
            reach = std::max(reach, (places[columns_[c].source] - run.centre).dot(run.aim));
        }
        for (u32 k = 1; k <= rows_; ++k) {
            const f32 t = static_cast<f32>(k) / static_cast<f32>(rows_);
            Vector3f shared = kNoWay;
            for (const u32 c : run.columns) {
                shared = shared + wayTo(columns_[c], t);
            }
            shared = shared * (1.0f / static_cast<f32>(run.columns.size()));
            const f32 climb = shared.dot(run.aim);
            const Vector3f drift = shared - run.aim * climb;
            const bool bends = bend_ != 0.0f && run.toward.length() > 0.5f;
            const Vector3f axis = cross(run.aim, run.toward);
            // An arc as long as the climb, turning toward `toward`, with each
            // row square to it.
            Vector3f path = run.aim * climb + drift;
            if (bends) {
                path = (run.aim * std::sin(bend_ * t) + run.toward * (1.0f - std::cos(bend_ * t))) *
                           (climb / (bend_ * t)) +
                       turned(drift, axis, bend_ * t);
            }
            for (const u32 c : run.columns) {
                const u32 vertex = columns_[c].ids[k];
                if (vertex >= placed.size() || placed[vertex]) {
                    continue; // the tip its run shares
                }
                placed[vertex] = 1;
                Vector3f offset = places[columns_[c].source] - run.centre;
                Vector3f own = wayTo(columns_[c], t) - shared;
                if (levels) {
                    offset = offset + run.aim * (t * (reach - offset.dot(run.aim)));
                    own = own - run.aim * (t * own.dot(run.aim));
                }
                if (twist_ != 0.0f) {
                    offset = turned(offset, run.aim, twist_ * t);
                    own = turned(own, run.aim, twist_ * t);
                }
                offset = offset * ((ends_ ? 1.0f - t : 1.0f) * (1.0f + taper_ * t));
                if (bends) {
                    offset = turned(offset, axis, bend_ * t);
                    own = turned(own, axis, bend_ * t);
                }
                motions.addFrom(vertex, run.centre + offset, path + own);
            }
        }
    }
    motions.into(tool_.plan());
}

/// Each run's tip shares its vertex data and its bones over the run's points: it
/// was made a copy of the first.
void EdgeStrip::blendTips(Mesh& mesh) {
    for (const Run& run : runs_) {
        std::vector<u32> feet;
        for (const u32 c : run.columns) {
            feet.push_back(columns_[c].source);
        }
        feet = sortedUnique(std::move(feet));
        const std::vector<f32> weights(feet.size(), 1.0f / static_cast<f32>(feet.size()));
        BlendVertex(mesh, feet, weights, columns_[run.columns.front()].ids.back());
    }
}

ModelPlan EdgeStrip::plan(const ElementSet& edges, bool interiors) {
    if (!tool_.connect()) {
        return tool_.done();
    }
    ModelPlan& plan = tool_.plan();
    const Twins twins(tool_.mesh(), points_);
    const StripEdges asked = stripEdges(tool_.topology(), twins, edges, interiors);
    if (asked.border.empty() && asked.inner.empty()) {
        return tool_.refuse(ModelRefusal::EmptySelection);
    }
    Mesh& mesh = tool_.arm();
    if (!asked.inner.empty()) {
        // Made now, so each base copy keeps its vertex's group through the rebuild.
        MergeGroupsOf(mesh);
    }
    layBorder(mesh, asked.border);
    layInner(mesh, asked);
    gatherRuns(mesh);
    for (Run& run : runs_) {
        aimRun(mesh, run);
    }
    // Before the rebuild: past it the point table no longer matches the mesh.
    aimColumns(mesh);

    FaceRebuild build(mesh);
    addVertices(build);
    rowsOf_.resize(walls_.size());
    for (u32 w = 0; w < walls_.size(); ++w) {
        const Wall& wall = walls_[w];
        const std::vector<u32>& from = columns_[wall.columns[0]].ids;
        const std::vector<u32>& to = columns_[wall.columns[1]].ids;
        for (u32 k = 0; k < rows_; ++k) {
            const u32 loop[4] = {from[k], to[k], to[k + 1], from[k + 1]};
            const HalfedgeId sources[4] = {wall.from, wall.to, wall.to, wall.from};
            if (const u32 face = build.addWall(loop, sources, wall.face); face != kInvalidId) {
                rowsOf_[w].push_back(face);
                plan.changedFaces.push_back(face);
            }
        }
    }
    std::vector<WallLayout::Cap> caps = addCaps(mesh, build);
    std::shared_ptr<const WallLayout> layout;
    if (params_.wallUv != WallUv::Preserve) {
        std::vector<EdgeWall> laid;
        for (u32 w = 0; w < walls_.size(); ++w) {
            const Wall& wall = walls_[w];
            laid.push_back({wall.inside, wall.from, wall.to, columns_[wall.columns[0]].interior,
                            rowsOf_[w], columns_[wall.columns[0]].ids,
                            columns_[wall.columns[1]].ids});
        }
        std::vector<std::vector<u32>> runs;
        for (const Run& run : runs_) {
            runs.push_back(run.walls);
        }
        layout = planEdgeWalls(mesh, points_, twins, laid, runs, std::move(caps), params_.wallUv,
                               params_.projectAxis);
    }
    build.allowZeroArea(); // the strip has none until the amount grows it
    if (!build.commit(mesh)) {
        return tool_.refuse(ModelRefusal::WouldFold);
    }
    std::vector<u32> made;
    for (const Column& column : columns_) {
        if (!column.pinned) {
            made.insert(made.end(), column.ids.begin() + 1, column.ids.end());
        }
    }
    freshGroups(mesh, sortedUnique(std::move(made))); // the strip's far side is its own point
    if (ends_) {
        blendTips(mesh);
    }
    plan.walls = std::move(layout);
    if (shaped()) {
        moveShaped(mesh);
    } else {
        moveStraight(mesh);
    }
    select(mesh);
    plan.changed = static_cast<u32>(asked.border.size() + asked.inner.size());
    // Below 0 a border's strip lies back over the faces it grew from (EXB-2):
    // it stops at 0, as Q4 has Inset and Chamfer do. A hinge drops the bound,
    // and a strip that goes another way has none.
    if (!asked.border.empty() && params_.angle == 0.0f && !given_ && !ends_) {
        plan.amountMin = 0.0f;
    }
    if (shaped()) {
        // Its walls may cross themselves near 0 by design, so no fold bounds it,
        // and have area there, so the mesh is put at 0 and every edge of theirs
        // is new to the crease rule.
        plan.touchedAreNew = true;
        ApplyAmount(mesh, plan, 0.0f);
    } else {
        AmountRange(mesh, plan);
    }
    return tool_.done();
}

} // namespace

ModelPlan PlanExtrudeBorder(Mesh& handed, const PointTable& points, const ElementSet& edges,
                            const EdgeExtrudeParams& params) {
    ToolScope tool(handed);
    return EdgeStrip(tool, points, params, {}).plan(edges, false);
}

ModelPlan PlanExtrudeEdges(Mesh& handed, const PointTable& points, const ElementSet& edges,
                           const EdgeExtrudeParams& params) {
    ToolScope tool(handed);
    return EdgeStrip(tool, points, params, {}).plan(edges, true);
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
    const std::vector<u8> onLine = onHingeLine(mesh, hinge);
    for (const u32 e : run) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        for (const u32 v : {topology.from(h).value(), topology.to(h).value()}) {
            if (v < onLine.size() && onLine[v] != 0) {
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
    ModelPlan plan = EdgeStrip(tool, points, {}, pinned).plan(edges, false);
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
