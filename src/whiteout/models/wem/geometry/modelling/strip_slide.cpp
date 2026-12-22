// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/strip_slide.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/interpolate.h>

#include "../modelling_common.h"
#include "face_rebuild.h"
#include "kit.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using modellingdetail::applyResamples;
using modellingdetail::FaceRebuild;
using modellingdetail::kNegligible;
using modellingdetail::outwardOf;
using modellingdetail::sortedUnique;

/// How near the drag's direction a flank runs: within 35 degrees. Steeper, its
/// wall is a real riser.
constexpr f32 kFlankCosine = 0.81915204f;
/// How far a wall must carry on the face behind it to gain the drag any ground:
/// the sine of 10 degrees.
constexpr f32 kForwardLean = 0.17364818f;
/// A corner this near a vertex of the flank, by the flank's height, is at it.
constexpr f32 kLevelShare = 1e-3f;

/// One border edge's wall in the strip as it was planned, its loop from the
/// edge's start: the edge, then the two copies.
struct Wall {
    u32 face = kInvalidId;
    std::array<HalfedgeId, 4> corners{};
    u32 from = kInvalidId, to = kInvalidId;
    u32 farTo = kInvalidId, farFrom = kInvalidId;
    u32 behind = kInvalidId; ///< The face it grew from.
};

/// Which way an edge goes for the drag.
enum class Runs : u8 {
    Forward, ///< Its wall goes forward.
    Up,      ///< A flank the drag climbs from its start.
    Down,    ///< A flank the drag climbs from its end.
    Neither, ///< Its wall gains no ground, and it is no flank.
};

/// The border walls of @p plan. An interior edge's (Extrude Edges) has no face
/// behind its base, and is not one.
std::vector<Wall> wallsOf(const Topology& topology, const ModelPlan& plan) {
    std::vector<u8> moves(topology.vertexCount(), 0);
    for (const VertexMotion& motion : plan.motions) {
        if (motion.vertex < moves.size()) {
            moves[motion.vertex] = 1;
        }
    }
    std::vector<Wall> out;
    for (const u32 f : plan.changedFaces) {
        if (f >= topology.faceCount() || topology.isDeleted(FaceId(f)) ||
            topology.valence(FaceId(f)) != 4) {
            continue;
        }
        std::array<HalfedgeId, 4> loop{};
        u32 n = 0;
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            loop[n++] = h;
        }
        for (u32 k = 0; k < 4; ++k) {
            const auto at = [&](u32 i) { return topology.from(loop[(k + i) % 4]).value(); };
            const FaceId behind = topology.face(Topology::opposite(loop[k]));
            if (moves[at(0)] || moves[at(1)] || !moves[at(2)] || !moves[at(3)] || !behind.valid()) {
                continue;
            }
            Wall wall;
            wall.face = f;
            for (u32 i = 0; i < 4; ++i) {
                wall.corners[i] = loop[(k + i) % 4];
            }
            wall.from = at(0);
            wall.to = at(1);
            wall.farTo = at(2);
            wall.farFrom = at(3);
            wall.behind = behind.value();
            out.push_back(wall);
            break;
        }
    }
    return out;
}

Runs runsOf(const Mesh& strip, const Wall& wall, std::span<const Vector3f> at) {
    const Vector3f drag = (at[wall.farFrom] - at[wall.from]) + (at[wall.farTo] - at[wall.to]);
    const Vector3f along = at[wall.to] - at[wall.from];
    if (!(drag.length() > kNegligible) || !(along.length() > kNegligible)) {
        return Runs::Neither;
    }
    const Vector3f way = drag * (1.0f / drag.length());
    const f32 climb = along.dot(way) / along.length();
    const f32 lean = outwardOf(strip, Topology::opposite(wall.corners[0])).dot(way);
    if (lean > kForwardLean) {
        return Runs::Forward;
    }
    if (std::abs(climb) < kFlankCosine) {
        return Runs::Neither;
    }
    return climb > 0.0f ? Runs::Up : Runs::Down;
}

/// @p slide settled for the drag at its corner: what each copy stands on, its
/// place where that is its own, and its part of the shape. False when the drag
/// is too short to leave the corner, or is not one drag along the flank.
bool settle(StripSlide& slide, std::span<const Vector3f> at, StripSlides& into) {
    const std::vector<u32>& flank = slide.flank;
    const u32 last = static_cast<u32>(flank.size() - 1);
    const Vector3f drag = at[slide.copies[0]] - at[flank[0]];
    const f32 length = drag.length();
    if (!(length > kNegligible)) {
        return false;
    }
    const Vector3f way = drag * (1.0f / length);
    std::vector<f32> height;
    for (u32 i = 0; i <= last; ++i) {
        // A seam's point held on its plane, or a pose, may drag two ends apart.
        if ((at[slide.copies[i]] - at[flank[i]] - drag).length() > kLevelShare * length) {
            return false;
        }
        height.push_back((at[flank[i]] - at[flank[0]]).dot(way));
    }
    const f32 level = kLevelShare * height[last];
    if (length <= level) {
        return false;
    }
    const auto placeAt = [&](f32 h) {
        for (u32 j = 0; j < last; ++j) {
            if (h < height[j + 1]) {
                const f32 share = (h - height[j]) / (height[j + 1] - height[j]);
                return at[flank[j]] + (at[flank[j + 1]] - at[flank[j]]) * share;
            }
        }
        return at[flank[last]] + way * (h - height[last]);
    };
    slide.stands.assign(slide.copies.begin(), slide.copies.end());
    for (u32 i = 0; i < last; ++i) {
        const f32 h = height[i] + length;
        for (u32 j = i + 1; j <= last; ++j) {
            if (std::abs(h - height[j]) <= level) {
                slide.stands[i] = flank[j];
            }
        }
        if (i > 0 && slide.stands[i] != flank[last] && h < height[last]) {
            slide.stands[i] = kInvalidId; // the flank's own vertices are the far side there
        }
        if (slide.stands[i] == slide.copies[i]) {
            into.places.emplace_back(slide.copies[i], placeAt(h));
        }
    }
    slide.passed = 1;
    while (slide.passed <= last && height[slide.passed] < length - level) {
        ++slide.passed;
    }
    into.shape.push_back(flank[0]);
    into.shape.push_back(slide.leaves ? 1u : 0u);
    into.shape.push_back(slide.passed);
    into.shape.insert(into.shape.end(), slide.stands.begin(), slide.stands.end());
    return true;
}

} // namespace

StripSlides SlidesOf(const Mesh& strip, const ModelPlan& plan, std::span<const Vector3f> at,
                     std::span<const u32> pinned) {
    StripSlides out;
    if (plan.refused() || plan.hinge || !strip.hasConnectivity() ||
        at.size() < strip.topology().vertexCount()) {
        return out;
    }
    const std::vector<Wall> walls = wallsOf(strip.topology(), plan);
    if (walls.size() < 3) {
        return out; // a flank, and a wall either side of it
    }
    // The wall leaving each border vertex and the one arriving. A vertex the
    // strip passes twice has no one next wall: nothing slides through it.
    std::unordered_map<u32, u32> leaving;
    std::unordered_map<u32, u32> arriving;
    std::set<u32> twice;
    std::vector<Runs> runs;
    bool any = false;
    for (u32 w = 0; w < walls.size(); ++w) {
        if (!leaving.emplace(walls[w].from, w).second) {
            twice.insert(walls[w].from);
        }
        if (!arriving.emplace(walls[w].to, w).second) {
            twice.insert(walls[w].to);
        }
        runs.push_back(runsOf(strip, walls[w], at));
        any = any || runs.back() == Runs::Up || runs.back() == Runs::Down;
    }
    if (!any) {
        return out;
    }
    const auto next = [&](u32 vertex, bool leaves) {
        const auto& from = leaves ? leaving : arriving;
        const auto found = from.find(vertex);
        return found == from.end() || twice.count(vertex) != 0 ? kInvalidId : found->second;
    };
    for (u32 w = 0; w < walls.size(); ++w) {
        if (runs[w] != Runs::Forward) {
            continue;
        }
        for (const bool leaves : {true, false}) {
            const Runs climbs = leaves ? Runs::Up : Runs::Down;
            StripSlide slide;
            slide.foot = walls[w].face;
            slide.leaves = leaves;
            slide.flank.push_back(leaves ? walls[w].to : walls[w].from);
            slide.copies.push_back(leaves ? walls[w].farTo : walls[w].farFrom);
            u32 on = next(slide.flank.back(), leaves);
            while (on != kInvalidId && runs[on] == climbs) {
                slide.walls.push_back(walls[on].face);
                slide.faces.push_back(walls[on].behind);
                slide.flank.push_back(leaves ? walls[on].to : walls[on].from);
                slide.copies.push_back(leaves ? walls[on].farTo : walls[on].farFrom);
                on = next(slide.flank.back(), leaves);
            }
            if (slide.walls.empty() || on == kInvalidId || on == w || runs[on] != Runs::Forward) {
                continue;
            }
            if (std::find_first_of(slide.copies.begin(), slide.copies.end(), pinned.begin(),
                                   pinned.end()) != slide.copies.end()) {
                continue;
            }
            slide.tip = walls[on].face;
            if (settle(slide, at, out)) {
                out.slides.push_back(std::move(slide));
            }
        }
    }
    return out;
}

bool SlideStrip(Mesh& strip, ModelPlan& plan, const StripSlides& slides) {
    if (slides.empty() || !strip.hasConnectivity()) {
        return false;
    }
    const Mesh& was = strip;
    const Topology& topology = was.topology();
    const std::vector<Wall> walls = wallsOf(topology, plan);
    std::unordered_map<u32, u32> wallAt; // face -> its index in `walls`
    for (u32 w = 0; w < walls.size(); ++w) {
        wallAt.emplace(walls[w].face, w);
    }
    // Each wall's two uprights, from the base up; and the far side, edge by edge.
    struct Sides {
        std::vector<u32> atFrom, atTo;
        bool bare = false; ///< A flank's: no wall.
        bool runs = false; ///< Something slides along it.
    };
    std::vector<Sides> sides;
    for (const Wall& wall : walls) {
        sides.push_back({{wall.from, wall.farFrom}, {wall.to, wall.farTo}});
    }
    std::set<std::pair<u32, u32>> chosen; // the selection, as its edges' ends
    const auto edgeOf = [](u32 a, u32 b) {
        return std::pair<u32, u32>(std::min(a, b), std::max(a, b));
    };
    for (const u32 e : plan.selection.edges) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        chosen.insert(edgeOf(topology.from(h).value(), topology.to(h).value()));
    }
    std::vector<std::pair<u32, u32>> farEdges;
    std::vector<u32> loose;
    // Corners put on a flank short of its tip: the face, the edge, the copy.
    struct Put {
        u32 face, a, b, copy;
    };
    std::vector<Put> puts;
    for (const StripSlide& slide : slides.slides) {
        const auto foot = wallAt.find(slide.foot);
        const auto tip = wallAt.find(slide.tip);
        if (foot == wallAt.end() || tip == wallAt.end()) {
            return false;
        }
        const u32 last = static_cast<u32>(slide.flank.size() - 1);
        for (const u32 f : slide.walls) {
            const auto flank = wallAt.find(f);
            if (flank == wallAt.end()) {
                return false;
            }
            sides[flank->second].bare = true;
            chosen.erase(edgeOf(walls[flank->second].farFrom, walls[flank->second].farTo));
        }
        const u32 corner = slide.stands[0];
        std::vector<u32> up{slide.flank[0]};
        for (u32 j = 1; j < slide.passed; ++j) {
            up.push_back(slide.flank[j]);
        }
        up.push_back(corner);
        std::vector<u32> past{slide.flank[last]};
        for (u32 i = 0; i <= last; ++i) {
            const bool own = slide.stands[i] == slide.copies[i];
            if (!own) {
                loose.push_back(slide.copies[i]);
            } else if (i > 0 || slide.passed > last) {
                past.push_back(slide.copies[i]);
            }
        }
        // The far side from the corner's copy to the tip's: up what is left of
        // the flank, then up the tip wall's edge.
        std::vector<u32> rim{corner};
        if (slide.passed <= last) {
            const bool level = corner == slide.flank[slide.passed];
            rim.insert(rim.end(), slide.flank.begin() + slide.passed + (level ? 1 : 0),
                       slide.flank.end());
            if (!level) {
                puts.push_back({slide.faces[slide.passed - 1], slide.flank[slide.passed - 1],
                                slide.flank[slide.passed], corner});
            }
        }
        for (const u32 v : past) {
            if (v != slide.flank[last] && v != corner) {
                rim.push_back(v);
            }
        }
        for (std::size_t i = 0; i + 1 < rim.size(); ++i) {
            farEdges.emplace_back(rim[i], rim[i + 1]);
        }
        Sides& below = sides[foot->second];
        Sides& above = sides[tip->second];
        (slide.leaves ? below.atTo : below.atFrom) = std::move(up);
        (slide.leaves ? above.atFrom : above.atTo) = std::move(past);
        below.runs = above.runs = true;
    }

    FaceRebuild identity(was);
    std::vector<FaceRebuild::Loop> loops = identity.unpack();
    for (const Put& put : puts) {
        FaceRebuild::Loop& loop = loops[put.face];
        bool placed = false;
        for (std::size_t k = 0; k < loop.size() && !placed; ++k) {
            if (edgeOf(loop[k].vertex, loop[(k + 1) % loop.size()].vertex) ==
                edgeOf(put.a, put.b)) {
                loop.insert(loop.begin() + static_cast<std::ptrdiff_t>(k) + 1,
                            {put.copy, loop[k].source});
                placed = true;
            }
        }
        if (!placed) {
            return false;
        }
    }
    FaceRebuild build(was, FaceRebuild::Start::Empty);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        build.addVertex(v);
    }
    std::vector<u32> changed; // the new walls
    std::vector<u32> slotOf(loops.size(), kInvalidId);
    const auto addPiece = [&](const FaceRebuild::Loop& corners, u32 source) {
        std::set<u32> distinct;
        for (const FaceRebuild::Corner& corner : corners) {
            distinct.insert(corner.vertex);
        }
        if (corners.size() < 3 || distinct.size() != corners.size()) {
            return false;
        }
        changed.push_back(build.addFace(corners, source));
        return true;
    };
    std::vector<std::pair<FaceRebuild::Loop, u32>> upper; // the walls' further pieces
    for (u32 f = 0; f < loops.size(); ++f) {
        const auto found = wallAt.find(f);
        if (found == wallAt.end() || (!sides[found->second].bare && !sides[found->second].runs)) {
            slotOf[f] = build.addFace(loops[f], f);
            continue;
        }
        const Sides& side = sides[found->second];
        if (side.bare) {
            continue;
        }
        const Wall& wall = walls[found->second];
        // A corner part way up copies the far corner on its side, so a cut
        // across takes the far edge's flags and never the base's.
        const auto sourceOf = [&](bool atTo, std::size_t level) {
            return identity.ordinal(wall.corners[atTo ? (level == 0 ? 1 : 2)
                                                      : (level == 0 ? 0 : 3)]);
        };
        const std::size_t cuts = std::min(side.atFrom.size(), side.atTo.size()) - 2;
        for (std::size_t row = 0; row <= cuts; ++row) {
            FaceRebuild::Loop piece;
            piece.push_back({side.atFrom[row], sourceOf(false, row)});
            const std::size_t endTo = row < cuts ? row + 1 : side.atTo.size() - 1;
            const std::size_t endFrom = row < cuts ? row + 1 : side.atFrom.size() - 1;
            for (std::size_t k = row; k <= endTo; ++k) {
                piece.push_back({side.atTo[k], sourceOf(true, k)});
            }
            for (std::size_t k = endFrom; k > row; --k) {
                piece.push_back({side.atFrom[k], sourceOf(false, k)});
            }
            if (row == 0) {
                if (!addPiece(piece, f)) {
                    return false;
                }
                slotOf[f] = changed.back();
            } else {
                upper.emplace_back(std::move(piece), f);
            }
        }
        // Its far edge may end on other vertices now.
        if (chosen.erase(edgeOf(wall.farFrom, wall.farTo)) != 0) {
            farEdges.emplace_back(side.atFrom.back(), side.atTo.back());
        }
    }
    for (const auto& [piece, source] : upper) {
        if (!addPiece(piece, source)) {
            return false;
        }
    }
    build.allowZeroArea(); // the strip's other walls may still have none
    Mesh made = was;
    if (!build.commit(made)) {
        return false;
    }

    const Topology& built = std::as_const(made).topology();
    ModelPlan carried = plan;
    carried.changedFaces.clear();
    for (const u32 f : plan.changedFaces) {
        if (f < slotOf.size() && slotOf[f] != kInvalidId) {
            carried.changedFaces.push_back(slotOf[f]);
        }
    }
    carried.changedFaces.insert(carried.changedFaces.end(), changed.begin(), changed.end());
    carried.changedFaces = sortedUnique(std::move(carried.changedFaces));
    carried.touchedEdges.clear();
    for (const u32 f : carried.changedFaces) {
        for (const HalfedgeId h : built.fh(FaceId(f))) {
            carried.touchedEdges.push_back(Topology::edge(h).value());
        }
    }
    carried.touchedEdges = sortedUnique(std::move(carried.touchedEdges));
    chosen.insert(farEdges.begin(), farEdges.end());
    carried.selection.edges.clear();
    for (const auto& [a, b] : chosen) {
        if (const HalfedgeId h = built.findHalfedge(VertexId(a), VertexId(b)); h.valid()) {
            carried.selection.edges.push_back(Topology::edge(h).value());
        }
    }
    carried.selection.normalise();
    carried.loose = sortedUnique(std::move(loose));
    carried.touchedAreNew = true;
    // A corner on a flank has the values of the face behind it there.
    for (const Put& put : puts) {
        Resample resample;
        resample.targetVertex = put.copy;
        resample.source = CapturePolygon(was, FaceId(put.face));
        for (const HalfedgeId h : built.fh(FaceId(slotOf[put.face]))) {
            if (built.from(h).value() == put.copy) {
                resample.targetCorners.push_back(h);
            }
        }
        carried.resamples.push_back(std::move(resample));
        carried.changedFaces.push_back(slotOf[put.face]);
    }
    carried.changedFaces = sortedUnique(std::move(carried.changedFaces));
    strip = std::move(made);
    plan = std::move(carried);
    return true;
}

void PlaceSlides(Mesh& strip, const ModelPlan& plan, const StripSlides& slides) {
    const std::span<Vector3f> positions =
        strip.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
    for (const auto& [vertex, place] : slides.places) {
        if (vertex < positions.size()) {
            positions[vertex] = place;
        }
    }
    applyResamples(strip, plan.resamples);
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
