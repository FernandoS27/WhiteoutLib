// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/geometry/print/shells.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <optional>
#include <unordered_map>
#include <utility>

#include "whiteout/models/wem/geometry/boolean.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {
namespace print {

namespace {

Vector3f Cross(const Vector3f& a, const Vector3f& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

f32 Dot(const Vector3f& a, const Vector3f& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

f32 Length(const Vector3f& v) {
    return std::sqrt(Dot(v, v));
}

Vector3f Unit(const Vector3f& v) {
    const f32 length = Length(v);
    return length > 0.0f ? v * (1.0f / length) : Vector3f{0.0f, 0.0f, 0.0f};
}

u64 EdgeKey(u32 a, u32 b) {
    return a < b ? (static_cast<u64>(a) << 32) | b : (static_cast<u64>(b) << 32) | a;
}

struct UnionFind {
    std::vector<u32> parent;
    explicit UnionFind(std::size_t n) : parent(n) {
        std::iota(parent.begin(), parent.end(), 0u);
    }
    u32 find(u32 x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    }
    void join(u32 a, u32 b) {
        a = find(a);
        b = find(b);
        if (a != b) {
            parent[std::max(a, b)] = std::min(a, b);
        }
    }
};

/// One side of a triangle: triangle `t`'s edge from corner `k` to corner `k + 1`.
struct Use {
    u32 t;
    u32 k;
};

/// Every edge's uses, by its points.
std::unordered_map<u64, std::vector<Use>> EdgeUses(const Surface& surface) {
    std::unordered_map<u64, std::vector<Use>> uses;
    uses.reserve(surface.triangles.size() * 2);
    for (u32 t = 0; t < surface.triangleCount(); ++t) {
        const std::array<u32, 3>& v = surface.triangles[t];
        for (u32 k = 0; k < 3; ++k) {
            uses[EdgeKey(v[k], v[(k + 1) % 3])].push_back({t, k});
        }
    }
    return uses;
}

u32 From(const Surface& surface, const Use& use) {
    return surface.triangles[use.t][use.k];
}

/// Turns triangle @p t round, its corner values with it.
void Flip(Surface& surface, u32 t) {
    std::swap(surface.triangles[t][1], surface.triangles[t][2]);
    const auto swapCorners = [t](auto& values) {
        if (!values.empty()) {
            std::swap(values[t * 3 + 1], values[t * 3 + 2]);
        }
    };
    for (u32 s = 0; s < kUvSets; ++s) {
        swapCorners(surface.uv[s]);
    }
    swapCorners(surface.colour);
    swapCorners(surface.normal);
}

/// Six times the signed volume the triangles enclose, about @p origin.
f64 SignedVolume6(const Surface& surface, std::span<const u32> triangles, const Vector3f& origin) {
    f64 volume = 0.0;
    for (u32 t : triangles) {
        const Vector3f a = surface.points[surface.triangles[t][0]] - origin;
        const Vector3f b = surface.points[surface.triangles[t][1]] - origin;
        const Vector3f c = surface.points[surface.triangles[t][2]] - origin;
        volume += static_cast<f64>(Dot(a, Cross(b, c)));
    }
    return volume;
}

std::vector<std::vector<u32>> TrianglesByIsland(const Islands& islands) {
    std::vector<std::vector<u32>> by(islands.count);
    for (u32 t = 0; t < islands.islandOf.size(); ++t) {
        by[islands.islandOf[t]].push_back(t);
    }
    return by;
}

/// The listed triangles as a surface of their own.
Surface Extract(const Surface& surface, std::span<const u32> triangles) {
    Surface out;
    std::unordered_map<u32, u32> pointOf;
    for (u32 t : triangles) {
        std::array<u32, 3> v{};
        for (u32 k = 0; k < 3; ++k) {
            const u32 p = surface.triangles[t][k];
            auto [found, inserted] = pointOf.emplace(p, static_cast<u32>(out.points.size()));
            if (inserted) {
                out.points.push_back(surface.points[p]);
            }
            v[k] = found->second;
        }
        out.triangles.push_back(v);
        out.part.push_back(surface.part[t]);
        out.made.push_back(surface.made[t]);
        for (u32 k = 0; k < 3; ++k) {
            for (u32 s = 0; s < kUvSets; ++s) {
                if (surface.hasUv(s)) {
                    out.uv[s].push_back(surface.uv[s][t * 3 + k]);
                }
            }
            if (!surface.colour.empty()) {
                out.colour.push_back(surface.colour[t * 3 + k]);
            }
            if (!surface.normal.empty()) {
                out.normal.push_back(surface.normal[t * 3 + k]);
            }
        }
    }
    return out;
}

// --- caps --------------------------------------------------------------------

/// Ear clipping of @p loop (point ids, already in the cap's winding) on its
/// best-fit plane. False when the outline folds there and no ear is left.
bool EarClip(const Surface& surface, std::span<const u32> loop, std::vector<std::array<u32, 3>>& out) {
    const std::size_t n = loop.size();
    Vector3f normal{0.0f, 0.0f, 0.0f};
    for (std::size_t i = 0; i < n; ++i) {
        const Vector3f& a = surface.points[loop[i]];
        const Vector3f& b = surface.points[loop[(i + 1) % n]];
        normal.x += (a.y - b.y) * (a.z + b.z);
        normal.y += (a.z - b.z) * (a.x + b.x);
        normal.z += (a.x - b.x) * (a.y + b.y);
    }
    normal = Unit(normal);
    if (Length(normal) == 0.0f) {
        return false;
    }
    const Vector3f helper = std::fabs(normal.x) < 0.9f ? Vector3f{1.0f, 0.0f, 0.0f} : Vector3f{0.0f, 1.0f, 0.0f};
    const Vector3f u = Unit(Cross(helper, normal));
    const Vector3f w = Cross(normal, u);
    std::vector<Vector2f> flat(n);
    for (std::size_t i = 0; i < n; ++i) {
        const Vector3f& p = surface.points[loop[i]];
        flat[i] = {Dot(p, u), Dot(p, w)};
    }
    const auto cross2 = [](const Vector2f& o, const Vector2f& a, const Vector2f& b) {
        return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
    };
    std::vector<u32> left(n);
    std::iota(left.begin(), left.end(), 0u);
    std::vector<std::array<u32, 3>> made;
    while (left.size() > 3) {
        bool clipped = false;
        const std::size_t m = left.size();
        for (std::size_t i = 0; i < m && !clipped; ++i) {
            const u32 ia = left[(i + m - 1) % m];
            const u32 ib = left[i];
            const u32 ic = left[(i + 1) % m];
            if (cross2(flat[ia], flat[ib], flat[ic]) <= 0.0f) {
                continue; // reflex or flat
            }
            bool empty = true;
            for (std::size_t j = 0; j < m && empty; ++j) {
                const u32 ip = left[j];
                if (ip == ia || ip == ib || ip == ic) {
                    continue;
                }
                const Vector2f& p = flat[ip];
                empty = !(cross2(flat[ia], flat[ib], p) >= 0.0f && cross2(flat[ib], flat[ic], p) >= 0.0f &&
                          cross2(flat[ic], flat[ia], p) >= 0.0f);
            }
            if (!empty) {
                continue;
            }
            made.push_back({loop[ia], loop[ib], loop[ic]});
            left.erase(left.begin() + static_cast<std::ptrdiff_t>(i));
            clipped = true;
        }
        if (!clipped) {
            return false;
        }
    }
    if (cross2(flat[left[0]], flat[left[1]], flat[left[2]]) <= 0.0f) {
        return false;
    }
    made.push_back({loop[left[0]], loop[left[1]], loop[left[2]]});
    out.insert(out.end(), made.begin(), made.end());
    return true;
}

/// A border loop: its points in the border's direction, and per point the
/// corner of the border triangle that starts there.
struct Loop {
    std::vector<u32> points;
    std::vector<std::pair<u32, u32>> corners;
    f32 length = 0.0f;
};

std::vector<Loop> BorderLoops(const Surface& surface, std::span<const u32> triangles,
                              const std::unordered_map<u64, std::vector<Use>>& uses) {
    // Border edges a→b by their start point; a point a fan split has one.
    std::unordered_map<u32, std::vector<Use>> startingAt;
    for (u32 t : triangles) {
        for (u32 k = 0; k < 3; ++k) {
            const u32 a = surface.triangles[t][k];
            const u32 b = surface.triangles[t][(k + 1) % 3];
            if (uses.at(EdgeKey(a, b)).size() == 1) {
                startingAt[a].push_back({t, k});
            }
        }
    }
    std::vector<Loop> loops;
    std::vector<u32> starts;
    starts.reserve(startingAt.size());
    for (const auto& [point, list] : startingAt) {
        starts.push_back(point);
    }
    std::sort(starts.begin(), starts.end()); // deterministic
    for (u32 start : starts) {
        while (!startingAt[start].empty()) {
            Loop loop;
            u32 at = start;
            bool closed = false;
            for (std::size_t guard = 0; guard <= surface.points.size(); ++guard) {
                auto found = startingAt.find(at);
                if (found == startingAt.end() || found->second.empty()) {
                    break;
                }
                const Use use = found->second.back();
                found->second.pop_back();
                const u32 next = surface.triangles[use.t][(use.k + 1) % 3];
                loop.points.push_back(at);
                loop.corners.emplace_back(use.t, use.k);
                loop.length += Length(surface.points[next] - surface.points[at]);
                at = next;
                if (at == start) {
                    closed = true;
                    break;
                }
            }
            if (closed && loop.points.size() >= 3) {
                loops.push_back(std::move(loop));
            }
        }
    }
    return loops;
}

/// Closes @p loop with faces turned against the border (each loop edge met
/// the other way round), coloured with the loop's mean.
bool Cap(Surface& surface, const Loop& loop, u32 part) {
    std::vector<u32> reversed(loop.points.rbegin(), loop.points.rend());
    std::vector<std::array<u32, 3>> triangles;
    const bool clipped = EarClip(surface, reversed, triangles);
    if (!clipped) {
        Vector3f centre{0.0f, 0.0f, 0.0f};
        for (u32 p : loop.points) {
            centre = centre + surface.points[p];
        }
        centre = centre * (1.0f / static_cast<f32>(loop.points.size()));
        const u32 middle = static_cast<u32>(surface.points.size());
        surface.points.push_back(centre);
        const std::size_t n = reversed.size();
        for (std::size_t i = 0; i < n; ++i) {
            triangles.push_back({middle, reversed[i], reversed[(i + 1) % n]});
        }
    }
    for (const std::array<u32, 3>& v : triangles) {
        const u32 t = surface.add(v, part, Made::Cap);
        surface.meanCorners(t, loop.corners);
    }
    return clipped;
}

// --- sheets ------------------------------------------------------------------

/// Thickens the island inward by @p wall: a back copy turned round and a rim
/// along every border. Returns the points thickened less than the wall.
u32 Thicken(Surface& surface, std::span<const u32> triangles, const std::vector<Loop>& loops, f32 wall) {
    std::unordered_map<u32, Vector3f> normalOf;
    for (u32 t : triangles) {
        const Vector3f n = surface.areaNormal(t);
        for (u32 v : surface.triangles[t]) {
            normalOf[v] = normalOf[v] + n;
        }
    }
    std::vector<u32> points;
    points.reserve(normalOf.size());
    for (auto& [point, n] : normalOf) {
        n = Unit(n);
        points.push_back(point);
    }
    std::sort(points.begin(), points.end());
    std::unordered_map<u32, f32> depth;
    for (u32 p : points) {
        depth[p] = wall;
    }
    const auto backOf = [&](u32 p) { return surface.points[p] - normalOf[p] * depth[p]; };
    // A face whose back copy turns over has its points' depth halved.
    for (u32 round = 0; round < 5; ++round) {
        bool turned = false;
        for (u32 t : triangles) {
            const std::array<u32, 3>& v = surface.triangles[t];
            const Vector3f a = backOf(v[0]);
            const Vector3f b = backOf(v[1]);
            const Vector3f c = backOf(v[2]);
            if (Dot(Cross(b - a, c - a), surface.areaNormal(t)) <= 0.0f) {
                for (u32 p : v) {
                    depth[p] *= 0.5f;
                }
                turned = true;
            }
        }
        if (!turned) {
            break;
        }
    }
    std::unordered_map<u32, u32> back;
    u32 thinned = 0;
    for (u32 p : points) {
        back[p] = static_cast<u32>(surface.points.size());
        surface.points.push_back(backOf(p));
        thinned += depth[p] < wall ? 1u : 0u;
    }
    for (u32 t : triangles) {
        const std::array<u32, 3> v = surface.triangles[t];
        surface.add({back[v[0]], back[v[2]], back[v[1]]}, surface.part[t], Made::Back, &surface, t, {0, 2, 1});
    }
    for (const Loop& loop : loops) {
        const std::size_t n = loop.points.size();
        for (std::size_t i = 0; i < n; ++i) {
            const auto [t, ka] = loop.corners[i];
            const u32 kb = (ka + 1) % 3;
            const u32 a = loop.points[i];
            const u32 b = loop.points[(i + 1) % n];
            surface.add({b, a, back[a]}, surface.part[t], Made::Rim, &surface, t, {kb, ka, ka});
            surface.add({b, back[a], back[b]}, surface.part[t], Made::Rim, &surface, t, {kb, ka, kb});
        }
    }
    return thinned;
}

} // namespace

// --- step 1 ----------------------------------------------------------------------

CleanResult DropDeadFaces(Surface& surface, f32 tolerance) {
    CleanResult result;
    const u32 count = surface.triangleCount();
    std::vector<u8> keep(count, 1);
    std::vector<u8> partHad;
    const auto mark = [](std::vector<u8>& flags, u32 part) {
        if (part == kNoPart) {
            return;
        }
        if (flags.size() <= part) {
            flags.resize(part + 1, 0);
        }
        flags[part] = 1;
    };
    const f32 minArea2 = tolerance * tolerance;
    std::unordered_map<u64, std::vector<u32>> byPoints; // sorted corner pair → triangles, checked on the third
    std::vector<u8> twoSided;
    for (u32 t = 0; t < count; ++t) {
        mark(partHad, surface.part[t]);
        const std::array<u32, 3>& v = surface.triangles[t];
        if (v[0] == v[1] || v[1] == v[2] || v[0] == v[2] || Length(surface.areaNormal(t)) <= minArea2) {
            keep[t] = 0;
            ++result.zeroArea;
            continue;
        }
        std::array<u32, 3> sorted = v;
        std::sort(sorted.begin(), sorted.end());
        std::vector<u32>& same = byPoints[EdgeKey(sorted[0], sorted[1])];
        bool dropped = false;
        for (u32 other : same) {
            std::array<u32, 3> o = surface.triangles[other];
            std::array<u32, 3> os = o;
            std::sort(os.begin(), os.end());
            if (os != sorted) {
                continue;
            }
            // Same points: the same way round if t is o rotated.
            const bool sameWay = (v == o) || (v == std::array<u32, 3>{o[1], o[2], o[0]}) ||
                                 (v == std::array<u32, 3>{o[2], o[0], o[1]});
            if (sameWay) {
                ++result.duplicates;
            } else {
                ++result.twoSidedPairs;
                mark(twoSided, surface.part[t]);
            }
            keep[t] = 0;
            dropped = true;
            break;
        }
        if (!dropped) {
            same.push_back(t);
        }
    }
    std::vector<u8> partHas;
    for (u32 t = 0; t < count; ++t) {
        if (keep[t] != 0) {
            mark(partHas, surface.part[t]);
        }
    }
    for (u32 p = 0; p < partHad.size(); ++p) {
        if (partHad[p] != 0 && (p >= partHas.size() || partHas[p] == 0)) {
            result.emptied.push_back(p);
        }
    }
    for (u32 p = 0; p < twoSided.size(); ++p) {
        if (twoSided[p] != 0) {
            result.twoSided.push_back(p);
        }
    }
    surface.keepTriangles(keep);
    surface.dropUnusedPoints();
    return result;
}

// --- step 2 ----------------------------------------------------------------------

u32 WeldPoints(Surface& surface, f32 tolerance) {
    struct Cell {
        i64 x, y, z;
        bool operator==(const Cell&) const = default;
    };
    struct CellHash {
        std::size_t operator()(const Cell& c) const {
            return static_cast<std::size_t>(c.x * 73856093LL ^ c.y * 19349663LL ^ c.z * 83492791LL);
        }
    };
    const f64 size = std::max(static_cast<f64>(tolerance), 1e-12);
    const auto cellOf = [size](const Vector3f& p) {
        return Cell{static_cast<i64>(std::floor(p.x / size)), static_cast<i64>(std::floor(p.y / size)),
                    static_cast<i64>(std::floor(p.z / size))};
    };
    std::unordered_map<Cell, std::vector<u32>, CellHash> grid;
    grid.reserve(surface.points.size());
    std::vector<u32> into(surface.points.size());
    const f32 tolerance2 = tolerance * tolerance;
    u32 merged = 0;
    for (u32 i = 0; i < surface.points.size(); ++i) {
        const Vector3f& p = surface.points[i];
        const Cell c = cellOf(p);
        u32 found = kNoPart;
        for (i64 dx = -1; dx <= 1 && found == kNoPart; ++dx) {
            for (i64 dy = -1; dy <= 1 && found == kNoPart; ++dy) {
                for (i64 dz = -1; dz <= 1 && found == kNoPart; ++dz) {
                    auto bucket = grid.find(Cell{c.x + dx, c.y + dy, c.z + dz});
                    if (bucket == grid.end()) {
                        continue;
                    }
                    for (u32 j : bucket->second) {
                        const Vector3f d = surface.points[j] - p;
                        if (Dot(d, d) <= tolerance2) {
                            found = j;
                            break;
                        }
                    }
                }
            }
        }
        if (found == kNoPart) {
            grid[c].push_back(i);
            into[i] = i;
        } else {
            into[i] = found;
            ++merged;
        }
    }
    std::vector<u8> keep(surface.triangleCount(), 1);
    for (u32 t = 0; t < surface.triangleCount(); ++t) {
        std::array<u32, 3>& v = surface.triangles[t];
        for (u32& p : v) {
            p = into[p];
        }
        keep[t] = (v[0] != v[1] && v[1] != v[2] && v[0] != v[2]) ? 1 : 0;
    }
    surface.keepTriangles(keep);
    surface.dropUnusedPoints();
    return merged;
}

// --- step 3 ----------------------------------------------------------------------

FanResult SplitFans(Surface& surface) {
    FanResult result;
    const u32 count = surface.triangleCount();
    std::vector<Vector3f> unit(count);
    for (u32 t = 0; t < count; ++t) {
        unit[t] = Unit(surface.areaNormal(t));
    }
    // Per use (t * 3 + k), the use it is paired with across its edge.
    std::vector<u32> partner(static_cast<std::size_t>(count) * 3, kNoPart);
    const auto uses = EdgeUses(surface);
    std::vector<u64> keys;
    keys.reserve(uses.size());
    for (const auto& [key, list] : uses) {
        keys.push_back(key);
    }
    std::sort(keys.begin(), keys.end());
    for (u64 key : keys) {
        const std::vector<Use>& list = uses.at(key);
        if (list.size() == 2) {
            partner[list[0].t * 3 + list[0].k] = list[1].t * 3 + list[1].k;
            partner[list[1].t * 3 + list[1].k] = list[0].t * 3 + list[0].k;
            continue;
        }
        if (list.size() < 2) {
            continue;
        }
        ++result.edges;
        // Round the edge, a solid wedge lies between a face that runs it
        // backward and the next one round that runs it forward: pair those.
        const u32 a = static_cast<u32>(key >> 32);
        const u32 b = static_cast<u32>(key & 0xFFFFFFFFu);
        const Vector3f along = Unit(surface.points[b] - surface.points[a]);
        const Vector3f helper =
            std::fabs(along.x) < 0.9f ? Vector3f{1.0f, 0.0f, 0.0f} : Vector3f{0.0f, 1.0f, 0.0f};
        const Vector3f u = Unit(Cross(helper, along));
        const Vector3f w = Cross(along, u);
        std::vector<std::pair<f32, u32>> round;
        for (u32 i = 0; i < list.size(); ++i) {
            const std::array<u32, 3>& v = surface.triangles[list[i].t];
            const Vector3f wing = surface.points[v[(list[i].k + 2) % 3]] - surface.points[a];
            round.emplace_back(std::atan2(Dot(wing, w), Dot(wing, u)), i);
        }
        std::stable_sort(round.begin(), round.end());
        std::vector<u8> taken(list.size(), 0);
        const auto pair = [&](u32 i, u32 j) {
            taken[i] = taken[j] = 1;
            const u32 x = list[i].t * 3 + list[i].k;
            const u32 y = list[j].t * 3 + list[j].k;
            partner[x] = y;
            partner[y] = x;
        };
        const std::size_t n = round.size();
        for (std::size_t r = 0; r < n; ++r) {
            const u32 i = round[r].second;
            const u32 j = round[(r + 1) % n].second;
            const bool backward = From(surface, list[i]) == b;
            const bool forward = From(surface, list[j]) == a;
            if (taken[i] == 0 && taken[j] == 0 && backward && forward) {
                pair(i, j);
            }
        }
        // What winding cannot settle (faces not yet turned alike): the
        // flattest turn, faces the same way round after every opposite pair.
        struct Candidate {
            f32 score;
            u32 i, j;
        };
        std::vector<Candidate> candidates;
        for (u32 i = 0; i < list.size(); ++i) {
            for (u32 j = i + 1; j < list.size(); ++j) {
                if (taken[i] != 0 || taken[j] != 0) {
                    continue;
                }
                const bool opposite = From(surface, list[i]) != From(surface, list[j]);
                const f32 d = Dot(unit[list[i].t], unit[list[j].t]);
                candidates.push_back({opposite ? 2.0f + d : -d - 2.0f, i, j});
            }
        }
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Candidate& x, const Candidate& y) { return x.score > y.score; });
        for (const Candidate& c : candidates) {
            if (taken[c.i] == 0 && taken[c.j] == 0) {
                pair(c.i, c.j);
            }
        }
    }
    // Corners at one point are one fan when a paired edge joins them.
    UnionFind corners(static_cast<std::size_t>(count) * 3);
    for (u32 t = 0; t < count; ++t) {
        for (u32 k = 0; k < 3; ++k) {
            const u32 other = partner[t * 3 + k];
            if (other == kNoPart) {
                continue;
            }
            const u32 ot = other / 3;
            // This use runs corner k → k+1; find the partner's corners on the same points.
            const u32 a = surface.triangles[t][k];
            const u32 b = surface.triangles[t][(k + 1) % 3];
            for (u32 j = 0; j < 3; ++j) {
                const u32 p = surface.triangles[ot][j];
                if (p == a) {
                    corners.join(t * 3 + k, ot * 3 + j);
                } else if (p == b) {
                    corners.join(t * 3 + (k + 1) % 3, ot * 3 + j);
                }
            }
        }
    }
    // The first fan at a point keeps it; every other fan takes a copy.
    std::vector<u32> fanPoint(static_cast<std::size_t>(count) * 3, kNoPart);
    std::vector<u32> firstFan(surface.points.size(), kNoPart);
    std::vector<u8> split(surface.points.size(), 0);
    for (u32 t = 0; t < count; ++t) {
        for (u32 k = 0; k < 3; ++k) {
            const u32 root = corners.find(t * 3 + k);
            const u32 p = surface.triangles[t][k];
            if (fanPoint[root] == kNoPart) {
                if (firstFan[p] == kNoPart) {
                    firstFan[p] = root;
                    fanPoint[root] = p;
                } else {
                    fanPoint[root] = static_cast<u32>(surface.points.size());
                    surface.points.push_back(surface.points[p]);
                    split[p] = 1;
                }
            }
            surface.triangles[t][k] = fanPoint[root];
        }
    }
    for (u8 s : split) {
        result.pinched += s;
    }
    return result;
}

// --- step 4 ----------------------------------------------------------------------

Islands FindIslands(const Surface& surface) {
    Islands islands;
    const u32 count = surface.triangleCount();
    const auto uses = EdgeUses(surface);
    UnionFind join(count);
    for (const auto& [key, list] : uses) {
        if (list.size() == 2) {
            join.join(list[0].t, list[1].t);
        }
    }
    std::vector<u32> number(count, kNoPart);
    islands.islandOf.resize(count);
    for (u32 t = 0; t < count; ++t) {
        const u32 root = join.find(t);
        if (number[root] == kNoPart) {
            number[root] = islands.count++;
        }
        islands.islandOf[t] = number[root];
    }
    islands.closed.assign(islands.count, 1);
    for (const auto& [key, list] : uses) {
        if (list.size() != 2) {
            for (const Use& use : list) {
                islands.closed[islands.islandOf[use.t]] = 0;
            }
        }
    }
    return islands;
}

// --- step 5 ----------------------------------------------------------------------

OrientResult OrientOutward(Surface& surface, const Islands& islands) {
    OrientResult result;
    const u32 count = surface.triangleCount();
    const auto uses = EdgeUses(surface);
    // flip[t]: whether t runs against the island's first face.
    std::vector<i8> flip(count, -1);
    const auto byIsland = TrianglesByIsland(islands);
    std::vector<u32> queue;
    for (u32 island = 0; island < islands.count; ++island) {
        const std::vector<u32>& triangles = byIsland[island];
        if (triangles.empty()) {
            continue;
        }
        bool conflict = false;
        queue.assign(1, triangles.front());
        flip[triangles.front()] = 0;
        for (std::size_t q = 0; q < queue.size(); ++q) {
            const u32 t = queue[q];
            for (u32 k = 0; k < 3; ++k) {
                const u32 a = surface.triangles[t][k];
                const u32 b = surface.triangles[t][(k + 1) % 3];
                const std::vector<Use>& list = uses.at(EdgeKey(a, b));
                if (list.size() != 2) {
                    continue;
                }
                const Use& other = list[0].t == t && list[0].k == k ? list[1] : list[0];
                // Agreeing faces run a shared edge opposite ways.
                const bool sameWay = From(surface, other) == a;
                const i8 want = static_cast<i8>(flip[t] ^ (sameWay ? 1 : 0));
                if (flip[other.t] < 0) {
                    flip[other.t] = want;
                    queue.push_back(other.t);
                } else if (flip[other.t] != want) {
                    conflict = true;
                }
            }
        }
        if (conflict) {
            ++result.nonOrientable;
        }
        // Turn the smaller side, so the faces counted are the ones that disagreed.
        u32 against = 0;
        for (u32 t : triangles) {
            against += flip[t] == 1 ? 1u : 0u;
        }
        const i8 turn = against * 2 > triangles.size() ? 0 : 1;
        for (u32 t : triangles) {
            if (flip[t] == turn) {
                Flip(surface, t);
                ++result.flippedFaces;
            }
        }
        // Outward: a closed island by its volume, an open one by its normals.
        bool reverse = false;
        if (islands.closed[island] != 0) {
            Vector3f centre{0.0f, 0.0f, 0.0f};
            for (u32 t : triangles) {
                centre = centre + surface.points[surface.triangles[t][0]];
            }
            centre = centre * (1.0f / static_cast<f32>(triangles.size()));
            reverse = SignedVolume6(surface, triangles, centre) < 0.0;
        } else if (!surface.normal.empty()) {
            f64 agree = 0.0;
            for (u32 t : triangles) {
                const Vector3f n = surface.areaNormal(t);
                for (u32 k = 0; k < 3; ++k) {
                    agree += Dot(n, surface.normal[t * 3 + k]);
                }
            }
            reverse = agree < 0.0;
        }
        if (reverse) {
            for (u32 t : triangles) {
                Flip(surface, t);
            }
            ++result.reversed;
        }
    }
    return result;
}

// --- steps 6, 7 --------------------------------------------------------------------

OpenResult CloseOpenParts(Surface& surface, const Islands& islands, const ShellsOptions& options) {
    OpenResult result;
    const auto uses = EdgeUses(surface);
    const auto byIsland = TrianglesByIsland(islands);
    for (u32 island = 0; island < islands.count; ++island) {
        if (islands.closed[island] != 0 || byIsland[island].empty()) {
            continue;
        }
        const std::vector<u32>& triangles = byIsland[island];
        for (u32 t : triangles) {
            if (surface.part[t] != kNoPart) {
                result.openParts.push_back(surface.part[t]);
            }
        }
        const std::vector<Loop> loops = BorderLoops(surface, triangles, uses);
        if (loops.empty()) {
            continue;
        }
        const u32 part = surface.part[triangles.front()];
        OpenRule rule = part < options.rules.size() ? options.rules[part] : OpenRule::Auto;
        if (rule == OpenRule::Auto) {
            f64 area = 0.0;
            for (u32 t : triangles) {
                area += 0.5 * Length(surface.areaNormal(t));
            }
            rule = OpenRule::Fill;
            for (const Loop& loop : loops) {
                const f64 measure = area > 0.0 ? static_cast<f64>(loop.length) * loop.length / area : 1e30;
                if (measure >= options.socketMeasure) {
                    rule = OpenRule::Thicken;
                }
            }
        }
        if (rule == OpenRule::Fill) {
            for (const Loop& loop : loops) {
                ++result.sockets;
                result.fannedCaps += Cap(surface, loop, part) ? 0u : 1u;
            }
        } else {
            ++result.sheets;
            result.thinnedPoints += Thicken(surface, triangles, loops, options.wall);
        }
    }
    std::sort(result.openParts.begin(), result.openParts.end());
    result.openParts.erase(std::unique(result.openParts.begin(), result.openParts.end()), result.openParts.end());
    return result;
}

// --- step 9 ----------------------------------------------------------------------

UniteResult Unite(Surface& surface) {
    UniteResult result;
    const Islands islands = FindIslands(surface);
    const auto byIsland = TrianglesByIsland(islands);
    std::vector<u32> closed;
    for (u32 island = 0; island < islands.count; ++island) {
        if (islands.closed[island] != 0) {
            closed.push_back(island);
        }
    }
    result.inputs = static_cast<u32>(closed.size());
    if (closed.size() < 2) {
        result.ok = true;
        return result;
    }
    result.ran = true;
    // Largest first: the body is the target the rest join.
    std::stable_sort(closed.begin(), closed.end(), [&](u32 a, u32 b) {
        return byIsland[a].size() > byIsland[b].size();
    });
    std::vector<Mesh> meshes;
    meshes.reserve(closed.size());
    for (u32 island : closed) {
        meshes.push_back(ToMesh(Extract(surface, byIsland[island])));
    }
    const bool normals = !surface.normal.empty();
    BooleanOptions options;
    options.op = BooleanOp::Union;
    options.faces = OperandFaces::JoinTarget;
    const auto openEdgesOf = [](const Surface& s) {
        u32 open = 0;
        for (const auto& [key, list] : EdgeUses(s)) {
            open += list.size() != 2 ? 1u : 0u;
        }
        return open;
    };

    // One union of every shell, as the kernel treats its inputs alike.
    std::vector<BooleanInput> inputs;
    for (std::size_t i = 0; i < meshes.size(); ++i) {
        inputs.push_back({&meshes[i], i != 0});
    }
    BooleanResult united = BooleanMeshes(inputs, options);
    result.failedFaces = united.failedFaces;
    if (!united.ok()) {
        result.refusal = ToString(united.refusal);
    }
    std::optional<Surface> joined;
    std::vector<u32> merged(closed.begin(), closed.end());
    if (united.ok() && !united.meshes.empty()) {
        Surface all = FromMesh(united.meshes.front(), normals);
        result.openEdges = openEdgesOf(all);
        if (result.openEdges == 0 && !all.triangles.empty()) {
            joined = std::move(all);
        }
    }

    // Where that came back open, shell by shell into the largest: a shell
    // whose union opens an edge stays apart, overlapping as modelled.
    if (!joined) {
        merged.assign(1, closed.front());
        Mesh body = meshes.front();
        std::vector<u32> waiting(meshes.size() - 1);
        std::iota(waiting.begin(), waiting.end(), 1u);
        // A shell that meets nothing yet may meet a shell merged after it.
        for (bool progress = true; progress && !waiting.empty();) {
            progress = false;
            std::vector<u32> still;
            for (u32 i : waiting) {
                const BooleanInput pair[2] = {{&body, false}, {&meshes[i], true}};
                BooleanResult step = BooleanMeshes(pair, options);
                if (step.ok() && !step.met) {
                    still.push_back(i);
                    continue;
                }
                std::optional<Surface> candidate;
                if (step.ok() && !step.meshes.empty()) {
                    candidate = FromMesh(step.meshes.front(), normals);
                }
                if (!candidate || candidate->triangles.empty() || openEdgesOf(*candidate) != 0) {
                    ++result.keptApart;
                    continue;
                }
                body = std::move(step.meshes.front());
                merged.push_back(closed[i]);
                progress = true;
            }
            waiting = std::move(still);
        }
        if (merged.size() > 1) {
            joined = FromMesh(body, normals);
        }
    }
    if (!joined) {
        return result;
    }
    result.merged = static_cast<u32>(merged.size());
    // The union replaces the shells it took; anything else stays as it was.
    std::vector<u8> keep(surface.triangleCount(), 1);
    for (u32 island : merged) {
        for (u32 t : byIsland[island]) {
            keep[t] = 0;
        }
    }
    surface.keepTriangles(keep);
    surface.dropUnusedPoints();
    surface.append(*joined);
    result.ok = result.keptApart == 0;
    return result;
}

ShellsResult MakeShells(Surface& surface, const ShellsOptions& options) {
    ShellsResult result;
    const f32 tolerance = WeldTolerance(surface);
    // Weld first: game meshes split their points at every UV seam, so a
    // two-sided pair only shares points once they are welded.
    result.welded = WeldPoints(surface, tolerance);
    result.clean = DropDeadFaces(surface, tolerance);
    result.fans = SplitFans(surface);
    Islands islands = FindIslands(surface);
    result.islands = islands.count;
    result.orient = OrientOutward(surface, islands);
    result.open = CloseOpenParts(surface, islands, options);
    if (options.unite) {
        result.unite = Unite(surface);
    }
    return result;
}

} // namespace print
} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
