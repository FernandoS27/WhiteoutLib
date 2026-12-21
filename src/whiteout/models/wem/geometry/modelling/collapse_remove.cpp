// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/collapse_remove.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numeric>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/interpolate.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/modelling/selection.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/repair.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>
#include <whiteout/models/wem/geometry/uv/seams.h>

#include "../disjoint_set.h"
#include "../modelling_common.h"
#include "../rebuild.h"
#include "../weld.h"
#include "kit.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using detail::RebuildMapping;
using namespace welddetail;
using modellingdetail::compactInto;
using modellingdetail::dividedBy;
using modellingdetail::dotOf;
using modellingdetail::Folds;
using modellingdetail::foldsOf;
using modellingdetail::foldsOver;
using modellingdetail::joinLanded;
using modellingdetail::kMaxUvSets;
using modellingdetail::kNegligible64;
using modellingdetail::lengthOf;
using modellingdetail::liveEdges;
using modellingdetail::liveVertices;
using modellingdetail::loopOf;
using modellingdetail::membersOfPoint;
using modellingdetail::newell;
using modellingdetail::newellUnit;
using modellingdetail::pairKey;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::settleChains;
using modellingdetail::sortedUnique;
using modellingdetail::tableFor;
using modellingdetail::toDouble;
using modellingdetail::ToolScope;
using modellingdetail::verticesOf;
using modellingdetail::whyNotCollapsed;
using modellingdetail::writeFolds;
using modellingdetail::zipAround;

/// @p places on the plane of their own Newell normal, as 2-D points.
std::vector<std::array<f64, 2>> flattened(std::span<const Vector3f> places) {
    const Vector3d n = newellUnit(places);
    Vector3d u{1.0, 0.0, 0.0};
    if (std::abs(n.x) > 0.9) {
        u = {0.0, 1.0, 0.0};
    }
    u = u - n * dotOf(u, n);
    const f64 length = lengthOf(u);
    if (!(length > kNegligible64)) {
        return {};
    }
    u = dividedBy(u, length);
    const Vector3d v = cross(n, u);
    std::vector<std::array<f64, 2>> out;
    out.reserve(places.size());
    for (const Vector3f& p : places) {
        const Vector3d q = toDouble(p);
        out.push_back({dotOf(q, u), dotOf(q, v)});
    }
    return out;
}

f64 turnOf(const std::array<f64, 2>& a, const std::array<f64, 2>& b, const std::array<f64, 2>& c) {
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

} // namespace

namespace modellingdetail {

/// Whether the closed polygon @p places crosses itself on its own plane: a
/// knife-edge crease (§3.7) or a rim that is not a simple loop (§3.10). Two
/// sides that only meet at a shared end do not count.
bool foldsOver(std::span<const Vector3f> places) {
    const std::vector<std::array<f64, 2>> flat = flattened(places);
    const std::size_t n = flat.size();
    if (n < 4) {
        return false;
    }
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = i + 1; j < n; ++j) {
            if ((i + 1) % n == j || (j + 1) % n == i) {
                continue; // they share an end
            }
            const std::array<f64, 2>& a = flat[i];
            const std::array<f64, 2>& b = flat[(i + 1) % n];
            const std::array<f64, 2>& c = flat[j];
            const std::array<f64, 2>& d = flat[(j + 1) % n];
            const bool straddles = (turnOf(a, b, c) > 0.0) != (turnOf(a, b, d) > 0.0);
            const bool crosses = (turnOf(c, d, a) > 0.0) != (turnOf(c, d, b) > 0.0);
            if (straddles && crosses) {
                return true;
            }
        }
    }
    return false;
}

} // namespace modellingdetail

namespace {

/// Collapse's corner rule (§3.7): the corners at @p vertices, per `uv` and
/// `color` layer, grouped into islands -- two corners of one fan are one
/// island while the layer agrees across the edge between them, and the corners
/// one face holds are one patch of it -- and each island set to the centre of
/// its own bounding box. The seams stay where they were, and a colour blends
/// as a UV does (COL-7).
void averageIslands(Mesh& mesh, const std::vector<u32>& vertices) {
    const Topology& topology = std::as_const(mesh).topology();
    std::vector<u32> corners;
    for (const u32 v : vertices) {
        if (v >= topology.vertexCount() || topology.isDeleted(VertexId(v))) {
            continue;
        }
        for (const HalfedgeId h : topology.voh(VertexId(v))) {
            if (!topology.isBoundary(h)) {
                corners.push_back(static_cast<u32>(h.index()));
            }
        }
    }
    corners = sortedUnique(std::move(corners));
    std::unordered_map<u32, u32> slotOf;
    for (u32 i = 0; i < corners.size(); ++i) {
        slotOf[corners[i]] = i;
    }
    std::vector<std::pair<u32, u32>> oneFace;
    {
        std::unordered_map<u32, u32> firstOfFace;
        for (u32 i = 0; i < corners.size(); ++i) {
            const auto [at, added] =
                firstOfFace.try_emplace(topology.face(HalfedgeId(corners[i])).value(), i);
            if (!added) {
                oneFace.emplace_back(i, at->second);
            }
        }
    }
    for (u32 set = 0; set < kMaxUvSets; ++set) {
        for (const std::string& name : {names::uv(set), names::color(set)}) {
            AttrLayer* layer = mesh.attributes.layer(name, Domain::Halfedge);
            if (layer == nullptr) {
                continue;
            }
            const bool bytes = layer->type == AttrType::U8x4;
            if (!bytes && layer->type != AttrType::F32x2 && layer->type != AttrType::F32x3 &&
                layer->type != AttrType::F32x4) {
                continue;
            }
            const std::size_t stride = AttrTypeSize(layer->type);
            const u32 components = AttrTypeComponents(layer->type);
            u8* data = layer->data.data();
            const auto has = [&](u32 corner) {
                return stride * (static_cast<std::size_t>(corner) + 1) <= layer->data.size();
            };
            DisjointSet sets(corners.size());
            for (u32 i = 0; i < corners.size(); ++i) {
                const HalfedgeId opposite = Topology::opposite(HalfedgeId(corners[i]));
                if (topology.isBoundary(opposite)) {
                    continue;
                }
                const u32 other = static_cast<u32>(topology.next(opposite).index());
                const auto at = slotOf.find(other);
                if (at != slotOf.end() && has(corners[i]) && has(other) &&
                    std::memcmp(data + stride * corners[i], data + stride * other, stride) == 0) {
                    sets.attach(at->second, i);
                }
            }
            for (const auto& [a, b] : oneFace) {
                sets.attach(b, a);
            }
            std::unordered_map<u32, std::vector<u32>> islands;
            for (u32 i = 0; i < corners.size(); ++i) {
                if (has(corners[i])) {
                    islands[sets.find(i)].push_back(corners[i]);
                }
            }
            for (const auto& entry : islands) {
                for (u32 k = 0; k < components; ++k) {
                    const auto read = [&](u32 corner) {
                        if (bytes) {
                            return static_cast<f32>(data[stride * corner + k]);
                        }
                        f32 value = 0.0f;
                        std::memcpy(&value, data + stride * corner + 4 * k, sizeof(f32));
                        return value;
                    };
                    f32 lo = read(entry.second.front());
                    f32 hi = lo;
                    for (const u32 c : entry.second) {
                        lo = std::min(lo, read(c));
                        hi = std::max(hi, read(c));
                    }
                    for (const u32 c : entry.second) {
                        if (bytes) {
                            data[stride * c + k] = static_cast<u8>(
                                (static_cast<u32>(lo) + static_cast<u32>(hi) + 1u) / 2u);
                        } else {
                            const f32 centre = (lo + hi) * 0.5f;
                            std::memcpy(data + stride * c + 4 * k, &centre, sizeof(f32));
                        }
                    }
                }
            }
        }
    }
}

/// One part of a Collapse (§3.7): its vertices, whole points; the centroid of
/// its points, each counted once however many vertices it holds (COL-6); and,
/// per side -- its vertices joined by the mesh's own edges, so the two sides
/// of a crack stay two (Q5) -- the most central vertex, which every other
/// vertex of the side becomes.
struct Gathered {
    std::vector<u32> vertices;
    std::vector<u32> into;  ///< Per vertex of `vertices`: its side's survivor.
    std::vector<u32> point; ///< Per vertex of `vertices`: its point.
    std::vector<u32> survivors;
    Vector3f centre{0.0f, 0.0f, 0.0f};
};

Gathered gather(const Mesh& mesh, const PointTable& points, const std::vector<u32>& part) {
    Gathered out;
    out.vertices = part;
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    const PointTable& table = tableFor(points, topology.vertexCount());
    std::unordered_set<u32> seen;
    f64 x = 0.0, y = 0.0, z = 0.0;
    for (const u32 v : part) {
        out.point.push_back(pointOf(table, v));
        if (seen.insert(out.point.back()).second) {
            x += places[v].x;
            y += places[v].y;
            z += places[v].z;
        }
    }
    const f64 n = static_cast<f64>(std::max<std::size_t>(seen.size(), 1));
    out.centre =
        Vector3f{static_cast<f32>(x / n), static_cast<f32>(y / n), static_cast<f32>(z / n)};
    std::unordered_map<u32, u32> indexOf;
    for (u32 i = 0; i < part.size(); ++i) {
        indexOf[part[i]] = i;
    }
    DisjointSet sets(part.size());
    for (u32 i = 0; i < part.size(); ++i) {
        for (const HalfedgeId h : topology.voh(VertexId(part[i]))) {
            const auto at = indexOf.find(topology.to(h).value());
            if (at != indexOf.end()) {
                sets.attach(at->second, i);
            }
        }
    }
    std::unordered_map<u32, u32> best; // a side's root -> its survivor
    for (u32 i = 0; i < part.size(); ++i) {
        const auto [at, added] = best.try_emplace(sets.find(i), part[i]);
        if (!added &&
            lengthOf(places[part[i]] - out.centre) < lengthOf(places[at->second] - out.centre)) {
            at->second = part[i];
        }
    }
    out.into.resize(part.size());
    for (u32 i = 0; i < part.size(); ++i) {
        out.into[i] = best[sets.find(i)];
        if (out.into[i] == part[i]) {
            out.survivors.push_back(part[i]);
        }
    }
    return out;
}

} // namespace

ModelPlan PlanCollapse(Mesh& handed, const PointTable& points, const ElementSet& selection) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& mesh = tool.mesh();
    if (verticesOf(mesh, points, selection).empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    // Grouped by what was selected (Q1), each part to its points' centroid. A
    // part whose every side is one vertex already is (a crack's twins alone).
    std::vector<Gathered> parts;
    for (const std::vector<u32>& part : SelectionParts(mesh, points, selection)) {
        Gathered gathered = gather(mesh, points, part);
        if (gathered.survivors.size() < gathered.vertices.size()) {
            parts.push_back(std::move(gathered));
        }
    }
    if (parts.empty()) {
        return tool.done();
    }
    // Planned on a copy, compacted: the trial and the rebuild index every slot.
    Mesh work = mesh;
    if (std::as_const(work).topology().hasDeleted()) {
        const Topology::Remap remap = GarbageCollect(work);
        for (Gathered& part : parts) {
            for (std::vector<u32>* ids : {&part.vertices, &part.into, &part.survivors}) {
                for (u32& v : *ids) {
                    v = v < remap.vertices.size() ? remap.vertices[v] : v;
                }
            }
        }
    }
    const FaceSet set = work.faceSet();
    const u32 vertexCount = set.vertexCount;
    const FaceTable table = tableOf(set);
    const std::vector<u32> sections(work.faceSections().begin(), work.faceSections().end());
    const std::span<const Vector3f> start = positionsOf(work);
    std::vector<u32> partOf(vertexCount, kInvalidId); // per survivor
    for (u32 p = 0; p < parts.size(); ++p) {
        for (const u32 s : parts[p].survivors) {
            partOf[s] = p;
        }
    }
    // All parts at once, as one rename; a part the trial repair names is left
    // (X1, Q2) and the rest tried again, so the legal parts are done.
    std::vector<ModelRefusal> left(parts.size(), ModelRefusal::None);
    std::vector<u32> survivorOf(vertexCount);
    std::vector<Vector3f> places;
    Candidate candidate;
    bool any = false;
    for (;;) {
        std::iota(survivorOf.begin(), survivorOf.end(), 0u);
        places.assign(start.begin(), start.end());
        any = false;
        for (u32 p = 0; p < parts.size(); ++p) {
            if (left[p] != ModelRefusal::None) {
                continue;
            }
            any = true;
            for (u32 i = 0; i < parts[p].vertices.size(); ++i) {
                survivorOf[parts[p].vertices[i]] = parts[p].into[i];
            }
            for (const u32 s : parts[p].survivors) {
                places[s] = parts[p].centre;
            }
        }
        if (!any) {
            break;
        }
        // A part landing beside a point kept apart is left (Q8, X1).
        bool leftBeside = false;
        for (const u32 v : joinLanded(work, set, table, survivorOf, places)) {
            if (v < vertexCount && partOf[v] != kInvalidId &&
                left[partOf[v]] == ModelRefusal::None) {
                left[partOf[v]] = ModelRefusal::CollapseIllegal;
                leftBeside = true;
            }
        }
        if (leftBeside) {
            continue;
        }
        candidate = candidateOf(table, sections, survivorOf, true);
        if (candidate.faces.faceCount() == 0) {
            // Every face would go: refused whole, as Delete refuses every face.
            for (u32 p = 0; p < parts.size(); ++p) {
                if (left[p] == ModelRefusal::None) {
                    left[p] = ModelRefusal::AllFaces;
                }
            }
            continue;
        }
        const RepairResult trial = Repair(candidate.faces, candidate.sections, places);
        if (!trial.changed) {
            break;
        }
        std::vector<u8> named(parts.size(), 0);
        const auto name = [&](u32 v) {
            if (v < vertexCount && partOf[v] != kInvalidId && survivorOf[v] == v) {
                named[partOf[v]] = 1;
            }
        };
        for (const VertexSplit& split : trial.log.splits) {
            name(split.original);
        }
        for (const FaceRecord& dropped : trial.log.droppedFaces) {
            for (const u32 v : dropped.corners) {
                name(v);
            }
        }
        bool leftAny = false;
        for (u32 p = 0; p < parts.size(); ++p) {
            if (left[p] == ModelRefusal::None && named[p] != 0) {
                left[p] = whyNotCollapsed(candidate, parts[p].survivors);
                leftAny = true;
            }
        }
        if (!leftAny) {
            for (u32 p = 0; p < parts.size(); ++p) {
                if (left[p] == ModelRefusal::None) {
                    left[p] = ModelRefusal::CollapseIllegal;
                }
            }
        }
    }
    for (u32 p = 0; p < parts.size(); ++p) {
        if (left[p] != ModelRefusal::None) {
            plan.kept += 1;
            if (plan.keptBecause == ModelRefusal::None) {
                plan.keptBecause = left[p];
            }
        }
    }
    if (!any) {
        return tool.refuse(plan.keptBecause);
    }
    // The parts kept: the skin blended over their points at equal weight, and
    // each island's corners to its centre, on every member, so the survivor
    // carries them; then the rename, rebuilt.
    for (u32 p = 0; p < parts.size(); ++p) {
        if (left[p] != ModelRefusal::None) {
            continue;
        }
        const std::vector<u32>& vertices = parts[p].vertices;
        if (!work.skin.empty()) {
            std::unordered_map<u32, u32> share; // the part's members of each point
            for (const u32 point : parts[p].point) {
                ++share[point];
            }
            std::vector<std::vector<Influence>> sources;
            std::vector<f32> weights;
            for (u32 i = 0; i < vertices.size(); ++i) {
                const std::span<const Influence> theirs =
                    std::as_const(work).skin.forVertex(vertices[i]);
                sources.emplace_back(theirs.begin(), theirs.end());
                weights.push_back(1.0f / static_cast<f32>(share[parts[p].point[i]]));
            }
            const std::vector<Influence> blended = BlendInfluences(sources, weights);
            for (const u32 v : vertices) {
                work.skin.assignVertex(v, blended);
            }
        }
        averageIslands(work, vertices);
    }
    const Folds folds = foldsOf(work, survivorOf, candidate);
    Settled settled;
    settled.survivorOf = survivorOf;
    settled.places = places;
    settled.candidate = std::move(candidate);
    const detail::RebuildResult result =
        commit(work, settled, static_cast<u32>(set.faceCount()), nullptr);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::CollapseIllegal);
    }
    std::vector<u32> newId(vertexCount, kInvalidId);
    u32 next = 0;
    for (u32 v = 0; v < vertexCount; ++v) {
        if (survivorOf[v] == v) {
            newId[v] = next++;
        }
    }
    writeFolds(work, folds, newId);
    for (u32 p = 0; p < parts.size(); ++p) {
        if (left[p] == ModelRefusal::None) {
            for (const u32 s : parts[p].survivors) {
                plan.selection.vertices.push_back(
                    newId[survivorOf[s]]); // joinLanded may have renamed it
            }
        }
    }
    plan.selection.normalise();
    plan.reshade = plan.selection.vertices;
    plan.changed = vertexCount - next;
    plan.renumbers = true;
    tool.commit() = std::move(work);
    return tool.done();
}

namespace {

/// Remove's face set (§3.7): each face of a renamed face set, and the regions
/// the dissolves join, each of which becomes one face over its border.
struct Dissolving {
    const Candidate* candidate = nullptr;
    std::vector<u32> base;                   ///< Per face, its first corner.
    std::unordered_map<u64, u32> faceOfSide; ///< Halfedge a -> b -> its face.
    DisjointSet sets;                        ///< Per face, its region.
    std::vector<std::vector<u32>> members;   ///< Per region root, its faces.
    std::vector<u8> dropped;                 ///< Per vertex: taken out of every loop.
    std::vector<std::vector<u32>> facesOf;   ///< Per vertex, the faces holding it.
    std::span<const Vector3f> places;
    std::vector<f64> area; ///< Per face, twice its area.

    /// Twice the area @p loop spans (its Newell vector's length).
    f64 spanOf(const std::vector<std::pair<u32, u32>>& loop) const {
        std::vector<Vector3f> shape;
        shape.reserve(loop.size());
        for (const auto& entry : loop) {
            shape.push_back(places[entry.first]);
        }
        return lengthOf(newell(shape));
    }

    Dissolving(const Candidate& made, std::span<const Vector3f> at) : candidate(&made), places(at) {
        const FaceSet& faces = made.faces;
        base.assign(faces.faceCount() + 1, 0);
        for (u32 f = 0; f < faces.faceCount(); ++f) {
            base[f + 1] = base[f] + faces.faceValence[f];
            for (u32 k = 0; k < faces.faceValence[f]; ++k) {
                faceOfSide[pairKey(corner(f, k), corner(f, k + 1))] = f;
            }
        }
        sets = DisjointSet(faces.faceCount());
        members.resize(faces.faceCount());
        for (u32 f = 0; f < faces.faceCount(); ++f) {
            members[f] = {f};
        }
        dropped.assign(faces.vertexCount, 0);
        facesOf.resize(faces.vertexCount);
        area.resize(faces.faceCount());
        std::vector<std::pair<u32, u32>> loop;
        for (u32 f = 0; f < faces.faceCount(); ++f) {
            loop.clear();
            for (u32 k = 0; k < faces.faceValence[f]; ++k) {
                facesOf[corner(f, k)].push_back(f);
                loop.emplace_back(corner(f, k), 0u);
            }
            area[f] = spanOf(loop);
        }
    }

    u32 corner(u32 f, u32 k) const {
        return candidate->faces.cornerVertex[base[f] + k % candidate->faces.faceValence[f]];
    }
    u32 find(u32 f) {
        return sets.find(f);
    }
    /// The face across a -> b, or kInvalidId on the border.
    u32 across(u32 a, u32 b) const {
        const auto at = faceOfSide.find(pairKey(b, a));
        return at == faceOfSide.end() ? kInvalidId : at->second;
    }

    /// The border of @p faces (one region, or two about to be one) as a single
    /// loop of (vertex, candidate corner), the dropped vertices left out; or
    /// why it is not one face's: two loops or a pinch (`WouldFold`), a vertex
    /// twice (`WouldRepeatVertex`).
    ModelRefusal loopOf(const std::vector<u32>& faces,
                        std::vector<std::pair<u32, u32>>& loop) const {
        std::unordered_set<u32> inside(faces.begin(), faces.end());
        std::unordered_map<u32, std::pair<u32, u32>> leaving; // a -> (b, corner at a)
        u32 sides = 0;
        for (const u32 f : faces) {
            const u32 valence = candidate->faces.faceValence[f];
            for (u32 k = 0; k < valence; ++k) {
                const u32 a = corner(f, k);
                const u32 b = corner(f, k + 1);
                const u32 other = across(a, b);
                if (other != kInvalidId && inside.count(other) != 0) {
                    continue;
                }
                if (!leaving.emplace(a, std::make_pair(b, base[f] + k)).second) {
                    return ModelRefusal::WouldFold; // two border runs through one vertex
                }
                ++sides;
            }
        }
        loop.clear();
        if (leaving.empty()) {
            return ModelRefusal::WouldFold; // a closed shell has no border to be a face
        }
        u32 at = leaving.begin()->first;
        for (u32 walked = 0; walked < sides; ++walked) {
            const auto next = leaving.find(at);
            if (next == leaving.end()) {
                return ModelRefusal::WouldFold;
            }
            if (dropped[at] == 0) {
                loop.emplace_back(at, next->second.second);
            }
            at = next->second.first;
            if (at == leaving.begin()->first && walked + 1 < sides) {
                return ModelRefusal::WouldFold; // the border is more than one loop
            }
        }
        std::vector<u32> seen;
        for (const auto& entry : loop) {
            seen.push_back(entry.first);
        }
        std::sort(seen.begin(), seen.end());
        if (std::adjacent_find(seen.begin(), seen.end()) != seen.end()) {
            return ModelRefusal::WouldRepeatVertex;
        }
        if (loop.size() < 3) {
            return ModelRefusal::WouldFold;
        }
        // A region wrapped round a tube or a shell spans next to nothing as
        // one polygon: it would fold over itself, and the repair drop it.
        f64 covered = 0.0;
        for (const u32 f : faces) {
            covered += area[f];
        }
        return spanOf(loop) > 1e-3 * covered ? ModelRefusal::None : ModelRefusal::WouldFold;
    }

    void join(u32 a, u32 b) {
        a = find(a);
        b = find(b);
        if (a == b) {
            return;
        }
        if (members[a].size() < members[b].size()) {
            std::swap(a, b);
        }
        members[a].insert(members[a].end(), members[b].begin(), members[b].end());
        members[b].clear();
        sets.attach(a, b);
    }
};

} // namespace

ModelPlan PlanRemove(Mesh& handed, const PointTable& points, const ElementSet& selection,
                     const RemoveParams& params) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    if (selection.edges.empty() && selection.vertices.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    // A crack's twins are one vertex (Q5): a vertex or edge on one is taken on
    // both sides, the crack zipped where it runs through what is removed.
    const Mesh& readable = tool.mesh();
    const Topology& topology = readable.topology();
    const ElementSet closed = PointClosed(readable, points, selection);
    const std::vector<u32> chosen = liveVertices(topology, closed.vertices);
    std::vector<u32> into(topology.vertexCount());
    std::iota(into.begin(), into.end(), 0u);
    for (const u32 v : chosen) {
        zipAround(readable, points, membersOfPoint(readable, points, v), into);
    }
    const auto rootOf = [&](u32 v) {
        for (u32 guard = 0; into[v] != v && guard < into.size(); ++guard) {
            v = into[v];
        }
        return v;
    };
    const auto zip = [&](u32 a, u32 b) {
        const u32 ra = rootOf(a);
        const u32 rb = rootOf(b);
        into[std::max(ra, rb)] = std::min(ra, rb);
    };
    std::vector<std::pair<u32, u32>> asked; // the edges, as their two ends
    for (const u32 e : liveEdges(topology, closed.edges)) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        const u32 a = topology.from(h).value();
        const u32 b = topology.to(h).value();
        if (topology.isBoundary(EdgeId(e))) {
            // A crack's edge: zipped with its twin, it is an inner edge.
            for (const u32 b2 : membersOfPoint(readable, points, b)) {
                for (const u32 a2 : membersOfPoint(readable, points, a)) {
                    const HalfedgeId twin = topology.findHalfedge(VertexId(b2), VertexId(a2));
                    if ((a2 != a || b2 != b) && twin.valid() &&
                        topology.isBoundary(Topology::edge(twin))) {
                        zip(a, a2);
                        zip(b, b2);
                    }
                }
            }
        }
        asked.emplace_back(a, b);
    }
    settleChains(into);
    std::vector<u32> removing; // vertices, as survivors
    for (const u32 v : chosen) {
        removing.push_back(into[v]);
    }
    removing = sortedUnique(std::move(removing));
    std::vector<Vector3f> places(positionsOf(readable).begin(), positionsOf(readable).end());
    std::vector<u32> named = removing;
    for (const auto& [a, b] : asked) {
        named.push_back(a);
        named.push_back(b);
    }
    Mesh work = readable;
    compactInto(work, into, places, named);
    for (u32 i = 0; i < removing.size(); ++i) {
        removing[i] = into[named[i]];
    }
    for (u32 i = 0; i < asked.size(); ++i) {
        asked[i] = {into[named[removing.size() + 2 * i]], into[named[removing.size() + 2 * i + 1]]};
    }
    const FaceSet set = work.faceSet();
    const FaceTable table = tableOf(set);
    const std::vector<u32> sections(work.faceSections().begin(), work.faceSections().end());
    const Candidate candidate = candidateOf(table, sections, into, true);
    Dissolving dissolve(candidate, places);
    const auto refuseOne = [&](ModelRefusal why) {
        ++plan.kept;
        if (plan.keptBecause == ModelRefusal::None) {
            plan.keptBecause = why;
        }
    };
    const auto sectionOf = [&](u32 f) {
        return f < candidate.sections.size() ? candidate.sections[f] : 0u;
    };
    std::vector<u32> left; // the ends of dissolved edges, for Clean vertices
    std::vector<std::pair<u32, u32>> loop;
    // The edges: the faces either side become one, while the region's border
    // stays one loop; a border edge has nothing to close (X1: the rest go on).
    for (const auto& [a, b] : asked) {
        const u32 one = dissolve.across(b, a);
        const u32 two = dissolve.across(a, b);
        if (one == kInvalidId || two == kInvalidId) {
            refuseOne(ModelRefusal::BorderEdgeRemove);
            continue;
        }
        const u32 ra = dissolve.find(one);
        const u32 rb = dissolve.find(two);
        if (ra == rb) {
            ++plan.changed; // already inside one region: it goes with it
            continue;
        }
        if (sectionOf(one) != sectionOf(two)) {
            refuseOne(ModelRefusal::CrossesSection);
            continue;
        }
        std::vector<u32> both = dissolve.members[ra];
        both.insert(both.end(), dissolve.members[rb].begin(), dissolve.members[rb].end());
        const ModelRefusal why = dissolve.loopOf(both, loop);
        if (why != ModelRefusal::None) {
            refuseOne(why);
            continue;
        }
        dissolve.join(ra, rb);
        left.push_back(a);
        left.push_back(b);
        ++plan.changed;
    }
    // The vertices: the faces round each one face over its ring, every outer
    // corner keeping its own values; a valence-2 vertex just leaves its two faces.
    for (const u32 v : removing) {
        const std::vector<u32> fan =
            v < dissolve.facesOf.size() ? dissolve.facesOf[v] : std::vector<u32>{};
        std::unordered_set<u32> neighbours;
        for (const u32 f : fan) {
            for (u32 k = 0; k < candidate.faces.faceValence[f]; ++k) {
                if (dissolve.corner(f, k) == v) {
                    neighbours.insert(dissolve.corner(f, k + 1));
                    neighbours.insert(dissolve.corner(f, k + candidate.faces.faceValence[f] - 1));
                }
            }
        }
        if (fan.empty()) {
            continue;
        }
        if (neighbours.size() == 2) {
            bool tooShort = false;
            for (const u32 f : fan) {
                tooShort = tooShort || candidate.faces.faceValence[f] < 4;
            }
            if (tooShort) {
                refuseOne(ModelRefusal::DissolveVertexIllegal);
            } else {
                dissolve.dropped[v] = 1;
                ++plan.changed;
            }
            continue;
        }
        std::vector<u32> region;
        for (const u32 f : fan) {
            const u32 root = dissolve.find(f);
            region.insert(region.end(), dissolve.members[root].begin(),
                          dissolve.members[root].end());
        }
        region = sortedUnique(std::move(region));
        bool mixed = false;
        for (const u32 f : region) {
            mixed = mixed || sectionOf(f) != sectionOf(region.front());
        }
        if (mixed) {
            refuseOne(ModelRefusal::CrossesSection);
            continue;
        }
        dissolve.dropped[v] = 1;
        ModelRefusal why = dissolve.loopOf(region, loop);
        if (why == ModelRefusal::None) {
            std::vector<Vector3f> shape;
            for (const auto& entry : loop) {
                shape.push_back(places[entry.first]);
            }
            why = foldsOver(shape) ? ModelRefusal::WouldFold
                                   : ModelRefusal::None; // a knife-edge crease
        }
        if (why != ModelRefusal::None) {
            dissolve.dropped[v] = 0;
            refuseOne(why);
            continue;
        }
        for (const u32 f : fan) {
            dissolve.join(fan.front(), f);
        }
        ++plan.changed;
    }
    // Clean vertices (3ds Max's Ctrl+Backspace): the valence-2 vertices the
    // dissolves left, and only those.
    if (params.cleanVertices) {
        for (const u32 v : sortedUnique(std::move(left))) {
            std::unordered_set<u32> neighbours;
            std::unordered_set<u32> regions;
            for (const u32 f : dissolve.facesOf[v]) {
                const u32 valence = candidate.faces.faceValence[f];
                for (u32 k = 0; k < valence; ++k) {
                    if (dissolve.corner(f, k) != v) {
                        continue;
                    }
                    regions.insert(dissolve.find(f));
                    for (const u32 n :
                         {dissolve.corner(f, k + 1), dissolve.corner(f, k + valence - 1)}) {
                        // A neighbour across an edge inside one region is gone with it.
                        const u32 out = dissolve.across(v, n);
                        const u32 in = dissolve.across(n, v);
                        if (out == kInvalidId || in == kInvalidId ||
                            dissolve.find(out) != dissolve.find(in)) {
                            neighbours.insert(n);
                        }
                    }
                }
            }
            if (neighbours.size() == 2 && regions.size() <= 2) {
                dissolve.dropped[v] = 1;
                ++plan.changed;
            }
        }
    }
    if (plan.changed == 0) {
        return tool.refuse(plan.keptBecause);
    }
    // The face set: each region one face over its border, every other face as
    // it was less its dropped corners, through the rebuild.
    detail::RebuildMapping mapping;
    std::vector<u32> newId(candidate.faces.vertexCount, kInvalidId);
    const auto use = [&](u32 v) {
        if (newId[v] == kInvalidId) {
            newId[v] = static_cast<u32>(mapping.vertexSource.size());
            mapping.vertexSource.push_back(v);
        }
        return newId[v];
    };
    std::vector<u32> made; // new face slots whose rows the finish materialises
    std::vector<u32> around;
    for (u32 f = 0; f < candidate.faces.faceCount(); ++f) {
        if (dissolve.find(f) != f) {
            continue; // emitted with its region's root
        }
        const std::vector<u32>& region = dissolve.members[f];
        std::vector<std::pair<u32, u32>> corners;
        bool reshaped = region.size() > 1;
        if (region.size() > 1) {
            if (dissolve.loopOf(region, corners) != ModelRefusal::None) {
                return tool.refuse(ModelRefusal::WouldFold);
            }
        } else {
            for (u32 k = 0; k < candidate.faces.faceValence[f]; ++k) {
                const u32 v = dissolve.corner(f, k);
                if (dissolve.dropped[v] == 0) {
                    corners.emplace_back(v, dissolve.base[f] + k);
                } else {
                    reshaped = true;
                }
            }
        }
        if (corners.size() < 3) {
            return tool.refuse(ModelRefusal::DissolveVertexIllegal);
        }
        u32 sourceFace = candidate.sourceFace[f];
        for (const u32 g : region) {
            sourceFace = std::min(sourceFace, candidate.sourceFace[g]);
        }
        if (reshaped) {
            made.push_back(static_cast<u32>(mapping.faces.faceValence.size()));
        }
        mapping.faces.faceValence.push_back(static_cast<u32>(corners.size()));
        for (const auto& [v, c] : corners) {
            mapping.faces.cornerVertex.push_back(use(v));
            mapping.cornerSource.push_back(candidate.sourceCorner[c]);
            if (reshaped) {
                around.push_back(newId[v]);
            }
        }
        mapping.faceSource.push_back(sourceFace);
    }
    mapping.faces.vertexCount = static_cast<u32>(mapping.vertexSource.size());
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(work);
    {
        const std::span<Vector3f> written =
            work.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
        for (u32 v = 0; v < places.size() && v < written.size(); ++v) {
            written[v] = places[v];
        }
    }
    const detail::RebuildResult result = detail::rebuild(work, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    plan.changedFaces = std::move(made);
    plan.reshade = sortedUnique(std::move(around));
    plan.renumbers = true;
    tool.commit() = std::move(work);
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
