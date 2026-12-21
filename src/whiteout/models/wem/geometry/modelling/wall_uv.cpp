// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "wall_uv.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/extrude.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../modelling_common.h"
#include "kit.h"
#include "regions.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using modellingdetail::faceArea;
using modellingdetail::Grown;
using modellingdetail::kFlatRatio;
using modellingdetail::kMaxUvSets;
using modellingdetail::kNegligible;
using modellingdetail::kSameUv;
using modellingdetail::layWalls;
using modellingdetail::planWalls;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::tableFor;
using modellingdetail::Twins;
using modellingdetail::unitOr;
using modellingdetail::useAt;

/// @p p seen along @p axis with V down, as a texture is read, so a face that
/// looks back along the axis is not mirrored.
Vector2f projected(const Vector3f& p, u32 axis) {
    switch (axis) {
    case 0:
        return Vector2f{p.y, -p.z};
    case 1:
        return Vector2f{-p.x, -p.z};
    default:
        return Vector2f{p.x, -p.y};
    }
}

/// @p wall unfolded flat a row at a time from its foot, or from its top when
/// @p fromTop: each column vertex's (s, d). Exact for a plain wall; a twisted
/// row is laid by its own frame.
void unfoldWall(std::span<const Vector3f> places, const WallLayout::Wall& wall, bool fromTop,
                std::vector<Vector2f>& from, std::vector<Vector2f>& to) {
    const std::size_t levels = wall.from.size();
    const auto at = [&](u32 v) {
        return v < places.size() ? places[v] : Vector3f{0.0f, 0.0f, 0.0f};
    };
    from.assign(levels, Vector2f{0.0f, 0.0f});
    to.assign(levels, Vector2f{0.0f, 0.0f});
    const std::size_t first = fromTop ? levels - 1 : 0;
    to[first] = Vector2f{(at(wall.to[first]) - at(wall.from[first])).length(), 0.0f};
    Vector3f x3{1.0f, 0.0f, 0.0f};
    for (std::size_t step = 1; step < levels; ++step) {
        const std::size_t inner = fromTop ? levels - step : step - 1;
        const std::size_t outer = fromTop ? levels - 1 - step : step;
        const Vector3f nl = at(wall.from[inner]);
        const Vector3f nr = at(wall.to[inner]);
        const Vector3f l = at(wall.from[outer]) - nl;
        const Vector3f r = at(wall.to[outer]) - nr;
        x3 = unitOr(nr - nl, x3);
        const Vector3f rise = (l + r) * 0.5f;
        const Vector3f y3 = unitOr(rise - x3 * rise.dot(x3), Vector3f{0.0f, 0.0f, 0.0f});
        Vector2f x2 = to[inner] - from[inner];
        const f32 length = x2.length();
        x2 = length > kNegligible ? x2 * (1.0f / length) : Vector2f{1.0f, 0.0f};
        const Vector2f y2{-x2.y, x2.x};
        from[outer] = from[inner] + x2 * l.dot(x3) + y2 * l.dot(y3);
        to[outer] = to[inner] + x2 * r.dot(x3) + y2 * r.dot(y3);
    }
}

} // namespace

namespace modellingdetail {

/// Every wall corner of @p layout, in every set, laid at the positions now.
void layWalls(Mesh& mesh, const WallLayout& layout) {
    const Topology& topology = std::as_const(mesh).topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    const auto at = [&](u32 v) {
        return v < places.size() ? places[v] : Vector3f{0.0f, 0.0f, 0.0f};
    };
    // Each wall's columns: (s, d) for a fold; for a strip, (u, d) from its
    // top-left; for a projection, the projected offset from there.
    std::vector<std::vector<Vector2f>> fromAt(layout.walls.size());
    std::vector<std::vector<Vector2f>> toAt(layout.walls.size());
    for (std::size_t w = 0; w < layout.walls.size(); ++w) {
        const WallLayout::Wall& wall = layout.walls[w];
        if (wall.extend) {
            unfoldWall(places, wall, wall.fromTop, fromAt[w], toAt[w]);
        }
    }
    for (const WallLayout::Strip& strip : layout.strips) {
        if (strip.walls.empty()) {
            continue;
        }
        const std::size_t levels = layout.walls[strip.walls.front()].from.size();
        const std::size_t top = levels - 1;
        if (layout.project) {
            const Vector2f origin =
                projected(at(layout.walls[strip.walls.front()].from[top]), layout.axis);
            for (const u32 w : strip.walls) {
                const WallLayout::Wall& wall = layout.walls[w];
                fromAt[w].clear();
                toAt[w].clear();
                for (std::size_t k = 0; k < levels; ++k) {
                    fromAt[w].push_back(projected(at(wall.from[k]), layout.axis) - origin);
                    toAt[w].push_back(projected(at(wall.to[k]), layout.axis) - origin);
                }
            }
            continue;
        }
        // Each level runs its own length round the loop, centred on the top's,
        // so a tapered loop is a trapezoid true to both its edges.
        std::vector<f32> total(levels, 0.0f);
        for (const u32 w : strip.walls) {
            for (std::size_t k = 0; k < levels; ++k) {
                total[k] += (at(layout.walls[w].to[k]) - at(layout.walls[w].from[k])).length();
            }
        }
        std::vector<f32> run(levels, 0.0f);
        for (std::size_t k = 0; k < levels; ++k) {
            run[k] = (total[top] - total[k]) * 0.5f;
        }
        for (const u32 w : strip.walls) {
            const WallLayout::Wall& wall = layout.walls[w];
            if (wall.extend) {
                for (std::size_t k = 0; k < levels; ++k) {
                    run[k] += (at(wall.to[k]) - at(wall.from[k])).length();
                }
                continue;
            }
            fromAt[w].assign(levels, Vector2f{0.0f, 0.0f});
            toAt[w].assign(levels, Vector2f{0.0f, 0.0f});
            f32 downFrom = 0.0f;
            f32 downTo = 0.0f;
            for (std::size_t k = levels; k-- > 0;) {
                if (k < top) {
                    downFrom += (at(wall.from[k + 1]) - at(wall.from[k])).length();
                    downTo += (at(wall.to[k + 1]) - at(wall.to[k])).length();
                }
                const f32 length = (at(wall.to[k]) - at(wall.from[k])).length();
                fromAt[w][k] = Vector2f{run[k], downFrom};
                toAt[w][k] = Vector2f{run[k] + length, downTo};
                run[k] += length;
            }
        }
    }
    for (std::size_t s = 0; s < layout.sets.size(); ++s) {
        const std::span<Vector2f> uv =
            mesh.attributes.get<Vector2f>(names::uv(layout.sets[s]), Domain::Halfedge);
        if (uv.empty()) {
            continue;
        }
        for (std::size_t w = 0; w < layout.walls.size(); ++w) {
            const WallLayout::Wall& wall = layout.walls[w];
            if (fromAt[w].size() != wall.from.size() || wall.strip >= layout.strips.size()) {
                continue;
            }
            const WallLayout::Strip& strip = layout.strips[wall.strip];
            for (std::size_t k = 0; k < wall.rows.size(); ++k) {
                if (wall.rows[k] >= topology.faceCount()) {
                    continue;
                }
                for (const HalfedgeId h : topology.fh(FaceId(wall.rows[k]))) {
                    const u32 v = topology.from(h).value();
                    const Vector2f* c = v == wall.from[k]       ? &fromAt[w][k]
                                        : v == wall.from[k + 1] ? &fromAt[w][k + 1]
                                        : v == wall.to[k]       ? &toAt[w][k]
                                        : v == wall.to[k + 1]   ? &toAt[w][k + 1]
                                                                : nullptr;
                    if (c == nullptr || h.index() >= uv.size()) {
                        continue;
                    }
                    if (wall.extend) {
                        const WallFold& fold = wall.folds[s];
                        uv[h.index()] = fold.origin + fold.along * c->x + fold.across * c->y;
                    } else {
                        uv[h.index()] = strip.anchor[s] + *c * strip.density[s];
                    }
                }
            }
        }
    }
}

} // namespace modellingdetail

namespace {

/// Row @p k's vertex over @p vertex, as `growRings` built it: the vertex at the
/// foot, its copy at the top, a rung between.
u32 rungOf(const Grown& grown, u32 vertex, u32 copy, u32 k, u32 segments) {
    if (k == 0 || copy == vertex) {
        return vertex;
    }
    return k >= segments ? copy : grown.rungs[copy - grown.copies.front()][k - 1];
}

} // namespace

namespace modellingdetail {

/// Extrude's walls for `WallUv`: each wall's rows and columns, the faces either
/// side folded over its edges, and the loops it chains into. Read off the mesh
/// before its rebuild; the ids are the rebuilt mesh's. Null with no UV set.
std::shared_ptr<WallLayout> planWalls(const Mesh& mesh, const PointTable& points,
                                      const Twins& twins,
                                      const std::vector<std::vector<u32>>& regions,
                                      const std::vector<Grown>& rings, u32 segments, WallUv mode,
                                      u32 axis) {
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    auto layout = std::make_shared<WallLayout>();
    std::vector<std::span<const Vector2f>> uvs;
    for (u32 set = 0; set < kMaxUvSets; ++set) {
        if (mesh.attributes.has(names::uv(set), Domain::Halfedge)) {
            layout->sets.push_back(set);
            uvs.push_back(mesh.attributes.get<const Vector2f>(names::uv(set), Domain::Halfedge));
        }
    }
    if (uvs.empty()) {
        return nullptr;
    }
    layout->project = mode == WallUv::Project;
    layout->axis = std::min(axis, 2u);
    const PointTable& table = tableFor(points, topology.vertexCount());
    const auto uvAt = [&](std::size_t s, HalfedgeId h) {
        return h.index() < uvs[s].size() ? uvs[s][h.index()] : Vector2f{0.0f, 0.0f};
    };
    // @p face's UV map about its edge from @p a to @p b (its corners there @p ca
    // and @p cb), carried over the edge onto the side away from the face. Empty
    // where the face or its map is degenerate there.
    const auto foldOf = [&](FaceId face, u32 a, u32 b, HalfedgeId ca, HalfedgeId cb) {
        std::vector<WallFold> folds;
        if (a >= places.size() || b >= places.size()) {
            return folds;
        }
        Vector3f e = places[b] - places[a];
        const f32 length = e.length();
        if (length < kNegligible) {
            return folds;
        }
        e = e * (1.0f / length);
        HalfedgeId apex;
        f32 height = 0.0f;
        f32 run = 0.0f;
        for (const HalfedgeId c : topology.fh(face)) {
            const u32 v = topology.from(c).value();
            if (c == ca || c == cb || v >= places.size()) {
                continue;
            }
            const Vector3f q = places[v] - places[a];
            const f32 off = (q - e * q.dot(e)).length();
            if (off > height) {
                height = off;
                run = q.dot(e);
                apex = c;
            }
        }
        if (!apex.valid() || height < kFlatRatio * length) {
            return folds;
        }
        for (std::size_t s = 0; s < uvs.size(); ++s) {
            const Vector2f origin = uvAt(s, ca);
            const Vector2f along = (uvAt(s, cb) - origin) * (1.0f / length);
            const Vector2f into = (uvAt(s, apex) - origin - along * run) * (1.0f / height);
            const f32 det = along.x * into.y - along.y * into.x;
            if (!(std::abs(det) > kFlatRatio * along.length() * into.length())) {
                return std::vector<WallFold>{};
            }
            folds.push_back({origin, along, into * -1.0f});
        }
        return folds;
    };
    const auto same = [](const Vector2f& a, const Vector2f& b) {
        return std::abs(a.x - b.x) <= kSameUv && std::abs(a.y - b.y) <= kSameUv;
    };
    for (std::size_t r = 0; r < regions.size(); ++r) {
        const Grown& grown = rings[r];
        // The region's texel density per set, which its strips keep; a region
        // with no UV area to read gives each loop the unit square's width.
        f32 area = 0.0f;
        std::vector<f32> uvArea(uvs.size(), 0.0f);
        for (const u32 f : regions[r]) {
            area += faceArea(mesh, FaceId(f)).length();
            for (std::size_t s = 0; s < uvs.size(); ++s) {
                f32 twice = 0.0f;
                for (const HalfedgeId h : topology.fh(FaceId(f))) {
                    const Vector2f p = uvAt(s, h);
                    const Vector2f q = uvAt(s, topology.next(h));
                    twice += p.x * q.y - p.y * q.x;
                }
                uvArea[s] += std::abs(twice) * 0.5f;
            }
        }
        f32 perimeter = 0.0f;
        for (const HalfedgeId h : grown.boundary) {
            const u32 a = topology.from(h).value();
            const u32 b = topology.to(h).value();
            if (a < places.size() && b < places.size()) {
                perimeter += (places[b] - places[a]).length();
            }
        }
        std::vector<f32> density(uvs.size(), perimeter > kNegligible ? 1.0f / perimeter : 1.0f);
        for (std::size_t s = 0; s < uvs.size(); ++s) {
            if (area > kNegligible && uvArea[s] > kNegligible) {
                density[s] = std::sqrt(uvArea[s] / area);
            }
        }
        std::vector<u32> mine;
        std::vector<std::vector<Vector2f>> anchors;
        for (std::size_t i = 0; i < grown.boundary.size() && i < grown.walls.size(); ++i) {
            if (grown.walls[i] == kInvalidId) {
                continue;
            }
            const HalfedgeId h = grown.boundary[i];
            const HalfedgeId next = topology.next(h);
            const u32 f = topology.face(h).value();
            const u32 from = topology.from(h).value();
            const u32 to = topology.to(h).value();
            const u32 fromCopy = useAt(grown, from, f);
            const u32 toCopy = useAt(grown, to, f);
            WallLayout::Wall wall;
            for (u32 k = 0; k <= segments; ++k) {
                wall.from.push_back(rungOf(grown, from, fromCopy, k, segments));
                wall.to.push_back(rungOf(grown, to, toCopy, k, segments));
            }
            for (u32 k = 0; k < segments; ++k) {
                wall.rows.push_back(grown.walls[i] + k);
            }
            // The face outside the edge, across a crack's twin when the weld
            // kept one; its corners at the wall's from and to.
            FaceId outside;
            HalfedgeId outFrom;
            HalfedgeId outTo;
            if (const HalfedgeId g = Topology::opposite(h); topology.face(g).valid()) {
                outside = topology.face(g);
                outTo = g;
                outFrom = topology.next(g);
            } else {
                for (const u32 other : twins.of(Topology::edge(h).value())) {
                    for (u32 side = 0; side < 2 && !outside.valid(); ++side) {
                        const HalfedgeId t = Topology::halfedge(EdgeId(other), side);
                        if (topology.face(t).valid() &&
                            pointOf(table, topology.from(t).value()) == pointOf(table, to) &&
                            pointOf(table, topology.to(t).value()) == pointOf(table, from)) {
                            outside = topology.face(t);
                            outTo = t;
                            outFrom = topology.next(t);
                        }
                    }
                }
            }
            if (mode == WallUv::Extend || mode == WallUv::Automatic) {
                std::vector<WallFold> foot;
                if (outside.valid()) {
                    foot = foldOf(outside, from, to, outFrom, outTo);
                }
                // Automatic folds the outside up only where the texture already
                // ran on across the edge, so the wall shows what lay beside it.
                bool runsOn = !foot.empty();
                for (std::size_t s = 0; s < uvs.size() && runsOn; ++s) {
                    runsOn =
                        same(uvAt(s, outFrom), uvAt(s, h)) && same(uvAt(s, outTo), uvAt(s, next));
                }
                if (!foot.empty() && (mode == WallUv::Extend || runsOn)) {
                    wall.extend = true;
                    wall.folds = std::move(foot);
                } else if (mode == WallUv::Extend) {
                    std::vector<WallFold> top = foldOf(FaceId(f), from, to, h, next);
                    if (!top.empty()) {
                        wall.extend = true;
                        wall.fromTop = true;
                        wall.folds = std::move(top);
                    }
                }
            }
            std::vector<Vector2f> anchor;
            for (std::size_t s = 0; s < uvs.size(); ++s) {
                anchor.push_back(uvAt(s, h));
            }
            mine.push_back(static_cast<u32>(layout->walls.size()));
            anchors.push_back(std::move(anchor));
            layout->walls.push_back(std::move(wall));
        }
        // The walls chained by the copy they share at the top: open runs from
        // their first wall, then the closed loops.
        std::unordered_map<u32, std::size_t> startsAt;
        std::unordered_set<u32> ends;
        for (std::size_t i = 0; i < mine.size(); ++i) {
            startsAt.emplace(layout->walls[mine[i]].from.back(), i);
            ends.insert(layout->walls[mine[i]].to.back());
        }
        std::vector<u8> taken(mine.size(), 0);
        for (u32 pass = 0; pass < 2; ++pass) {
            for (std::size_t i = 0; i < mine.size(); ++i) {
                if (taken[i] != 0 ||
                    (pass == 0 && ends.count(layout->walls[mine[i]].from.back()) != 0)) {
                    continue;
                }
                WallLayout::Strip strip;
                strip.anchor = anchors[i];
                strip.density = density;
                for (std::size_t at = i; taken[at] == 0;) {
                    taken[at] = 1;
                    layout->walls[mine[at]].strip = static_cast<u32>(layout->strips.size());
                    strip.walls.push_back(mine[at]);
                    const auto found = startsAt.find(layout->walls[mine[at]].to.back());
                    if (found == startsAt.end()) {
                        break;
                    }
                    at = found->second;
                }
                layout->strips.push_back(std::move(strip));
            }
        }
    }
    return layout;
}

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
