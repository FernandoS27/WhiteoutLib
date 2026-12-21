// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/planar.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../modelling_common.h"
#include "kit.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using modellingdetail::facesAround;
using modellingdetail::kNegligible;
using modellingdetail::positionsOf;
using modellingdetail::sortedUnique;
using modellingdetail::ToolScope;
using modellingdetail::unitOr;
using modellingdetail::verticesOf;

/// Every form of Make Planar once its planes are settled (§3.17): one motion
/// per point of a part that is off that part's plane, landing it there at
/// amount 1.
ModelPlan planarOnto(ToolScope& tool, std::span<const PlanarPart> parts) {
    ModelPlan& plan = tool.plan();
    plan.renumbers = false;
    const Mesh& mesh = tool.mesh();
    const std::span<const Vector3f> at = positionsOf(mesh);
    const Topology& topology = tool.topology();
    std::vector<u32> chosen;
    // Off by no more than rounding everywhere is already flat (PLN-5).
    const f32 rounding = CoincidenceTolerance(mesh);
    f32 farthest = 0.0f;
    bool anyPlane = false;
    for (const PlanarPart& part : parts) {
        if (part.normal.length() <= kNegligible) {
            // No plane to go onto: the rest go, and the result line counts it (Q2).
            if (!part.vertices.empty()) {
                ++plan.kept;
                plan.keptBecause = ModelRefusal::NoPlane;
            }
            continue;
        }
        anyPlane = true;
        const Vector3f normal = part.normal.normalized();
        for (const u32 v : part.vertices) {
            if (v >= at.size() || topology.isDeleted(VertexId(v))) {
                continue;
            }
            chosen.push_back(v);
            const f32 distance = (at[v] - part.origin).dot(normal);
            farthest = std::max(farthest, std::abs(distance));
            if (std::abs(distance) <= 0.0f) {
                continue;
            }
            VertexMotion motion;
            motion.vertex = v;
            motion.base = at[v];
            motion.direction = normal * -distance; // amount 1 lands it on the plane
            plan.motions.push_back(motion);
        }
    }
    if (!anyPlane) {
        return tool.refuse(ModelRefusal::NoPlane);
    }
    if (plan.motions.empty() || farthest <= rounding) {
        return tool.refuse(ModelRefusal::ZeroAmount); // already flat
    }
    std::sort(plan.motions.begin(), plan.motions.end(),
              [](const VertexMotion& a, const VertexMotion& b) { return a.vertex < b.vertex; });
    plan.changed = static_cast<u32>(plan.motions.size());
    plan.amountMin = -1.0f;
    plan.amountMax = 1.0f;
    chosen = sortedUnique(std::move(chosen));
    plan.changedFaces = facesAround(mesh, chosen);
    plan.selection.vertices = std::move(chosen);
    return tool.done();
}

/// One plane for the whole of @p chosen.
ModelPlan planarOnto(ToolScope& tool, const std::vector<u32>& chosen, const Vector3f& origin,
                     const Vector3f& normal) {
    const PlanarPart part{chosen, origin, normal};
    return planarOnto(tool, std::span<const PlanarPart>(&part, 1));
}

} // namespace

ModelPlan PlanMakePlanar(Mesh& handed, const PointTable& points, const ElementSet& selection,
                         u32 axis) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    const std::vector<u32> chosen = verticesOf(tool.mesh(), points, selection);
    if (chosen.size() < 3) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    const std::span<const Vector3f> at = positionsOf(tool.mesh());
    Vector3f centre{0.0f, 0.0f, 0.0f};
    for (const u32 v : chosen) {
        centre = centre + at[v];
    }
    centre = centre * (1.0f / static_cast<f32>(chosen.size()));
    Vector3f normal{0.0f, 0.0f, 1.0f};
    if (axis < 3) {
        normal = {0.0f, 0.0f, 0.0f};
        (&normal.x)[axis] = 1.0f;
    } else {
        // The fit, which is `FitPlane`'s: the same plane the viewer draws when
        // it offers Best fit, because it is the same code and not a second one.
        std::vector<Vector3f> gathered;
        gathered.reserve(chosen.size());
        for (const u32 v : chosen) {
            gathered.push_back(at[v]);
        }
        if (!FitPlane(gathered, &centre, &normal)) {
            return tool.refuse(ModelRefusal::NoPlane); // a line fits no plane (PLN-7)
        }
    }
    return planarOnto(tool, chosen, centre, normal);
}

bool FitPlane(std::span<const Vector3f> points, Vector3f* origin, Vector3f* normal) {
    // The plane through the centre whose normal is the scatter's smallest
    // eigenvector, by Jacobi rotations: exact where one adjugate row is not
    // (PLN-1), and the same however the points are turned.
    Vector3f centre{0.0f, 0.0f, 0.0f};
    for (const Vector3f& p : points) {
        centre = centre + p;
    }
    if (!points.empty()) {
        centre = centre * (1.0f / static_cast<f32>(points.size()));
    }
    if (origin != nullptr) {
        *origin = centre;
    }
    if (normal != nullptr) {
        *normal = {0.0f, 0.0f, 1.0f};
    }
    if (points.size() < 3) {
        return false;
    }
    std::array<std::array<f64, 3>, 3> a{};
    for (const Vector3f& p : points) {
        const f64 d[3] = {static_cast<f64>(p.x) - centre.x, static_cast<f64>(p.y) - centre.y,
                          static_cast<f64>(p.z) - centre.z};
        for (u32 i = 0; i < 3; ++i) {
            for (u32 j = 0; j < 3; ++j) {
                a[i][j] += d[i] * d[j];
            }
        }
    }
    std::array<std::array<f64, 3>, 3> v{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    for (u32 sweep = 0; sweep < 32; ++sweep) {
        const f64 off = a[0][1] * a[0][1] + a[0][2] * a[0][2] + a[1][2] * a[1][2];
        const f64 diagonal = a[0][0] * a[0][0] + a[1][1] * a[1][1] + a[2][2] * a[2][2];
        if (!(off > 1e-30 * diagonal)) {
            break;
        }
        for (const auto& [p, q] : {std::pair<u32, u32>{0, 1}, {0, 2}, {1, 2}}) {
            const f64 apq = a[p][q];
            if (apq == 0.0) {
                continue;
            }
            const f64 theta = (a[q][q] - a[p][p]) / (2.0 * apq);
            const f64 t =
                (theta >= 0.0 ? 1.0 : -1.0) / (std::abs(theta) + std::sqrt(theta * theta + 1.0));
            const f64 c = 1.0 / std::sqrt(t * t + 1.0);
            const f64 sn = t * c;
            const f64 tau = sn / (1.0 + c);
            a[p][p] -= t * apq;
            a[q][q] += t * apq;
            a[p][q] = a[q][p] = 0.0;
            const u32 r = 3 - p - q;
            const f64 arp = a[r][p], arq = a[r][q];
            a[r][p] = a[p][r] = arp - sn * (arq + tau * arp);
            a[r][q] = a[q][r] = arq + sn * (arp - tau * arq);
            for (u32 k = 0; k < 3; ++k) {
                const f64 vkp = v[k][p], vkq = v[k][q];
                v[k][p] = vkp - sn * (vkq + tau * vkp);
                v[k][q] = vkq + sn * (vkp - tau * vkq);
            }
        }
    }
    // Eigenvalues smallest first; a line or a point leaves the middle one at 0.
    std::array<u32, 3> order{0, 1, 2};
    std::sort(order.begin(), order.end(), [&](u32 l, u32 r) { return a[l][l] < a[r][r]; });
    if (!(a[order[1]][order[1]] > 1e-10 * a[order[2]][order[2]]) ||
        !(a[order[2]][order[2]] > 0.0)) {
        return false; // one point, or a line: no smallest direction to find
    }
    if (normal != nullptr) {
        const u32 k = order[0];
        *normal = unitOr(Vector3f{static_cast<f32>(v[0][k]), static_cast<f32>(v[1][k]),
                                  static_cast<f32>(v[2][k])},
                         Vector3f{0.0f, 0.0f, 1.0f});
    }
    return true;
}

ModelPlan PlanMakePlanar(Mesh& handed, const PointTable& points, const ElementSet& selection,
                         const Vector3f& origin, const Vector3f& normal) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    // A plane the caller names needs no three points to find it.
    const std::vector<u32> chosen = verticesOf(tool.mesh(), points, selection);
    if (chosen.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    if (normal.length() <= kNegligible) {
        return tool.refuse(ModelRefusal::ZeroAmount); // that is no plane
    }
    return planarOnto(tool, chosen, origin, normal.normalized());
}

ModelPlan PlanMakePlanar(Mesh& handed, std::span<const PlanarPart> parts) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    bool any = false;
    for (const PlanarPart& part : parts) {
        any = any || !part.vertices.empty();
    }
    if (!any) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    return planarOnto(tool, parts);
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
