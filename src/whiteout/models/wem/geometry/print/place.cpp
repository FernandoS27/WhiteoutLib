// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/geometry/print/place.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace whiteout {
namespace models {
namespace wem {
namespace geom {
namespace print {

namespace {

f32 Length2(const Vector3f& v) {
    return v.x * v.x + v.y * v.y + v.z * v.z;
}

/// A closed prism over @p ring (counter-clockwise seen from above), from
/// @p bottom to @p top.
void AddPrism(Surface& surface, std::span<const Vector2f> ring, Vector2f centre, f32 bottom, f32 top) {
    const u32 n = static_cast<u32>(ring.size());
    const u32 base = static_cast<u32>(surface.points.size());
    for (const Vector2f& p : ring) {
        surface.points.push_back({p.x, p.y, bottom});
    }
    for (const Vector2f& p : ring) {
        surface.points.push_back({p.x, p.y, top});
    }
    const u32 lowCentre = static_cast<u32>(surface.points.size());
    surface.points.push_back({centre.x, centre.y, bottom});
    surface.points.push_back({centre.x, centre.y, top});
    const u32 highCentre = lowCentre + 1;
    for (u32 i = 0; i < n; ++i) {
        const u32 j = (i + 1) % n;
        const u32 bi = base + i;
        const u32 bj = base + j;
        const u32 ti = base + n + i;
        const u32 tj = base + n + j;
        surface.add({bi, bj, tj}, kNoPart, Made::Base);
        surface.add({bi, tj, ti}, kNoPart, Made::Base);
        surface.add({highCentre, ti, tj}, kNoPart, Made::Base);
        surface.add({lowCentre, bj, bi}, kNoPart, Made::Base);
    }
}

} // namespace

bool AddBase(Surface& surface, const BaseOptions& options) {
    if (options.shape == BaseShape::None || surface.points.empty()) {
        return false;
    }
    f32 low = std::numeric_limits<f32>::max();
    f32 high = std::numeric_limits<f32>::lowest();
    for (const Vector3f& p : surface.points) {
        low = std::min(low, p.z);
        high = std::max(high, p.z);
    }
    const f32 band = std::max((high - low) / 20.0f, 1.0f);
    Vector2f boxLow{std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max()};
    Vector2f boxHigh{std::numeric_limits<f32>::lowest(), std::numeric_limits<f32>::lowest()};
    std::vector<Vector2f> foot;
    for (const Vector3f& p : surface.points) {
        if (p.z <= low + band) {
            foot.push_back({p.x, p.y});
            boxLow = {std::min(boxLow.x, p.x), std::min(boxLow.y, p.y)};
            boxHigh = {std::max(boxHigh.x, p.x), std::max(boxHigh.y, p.y)};
        }
    }
    if (foot.empty()) {
        return false;
    }
    const Vector2f centre{(boxLow.x + boxHigh.x) * 0.5f, (boxLow.y + boxHigh.y) * 0.5f};
    const f32 top = low + options.sink;
    const f32 bottom = top - options.thickness;
    std::vector<Vector2f> ring;
    if (options.shape == BaseShape::Round) {
        f32 radius = 0.0f;
        for (const Vector2f& p : foot) {
            const f32 dx = p.x - centre.x;
            const f32 dy = p.y - centre.y;
            radius = std::max(radius, std::sqrt(dx * dx + dy * dy));
        }
        radius += options.margin;
        const u32 segments = 96;
        for (u32 i = 0; i < segments; ++i) {
            const f32 a = 6.28318530718f * static_cast<f32>(i) / static_cast<f32>(segments);
            ring.push_back({centre.x + radius * std::cos(a), centre.y + radius * std::sin(a)});
        }
    } else {
        const f32 m = options.margin;
        ring = {{boxLow.x - m, boxLow.y - m},
                {boxHigh.x + m, boxLow.y - m},
                {boxHigh.x + m, boxHigh.y + m},
                {boxLow.x - m, boxHigh.y + m}};
    }
    AddPrism(surface, ring, centre, bottom, top);
    return true;
}

Vector3f PutOnGround(Surface& surface) {
    if (surface.points.empty()) {
        return {0.0f, 0.0f, 0.0f};
    }
    Vector3f low = surface.points.front();
    for (const Vector3f& p : surface.points) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
    }
    for (Vector3f& p : surface.points) {
        p = p - low;
    }
    return low * -1.0f;
}

SnapResult SnapToGrid(Surface& surface, f32 step) {
    SnapResult result;
    const f64 inverse = 1.0 / static_cast<f64>(step);
    const auto snap = [&](f32 c) {
        return static_cast<f32>(static_cast<f64>(std::llround(static_cast<f64>(c) * inverse)) / inverse);
    };
    // Each point stays a point of its own: two that land together may be a
    // fan's split copies or two shells touching, and joining them would give
    // their edges a third face.
    for (Vector3f& p : surface.points) {
        p = {snap(p.x), snap(p.y), snap(p.z)};
    }
    // A face left flat goes by collapsing its shortest edge: its neighbour
    // across that edge goes with it, and every other face keeps its sides.
    const f64 flat = static_cast<f64>(step) * static_cast<f64>(step) * 1e-6;
    std::vector<u32> merge(surface.points.size());
    for (u32 round = 0; round < 64; ++round) {
        for (u32 i = 0; i < merge.size(); ++i) {
            merge[i] = i;
        }
        std::vector<u8> touched(surface.points.size(), 0);
        bool any = false;
        for (u32 t = 0; t < surface.triangleCount(); ++t) {
            const std::array<u32, 3>& v = surface.triangles[t];
            if (v[0] == v[1] || v[1] == v[2] || v[0] == v[2]) {
                continue;
            }
            if (static_cast<f64>(Length2(surface.areaNormal(t))) > flat) {
                continue;
            }
            if (touched[v[0]] != 0 || touched[v[1]] != 0 || touched[v[2]] != 0) {
                continue; // next round, once this round's collapses are done
            }
            u32 best = 0;
            f32 shortest = std::numeric_limits<f32>::max();
            for (u32 k = 0; k < 3; ++k) {
                const f32 l = Length2(surface.points[v[(k + 1) % 3]] - surface.points[v[k]]);
                if (l < shortest) {
                    shortest = l;
                    best = k;
                }
            }
            const u32 a = v[best];
            const u32 b = v[(best + 1) % 3];
            merge[std::max(a, b)] = std::min(a, b);
            touched[v[0]] = touched[v[1]] = touched[v[2]] = 1;
            ++result.collapsed;
            any = true;
        }
        for (std::array<u32, 3>& t : surface.triangles) {
            for (u32& v : t) {
                v = merge[v];
            }
        }
        if (!any) {
            break;
        }
    }
    std::vector<u8> keep(surface.triangleCount(), 1);
    for (u32 t = 0; t < surface.triangleCount(); ++t) {
        const std::array<u32, 3>& v = surface.triangles[t];
        keep[t] = (v[0] != v[1] && v[1] != v[2] && v[0] != v[2]) ? 1 : 0;
    }
    surface.keepTriangles(keep);
    surface.dropUnusedPoints();
    return result;
}

} // namespace print
} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
