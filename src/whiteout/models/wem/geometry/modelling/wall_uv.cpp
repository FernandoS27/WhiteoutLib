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

using modellingdetail::kNegligible;
using modellingdetail::unitOr;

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

namespace {

/// The mesh as `planWalls` reads it, before its rebuild: its UV sets, the face
/// outside each wall's edge, and a face's map folded over an edge.
class WallSource {
public:
    /// A face outside a wall's edge, with its corners at the wall's from and to.
    struct Outside {
        FaceId face;
        HalfedgeId from;
        HalfedgeId to;
    };

    WallSource(const RegionBuild& region, std::vector<std::span<const Vector2f>> uvs)
        : topology_(region.mesh.topology()), places_(positionsOf(region.mesh)),
          twins_(region.twins), table_(tableFor(region.points, topology_.vertexCount())),
          uvs_(std::move(uvs)) {}

    std::size_t sets() const {
        return uvs_.size();
    }
    Vector2f uvAt(std::size_t s, HalfedgeId h) const {
        return h.index() < uvs_[s].size() ? uvs_[s][h.index()] : Vector2f{0.0f, 0.0f};
    }
    Outside outsideOf(HalfedgeId h) const;
    std::vector<WallFold> foldOf(FaceId face, u32 a, u32 b, HalfedgeId ca, HalfedgeId cb) const;

private:
    const Topology& topology_;
    const std::span<const Vector3f> places_;
    const Twins& twins_;
    const PointTable& table_;
    const std::vector<std::span<const Vector2f>> uvs_;
};

/// The face outside @p h, the region's halfedge on a wall's edge: across a
/// crack's twin when the weld kept one.
WallSource::Outside WallSource::outsideOf(HalfedgeId h) const {
    Outside outside;
    if (const HalfedgeId g = Topology::opposite(h); topology_.face(g).valid()) {
        outside.face = topology_.face(g);
        outside.to = g;
        outside.from = topology_.next(g);
        return outside;
    }
    const u32 from = topology_.from(h).value();
    const u32 to = topology_.to(h).value();
    for (const u32 other : twins_.of(Topology::edge(h).value())) {
        for (u32 side = 0; side < 2 && !outside.face.valid(); ++side) {
            const HalfedgeId t = Topology::halfedge(EdgeId(other), side);
            if (topology_.face(t).valid() &&
                pointOf(table_, topology_.from(t).value()) == pointOf(table_, to) &&
                pointOf(table_, topology_.to(t).value()) == pointOf(table_, from)) {
                outside.face = topology_.face(t);
                outside.to = t;
                outside.from = topology_.next(t);
            }
        }
    }
    return outside;
}

/// @p face's UV map about its edge from @p a to @p b (its corners there @p ca
/// and @p cb), carried over the edge onto the side away from the face. Empty
/// where the face or its map is degenerate there.
std::vector<WallFold> WallSource::foldOf(FaceId face, u32 a, u32 b, HalfedgeId ca,
                                         HalfedgeId cb) const {
    std::vector<WallFold> folds;
    if (a >= places_.size() || b >= places_.size()) {
        return folds;
    }
    Vector3f e = places_[b] - places_[a];
    const f32 length = e.length();
    if (length < kNegligible) {
        return folds;
    }
    e = e * (1.0f / length);
    HalfedgeId apex;
    f32 height = 0.0f;
    f32 run = 0.0f;
    for (const HalfedgeId c : topology_.fh(face)) {
        const u32 v = topology_.from(c).value();
        if (c == ca || c == cb || v >= places_.size()) {
            continue;
        }
        const Vector3f q = places_[v] - places_[a];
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
    for (std::size_t s = 0; s < uvs_.size(); ++s) {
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
}

/// A wall's edge as the region face sees it: its halfedge there, the next one,
/// the face, and the edge's two ends.
struct WallEdge {
    HalfedgeId h;
    HalfedgeId next;
    u32 face = kInvalidId;
    u32 from = kInvalidId;
    u32 to = kInvalidId;
};

/// The outside face's map folded up over the wall from its foot; empty where
/// there is none to fold.
std::vector<WallFold> footOf(const WallSource& source, const WallEdge& edge,
                             WallSource::Outside& outside) {
    outside = source.outsideOf(edge.h);
    if (!outside.face.valid()) {
        return {};
    }
    return source.foldOf(outside.face, edge.from, edge.to, outside.from, outside.to);
}

/// Extend: the face outside folded up over the wall, so its texture runs on
/// with no seam at the foot; the region face folded down from the top where
/// there is none.
void extendWall(const WallSource& source, const WallEdge& edge, WallLayout::Wall& wall) {
    WallSource::Outside outside;
    std::vector<WallFold> foot = footOf(source, edge, outside);
    if (!foot.empty()) {
        wall.extend = true;
        wall.folds = std::move(foot);
        return;
    }
    std::vector<WallFold> top =
        source.foldOf(FaceId(edge.face), edge.from, edge.to, edge.h, edge.next);
    if (!top.empty()) {
        wall.extend = true;
        wall.fromTop = true;
        wall.folds = std::move(top);
    }
}

/// Automatic: Extend's fold from the foot only where the texture already ran
/// on across the edge, so the wall shows what lay beside it; its strip
/// elsewhere.
void automaticWall(const WallSource& source, const WallEdge& edge, WallLayout::Wall& wall) {
    const auto same = [](const Vector2f& a, const Vector2f& b) {
        return std::abs(a.x - b.x) <= kSameUv && std::abs(a.y - b.y) <= kSameUv;
    };
    WallSource::Outside outside;
    std::vector<WallFold> foot = footOf(source, edge, outside);
    bool runsOn = !foot.empty();
    for (std::size_t s = 0; s < source.sets() && runsOn; ++s) {
        runsOn = same(source.uvAt(s, outside.from), source.uvAt(s, edge.h)) &&
                 same(source.uvAt(s, outside.to), source.uvAt(s, edge.next));
    }
    if (runsOn) {
        wall.extend = true;
        wall.folds = std::move(foot);
    }
}

/// One wall laid as @p mode says: by a fold, set here, else by its strip. Strip
/// and Project lay every wall by its strip, Project through `layout.project`;
/// Preserve plans no walls.
void layWall(WallUv mode, const WallSource& source, const WallEdge& edge, WallLayout::Wall& wall) {
    switch (mode) {
    case WallUv::Extend:
        extendWall(source, edge, wall);
        return;
    case WallUv::Automatic:
        automaticWall(source, edge, wall);
        return;
    case WallUv::Preserve:
    case WallUv::Strip:
    case WallUv::Project:
        return;
    }
}

/// A region's texel density per set, which its strips keep; a region with no
/// UV area to read gives each loop the unit square's width.
std::vector<f32> densityOf(const Mesh& mesh, const WallSource& source,
                           const std::vector<u32>& faces, const Grown& grown) {
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    f32 area = 0.0f;
    std::vector<f32> uvArea(source.sets(), 0.0f);
    for (const u32 f : faces) {
        area += faceArea(mesh, FaceId(f)).length();
        for (std::size_t s = 0; s < source.sets(); ++s) {
            f32 twice = 0.0f;
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                const Vector2f p = source.uvAt(s, h);
                const Vector2f q = source.uvAt(s, topology.next(h));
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
    std::vector<f32> density(source.sets(), perimeter > kNegligible ? 1.0f / perimeter : 1.0f);
    for (std::size_t s = 0; s < source.sets(); ++s) {
        if (area > kNegligible && uvArea[s] > kNegligible) {
            density[s] = std::sqrt(uvArea[s] / area);
        }
    }
    return density;
}

/// The walls @p mine chained into strips by the copy they share at the top:
/// open runs from their first wall, then the closed loops. Each strip hangs
/// from its first wall's anchor.
void chainStrips(WallLayout& layout, const std::vector<u32>& mine,
                 const std::vector<std::vector<Vector2f>>& anchors,
                 const std::vector<f32>& density) {
    std::unordered_map<u32, std::size_t> startsAt;
    std::unordered_set<u32> ends;
    for (std::size_t i = 0; i < mine.size(); ++i) {
        startsAt.emplace(layout.walls[mine[i]].from.back(), i);
        ends.insert(layout.walls[mine[i]].to.back());
    }
    std::vector<u8> taken(mine.size(), 0);
    for (u32 pass = 0; pass < 2; ++pass) {
        for (std::size_t i = 0; i < mine.size(); ++i) {
            if (taken[i] != 0 ||
                (pass == 0 && ends.count(layout.walls[mine[i]].from.back()) != 0)) {
                continue;
            }
            WallLayout::Strip strip;
            strip.anchor = anchors[i];
            strip.density = density;
            for (std::size_t at = i; taken[at] == 0;) {
                taken[at] = 1;
                layout.walls[mine[at]].strip = static_cast<u32>(layout.strips.size());
                strip.walls.push_back(mine[at]);
                const auto found = startsAt.find(layout.walls[mine[at]].to.back());
                if (found == startsAt.end()) {
                    break;
                }
                at = found->second;
            }
            layout.strips.push_back(std::move(strip));
        }
    }
}

} // namespace

/// Extrude's walls for `WallUv`: each wall's rows and columns, the faces either
/// side folded over its edges, and the loops it chains into. Read off the mesh
/// before its rebuild; the ids are the rebuilt mesh's. Null with no UV set.
std::shared_ptr<WallLayout> planWalls(const RegionBuild& region, const std::vector<Grown>& rings,
                                      u32 segments, WallUv mode, u32 axis) {
    const Mesh& mesh = region.mesh;
    const Topology& topology = mesh.topology();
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
    const WallSource source(region, std::move(uvs));
    for (std::size_t r = 0; r < region.regions.size(); ++r) {
        const Grown& grown = rings[r];
        const std::vector<f32> density = densityOf(mesh, source, region.regions[r], grown);
        std::vector<u32> mine;
        std::vector<std::vector<Vector2f>> anchors;
        for (std::size_t i = 0; i < grown.boundary.size() && i < grown.walls.size(); ++i) {
            if (grown.walls[i] == kInvalidId) {
                continue;
            }
            WallEdge edge;
            edge.h = grown.boundary[i];
            edge.next = topology.next(edge.h);
            edge.face = topology.face(edge.h).value();
            edge.from = topology.from(edge.h).value();
            edge.to = topology.to(edge.h).value();
            const u32 fromCopy = useAt(grown, edge.from, edge.face);
            const u32 toCopy = useAt(grown, edge.to, edge.face);
            WallLayout::Wall wall;
            for (u32 k = 0; k <= segments; ++k) {
                wall.from.push_back(rungOf(grown, edge.from, fromCopy, k, segments));
                wall.to.push_back(rungOf(grown, edge.to, toCopy, k, segments));
            }
            for (u32 k = 0; k < segments; ++k) {
                wall.rows.push_back(grown.walls[i] + k);
            }
            layWall(mode, source, edge, wall);
            std::vector<Vector2f> anchor;
            for (std::size_t s = 0; s < source.sets(); ++s) {
                anchor.push_back(source.uvAt(s, edge.h));
            }
            mine.push_back(static_cast<u32>(layout->walls.size()));
            anchors.push_back(std::move(anchor));
            layout->walls.push_back(std::move(wall));
        }
        chainStrips(*layout, mine, anchors, density);
    }
    return layout;
}

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
