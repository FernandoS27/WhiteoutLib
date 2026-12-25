// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/weld_tools.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <numeric>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/repair.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../disjoint_set.h"
#include "../modelling_common.h"
#include "../rebuild.h"
#include "../weld.h"
#include "face_rebuild.h"
#include "kit.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using namespace welddetail;
using modellingdetail::Compacted;
using modellingdetail::compactInto;
using modellingdetail::dotOf;
using modellingdetail::Folds;
using modellingdetail::foldsOf;
using modellingdetail::joinLanded;
using modellingdetail::lengthOf;
using modellingdetail::membersOfPoint;
using modellingdetail::newellUnit;
using modellingdetail::pointClosed;
using modellingdetail::pointOf;
using modellingdetail::positionsOf;
using modellingdetail::rebuiltAsBuilt;
using modellingdetail::settleChains;
using modellingdetail::sortedUnique;
using modellingdetail::tableFor;
using modellingdetail::ToolScope;
using modellingdetail::whyNotCollapsed;
using modellingdetail::writeFolds;
using modellingdetail::zipAround;

} // namespace

namespace modellingdetail {

std::vector<u32> membersOfPoint(const Mesh& mesh, const PointTable& points, u32 vertex) {
    const u32 vertexCount = mesh.topology().vertexCount();
    if (points.pointOf.size() != vertexCount || vertex >= vertexCount) {
        return {vertex};
    }
    const std::span<const u32> span = points.membersOf(points.pointOf[vertex]);
    std::vector<u32> out;
    for (const u32 m : span) {
        if (!mesh.topology().isDeleted(VertexId(m))) {
            out.push_back(m);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

/// Why a part whose @p survivors the trial repair named is left: `WouldPinch`
/// when one of them would hold two fans (Q6), `WouldDuplicateFace` when two
/// faces round one would hold the same corners, else the general case.
ModelRefusal whyNotCollapsed(const Candidate& candidate, const std::vector<u32>& survivors) {
    const FaceSet& faces = candidate.faces;
    std::vector<u32> base(faces.faceCount() + 1, 0);
    for (u32 f = 0; f < faces.faceCount(); ++f) {
        base[f + 1] = base[f] + faces.faceValence[f];
    }
    bool duplicate = false;
    for (const u32 s : survivors) {
        // The faces round the survivor, each with the corners before and after it.
        std::vector<std::array<u32, 3>> round;
        for (u32 f = 0; f < faces.faceCount(); ++f) {
            const u32 valence = faces.faceValence[f];
            for (u32 k = 0; k < valence; ++k) {
                if (faces.cornerVertex[base[f] + k] == s) {
                    round.push_back({f, faces.cornerVertex[base[f] + (k + valence - 1) % valence],
                                     faces.cornerVertex[base[f] + (k + 1) % valence]});
                }
            }
        }
        DisjointSet sets(round.size());
        for (u32 i = 0; i < round.size(); ++i) {
            for (u32 j = 0; j < round.size(); ++j) {
                if (i != j && round[i][2] == round[j][1]) {
                    sets.attach(j, i); // the two faces either side of one edge at s
                }
            }
        }
        u32 fans = 0;
        for (u32 i = 0; i < round.size(); ++i) {
            fans += sets.find(i) == i ? 1u : 0u;
        }
        if (fans > 1) {
            return ModelRefusal::WouldPinch;
        }
        for (u32 i = 0; i < round.size() && !duplicate; ++i) {
            for (u32 j = i + 1; j < round.size() && !duplicate; ++j) {
                const u32 a = round[i][0];
                const u32 b = round[j][0];
                if (a == b || faces.faceValence[a] != faces.faceValence[b]) {
                    continue;
                }
                std::vector<u32> left(faces.cornerVertex.begin() + base[a],
                                      faces.cornerVertex.begin() + base[a + 1]);
                std::vector<u32> right(faces.cornerVertex.begin() + base[b],
                                       faces.cornerVertex.begin() + base[b + 1]);
                std::sort(left.begin(), left.end());
                std::sort(right.begin(), right.end());
                duplicate = left == right;
            }
        }
    }
    return duplicate ? ModelRefusal::WouldDuplicateFace : ModelRefusal::CollapseIllegal;
}

Folds foldsOf(const Mesh& mesh, const std::vector<u32>& survivorOf, const Candidate& candidate) {
    const Topology& topology = mesh.topology();
    std::vector<u8> kept(topology.faceCount(), 0);
    for (const u32 f : candidate.sourceFace) {
        if (f < kept.size()) {
            kept[f] = 1;
        }
    }
    std::vector<const AttrLayer*> layers;
    Folds folds;
    for (const AttrLayer& layer : mesh.attributes.layers()) {
        if (layer.domain == Domain::Edge) {
            layers.push_back(&layer);
            folds.layers.push_back(layer.name);
        }
    }
    std::vector<Fold>& out = folds.folds;
    if (layers.empty()) {
        return folds;
    }
    std::unordered_map<u64, u32> foldOf;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        if (kept[f] != 0 || topology.isDeleted(FaceId(f))) {
            continue;
        }
        std::vector<u32> distinct;
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            distinct.push_back(survivorOf[topology.from(h).value()]);
        }
        distinct = sortedUnique(std::move(distinct));
        if (distinct.size() != 2) {
            continue;
        }
        const u64 key = pairKey(distinct[0], distinct[1]);
        const auto [at, added] = foldOf.try_emplace(key, static_cast<u32>(out.size()));
        if (added) {
            Fold fold;
            fold.a = distinct[0];
            fold.b = distinct[1];
            for (const AttrLayer* layer : layers) {
                fold.values.emplace_back(AttrTypeSize(layer->type), u8{0});
            }
            out.push_back(std::move(fold));
        }
        Fold& fold = out[at->second];
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            if (survivorOf[topology.from(h).value()] == survivorOf[topology.to(h).value()]) {
                continue;
            }
            const std::size_t e = Topology::edge(h).index();
            for (std::size_t l = 0; l < layers.size(); ++l) {
                const std::size_t stride = fold.values[l].size();
                if (stride * (e + 1) > layers[l]->data.size()) {
                    continue;
                }
                const u8* in = layers[l]->data.data() + stride * e;
                u8* acc = fold.values[l].data();
                if (layers[l]->type == AttrType::Bool) {
                    acc[0] = acc[0] != 0 || in[0] != 0 ? 1 : 0;
                } else if (layers[l]->type == AttrType::F32) {
                    f32 x = 0.0f, y = 0.0f;
                    std::memcpy(&x, acc, sizeof(f32));
                    std::memcpy(&y, in, sizeof(f32));
                    const f32 larger = std::max(x, y);
                    std::memcpy(acc, &larger, sizeof(f32));
                }
            }
        }
    }
    return folds;
}

void writeFolds(Mesh& mesh, const Folds& folds, const std::vector<u32>& newId) {
    const Topology& topology = std::as_const(mesh).topology();
    for (const Fold& fold : folds.folds) {
        const u32 a = newId[fold.a];
        const u32 b = newId[fold.b];
        if (a == kInvalidId || b == kInvalidId) {
            continue;
        }
        const HalfedgeId h = topology.findHalfedge(VertexId(a), VertexId(b));
        if (!h.valid()) {
            continue;
        }
        const std::size_t e = Topology::edge(h).index();
        for (std::size_t l = 0; l < folds.layers.size(); ++l) {
            AttrLayer* found = mesh.attributes.layer(folds.layers[l], Domain::Edge);
            if (found == nullptr) {
                continue;
            }
            AttrLayer& target = *found;
            const std::vector<u8>& value = fold.values[l];
            if (value.size() != AttrTypeSize(target.type) ||
                value.size() * (e + 1) > target.data.size()) {
                continue;
            }
            const auto written = target.data.write();
            u8* out = written.data() + value.size() * e;
            if (target.type == AttrType::Bool) {
                out[0] = out[0] != 0 || value[0] != 0 ? 1 : 0;
            } else if (target.type == AttrType::F32) {
                f32 x = 0.0f, y = 0.0f;
                std::memcpy(&x, out, sizeof(f32));
                std::memcpy(&y, value.data(), sizeof(f32));
                const f32 larger = std::max(x, y);
                std::memcpy(out, &larger, sizeof(f32));
            }
        }
    }
}

/// A rename's survivor that lands on a vertex of its own point and now sits
/// beside it in a face takes it in (Collapse, Target Weld, Cap): the two would
/// be an edge of no length, and they are one point to the user (Q5, Q8).
/// Only a pair the rename or a move made; the landed one is kept, of two the
/// lower. Beside a vertex kept apart (another stamp) nothing is joined: the
/// landed vertices there are returned, for the caller to refuse (Q8).
std::vector<u32> joinLanded(const Mesh& mesh, const FaceSet& set, const FaceTable& table,
                            std::vector<u32>& into, const std::vector<Vector3f>& places) {
    std::vector<u32> blocked;
    settleChains(into);
    const std::span<const Vector3f> was = positionsOf(mesh);
    const std::span<const u32> stamps =
        mesh.attributes.get<const u32>(names::kApart, Domain::Vertex);
    const f32 tolerance = CoincidenceTolerance(mesh);
    const auto stampOf = [&](u32 v) { return v < stamps.size() ? stamps[v] : 0u; };
    std::vector<u8> landed(into.size(), 0);
    for (u32 v = 0; v < into.size() && v < places.size() && v < was.size(); ++v) {
        if (into[v] != v) {
            landed[into[v]] = 1;
        } else if ((places[v] - was[v]).length() > 0.0f) {
            landed[v] = 1;
        }
    }
    for (bool again = true; again;) {
        again = false;
        for (u32 f = 0; f < set.faceCount(); ++f) {
            const u32 n = set.faceValence[f];
            for (u32 k = 0; k < n; ++k) {
                const u32 a = into[set.cornerVertex[table.base[f] + k]];
                const u32 b = into[set.cornerVertex[table.base[f] + (k + 1) % n]];
                if (a == b || (landed[a] == 0 && landed[b] == 0) ||
                    (places[a] - places[b]).length() > tolerance) {
                    continue;
                }
                if (stampOf(a) != stampOf(b)) {
                    blocked.push_back(landed[a] != 0 ? a : b);
                    continue;
                }
                const u32 keep = landed[a] != landed[b] ? (landed[a] != 0 ? a : b) : std::min(a, b);
                const u32 gone = keep == a ? b : a;
                for (u32& to : into) {
                    to = to == gone ? keep : to;
                }
                landed[keep] = 1;
                again = true;
            }
        }
    }
    return sortedUnique(std::move(blocked));
}

} // namespace modellingdetail

namespace {

/// A rename, rebuilt -- Target Weld's engine, as Weld's and Collapse's: each
/// vertex becomes `into[v]` (itself when not renamed) at `places`; a face's
/// runs merge, a face it empties goes, and the edges it folds keep their flags.
/// The new id of each old vertex, or a refusal: the trial repair would change
/// the result (`WouldPinch` when a vertex of @p watched would hold two fans,
/// Q6), every face would go, or a face it moves would turn over (TWL-2).
/// @p mesh is a compacted copy; on a refusal the caller drops it.
struct Renamed {
    ModelRefusal refusal = ModelRefusal::None;
    std::vector<u32> newId;
};

Renamed renameRebuild(Mesh& mesh, std::vector<u32> into, const std::vector<Vector3f>& places,
                      const std::vector<u32>& watched) {
    Renamed out;
    const FaceSet set = mesh.faceSet();
    const FaceTable table = tableOf(set);
    const std::vector<u32> sections(mesh.faceSections().begin(), mesh.faceSections().end());
    if (!joinLanded(mesh, set, table, into, places).empty()) {
        out.refusal =
            ModelRefusal::TargetCollapseIllegal; // onto a point kept apart: no edge of no length
        return out;
    }
    Candidate candidate = candidateOf(table, sections, into, true);
    if (candidate.faces.faceCount() == 0) {
        out.refusal = ModelRefusal::AllFaces;
        return out;
    }
    if (Repair(candidate.faces, candidate.sections, places).changed) {
        out.refusal = whyNotCollapsed(candidate, watched);
        if (out.refusal == ModelRefusal::CollapseIllegal) {
            out.refusal = ModelRefusal::TargetCollapseIllegal;
        }
        return out;
    }
    {
        const std::span<const Vector3f> before = positionsOf(mesh);
        std::vector<Vector3f> was;
        std::vector<Vector3f> now;
        u32 corner = 0;
        for (u32 j = 0; j < candidate.sourceFace.size(); ++j) {
            const u32 f = candidate.sourceFace[j];
            was.clear();
            now.clear();
            for (u32 k = 0; k < set.faceValence[f]; ++k) {
                was.push_back(before[set.cornerVertex[table.base[f] + k]]);
            }
            for (u32 k = 0; k < candidate.faces.faceValence[j]; ++k) {
                now.push_back(places[candidate.faces.cornerVertex[corner + k]]);
            }
            corner += candidate.faces.faceValence[j];
            if (dotOf(newellUnit(was), newellUnit(now)) < 0.0) {
                out.refusal = ModelRefusal::WouldFold;
                return out;
            }
        }
    }
    const Folds folds = foldsOf(mesh, into, candidate);
    Settled settled;
    settled.survivorOf = into;
    settled.places = places;
    settled.candidate = std::move(candidate);
    const detail::RebuildResult result =
        commit(mesh, settled, static_cast<u32>(set.faceCount()), nullptr);
    if (!rebuiltAsBuilt(result)) {
        out.refusal = ModelRefusal::TargetCollapseIllegal;
        return out;
    }
    out.newId.assign(into.size(), kInvalidId);
    u32 next = 0;
    for (u32 v = 0; v < into.size(); ++v) {
        if (into[v] == v) {
            out.newId[v] = next++;
        }
    }
    for (u32 v = 0; v < into.size(); ++v) {
        out.newId[v] = out.newId[into[v]];
    }
    writeFolds(mesh, folds, out.newId);
    return out;
}

} // namespace

namespace modellingdetail {

/// Q5 for a point a tool moves: a crack's twins act as one vertex. Each border
/// edge at a member of @p members whose twin -- a border edge between the same
/// two points, running the other way -- lies across a crack is zipped in
/// @p into, both ends' members renamed into their lowest.
void zipAround(const Mesh& mesh, const PointTable& points, const std::vector<u32>& members,
               std::vector<u32>& into) {
    const Topology& topology = mesh.topology();
    std::unordered_map<u32, u32> parent;
    const std::function<u32(u32)> find = [&](u32 v) {
        const auto at = parent.find(v);
        if (at == parent.end() || at->second == v) {
            return v;
        }
        const u32 root = find(at->second);
        parent[v] = root;
        return root;
    };
    const auto join = [&](u32 a, u32 b) {
        const u32 ra = find(a);
        const u32 rb = find(b);
        if (ra != rb) {
            parent[std::max(ra, rb)] = std::min(ra, rb);
        }
    };
    for (const u32 m : members) {
        for (const HalfedgeId h : topology.voh(VertexId(m))) {
            for (const HalfedgeId side : {h, Topology::opposite(h)}) {
                if (topology.isBoundary(side) || !topology.isBoundary(Topology::opposite(side))) {
                    continue; // not the face side of a border edge
                }
                const u32 a = topology.from(side).value();
                const u32 b = topology.to(side).value();
                for (const u32 b2 : membersOfPoint(mesh, points, b)) {
                    for (const u32 a2 : membersOfPoint(mesh, points, a)) {
                        if (a2 == a && b2 == b) {
                            continue;
                        }
                        const HalfedgeId twin = topology.findHalfedge(VertexId(b2), VertexId(a2));
                        if (twin.valid() && !topology.isBoundary(twin) &&
                            topology.isBoundary(Topology::opposite(twin))) {
                            join(a, a2);
                            join(b, b2);
                        }
                    }
                }
            }
        }
    }
    for (const auto& entry : parent) {
        into[entry.first] = find(entry.first);
    }
}

/// @p into with every chain followed to its end, so each vertex names a survivor.
void settleChains(std::vector<u32>& into) {
    for (u32 v = 0; v < into.size(); ++v) {
        u32 at = into[v];
        for (u32 guard = 0; into[at] != at && guard < into.size(); ++guard) {
            at = into[at];
        }
        into[v] = at;
    }
}

/// @p into and @p places, named in @p work's ids, onto @p work compacted
/// when it holds lazy deletes; the renumbering, for the ids a tool holds.
Compacted compactInto(Mesh& work, std::vector<u32>& into, std::vector<Vector3f>& places) {
    if (!std::as_const(work).topology().hasDeleted()) {
        return {};
    }
    Compacted to{GarbageCollect(work).vertices};
    const u32 count = std::as_const(work).topology().vertexCount();
    std::vector<u32> moved(count);
    std::vector<Vector3f> placed(count);
    for (u32 v = 0; v < into.size(); ++v) {
        if (to(v) != kInvalidId) {
            moved[to(v)] = to(into[v]);
            placed[to(v)] = places[v];
        }
    }
    into = std::move(moved);
    places = std::move(placed);
    return to;
}

} // namespace modellingdetail

ModelPlan PlanTargetWeld(Mesh& handed, const PointTable& points, VertexId source, VertexId target) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& readable = tool.mesh();
    const Topology& topology = readable.topology();
    if (source.index() >= topology.vertexCount() || target.index() >= topology.vertexCount() ||
        topology.isDeleted(source) || topology.isDeleted(target)) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    const std::vector<u32> from = membersOfPoint(readable, points, source.value());
    const std::vector<u32> onto = membersOfPoint(readable, points, target.value());
    // The point moves as one (Q5): onto the target member it shares an edge
    // with, else onto the target. A twin onto its own twin zips the crack
    // there; two border points with no edge join as Max joins them (Q14).
    const bool samePoint = std::find(from.begin(), from.end(), target.value()) != from.end();
    u32 goal = target.value();
    bool adjacent = false;
    for (const u32 s : from) {
        for (const u32 t : onto) {
            if (!samePoint && !adjacent &&
                topology.findHalfedge(VertexId(s), VertexId(t)).valid()) {
                goal = t;
                adjacent = true;
            }
        }
    }
    if (!samePoint && !adjacent) {
        bool sourceBorder = false;
        bool targetBorder = false;
        for (const u32 s : from) {
            sourceBorder = sourceBorder || topology.isBoundary(VertexId(s));
        }
        for (const u32 t : onto) {
            targetBorder = targetBorder || topology.isBoundary(VertexId(t));
        }
        if (!sourceBorder || !targetBorder) {
            return tool.refuse(ModelRefusal::NotAdjacent);
        }
    }
    std::vector<u32> into(topology.vertexCount());
    std::iota(into.begin(), into.end(), 0u);
    zipAround(readable, points, from, into);
    for (const u32 s : from) {
        into[s] = goal;
    }
    into[goal] = goal;
    settleChains(into);
    const std::span<const Vector3f> positions = positionsOf(readable);
    std::vector<Vector3f> places(positions.begin(), positions.end());
    for (const u32 s : from) {
        places[s] = positions[goal];
    }
    std::vector<u32> watched;
    for (u32 v = 0; v < into.size(); ++v) {
        if (into[v] != v) {
            watched.push_back(into[v]);
        }
    }
    watched = sortedUnique(std::move(watched));
    Mesh work = readable;
    const Compacted to = compactInto(work, into, places);
    for (u32& v : watched) {
        v = to(v);
    }
    const Renamed renamed = renameRebuild(work, into, places, watched);
    if (renamed.refusal != ModelRefusal::None) {
        plan.refusal = renamed.refusal;
        return tool.done();
    }
    plan.selection.vertices = {renamed.newId[to(goal)]};
    for (const u32 v : watched) {
        plan.reshade.push_back(renamed.newId[v]);
    }
    plan.changed = static_cast<u32>(into.size()) - std::as_const(work).topology().vertexCount();
    tool.commit() = std::move(work);
    return tool.done();
}

ModelPlan PlanTargetWeldEdges(Mesh& handed, EdgeId source, EdgeId target) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Mesh& readable = tool.mesh();
    const Topology& topology = readable.topology();
    const auto live = [&](EdgeId e) {
        return e.index() < topology.edgeCount() && !topology.isDeleted(e);
    };
    if (!live(source) || !live(target) || source == target) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    if (!topology.isBoundary(source) || !topology.isBoundary(target)) {
        return tool.refuse(ModelRefusal::NotAdjacent);
    }
    const auto borderSide = [&](EdgeId e) {
        const HalfedgeId h = Topology::halfedge(e, 0);
        return topology.face(h).valid() ? Topology::halfedge(e, 1) : h;
    };
    // Facing across a crack, the two border edges run opposite ways.
    const HalfedgeId s = borderSide(source);
    const HalfedgeId t = borderSide(target);
    const u32 s0 = topology.from(s).value();
    const u32 s1 = topology.to(s).value();
    const u32 t0 = topology.from(t).value();
    const u32 t1 = topology.to(t).value();
    if (s0 == t0 || s1 == t1) {
        return tool.refuse(ModelRefusal::WindingDisagrees);
    }
    std::vector<u32> into(topology.vertexCount());
    std::iota(into.begin(), into.end(), 0u);
    into[s0] = t1;
    into[s1] = t0;
    // The notch's condition at each end: no face may hold both vertices a
    // weld joins, or the crack's last edge would make a pillow.
    for (const u32 v : {s0, s1}) {
        if (into[v] == v) {
            continue;
        }
        for (const FaceId f : topology.vf(VertexId(v))) {
            if (!f.valid()) {
                continue;
            }
            for (const VertexId w : topology.fv(f)) {
                if (w.value() == into[v]) {
                    return tool.refuse(ModelRefusal::WouldPinch);
                }
            }
        }
    }
    const std::span<const Vector3f> positions = positionsOf(readable);
    std::vector<Vector3f> places(positions.begin(), positions.end());
    places[s0] = positions[t1];
    places[s1] = positions[t0];
    Mesh work = readable;
    const Compacted to = compactInto(work, into, places);
    const std::vector<u32> named = {to(t0), to(t1)};
    const Renamed renamed = renameRebuild(work, into, places, named);
    if (renamed.refusal != ModelRefusal::None) {
        plan.refusal = renamed.refusal;
        return tool.done();
    }
    const u32 a = renamed.newId[named[0]];
    const u32 b = renamed.newId[named[1]];
    const HalfedgeId welded = std::as_const(work).topology().findHalfedge(VertexId(a), VertexId(b));
    if (welded.valid()) {
        plan.selection.edges = {Topology::edge(welded).value()};
    }
    plan.reshade = {a, b};
    plan.changed = 1;
    tool.commit() = std::move(work);
    return tool.done();
}

f32 DefaultWeldThreshold(const Mesh& mesh) {
    return CoincidenceTolerance(mesh) * 100.0f;
}

namespace {

/// Weld's engine (§3.6): @p unions joins vertices into clusters; rule 2 splits a
/// cluster that would repeat a non-consecutive corner; rule 3's fixed point
/// keeps the rest manifold. Each cluster keeps its most central vertex, at its
/// centroid.
ModelPlan weldClusters(Mesh& mesh, const std::vector<std::vector<u32>>& clusters) {
    ModelPlan plan;
    const FaceSet set = mesh.faceSet();
    const u32 vertexCount = set.vertexCount;
    const FaceTable table = tableOf(set);
    const std::vector<u32> sections(mesh.faceSections().begin(), mesh.faceSections().end());
    const std::span<const Vector3f> positions = positionsOf(mesh);
    const std::vector<Vector3f> original(positions.begin(), positions.end());
    Partition partition(vertexCount);
    std::vector<u8> inCluster(vertexCount, 0);
    for (const std::vector<u32>& cluster : clusters) {
        // Rule 2 reads only the faces the cluster leaves standing: one it
        // empties (the four corners of a tiny quad, WLD-1) simply goes.
        for (const u32 v : cluster) {
            inCluster[v] = 1;
        }
        const auto empties = [&](u32 f) {
            const u32 base = table.base[f];
            const u32 valence = set.faceValence[f];
            u32 runs = 0;
            u32 outside = 0;
            for (u32 i = 0; i < valence; ++i) {
                const bool in = inCluster[set.cornerVertex[base + i]] != 0;
                const bool before =
                    inCluster[set.cornerVertex[base + (i + valence - 1) % valence]] != 0;
                outside += in ? 0u : 1u;
                runs += in && !before ? 1u : 0u;
            }
            return outside + (runs == 0 && outside < valence ? 1u : runs) < 3u;
        };
        const auto apartIn = [&](u32 a, u32 b) {
            for (const u32 f : table.facesOf[a]) {
                if (!std::binary_search(table.facesOf[b].begin(), table.facesOf[b].end(), f) ||
                    empties(f)) {
                    continue;
                }
                const u32 base = table.base[f];
                const u32 valence = set.faceValence[f];
                for (u32 i = 0; i < valence; ++i) {
                    if (set.cornerVertex[base + i] == a &&
                        set.cornerVertex[base + (i + 1) % valence] != b &&
                        set.cornerVertex[base + (i + valence - 1) % valence] != b) {
                        return true;
                    }
                }
            }
            return false;
        };
        const std::vector<std::vector<u32>> apart = greedy(cluster, apartIn);
        for (const u32 v : cluster) {
            inCluster[v] = 0;
        }
        plan.kept += static_cast<u32>(apart.size() - 1);
        for (const std::vector<u32>& sub : apart) {
            partition.join(sub);
        }
    }
    const auto centroidOf = [&](const std::vector<u32>& group) {
        f64 x = 0.0;
        f64 y = 0.0;
        f64 z = 0.0;
        for (const u32 v : group) {
            x += original[v].x;
            y += original[v].y;
            z += original[v].z;
        }
        const f64 n = static_cast<f64>(group.size());
        return Vector3f{static_cast<f32>(x / n), static_cast<f32>(y / n), static_cast<f32>(z / n)};
    };
    const Chooser central = [&](const std::vector<u32>& group) {
        const Vector3f centre = centroidOf(group);
        u32 best = group[0];
        f64 bestDistance = lengthOf(original[best] - centre);
        for (const u32 v : group) {
            const f64 d = lengthOf(original[v] - centre);
            if (d < bestDistance) {
                best = v;
                bestDistance = d;
            }
        }
        return best;
    };
    const Placer place = [&](const Partition& parts, std::span<const u8> own,
                             std::vector<Vector3f>& out) {
        out = original;
        for (const std::vector<u32>& group : parts.groups) {
            if (group.size() < 2) {
                continue;
            }
            const Vector3f centre = centroidOf(group);
            for (const u32 v : group) {
                if (own[v] == 0) {
                    out[v] = centre;
                }
            }
        }
    };
    const Settled settled = settle(table, sections, partition, central, place, true);
    plan.kept += settled.keptNonManifold;
    if (!mergesAny(partition)) {
        return plan;
    }
    if (settled.candidate.faces.faceCount() == 0 && set.faceCount() != 0) {
        plan.refusal = ModelRefusal::AllFaces; // as Delete: a mesh keeps a polygon (Q10)
        return plan;
    }
    const detail::RebuildResult result =
        commit(mesh, settled, static_cast<u32>(set.faceCount()), nullptr);
    if (!rebuiltAsBuilt(result)) {
        // As Target Weld and Collapse: a weld the repair had to mend is refused.
        plan.refusal = ModelRefusal::WouldFold;
        return plan;
    }
    plan.changed = vertexCount - std::as_const(mesh).vertexCount();
    // The survivors, renumbered as the rebuild numbered them.
    std::vector<u32> newId(vertexCount, kInvalidId);
    u32 next = 0;
    for (u32 v = 0; v < vertexCount; ++v) {
        if (settled.survivorOf[v] == v) {
            newId[v] = next++;
        }
    }
    for (const std::vector<u32>& group : partition.groups) {
        if (group.size() > 1) {
            plan.selection.vertices.push_back(newId[settled.survivorOf[group[0]]]);
        }
    }
    plan.selection.normalise();
    plan.reshade = plan.selection.vertices;
    return plan;
}

/// @p clusters, named in the mesh's own ids, welded. A mesh with lazy deletes
/// is compacted first, on a copy, and the clusters follow the compaction
/// (WLD-5).
ModelPlan weldNamed(ToolScope& tool, std::vector<std::vector<u32>> clusters) {
    if (!tool.topology().hasDeleted()) {
        tool.plan() = weldClusters(tool.arm(), clusters);
        return tool.done();
    }
    Mesh copy = tool.mesh();
    const Topology::Remap remap = GarbageCollect(copy);
    std::vector<std::vector<u32>> renamed;
    for (const std::vector<u32>& cluster : clusters) {
        std::vector<u32> now;
        for (const u32 v : cluster) {
            const u32 to = v < remap.vertices.size() ? remap.vertices[v] : kInvalidId;
            if (to != kInvalidId) {
                now.push_back(to);
            }
        }
        now = sortedUnique(std::move(now));
        if (now.size() > 1) {
            renamed.push_back(std::move(now));
        }
    }
    tool.plan() = weldClusters(copy, renamed);
    if (!tool.refused()) {
        tool.commit() = std::move(copy);
    }
    return tool.done();
}

/// Clusters over @p vertices, Blender's Merge by Distance (Q9): the members of
/// one point always together; then, in order of x + y + z, each point not yet
/// taken takes every later one within @p threshold of it, and a point taken
/// takes nothing, so a row spaced under the threshold does not chain.
std::vector<std::vector<u32>> clustersOf(const Mesh& mesh, const PointTable& points,
                                         const std::vector<u32>& vertices, f32 threshold) {
    const std::span<const Vector3f> positions = positionsOf(mesh);
    const PointTable& table = tableFor(points, mesh.topology().vertexCount());
    std::vector<std::vector<u32>> units; // one per point, its members among `vertices`
    {
        std::unordered_map<u32, u32> unitOf;
        for (const u32 v : vertices) {
            const auto [at, added] =
                unitOf.try_emplace(pointOf(table, v), static_cast<u32>(units.size()));
            if (added) {
                units.emplace_back();
            }
            units[at->second].push_back(v);
        }
    }
    const auto placeOf = [&](u32 unit) { return positions[units[unit].front()]; };
    std::vector<u32> order(units.size());
    for (u32 u = 0; u < order.size(); ++u) {
        order[u] = u;
    }
    const auto sumOf = [&](u32 unit) {
        const Vector3f p = placeOf(unit);
        return static_cast<f64>(p.x) + static_cast<f64>(p.y) + static_cast<f64>(p.z);
    };
    std::sort(order.begin(), order.end(), [&](u32 a, u32 b) {
        const f64 sa = sumOf(a);
        const f64 sb = sumOf(b);
        return sa != sb ? sa < sb : units[a].front() < units[b].front();
    });
    std::vector<u32> rank(units.size());
    for (u32 i = 0; i < order.size(); ++i) {
        rank[order[i]] = i;
    }
    std::vector<u32> targetOf(units.size(), kInvalidId);
    if (threshold > 0.0f) {
        struct Key {
            i64 x, y, z;
            bool operator==(const Key& o) const {
                return x == o.x && y == o.y && z == o.z;
            }
        };
        struct KeyHash {
            std::size_t operator()(const Key& k) const {
                u64 h = 1469598103934665603ull;
                for (const i64 c : {k.x, k.y, k.z}) {
                    h ^= static_cast<u64>(c);
                    h *= 1099511628211ull;
                }
                return static_cast<std::size_t>(h);
            }
        };
        // Clamped, so a tiny threshold far from the origin shares a cell
        // rather than overflowing (WLD-3); the distance test stays exact.
        const auto cell = [&](f32 c) {
            return static_cast<i64>(
                std::clamp(std::floor(static_cast<f64>(c) / threshold), -4e18, 4e18));
        };
        const auto cellOf = [&](const Vector3f& p) { return Key{cell(p.x), cell(p.y), cell(p.z)}; };
        std::unordered_map<Key, std::vector<u32>, KeyHash> grid; // looked up, never iterated
        for (u32 u = 0; u < units.size(); ++u) {
            grid[cellOf(placeOf(u))].push_back(u);
        }
        std::vector<u8> taken(units.size(), 0);
        for (const u32 u : order) {
            if (taken[u] != 0) {
                continue;
            }
            const Vector3f at = placeOf(u);
            const Key key = cellOf(at);
            for (i64 dx = -1; dx <= 1; ++dx) {
                for (i64 dy = -1; dy <= 1; ++dy) {
                    for (i64 dz = -1; dz <= 1; ++dz) {
                        const auto found = grid.find(Key{key.x + dx, key.y + dy, key.z + dz});
                        if (found == grid.end()) {
                            continue;
                        }
                        for (const u32 w : found->second) {
                            if (rank[w] > rank[u] && taken[w] == 0 &&
                                lengthOf(at - placeOf(w)) <= threshold) {
                                taken[w] = 1;
                                targetOf[w] = u;
                            }
                        }
                    }
                }
            }
        }
    }
    std::vector<std::vector<u32>> merged(units.size());
    for (u32 u = 0; u < units.size(); ++u) {
        std::vector<u32>& into = merged[targetOf[u] == kInvalidId ? u : targetOf[u]];
        into.insert(into.end(), units[u].begin(), units[u].end());
    }
    std::vector<std::vector<u32>> out;
    for (std::vector<u32>& cluster : merged) {
        if (cluster.size() > 1) {
            out.push_back(sortedUnique(std::move(cluster)));
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

/// Kuhn's augmenting path from source @p s: it takes the first of its
/// @p choices that is free, or whose holder can move on to another.
bool augment(std::size_t s, const std::vector<std::vector<u32>>& choices,
             std::unordered_map<u32, u32>& holder, std::vector<u32>& matched,
             std::unordered_map<u32, u8>& seen) {
    for (const u32 t : choices[s]) {
        if (seen[t] != 0) {
            continue;
        }
        seen[t] = 1;
        const auto at = holder.find(t);
        if (at == holder.end() || augment(at->second, choices, holder, matched, seen)) {
            holder[t] = static_cast<u32>(s);
            matched[s] = t;
            return true;
        }
    }
    return false;
}

/// One target per source, for as many sources as a matching can take (WLD-4),
/// from each source's targets best first: per source its target, or
/// kInvalidId.
std::vector<u32> matchOneToOne(const std::vector<std::vector<u32>>& choices) {
    std::unordered_map<u32, u32> holder; // target -> source
    std::vector<u32> matched(choices.size(), kInvalidId);
    for (std::size_t i = 0; i < choices.size(); ++i) {
        std::unordered_map<u32, u8> seen;
        augment(i, choices, holder, matched, seen);
    }
    return matched;
}

} // namespace

namespace modellingdetail {

std::vector<u32> pointClosed(const Mesh& mesh, const PointTable& points,
                             const std::vector<u32>& vertices) {
    std::vector<u32> out;
    for (const u32 v : vertices) {
        if (v >= mesh.topology().vertexCount() || mesh.topology().isDeleted(VertexId(v))) {
            continue;
        }
        for (const u32 m : membersOfPoint(mesh, points, v)) {
            out.push_back(m);
        }
    }
    return sortedUnique(std::move(out));
}

} // namespace modellingdetail

ModelPlan PlanWeld(Mesh& handed, const PointTable& points, const ElementSet& selection,
                   f32 threshold) {
    ToolScope tool(handed);
    if (selection.vertices.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    const std::vector<u32> chosen = pointClosed(tool.mesh(), points, selection.vertices);
    return weldNamed(tool, clustersOf(tool.mesh(), points, chosen, threshold));
}

ModelPlan PlanWeld(Mesh& handed, const ElementSet& sources, const ElementSet& targets,
                   f32 threshold) {
    ToolScope tool(handed);
    if (sources.vertices.empty() || targets.vertices.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    const Mesh& mesh = tool.mesh();
    const std::span<const Vector3f> positions = positionsOf(mesh);
    // The caller names whole points on both sides: after a Snap the sources
    // sit on the target, and the point table would make them one point.
    const auto liveOf = [&](const std::vector<u32>& list) {
        std::vector<u32> out;
        for (const u32 v : list) {
            if (v < mesh.topology().vertexCount() && !mesh.topology().isDeleted(VertexId(v))) {
                out.push_back(v);
            }
        }
        return sortedUnique(std::move(out));
    };
    const std::vector<u32> onto = liveOf(targets.vertices);
    std::vector<u32> from;
    for (const u32 v : liveOf(sources.vertices)) {
        if (!std::binary_search(onto.begin(), onto.end(), v)) {
            from.push_back(v);
        }
    }
    // One to one, never two sources together, so the twins of a crease moved
    // as one point stay apart. Each source lists the targets within the
    // threshold, the one bound alike first, then the nearest; the matching
    // takes as many sources as it can (WLD-4), each its best target that an
    // augmenting path leaves free.
    const std::span<const u16> pins =
        mesh.attributes.get<const u16>(names::kClassicBones, Domain::Vertex);
    std::vector<std::vector<u32>> choices(from.size());
    for (std::size_t i = 0; i < from.size(); ++i) {
        std::vector<std::tuple<bool, f64, u32>> ranked;
        for (const u32 t : onto) {
            const f64 d = lengthOf(positions[from[i]] - positions[t]);
            if (d <= threshold) {
                ranked.emplace_back(!sameBinding(mesh, {}, pins, from[i], t), d, t);
            }
        }
        std::sort(ranked.begin(), ranked.end());
        for (const auto& entry : ranked) {
            choices[i].push_back(std::get<2>(entry));
        }
    }
    const std::vector<u32> matched = matchOneToOne(choices);
    std::vector<std::vector<u32>> clusters;
    for (std::size_t i = 0; i < from.size(); ++i) {
        if (matched[i] != kInvalidId) {
            clusters.push_back(sortedUnique({from[i], matched[i]}));
        }
    }
    return weldNamed(tool, clusters);
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
