// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// Triangles with no area, mended rather than dropped: a mesh drops them
// (`Repair`), and a closed shell that loses one is open, so no union takes it.

#include <algorithm>
#include <cmath>
#include <iterator>
#include <optional>

#include "whiteout/models/wem/geometry/print/shells.h"
#include "whiteout/models/wem/geometry/repair.h"

#include "surface_edges.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {
namespace print {

namespace {

using Corners = std::array<u32, 3>;

class Mender {
public:
    explicit Mender(Surface& surface) : s_(surface), uses_(EdgeUses(surface)), gone_(surface.triangleCount(), 0) {}

    u32 run(std::vector<u32> flat);

private:
    bool flat(const Corners& v) const {
        return HasNoArea(v, s_.points);
    }
    f32 length(u32 a, u32 b) const {
        return Length(s_.points[b] - s_.points[a]);
    }
    /// The side of @p v that is longest, or shortest.
    u32 side(const Corners& v, bool longest) const {
        u32 best = 0;
        for (u32 k = 1; k < 3; ++k) {
            const f32 now = length(v[k], v[(k + 1) % 3]);
            const f32 then = length(v[best], v[(best + 1) % 3]);
            best = (longest ? now > then : now < then) ? k : best;
        }
        return best;
    }
    /// The use across side @p k of triangle @p t, wound to agree with it.
    std::optional<Use> across(u32 t, u32 k) const {
        const Corners& v = s_.triangles[t];
        const std::vector<Use>& list = uses_.at(EdgeKey(v[k], v[(k + 1) % 3]));
        if (list.size() != 2) {
            return std::nullopt;
        }
        const Use other = list[0].t == t ? list[1] : list[0];
        return other.t != t && From(s_, other) == v[(k + 1) % 3] ? std::optional(other) : std::nullopt;
    }
    void link(u32 t) {
        for (u32 k = 0; k < 3; ++k) {
            uses_[EdgeKey(s_.triangles[t][k], s_.triangles[t][(k + 1) % 3])].push_back({t, k});
        }
    }
    void unlink(u32 t) {
        for (u32 k = 0; k < 3; ++k) {
            const auto found = uses_.find(EdgeKey(s_.triangles[t][k], s_.triangles[t][(k + 1) % 3]));
            std::erase_if(found->second, [t](const Use& use) { return use.t == t; });
            if (found->second.empty()) {
                uses_.erase(found);
            }
        }
    }
    bool flip(u32 t);
    bool merge(u32 t, f32 reach);
    std::vector<u32> fan(u32 t, u32 k) const;

    Surface& s_;
    std::unordered_map<u64, std::vector<Use>> uses_;
    std::vector<u8> gone_;
};

/// The triangle's third corner lies on its longest side: the side goes, and a
/// new one joins that corner to the one across. Nothing drawn moves.
bool Mender::flip(u32 t) {
    const Corners v = s_.triangles[t];
    const u32 k = side(v, true);
    const u32 a = v[k];
    const u32 b = v[(k + 1) % 3];
    const u32 c = v[(k + 2) % 3];
    const std::optional<Use> other = across(t, k);
    if (!other) {
        return false;
    }
    const u32 o = other->t;
    const u32 d = s_.triangles[o][(other->k + 2) % 3];
    if (d == c || uses_.count(EdgeKey(c, d)) != 0) {
        return false; // A third face on that edge.
    }
    // Two good halves, or a shorter edge between slivers: so it ends.
    const Corners one{c, a, d};
    const Corners two{d, b, c};
    if (length(c, d) >= length(a, b) && (flat(one) || flat(two))) {
        return false;
    }
    const Vector3f along = s_.points[b] - s_.points[a];
    const f32 at = std::clamp(Dot(s_.points[c] - s_.points[a], along) / Dot(along, along), 0.0f, 1.0f);
    // Both halves take the neighbour's values: the sliver showed none.
    const auto share = [&](auto& values, const auto& between) {
        if (values.empty()) {
            return;
        }
        const auto vb = values[o * 3 + other->k];
        const auto va = values[o * 3 + (other->k + 1) % 3];
        const auto vd = values[o * 3 + (other->k + 2) % 3];
        const auto vc = between(va, vb);
        values[t * 3] = vc;
        values[t * 3 + 1] = va;
        values[t * 3 + 2] = vd;
        values[o * 3] = vd;
        values[o * 3 + 1] = vb;
        values[o * 3 + 2] = vc;
    };
    for (std::vector<Vector2f>& uv : s_.uv) {
        share(uv, [at](const Vector2f& l, const Vector2f& r) {
            return Vector2f{l.x + (r.x - l.x) * at, l.y + (r.y - l.y) * at};
        });
    }
    share(s_.colour, [at](const std::array<u8, 4>& l, const std::array<u8, 4>& r) {
        std::array<u8, 4> mixed{};
        for (u32 i = 0; i < 4; ++i) {
            mixed[i] = static_cast<u8>(std::lround(l[i] + (static_cast<f32>(r[i]) - l[i]) * at));
        }
        return mixed;
    });
    share(s_.normal, [at](const Vector3f& l, const Vector3f& r) { return Unit(l + (r - l) * at); });
    unlink(t);
    unlink(o);
    s_.triangles[t] = one;
    s_.triangles[o] = two;
    s_.part[t] = s_.part[o];
    s_.made[t] = s_.made[o];
    link(t);
    link(o);
    return true;
}

/// The triangles round corner @p k of @p t, itself first; none at a border.
std::vector<u32> Mender::fan(u32 t, u32 k) const {
    const u32 p = s_.triangles[t][k];
    std::vector<u32> round;
    for (u32 at = t, corner = k; round.empty() || at != t;) {
        round.push_back(at);
        // Over the side that ends at the corner.
        const std::optional<Use> next = across(at, (corner + 2) % 3);
        if (!next || round.size() > 256) {
            return {};
        }
        at = next->t;
        corner = next->k;
        if (s_.triangles[at][corner] != p) {
            return {};
        }
    }
    return round;
}

/// Its shortest side's two points made one, where that turns no triangle over.
bool Mender::merge(u32 t, f32 reach) {
    const Corners v = s_.triangles[t];
    const u32 k = side(v, false);
    const u32 keep = v[k];
    const u32 lose = v[(k + 1) % 3];
    const std::optional<Use> other = across(t, k);
    if (!other || length(keep, lose) > reach) {
        return false;
    }
    const std::vector<u32> kept = fan(t, k);
    const std::vector<u32> lost = fan(t, (k + 1) % 3);
    if (kept.empty() || lost.empty()) {
        return false;
    }
    // The two may share the corners across their side alone, or the merge
    // would fold the surface onto itself.
    const auto ring = [&](const std::vector<u32>& round) {
        std::vector<u32> points;
        for (u32 f : round) {
            points.insert(points.end(), s_.triangles[f].begin(), s_.triangles[f].end());
        }
        std::sort(points.begin(), points.end());
        points.erase(std::unique(points.begin(), points.end()), points.end());
        return points;
    };
    const std::vector<u32> a = ring(kept);
    const std::vector<u32> b = ring(lost);
    std::vector<u32> both;
    std::set_intersection(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(both));
    // The side's own two and the two across; and three faces at the least are left round it.
    if (both.size() != 4 || kept.size() + lost.size() < 7) {
        return false;
    }
    const auto moved = [&](u32 f) {
        Corners now = s_.triangles[f];
        std::replace(now.begin(), now.end(), lose, keep);
        return now;
    };
    const auto normal = [&](const Corners& c) {
        return Cross(s_.points[c[1]] - s_.points[c[0]], s_.points[c[2]] - s_.points[c[0]]);
    };
    for (u32 f : lost) {
        if (f != t && f != other->t && !flat(s_.triangles[f]) &&
            (flat(moved(f)) || Dot(normal(s_.triangles[f]), normal(moved(f))) <= 0.0f)) {
            return false;
        }
    }
    for (u32 f : lost) {
        unlink(f);
    }
    for (u32 f : lost) {
        if (f == t || f == other->t) {
            gone_[f] = 1;
        } else {
            s_.triangles[f] = moved(f);
            link(f);
        }
    }
    return true;
}

u32 Mender::run(std::vector<u32> slivers) {
    const f32 reach = 100.0f * WeldTolerance(s_);
    u32 mended = 0;
    for (bool progress = true; progress && !slivers.empty();) {
        progress = false;
        std::vector<u32> next;
        for (u32 t : slivers) {
            if (gone_[t] != 0 || !flat(s_.triangles[t])) {
                continue;
            }
            const u32 o = across(t, side(s_.triangles[t], true)).value_or(Use{t, 0}).t;
            const bool done = flip(t) || merge(t, reach);
            mended += done ? 1u : 0u;
            progress = progress || done;
            next.push_back(t);
            next.push_back(o);
        }
        slivers = std::move(next);
    }
    if (std::find(gone_.begin(), gone_.end(), u8{1}) != gone_.end()) {
        for (u8& g : gone_) {
            g = g == 0 ? 1 : 0;
        }
        s_.keepTriangles(gone_);
        s_.dropUnusedPoints();
    }
    return mended;
}

} // namespace

u32 MendSlivers(Surface& surface) {
    std::vector<u32> slivers;
    for (u32 t = 0; t < surface.triangleCount(); ++t) {
        if (HasNoArea(surface.triangles[t], surface.points)) {
            slivers.push_back(t);
        }
    }
    return slivers.empty() ? 0 : Mender(surface).run(std::move(slivers));
}

} // namespace print
} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
