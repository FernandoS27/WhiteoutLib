// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/inset.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/select.h>

#include "../disjoint_set.h"
#include "../modelling_common.h"
#include "face_rebuild.h"
#include "kit.h"
#include "regions.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using modellingdetail::cornerAngle;
using modellingdetail::faceArea;
using modellingdetail::FaceRebuild;
using modellingdetail::freshGroups;
using modellingdetail::kInsetReach;
using modellingdetail::kMaxSegments;
using modellingdetail::kRadiansPerDegree;
using modellingdetail::miterOf;
using modellingdetail::Motions;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::resampleAtHalf;
using modellingdetail::sortedUnique;
using modellingdetail::surfaceAt;
using modellingdetail::tableFor;
using modellingdetail::ToolScope;
using modellingdetail::touchFaces;
using modellingdetail::Twins;
using modellingdetail::unitOr;

constexpr Vector3f kZero{0.0f, 0.0f, 0.0f};
constexpr Vector3f kUp{0.0f, 0.0f, 1.0f};
/// An edge that carries a lip on to within 30 degrees of straight is no way
/// inward: nothing is slid along it.
constexpr f32 kStraightOn = 150.0f * kRadiansPerDegree;
/// An open run bends when its turns come to this much.
constexpr f32 kBend = 10.0f * kRadiansPerDegree;
/// The most rows of quads looked through for an open border.
constexpr u32 kFarRows = 64;
/// More faces than any vertex has: a walk round one ends.
constexpr u32 kMostRound = 4096;

/// One chosen edge, a crack's twins taken as one.
struct Lip {
    u32 points[2] = {kInvalidId, kInvalidId};
    /// The halfedge along it inside the face on either side: [0] runs from the
    /// first point to the second, [1] back. Invalid where there is no face.
    HalfedgeId sides[2];
    bool used[2] = {false, false}; ///< Whether a rim goes there.
};

/// A lip as its run is walked: `way` 0 runs it from its first point.
struct Step {
    u32 lip = 0;
    u32 way = 0;
};

/// The faces round one end of a lip, from the lip's own to the first edge that
/// ends them: another lip, or an open border.
struct Sector {
    std::vector<HalfedgeId> corners; ///< Per face, its halfedge leaving the end.
    HalfedgeId last;                 ///< That edge, in the last face.
    bool lip = false;                ///< It is a lip.
    f32 angle = 0.0f;
};

/// The vertices the rim climbs through from one vertex, nearest first.
struct Column {
    u32 source = kInvalidId;
    std::vector<u32> rows;
    Vector3f way = kZero; ///< The last row's, per unit of amount: the mean of its askers'.
    u32 askers = 0;
    Vector3f lift = kZero;
};

class EdgeInset {
public:
    EdgeInset(const Mesh& mesh, const PointTable& points, const EdgeInsetParams& params)
        : mesh_(mesh), topology_(mesh.topology()), places_(positionsOf(mesh)),
          points_(tableFor(points, topology_.vertexCount())), params_(params),
          rows_(std::clamp(params.segments, 1u, kMaxSegments)), twins_(mesh, points) {}

    /// @p edges as lips, their runs walked and each one's side chosen. False
    /// when none of them is beside a face.
    bool gather(const std::vector<u32>& edges);
    /// A column at every corner the rim moves.
    void aim();
    /// The rebuild and the plan's motions. False when nothing fits.
    bool commit(Mesh& mesh, ModelPlan& plan);

private:
    Vector3f at(u32 vertex) const {
        return vertex < places_.size() ? places_[vertex] : kZero;
    }
    u32 from(HalfedgeId h) const {
        return topology_.from(h).value();
    }
    u32 to(HalfedgeId h) const {
        return topology_.to(h).value();
    }
    u32 point(u32 vertex) const {
        return pointOf(points_, vertex);
    }
    u32 lipOf(HalfedgeId h) const {
        const auto found = lipOf_.find(Topology::edge(h).value());
        return found == lipOf_.end() ? kInvalidId : found->second;
    }
    /// Whether a rim goes into the face @p h runs in, along it.
    bool used(HalfedgeId h) const {
        const u32 lip = lipOf(h);
        return lip != kInvalidId &&
               ((lips_[lip].used[0] && lips_[lip].sides[0] == h) ||
                (lips_[lip].used[1] && lips_[lip].sides[1] == h));
    }
    /// The side of @p step's lip on the left (0) or the right (1) of its walk.
    HalfedgeId sideOf(const Step& step, u32 side) const {
        return lips_[step.lip].sides[step.way ^ side];
    }
    HalfedgeId across(HalfedgeId h) const;
    /// Unit, in the face @p side runs in, square to its edge.
    Vector3f inward(HalfedgeId side) const {
        return surfaceAt(mesh_, side).outward * -1.0f;
    }
    f32 lengthOf(HalfedgeId h) const {
        return (at(to(h)) - at(from(h))).length();
    }

    void walkRuns();
    void chooseSides(const std::vector<Step>& run, bool closed);
    u32 insideOf(const std::vector<Step>& run, bool closed);
    std::optional<u32> rowsToBorder(const std::vector<Step>& run, u32 side) const;
    std::optional<u32> enclosed(const std::vector<Step>& run);
    f32 bendOf(const std::vector<Step>& run) const;
    Vector3f shellCentre(FaceId face);

    Sector sectorAt(HalfedgeId side, bool atEnd) const;
    void corner(HalfedgeId side, const Sector& sector);
    void end(HalfedgeId side, bool atEnd, const Sector& sector);
    Vector3f laidOn(const Sector& sector, HalfedgeId side, Vector3f way, const Vector3f& first,
                    const Vector3f& second) const;
    Vector3f slideWay(HalfedgeId side, const Vector3f& rail) const;
    Vector3f liftOver(std::span<const HalfedgeId> corners) const;
    u32 addColumn(u32 vertex, const Vector3f& lift);
    void ask(u32 column, const Vector3f& way);
    u32 slideColumn(HalfedgeId rail, u32 vertex, const Vector3f& way, const Vector3f& lift);
    void moveCorners(const Sector& sector, const Vector3f& way);

    /// The column of the corner @p leaving leaves, or `kInvalidId`: it stays.
    u32 columnAt(HalfedgeId leaving) const {
        const auto found = corner_.find(leaving.value());
        return found == corner_.end() ? kInvalidId : found->second;
    }
    /// Row @p k over the corner @p leaving leaves: its vertex at 0, and at
    /// every row where the rim is pinned.
    u32 rung(HalfedgeId leaving, u32 k) const {
        const u32 column = columnAt(leaving);
        return k == 0 || column == kInvalidId ? from(leaving) : columns_[column].rows[k - 1];
    }
    /// Whether a face keeps its old vertex at the corner @p leaving leaves.
    bool stays(HalfedgeId leaving) const {
        return columnAt(leaving) == kInvalidId || square_.count(leaving.value()) != 0;
    }
    FaceRebuild::Loop loopOfFace(const FaceRebuild& build, FaceId face);
    void restoreCorners(Mesh& mesh) const;
    void resampleRows(const Mesh& mesh, ModelPlan& plan) const;

    const Mesh& mesh_;
    const Topology& topology_; ///< The mesh as it was, until `commit` rebuilds it.
    const std::span<const Vector3f> places_;
    const PointTable& points_;
    const EdgeInsetParams& params_;
    const u32 rows_;
    const Twins twins_;
    std::vector<Lip> lips_;
    std::unordered_map<u32, u32> lipOf_; ///< By edge, a twin's too.
    std::vector<u32> regionOf_;          ///< Per face, what the lips part; made when asked for.
    std::vector<f32> regionArea_;
    std::vector<u32> shellOf_; ///< Per face, its shell; made when asked for.
    std::vector<Vector3f> centres_;
    std::vector<Column> columns_;
    std::unordered_map<u32, u32> corner_;    ///< Halfedge leaving a moved corner -> its column.
    std::unordered_map<u32, u32> fromStart_; ///< Halfedge past a run's end -> the column that
    std::unordered_map<u32, u32> fromEnd_;   ///< cuts it, from its start or its end.
    /// Corners the rim ends square at, inside their own face, which keeps the
    /// old vertex too: whether it is the lip's end (or its start).
    std::unordered_map<u32, bool> square_;
    std::map<std::pair<u32, u32>, u32> slides_; ///< (rail, vertex) -> its column
    /// A new corner that copies its edge's far end, for the edge's flags alone,
    /// and the corner of its face that is where it starts.
    struct Borrowed {
        u32 face = kInvalidId;
        u32 corner = 0;
        u32 own = 0;
    };
    std::vector<Borrowed> borrowed_;
    /// One side of a lip's rim: the columns at its ends (`kInvalidId`: pinned),
    /// and its wall on each row.
    struct Rim {
        u32 ends[2] = {kInvalidId, kInvalidId};
        std::vector<u32> walls;
    };
    std::vector<Rim> rims_;
};

/// The halfedge on the other side of @p h's edge, over a crack too.
HalfedgeId EdgeInset::across(HalfedgeId h) const {
    const HalfedgeId back = Topology::opposite(h);
    if (topology_.face(back).valid()) {
        return back;
    }
    const std::vector<u32> twins = twins_.of(Topology::edge(h).value());
    if (twins.size() != 1) {
        return {}; // a hole, or three sheets on one line: no one face is across
    }
    HalfedgeId twin = Topology::halfedge(EdgeId(twins[0]), 0);
    if (!topology_.face(twin).valid()) {
        twin = Topology::opposite(twin);
    }
    return topology_.face(twin).valid() && point(from(twin)) == point(to(h)) &&
                   point(to(twin)) == point(from(h))
               ? twin
               : HalfedgeId{};
}

bool EdgeInset::gather(const std::vector<u32>& edges) {
    for (const u32 e : edges) {
        if (lipOf_.count(e) != 0) {
            continue; // its twin is taken
        }
        HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        if (!topology_.face(h).valid()) {
            h = Topology::opposite(h);
        }
        if (!topology_.face(h).valid() || point(from(h)) == point(to(h))) {
            continue;
        }
        Lip lip;
        lip.points[0] = point(from(h));
        lip.points[1] = point(to(h));
        lip.sides[0] = h;
        lip.sides[1] = across(h);
        lipOf_[e] = static_cast<u32>(lips_.size());
        if (lip.sides[1].valid()) {
            lipOf_[Topology::edge(lip.sides[1]).value()] = static_cast<u32>(lips_.size());
        }
        lips_.push_back(lip);
    }
    walkRuns();
    return !lips_.empty();
}

/// The lips joined into runs over the points they share, each walked from an
/// end, or from its first lip when it closes. Where three meet it has no one
/// inside: such a net gets a rim on every side, round each part it cuts off.
void EdgeInset::walkRuns() {
    std::map<u32, std::vector<u32>> lipsAt; // point -> lips
    for (u32 l = 0; l < lips_.size(); ++l) {
        for (const u32 p : lips_[l].points) {
            lipsAt[p].push_back(l);
        }
    }
    DisjointSet sets(lips_.size());
    for (const auto& [point, list] : lipsAt) {
        for (const u32 l : list) {
            sets.unite(list.front(), l);
        }
    }
    std::map<u32, std::vector<u32>> runs;
    for (u32 l = 0; l < lips_.size(); ++l) {
        runs[sets.find(l)].push_back(l);
    }
    for (const auto& [root, list] : runs) {
        bool branches = false;
        Step start{list.front(), 0};
        bool closed = true;
        for (const u32 l : list) {
            for (u32 k = 0; k < 2; ++k) {
                const std::size_t meet = lipsAt[lips_[l].points[k]].size();
                branches = branches || meet > 2;
                if (meet == 1 && closed) {
                    start = {l, k};
                    closed = false;
                }
            }
        }
        if (branches) {
            for (const u32 l : list) {
                for (u32 k = 0; k < 2; ++k) {
                    lips_[l].used[k] = lips_[l].sides[k].valid();
                }
            }
            continue;
        }
        std::vector<Step> run{start};
        while (run.size() < list.size()) {
            const Step& last = run.back();
            const u32 p = lips_[last.lip].points[1 - last.way];
            const std::vector<u32>& here = lipsAt[p];
            const u32 next = here.front() == last.lip ? here.back() : here.front();
            run.push_back({next, lips_[next].points[0] == p ? 0u : 1u});
        }
        chooseSides(run, closed);
    }
}

void EdgeInset::chooseSides(const std::vector<Step>& run, bool closed) {
    const bool both = params_.side == InsetSide::Both;
    u32 side = both ? 0 : insideOf(run, closed);
    side = params_.side == InsetSide::Outside ? 1 - side : side;
    for (const Step& step : run) {
        Lip& lip = lips_[step.lip];
        const u32 wanted = step.way ^ side;
        for (u32 k = 0; k < 2; ++k) {
            lip.used[k] =
                lip.sides[k].valid() && (both || k == wanted || !lip.sides[1 - k].valid());
        }
    }
}

/// The side of @p run an inset goes to unasked: 0 its left, 1 its right.
u32 EdgeInset::insideOf(const std::vector<Step>& run, bool closed) {
    // An open edge has a face on one side, and the run follows it there.
    u32 alone[2] = {0, 0};
    for (const Step& step : run) {
        for (u32 side = 0; side < 2; ++side) {
            alone[side] += sideOf(step, 1 - side).valid() ? 0 : 1;
        }
    }
    if (alone[0] != alone[1]) {
        return alone[0] > alone[1] ? 0 : 1;
    }
    // Along an open border, the run is a rim's inner edge: it goes on inward.
    const std::optional<u32> left = rowsToBorder(run, 0);
    const std::optional<u32> right = rowsToBorder(run, 1);
    if (left != right) {
        return left.value_or(kInvalidId) > right.value_or(kInvalidId) ? 0 : 1;
    }
    if (closed) {
        if (const std::optional<u32> side = enclosed(run)) {
            return *side;
        }
    } else if (const f32 bend = bendOf(run); std::abs(bend) > kBend) {
        return bend > 0.0f ? 0 : 1; // the left is inside a turn to the left
    }
    f32 area[2] = {0.0f, 0.0f};
    f32 centred[2] = {0.0f, 0.0f};
    f32 length = 0.0f;
    Vector3f into = kZero; // the left's
    for (const Step& step : run) {
        for (u32 side = 0; side < 2; ++side) {
            const HalfedgeId h = sideOf(step, side);
            if (h.valid()) {
                area[side] += faceArea(mesh_, topology_.face(h)).length();
                centred[side] += (shellCentre(topology_.face(h)) - at(from(h))).dot(inward(h));
                into = into + inward(h) * (side == 0 ? 1.0f : -1.0f);
                length += lengthOf(h);
            }
        }
    }
    if (std::abs(area[0] - area[1]) > 0.01f * std::max(area[0], area[1])) {
        return area[0] > area[1] ? 0 : 1;
    }
    // The middle of a shell is on the same side of an edge and of its mirror image.
    if (std::abs(centred[0] - centred[1]) > 0.001f * length) {
        return centred[0] > centred[1] ? 0 : 1;
    }
    // Nothing tells the two apart: every such edge goes the same way.
    for (const f32 axis : {into.x, into.y, into.z}) {
        if (std::abs(axis) > 0.01f) {
            return axis > 0.0f ? 0 : 1;
        }
    }
    return 0;
}

/// The middle of the shell @p face is on, a crack no gap in it.
Vector3f EdgeInset::shellCentre(FaceId face) {
    if (shellOf_.empty()) {
        const u32 faces = topology_.faceCount();
        DisjointSet sets(faces);
        for (u32 f = 0; f < faces; ++f) {
            if (topology_.isDeleted(FaceId(f))) {
                continue;
            }
            for (const HalfedgeId h : topology_.fh(FaceId(f))) {
                if (const HalfedgeId other = across(h); other.valid()) {
                    sets.unite(f, topology_.face(other).value());
                }
            }
        }
        shellOf_.resize(faces);
        std::vector<u32> corners(faces, 0);
        centres_.assign(faces, kZero);
        for (u32 f = 0; f < faces; ++f) {
            const u32 shell = shellOf_[f] = sets.find(f);
            if (topology_.isDeleted(FaceId(f))) {
                continue;
            }
            for (const HalfedgeId h : topology_.fh(FaceId(f))) {
                const f32 share = 1.0f / static_cast<f32>(++corners[shell]);
                centres_[shell] = centres_[shell] + (at(from(h)) - centres_[shell]) * share;
            }
        }
    }
    return centres_[shellOf_[face.value()]];
}

/// How many rows of quads part @p run from an open border on @p side, the most
/// of any of its lips; none when one of them reaches no border that way.
std::optional<u32> EdgeInset::rowsToBorder(const std::vector<Step>& run, u32 side) const {
    u32 most = 0;
    for (const Step& step : run) {
        HalfedgeId h = sideOf(step, side);
        for (u32 rows = 1; h.valid(); ++rows) {
            const HalfedgeId far = topology_.next(topology_.next(h));
            if (rows > kFarRows || topology_.next(topology_.next(far)) != h ||
                lipOf(far) != kInvalidId) {
                return std::nullopt;
            }
            h = across(far);
            most = std::max(most, rows);
        }
    }
    return most;
}

/// The smaller of the two parts closed @p run cuts the surface into, when it
/// does and they differ.
std::optional<u32> EdgeInset::enclosed(const std::vector<Step>& run) {
    if (regionOf_.empty()) {
        const u32 faces = topology_.faceCount();
        DisjointSet sets(faces);
        regionOf_.assign(faces, 0);
        regionArea_.assign(faces, 0.0f);
        for (u32 f = 0; f < faces; ++f) {
            if (topology_.isDeleted(FaceId(f))) {
                continue;
            }
            for (const HalfedgeId h : topology_.fh(FaceId(f))) {
                if (const HalfedgeId other = across(h); other.valid() && lipOf(h) == kInvalidId) {
                    sets.unite(f, topology_.face(other).value());
                }
            }
        }
        for (u32 f = 0; f < faces; ++f) {
            regionOf_[f] = sets.find(f);
            if (!topology_.isDeleted(FaceId(f))) {
                regionArea_[regionOf_[f]] += faceArea(mesh_, FaceId(f)).length();
            }
        }
    }
    std::set<u32> parts[2];
    for (const Step& step : run) {
        for (u32 side = 0; side < 2; ++side) {
            if (const HalfedgeId h = sideOf(step, side); h.valid()) {
                parts[side].insert(regionOf_[topology_.face(h).value()]);
            }
        }
    }
    f32 area[2] = {0.0f, 0.0f};
    for (u32 side = 0; side < 2; ++side) {
        for (const u32 part : parts[side]) {
            if (parts[1 - side].count(part) != 0) {
                return std::nullopt; // round a handle: it parts nothing
            }
            area[side] += regionArea_[part];
        }
    }
    if (std::abs(area[0] - area[1]) <= 0.001f * std::max(area[0], area[1])) {
        return std::nullopt;
    }
    return area[0] < area[1] ? 0u : 1u;
}

/// How far @p run turns to its left over its length, in radians.
f32 EdgeInset::bendOf(const std::vector<Step>& run) const {
    f32 bend = 0.0f;
    for (std::size_t i = 0; i + 1 < run.size(); ++i) {
        Vector3f along[2];
        Vector3f normal = kZero;
        for (u32 k = 0; k < 2; ++k) {
            for (u32 side = 0; side < 2; ++side) {
                if (const HalfedgeId h = sideOf(run[i + k], side); h.valid()) {
                    const Vector3f span = at(to(h)) - at(from(h));
                    along[k] = side == 0 ? span : span * -1.0f;
                    normal = normal + surfaceAt(mesh_, h).normal;
                }
            }
        }
        bend += std::atan2(cross(along[0], along[1]).dot(unitOr(normal, kUp)),
                           along[0].dot(along[1]));
    }
    return bend;
}

/// The sector at the end of @p side's lip, or at its start.
Sector EdgeInset::sectorAt(HalfedgeId side, bool atEnd) const {
    Sector sector;
    HalfedgeId leaving = atEnd ? topology_.next(side) : side;
    for (u32 k = 0; k < kMostRound; ++k) {
        sector.corners.push_back(leaving);
        sector.angle += cornerAngle(topology_, places_, leaving);
        sector.last = atEnd ? leaving : topology_.prev(leaving);
        sector.lip = lipOf(sector.last) != kInvalidId;
        const HalfedgeId beyond = sector.lip ? HalfedgeId{} : across(sector.last);
        if (!beyond.valid()) {
            break;
        }
        leaving = atEnd ? topology_.next(beyond) : beyond;
    }
    return sector;
}

void EdgeInset::aim() {
    for (const Lip& lip : lips_) {
        for (u32 k = 0; k < 2; ++k) {
            if (!lip.used[k]) {
                continue;
            }
            for (const bool atEnd : {true, false}) {
                const HalfedgeId side = lip.sides[k];
                const Sector sector = sectorAt(side, atEnd);
                // Another lip's rim ends the sector: one corner of both, made
                // from the one that runs into it.
                if (sector.lip && used(sector.last) && lipOf(sector.last) != lipOf(side)) {
                    if (atEnd) {
                        corner(side, sector);
                    }
                } else {
                    end(side, atEnd, sector);
                }
            }
        }
    }
}

/// The corner where @p side runs into @p sector's last lip: the miter of the
/// two, or their mean, over every vertex the sector's faces have there.
void EdgeInset::corner(HalfedgeId side, const Sector& sector) {
    const Vector3f first = inward(side);
    const Vector3f second = inward(sector.last);
    Vector3f way = unitOr(first + second, first);
    if (params_.even) {
        way = miterOf(first, second, 1e-6f).value_or(way * kInsetReach);
        if (way.length() > kInsetReach) {
            way = unitOr(way, kZero) * kInsetReach;
        }
    }
    if (sector.corners.size() > 1) {
        way = laidOn(sector, side, way, first, second);
    }
    if (params_.relative) {
        way = way * ((lengthOf(side) + lengthOf(sector.last)) * 0.5f);
    }
    moveCorners(sector, way);
}

/// @p way turned down onto the face of @p sector it runs over, so the corner
/// stays on a surface that is not flat, and drawn out until it is as far from
/// the two lips, @p first and @p second into them, as it was.
Vector3f EdgeInset::laidOn(const Sector& sector, HalfedgeId side, Vector3f way,
                           const Vector3f& first, const Vector3f& second) const {
    Vector3f mean = kZero;
    for (const HalfedgeId leaving : sector.corners) {
        mean = mean + faceArea(mesh_, topology_.face(leaving));
    }
    mean = unitOr(mean, kUp);
    const auto flat = [&](const Vector3f& v) { return v - mean * v.dot(mean); };
    const Vector3f over = flat(way);
    // Each face's wedge, seen along the mean normal: the first that holds the
    // way, else one that turns back on itself, which is where it must be.
    u32 found = 0;
    bool held = false;
    Vector3f low = flat(at(from(side)) - at(to(side)));
    for (u32 i = 0; i < sector.corners.size() && !held; ++i) {
        const HalfedgeId leaving = sector.corners[i];
        const Vector3f high = flat(at(to(leaving)) - at(from(leaving)));
        const f32 open = cross(high, low).dot(mean);
        if (open > 0.0f) {
            held = cross(high, over).dot(mean) >= 0.0f && cross(over, low).dot(mean) >= 0.0f;
        }
        found = held || open <= 0.0f ? i : found;
        low = high;
    }
    const Vector3f normal = unitOr(faceArea(mesh_, topology_.face(sector.corners[found])), mean);
    const f32 upright = normal.dot(mean);
    if (upright < 0.1f) {
        return way; // the faces fold right over: no one of them carries it
    }
    const Vector3f laid = over - mean * (over.dot(normal) / upright);
    if (!params_.even) {
        return unitOr(laid, way);
    }
    const f32 off = (laid.dot(first) + laid.dot(second)) * 0.5f;
    return off > 1.0f / kInsetReach ? laid * (1.0f / off) : way;
}

/// Where a run ends, at the end of @p side or at its start: along the next edge
/// round, which the face past it then has the new corner on. At a corner of the
/// sheet, along the sheet's border, with every face there; and where the next
/// edge only carries the lip on, square to it, across its own face.
void EdgeInset::end(HalfedgeId side, bool atEnd, const Sector& sector) {
    const auto away = [&](HalfedgeId rail) {
        const Vector3f span = at(to(rail)) - at(from(rail));
        return atEnd ? span : span * -1.0f;
    };
    if (!sector.lip && sector.angle < kStraightOn &&
        away(sector.last).dot(inward(side)) > 0.0f) {
        moveCorners(sector, slideWay(side, away(sector.last)));
        return;
    }
    const HalfedgeId rail = atEnd ? topology_.next(side) : topology_.prev(side);
    if (lipOf(rail) != kInvalidId) {
        return; // a lip is no way along: the rim ends in a point
    }
    const HalfedgeId leaving = atEnd ? rail : side;
    if (cornerAngle(topology_, places_, leaving) >= kStraightOn ||
        away(rail).dot(inward(side)) <= 0.0f) {
        const u32 column = addColumn(from(leaving), liftOver({&leaving, 1}));
        ask(column, inward(side) * (params_.relative ? lengthOf(side) : 1.0f));
        corner_[leaving.value()] = column;
        square_[leaving.value()] = atEnd;
        return;
    }
    const HalfedgeId beyond = across(rail);
    const Vector3f way = slideWay(side, away(rail));
    const HalfedgeId round[2] = {leaving, atEnd && beyond.valid() ? topology_.next(beyond) : beyond};
    const Vector3f lift = liftOver(std::span<const HalfedgeId>(round, beyond.valid() ? 2 : 1));
    corner_[leaving.value()] = slideColumn(rail, from(leaving), way, lift);
    if (beyond.valid()) {
        // Over a crack the face past it has a vertex of its own there.
        (atEnd ? fromEnd_ : fromStart_)[beyond.value()] =
            slideColumn(rail, from(round[1]), way, lift);
    }
}

/// Along @p rail, as fast as keeps it the amount off @p side's edge when even.
Vector3f EdgeInset::slideWay(HalfedgeId side, const Vector3f& rail) const {
    const Vector3f along = unitOr(rail, kZero);
    const f32 off = along.dot(inward(side));
    const f32 speed = !params_.even ? 1.0f : off > 1.0f / kInsetReach ? 1.0f / off : kInsetReach;
    return along * (params_.relative ? speed * (lengthOf(side) + rail.length()) * 0.5f : speed);
}

Vector3f EdgeInset::liftOver(std::span<const HalfedgeId> corners) const {
    if (params_.depth == 0.0f) {
        return kZero;
    }
    Vector3f normal = kZero;
    for (const HalfedgeId leaving : corners) {
        normal = normal + faceArea(mesh_, topology_.face(leaving));
    }
    return unitOr(normal, kUp) * params_.depth;
}

u32 EdgeInset::addColumn(u32 vertex, const Vector3f& lift) {
    Column column;
    column.source = vertex;
    column.lift = lift;
    columns_.push_back(std::move(column));
    return static_cast<u32>(columns_.size() - 1);
}

void EdgeInset::ask(u32 index, const Vector3f& way) {
    Column& column = columns_[index];
    const f32 before = static_cast<f32>(column.askers++);
    column.way = (column.way * before + way) * (1.0f / (before + 1.0f));
}

/// The column of @p vertex along @p rail: one, whichever of the edge's two
/// faces asks for it.
u32 EdgeInset::slideColumn(HalfedgeId rail, u32 vertex, const Vector3f& way, const Vector3f& lift) {
    u32 edge = Topology::edge(rail).value();
    for (const u32 twin : twins_.of(edge)) {
        edge = std::min(edge, twin);
    }
    const auto [found, made] = slides_.try_emplace({edge, vertex}, 0);
    if (made) {
        found->second = addColumn(vertex, lift);
    }
    ask(found->second, way);
    return found->second;
}

/// Every corner of @p sector moved @p way: a column for each vertex there, more
/// than one where a crack runs through it.
void EdgeInset::moveCorners(const Sector& sector, const Vector3f& way) {
    const Vector3f lift = liftOver(sector.corners);
    std::map<u32, u32> columnOf;
    for (const HalfedgeId leaving : sector.corners) {
        const auto [found, made] = columnOf.try_emplace(from(leaving), 0);
        if (made) {
            found->second = addColumn(from(leaving), lift);
            ask(found->second, way);
        }
        corner_[leaving.value()] = found->second;
    }
}

/// @p face as it will be: its moved corners at the last row, and the rows of
/// each column that cuts one of its edges on that edge.
FaceRebuild::Loop EdgeInset::loopOfFace(const FaceRebuild& build, FaceId face) {
    FaceRebuild::Loop loop;
    // The corners on an edge copy its two ends in turn: a piece of an edge keeps
    // the edge's flags when its two corners' sources are that edge's ends.
    const auto cut = [&](u32 vertex, u32 own, u32 far, bool borrows, u32 at) {
        if (borrows) {
            borrowed_.push_back({face.value(), static_cast<u32>(loop.size()), at});
        }
        loop.push_back({vertex, borrows ? far : own});
    };
    for (const HalfedgeId h : topology_.fh(face)) {
        const HalfedgeId next = topology_.next(h);
        const u32 here = build.ordinal(h);
        const u32 ahead = build.ordinal(next);
        const u32 first = static_cast<u32>(loop.size());
        if (const auto square = square_.find(h.value()); square == square_.end()) {
            loop.push_back({rung(h, rows_), here});
        } else {
            for (u32 k = 0; k <= rows_; ++k) {
                loop.push_back({rung(h, square->second ? rows_ - k : k), here});
            }
        }
        const auto start = fromStart_.find(h.value());
        if (start != fromStart_.end() && stays(h)) {
            for (u32 k = 0; k < rows_; ++k) {
                cut(columns_[start->second].rows[k], here, ahead, k % 2 == 0, first);
            }
        }
        const auto stop = fromEnd_.find(h.value());
        if (stop != fromEnd_.end() && stays(next)) {
            const u32 at = next == topology_.halfedge(face)
                               ? 0
                               : static_cast<u32>(loop.size()) + rows_; // past these
            for (u32 k = rows_; k-- > 0;) {
                cut(columns_[stop->second].rows[k], ahead, here, k % 2 == 0, at);
            }
        }
    }
    return loop;
}

/// The borrowed corners given what the corner they start at has.
void EdgeInset::restoreCorners(Mesh& mesh) const {
    std::vector<HalfedgeId> corners;
    u32 face = kInvalidId;
    for (const Borrowed& borrowed : borrowed_) {
        if (borrowed.face != face) {
            face = borrowed.face;
            corners.clear();
            for (const HalfedgeId h : std::as_const(mesh).topology().fh(FaceId(face))) {
                corners.push_back(h);
            }
        }
        mesh.attributes.copyElement(Domain::Halfedge, corners[borrowed.own].value(),
                                    corners[borrowed.corner].value());
    }
}

/// The rows between a lip and its last: they lie on walls alone, which have no
/// area to read until the amount opens them, so each reads what the last row
/// over the same corner does.
void EdgeInset::resampleRows(const Mesh& mesh, ModelPlan& plan) const {
    const Topology& built = mesh.topology();
    const auto cornerOf = [&](u32 wall, u32 vertex) {
        for (const HalfedgeId h : built.fh(FaceId(wall))) {
            if (built.from(h).value() == vertex) {
                return h;
            }
        }
        return HalfedgeId{};
    };
    std::unordered_map<u32, u32> readBy; // corner -> its resample
    for (u32 r = 0; r < plan.resamples.size(); ++r) {
        for (const HalfedgeId h : plan.resamples[r].targetCorners) {
            readBy[h.value()] = r;
        }
    }
    std::map<std::pair<u32, u32>, std::vector<HalfedgeId>> corners; // (vertex, resample) ->
    for (const Rim& rim : rims_) {
        for (const u32 column : rim.ends) {
            if (column == kInvalidId) {
                continue;
            }
            const std::vector<u32>& rows = columns_[column].rows;
            const HalfedgeId last = cornerOf(rim.walls.back(), rows.back());
            const auto found = last.valid() ? readBy.find(last.value()) : readBy.end();
            if (found == readBy.end()) {
                continue;
            }
            for (u32 k = 0; k + 1 < rows_; ++k) {
                for (const u32 wall : {rim.walls[k], rim.walls[k + 1]}) {
                    if (const HalfedgeId h = cornerOf(wall, rows[k]); h.valid()) {
                        corners[{rows[k], found->second}].push_back(h);
                    }
                }
            }
        }
    }
    for (auto& [key, list] : corners) {
        Resample resample;
        resample.targetVertex =
            plan.resamples[key.second].targetVertex != kInvalidId ? key.first : kInvalidId;
        resample.targetCorners = std::move(list);
        resample.source = plan.resamples[key.second].source;
        plan.resamples.push_back(std::move(resample));
    }
}

bool EdgeInset::commit(Mesh& mesh, ModelPlan& plan) {
    FaceRebuild build(mesh);
    std::vector<u32> made;
    for (Column& column : columns_) {
        for (u32 k = 0; k < rows_; ++k) {
            column.rows.push_back(build.addVertex(column.source));
        }
        made.insert(made.end(), column.rows.begin(), column.rows.end());
    }
    std::vector<std::pair<u32, u32>> inner; // the new edges' ends
    for (const Lip& lip : lips_) {
        bool rimmed = false;
        for (u32 side = 0; side < 2; ++side) {
            if (!lip.used[side]) {
                continue;
            }
            const HalfedgeId h = lip.sides[side];
            const HalfedgeId next = topology_.next(h);
            const HalfedgeId sources[4] = {h, next, next, h};
            Rim rim{{columnAt(h), columnAt(next)}, {}};
            for (u32 k = 0; k < rows_; ++k) {
                const u32 loop[4] = {rung(h, k), rung(next, k), rung(next, k + 1), rung(h, k + 1)};
                const u32 wall = build.addWall(loop, sources, topology_.face(h).value());
                if (wall != kInvalidId) {
                    plan.changedFaces.push_back(wall);
                    rim.walls.push_back(wall);
                }
            }
            if (rim.walls.size() == rows_) { // else it is pinned at both its ends
                rims_.push_back(std::move(rim));
                inner.emplace_back(rung(h, rows_), rung(next, rows_));
                rimmed = true;
            }
        }
        plan.changed += rimmed ? 1 : 0;
    }
    if (inner.empty()) {
        return false;
    }
    std::set<u32> faces;
    for (const auto* list : {&corner_, &fromStart_, &fromEnd_}) {
        for (const auto& [h, column] : *list) {
            faces.insert(topology_.face(HalfedgeId(h)).value());
        }
    }
    std::vector<FaceRebuild::Loop> loops = build.unpack();
    for (const u32 f : faces) {
        loops[f] = loopOfFace(build, FaceId(f));
        plan.changedFaces.push_back(f);
    }
    build.repack(loops, {});
    build.allowZeroArea(); // the rim has none until the amount opens it
    if (!build.commit(mesh)) {
        return false;
    }
    restoreCorners(mesh);
    freshGroups(mesh, made); // the new edges are their own points
    Motions motions(mesh);
    std::unordered_map<u32, Vector3f> raisedBy;
    for (const Column& column : columns_) {
        for (u32 k = 0; k < rows_; ++k) {
            const f32 share = static_cast<f32>(k + 1) / static_cast<f32>(rows_);
            const u32 vertex = column.rows[k];
            const Vector3f lift = column.lift * share;
            motions.addFrom(vertex, motions.placeOf(vertex) + lift, column.way * share);
            if (params_.depth != 0.0f) {
                raisedBy[vertex] = lift;
            }
        }
    }
    motions.into(plan);
    const Topology& built = std::as_const(mesh).topology();
    for (const auto& [a, b] : inner) {
        for (const auto& [start, stop] : {std::pair{a, b}, std::pair{b, a}}) {
            if (const HalfedgeId h = built.findHalfedge(VertexId(start), VertexId(stop));
                h.valid()) {
                plan.selection.edges.push_back(Topology::edge(h).value());
                break;
            }
        }
    }
    plan.selection.edges = sortedUnique(std::move(plan.selection.edges));
    touchFaces(mesh, plan);
    plan.amountMin = 0.0f; // as `PlanInset`: below 0 the rim folds over what it came from
    AmountRange(mesh, plan);
    resampleAtHalf(mesh, plan, raisedBy);
    resampleRows(mesh, plan);
    if (!params_.clamp) {
        plan.amountMax = FLT_MAX;
    }
    if (params_.depth != 0.0f) {
        ApplyAmount(mesh, plan, 0.0f); // the bases are off the old surface
    }
    return true;
}

} // namespace

ModelPlan PlanInsetEdges(Mesh& handed, const PointTable& points, const ElementSet& edges,
                         const EdgeInsetParams& params) {
    ToolScope tool(handed);
    const std::vector<u32> chosen = tool.edges(edges.edges);
    if (tool.refused()) {
        return tool.done();
    }
    EdgeInset inset(tool.mesh(), points, params);
    if (!inset.gather(chosen)) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    inset.aim();
    if (!inset.commit(tool.arm(), tool.plan())) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
