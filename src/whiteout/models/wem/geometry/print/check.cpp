// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/geometry/print/check.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <unordered_map>

#include "whiteout/models/wem/geometry/bvh.h"
#include "whiteout/models/wem/geometry/print/shells.h"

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

u64 EdgeKey(u32 a, u32 b) {
    return a < b ? (static_cast<u64>(a) << 32) | b : (static_cast<u64>(b) << 32) | a;
}

/// Whether segment p→q passes through the inside of triangle abc (its ends
/// and the triangle's border excluded by @p eps, a fraction).
bool SegmentCrosses(const Vector3f& p, const Vector3f& q, const Vector3f& a, const Vector3f& b,
                    const Vector3f& c, f32 eps) {
    const Vector3f d = q - p;
    const Vector3f e1 = b - a;
    const Vector3f e2 = c - a;
    const Vector3f h = Cross(d, e2);
    const f32 det = Dot(e1, h);
    if (std::fabs(det) <= std::numeric_limits<f32>::min()) {
        return false; // parallel: coplanar contact is not a crossing
    }
    const f32 inv = 1.0f / det;
    const Vector3f s = p - a;
    const f32 u = Dot(s, h) * inv;
    if (u <= eps || u >= 1.0f - eps) {
        return false;
    }
    const Vector3f qv = Cross(s, e1);
    const f32 v = Dot(d, qv) * inv;
    if (v <= eps || u + v >= 1.0f - eps) {
        return false;
    }
    const f32 t = Dot(e2, qv) * inv;
    return t > eps && t < 1.0f - eps;
}

bool TrianglesCross(const Surface& s, u32 x, u32 y) {
    const auto& tx = s.triangles[x];
    const auto& ty = s.triangles[y];
    const Vector3f a[3] = {s.points[tx[0]], s.points[tx[1]], s.points[tx[2]]};
    const Vector3f b[3] = {s.points[ty[0]], s.points[ty[1]], s.points[ty[2]]};
    constexpr f32 eps = 1e-5f;
    for (u32 k = 0; k < 3; ++k) {
        if (SegmentCrosses(a[k], a[(k + 1) % 3], b[0], b[1], b[2], eps) ||
            SegmentCrosses(b[k], b[(k + 1) % 3], a[0], a[1], a[2], eps)) {
            return true;
        }
    }
    return false;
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

} // namespace

PrintReport CheckSolid(const Surface& surface, const CheckOptions& options) {
    PrintReport report;
    const u32 count = surface.triangleCount();
    report.triangles = count;
    report.tooFewTriangles = count < 4;
    if (count == 0) {
        return report;
    }

    // Edges.
    std::unordered_map<u64, std::vector<std::pair<u32, u32>>> uses; // key → (triangle, from point)
    uses.reserve(static_cast<std::size_t>(count) * 2);
    for (u32 t = 0; t < count; ++t) {
        const auto& v = surface.triangles[t];
        for (u32 k = 0; k < 3; ++k) {
            uses[EdgeKey(v[k], v[(k + 1) % 3])].emplace_back(t, v[k]);
        }
    }
    for (const auto& [key, list] : uses) {
        if (list.size() == 1) {
            ++report.openEdges;
        } else if (list.size() > 2) {
            ++report.nonManifoldEdges;
        } else if (list[0].second == list[1].second) {
            ++report.misWoundEdges;
        }
    }

    // Faces, size, area.
    Vector3f low = surface.points[surface.triangles[0][0]];
    Vector3f high = low;
    std::vector<f32> area(count);
    for (u32 t = 0; t < count; ++t) {
        const Vector3f n = surface.areaNormal(t);
        area[t] = 0.5f * std::sqrt(Dot(n, n));
        report.area += area[t];
        for (u32 v : surface.triangles[t]) {
            const Vector3f& p = surface.points[v];
            low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
        }
    }
    report.size = high - low;
    const f32 extent = std::max({report.size.x, report.size.y, report.size.z, 1e-6f});
    const f32 minArea = extent * extent * 1e-12f;
    for (u32 t = 0; t < count; ++t) {
        report.zeroAreaFaces += area[t] <= minArea ? 1u : 0u;
    }

    // Shells: orientation and volume.
    const Islands islands = FindIslands(surface);
    report.shells = islands.count;
    std::vector<f64> volume(islands.count, 0.0);
    const Vector3f centre = (low + high) * 0.5f;
    for (u32 t = 0; t < count; ++t) {
        const Vector3f a = surface.points[surface.triangles[t][0]] - centre;
        const Vector3f b = surface.points[surface.triangles[t][1]] - centre;
        const Vector3f c = surface.points[surface.triangles[t][2]] - centre;
        volume[islands.islandOf[t]] += static_cast<f64>(Dot(a, Cross(b, c))) / 6.0;
    }
    for (u32 i = 0; i < islands.count; ++i) {
        if (islands.closed[i] != 0) {
            report.volume += volume[i];
        }
    }

    // Crossings, through the tree; faces sharing a point are neighbours, not a crossing.
    std::vector<u32> indices;
    indices.reserve(static_cast<std::size_t>(count) * 3);
    for (const auto& t : surface.triangles) {
        indices.insert(indices.end(), t.begin(), t.end());
    }
    TriangleBvh tree;
    tree.build(indices, surface.points);
    UnionFind touching(islands.count);
    std::vector<u32> near;
    for (u32 t = 0; t < count; ++t) {
        const auto& v = surface.triangles[t];
        Vector3f tl = surface.points[v[0]];
        Vector3f th = tl;
        for (u32 k = 1; k < 3; ++k) {
            const Vector3f& p = surface.points[v[k]];
            tl = {std::min(tl.x, p.x), std::min(tl.y, p.y), std::min(tl.z, p.z)};
            th = {std::max(th.x, p.x), std::max(th.y, p.y), std::max(th.z, p.z)};
        }
        near.clear();
        tree.overlapping(tl, th, near);
        for (u32 u : near) {
            if (u <= t) {
                continue;
            }
            const auto& w = surface.triangles[u];
            bool shares = false;
            for (u32 a : v) {
                shares = shares || a == w[0] || a == w[1] || a == w[2];
            }
            if (shares || !TrianglesCross(surface, t, u)) {
                continue;
            }
            if (islands.islandOf[t] == islands.islandOf[u]) {
                ++report.crossingWithin;
            } else {
                ++report.crossingBetween;
                touching.join(islands.islandOf[t], islands.islandOf[u]);
            }
        }
    }

    // Nesting: a shell inside another, by the parity of a ray from one of its points.
    std::vector<u8> nested(islands.count, 0);
    if (islands.count > 1) {
        std::vector<u32> firstOf(islands.count, kNoPart);
        for (u32 t = 0; t < count; ++t) {
            if (firstOf[islands.islandOf[t]] == kNoPart) {
                firstOf[islands.islandOf[t]] = t;
            }
        }
        const Vector3f up{0.0123f, 0.0071f, 1.0f}; // off the axes, so it misses edges
        for (u32 i = 0; i < islands.count; ++i) {
            const auto& v = surface.triangles[firstOf[i]];
            const Vector3f from = (surface.points[v[0]] + surface.points[v[1]] + surface.points[v[2]]) * (1.0f / 3.0f);
            std::vector<u32> hits(islands.count, 0);
            f32 along = 1e-4f * extent;
            for (u32 guard = 0; guard < 4096; ++guard) {
                const RayHit hit = tree.raycast(from, up, along);
                if (!hit.hit()) {
                    break;
                }
                ++hits[islands.islandOf[hit.triangle]];
                along = hit.distance + 1e-5f * extent;
            }
            for (u32 o = 0; o < islands.count; ++o) {
                if (o != i && (hits[o] & 1u) != 0) {
                    touching.join(i, o);
                    nested[i] = 1;
                }
            }
        }
        std::vector<f64> pieceArea(islands.count, 0.0);
        for (u32 t = 0; t < count; ++t) {
            pieceArea[touching.find(islands.islandOf[t])] += area[t];
        }
        const u32 main = static_cast<u32>(std::max_element(pieceArea.begin(), pieceArea.end()) - pieceArea.begin());
        for (u32 i = 0; i < islands.count; ++i) {
            report.loosePieces += touching.find(i) != main ? 1u : 0u;
        }
    }

    // A shell wound inward inside another is a void in it, which a solid may
    // hold; one inside nothing is inside out.
    for (u32 i = 0; i < islands.count; ++i) {
        if (islands.closed[i] != 0 && volume[i] < 0.0) {
            if (nested[i] != 0) {
                ++report.cavities;
            } else {
                ++report.inwardShells;
            }
        }
    }

    // Walls: from each sampled face a ray inward to the first face turned the other way.
    const u32 step = options.wallSamples == 0 ? 1u : std::max(1u, count / options.wallSamples);
    f64 sampled = 0.0;
    f64 thin = 0.0;
    f32 thinnest = std::numeric_limits<f32>::max();
    for (u32 t = 0; t < count; t += step) {
        const auto& v = surface.triangles[t];
        const Vector3f n = surface.areaNormal(t);
        const f32 length = std::sqrt(Dot(n, n));
        if (length <= 0.0f) {
            continue;
        }
        const Vector3f inward = n * (-1.0f / length);
        const Vector3f from = (surface.points[v[0]] + surface.points[v[1]] + surface.points[v[2]]) * (1.0f / 3.0f);
        sampled += area[t];
        // A sheet thickened to the wall measures the wall; a face met at no
        // distance is a fold through the shell, not a wall.
        f32 along = std::max(1e-5f * extent, options.wall * 0.01f);
        for (u32 guard = 0; guard < 16; ++guard) {
            const RayHit hit = tree.raycast(from, inward, along, options.wall * 0.99f);
            if (!hit.hit()) {
                break;
            }
            // A wall is a shell's own: another shell's face met inside is an overlap.
            if (hit.triangle != t && islands.islandOf[hit.triangle] == islands.islandOf[t] &&
                Dot(surface.areaNormal(hit.triangle), inward) > 0.0f) {
                thin += area[t];
                thinnest = std::min(thinnest, hit.distance);
                break;
            }
            along = hit.distance + 1e-5f * extent;
        }
    }
    report.thinShare = sampled > 0.0 ? static_cast<f32>(thin / sampled) : 0.0f;
    report.thinnest = thin > 0.0 ? thinnest : 0.0f;

    if (report.errors()) {
        report.level = PrintLevel::Broken;
    } else if (report.crossingBetween != 0 || report.crossingWithin != 0) {
        report.level = PrintLevel::Closed;
    } else {
        report.level = PrintLevel::OneSkin;
    }
    return report;
}

} // namespace print
} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
