// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/retriangulate.h>

#include <algorithm>
#include <array>
#include <numeric>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/ops.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../modelling_common.h"
#include "../rebuild.h"
#include "kit.h"
#include "regions.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using detail::RebuildMapping;
using modellingdetail::dotOf;
using modellingdetail::drawnOf;
using modellingdetail::joined;
using modellingdetail::loopOf;
using modellingdetail::positionsOf;
using modellingdetail::sortedUnique;
using modellingdetail::storeRows;
using modellingdetail::ToolScope;
using modellingdetail::triangleNormal;
using modellingdetail::turned;

/// @p loop split by non-crossing @p diagonals (ordinal pairs) into cells, each a
/// list of ordinals in loop order.
void splitCells(const std::vector<u32>& cell, std::vector<std::pair<u32, u32>> diagonals,
                std::vector<std::vector<u32>>& out) {
    for (std::size_t d = 0; d < diagonals.size(); ++d) {
        const auto [x, y] = diagonals[d];
        const auto ix = std::find(cell.begin(), cell.end(), x);
        const auto iy = std::find(cell.begin(), cell.end(), y);
        if (ix == cell.end() || iy == cell.end()) {
            continue;
        }
        std::size_t i = static_cast<std::size_t>(ix - cell.begin());
        std::size_t j = static_cast<std::size_t>(iy - cell.begin());
        if (i > j) {
            std::swap(i, j);
        }
        if (j - i < 2 || (i == 0 && j == cell.size() - 1)) {
            continue; // a side of this cell
        }
        std::vector<u32> left(cell.begin() + static_cast<std::ptrdiff_t>(i),
                              cell.begin() + static_cast<std::ptrdiff_t>(j) + 1);
        std::vector<u32> right(cell.begin() + static_cast<std::ptrdiff_t>(j), cell.end());
        right.insert(right.end(), cell.begin(), cell.begin() + static_cast<std::ptrdiff_t>(i) + 1);
        diagonals.erase(diagonals.begin() + static_cast<std::ptrdiff_t>(d));
        splitCells(left, diagonals, out);
        splitCells(right, diagonals, out);
        return;
    }
    out.push_back(cell);
}

/// Whether chords (a, b) and (c, d) of an n-gon cross, by ordinals.
bool chordsCross(u32 a, u32 b, u32 c, u32 d) {
    if (a > b) {
        std::swap(a, b);
    }
    if (a == c || a == d || b == c || b == d) {
        return false;
    }
    const bool cInside = c > a && c < b;
    const bool dInside = d > a && d < b;
    return cInside != dInside;
}

/// @p cut's diagonals, as ordinal pairs (low, high).
std::vector<std::pair<u32, u32>> diagonalsOf(std::span<const u32> cut, u32 n) {
    std::vector<std::pair<u32, u32>> out;
    for (std::size_t t = 0; t + 2 < cut.size(); t += 3) {
        for (u32 side = 0; side < 3; ++side) {
            const u32 a = cut[t + side];
            const u32 b = cut[t + (side + 1) % 3];
            if (a < b && b != a + 1 && !(a == 0 && b == n - 1)) {
                out.push_back({a, b});
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

bool liveFace(const Mesh& mesh, FaceId face) {
    return mesh.hasConnectivity() && face.valid() && face.index() < mesh.topology().faceCount() &&
           !mesh.topology().isDeleted(face);
}

} // namespace

ModelPlan PlanTurn(Mesh& handed, FaceId face, VertexId a, VertexId b) {
    ToolScope tool(handed);
    ModelPlan& plan = tool.plan();
    plan.renumbers = false;
    const Mesh& readable = tool.mesh();
    if (!liveFace(readable, face)) {
        return tool.refuse(ModelRefusal::NotOneFace);
    }
    const std::vector<u32> loop = loopOf(readable.topology(), face);
    if (std::find(loop.begin(), loop.end(), a.value()) == loop.end() ||
        std::find(loop.begin(), loop.end(), b.value()) == loop.end()) {
        return tool.refuse(ModelRefusal::NotOneFace);
    }
    std::vector<u32> row = drawnOf(readable, face);
    // The two triangles on the diagonal: (a, b, x) and (b, a, y).
    std::size_t first = row.size();
    std::size_t second = row.size();
    u32 x = kInvalidId;
    u32 y = kInvalidId;
    for (std::size_t t = 0; t + 2 < row.size(); t += 3) {
        for (u32 s = 0; s < 3; ++s) {
            const u32 p = row[t + s];
            const u32 q = row[t + (s + 1) % 3];
            const u32 r = row[t + (s + 2) % 3];
            if (p == a.value() && q == b.value()) {
                first = t;
                x = r;
            } else if (p == b.value() && q == a.value()) {
                second = t;
                y = r;
            }
        }
    }
    if (first == row.size() || second == row.size()) {
        return tool.refuse(ModelRefusal::DiagonalOutside);
    }
    row[first] = x;
    row[first + 1] = a.value();
    row[first + 2] = y;
    row[second] = y;
    row[second + 1] = b.value();
    row[second + 2] = x;
    if (!RowValid(loop, positionsOf(readable), row)) {
        return tool.refuse(ModelRefusal::ConcaveTurn);
    }
    tool.commit().triangulation.setRow(face.value(), row, readable.topology().faceCount());
    plan.changed = 1;
    plan.selection.faces = {face.value()};
    return tool.done();
}

ModelPlan PlanEditTriangulation(Mesh& handed, FaceId face, VertexId a, VertexId b) {
    ToolScope tool(handed);
    ModelPlan& plan = tool.plan();
    plan.renumbers = false;
    const Mesh& readable = tool.mesh();
    if (!liveFace(readable, face)) {
        return tool.refuse(ModelRefusal::NotOneFace);
    }
    const std::vector<u32> loop = loopOf(readable.topology(), face);
    const u32 n = static_cast<u32>(loop.size());
    const auto ia = std::find(loop.begin(), loop.end(), a.value());
    const auto ib = std::find(loop.begin(), loop.end(), b.value());
    if (ia == loop.end() || ib == loop.end()) {
        return tool.refuse(ModelRefusal::NotOneFace);
    }
    u32 i = static_cast<u32>(ia - loop.begin());
    u32 j = static_cast<u32>(ib - loop.begin());
    if (i > j) {
        std::swap(i, j);
    }
    if (i == j || j == i + 1 || (i == 0 && j == n - 1)) {
        return tool.refuse(ModelRefusal::AdjacentCorners);
    }
    const std::span<const Vector3f> positions = positionsOf(readable);
    std::vector<u32> cut;
    TriangulateFace(loop, positions, readable.triangulation.row(face.value()), cut);
    std::vector<std::pair<u32, u32>> kept{{i, j}};
    for (const auto& [c, d] : diagonalsOf(cut, n)) {
        if ((c != i || d != j) && !chordsCross(i, j, c, d)) {
            kept.push_back({c, d});
        }
    }
    std::vector<u32> whole(n);
    std::iota(whole.begin(), whole.end(), 0u);
    std::vector<std::vector<u32>> cells;
    splitCells(whole, kept, cells);
    std::vector<u32> row;
    for (const std::vector<u32>& cell : cells) {
        std::vector<u32> cellLoop;
        for (const u32 o : cell) {
            cellLoop.push_back(loop[o]);
        }
        std::vector<u32> cellCut;
        TriangulateFace(cellLoop, positions, {}, cellCut);
        for (const u32 o : cellCut) {
            row.push_back(cellLoop[o]);
        }
    }
    if (!RowValid(loop, positions, row)) {
        return tool.refuse(ModelRefusal::DiagonalOutside);
    }
    tool.commit().triangulation.setRow(face.value(), row, readable.topology().faceCount());
    plan.changed = 1;
    plan.selection.faces = {face.value()};
    return tool.done();
}

ModelPlan PlanRetriangulate(Mesh& handed, const ElementSet& faces) {
    ToolScope tool(handed);
    ModelPlan& plan = tool.plan();
    plan.renumbers = false;
    if (faces.faces.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    const Mesh& readable = tool.mesh();
    const std::span<const Vector3f> positions = positionsOf(readable);
    std::unordered_map<u32, std::vector<u32>> rows;
    for (const u32 f : faces.faces) {
        if (!liveFace(readable, FaceId(f)) || readable.topology().valence(FaceId(f)) < 4) {
            continue;
        }
        const std::vector<u32> loop = loopOf(readable.topology(), FaceId(f));
        std::vector<u32> cut;
        TriangulateFace(loop, positions, {}, cut);
        for (u32& corner : cut) {
            corner = loop[corner];
        }
        rows[f] = std::move(cut);
    }
    storeRows(tool.commit(), rows, {});
    plan.changed = static_cast<u32>(rows.size());
    plan.selection.faces = faces.faces;
    plan.selection.normalise();
    return tool.done();
}

ModelPlan PlanTriangulate(Mesh& handed, const ElementSet& faces) {
    ToolScope tool(handed);
    ModelPlan& plan = tool.plan();
    if (faces.faces.empty()) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    const Mesh& readable = tool.mesh();
    for (const u32 f : sortedUnique(faces.faces)) {
        if (!liveFace(readable, FaceId(f))) {
            continue;
        }
        plan.selection.faces.push_back(f);
        if (readable.topology().valence(FaceId(f)) < 4) {
            continue;
        }
        // A diagonal that already is an edge elsewhere cannot be cut (§2.7.8):
        // the face stays a polygon with its row.
        const std::vector<u32> loop = loopOf(readable.topology(), FaceId(f));
        std::vector<u32> cut;
        TriangulateFace(loop, positionsOf(readable), readable.triangulation.row(f), cut);
        bool blocked = false;
        for (const auto& [x, y] : diagonalsOf(cut, static_cast<u32>(loop.size()))) {
            blocked =
                blocked ||
                readable.topology().findHalfedge(VertexId(loop[x]), VertexId(loop[y])).valid();
        }
        if (blocked) {
            ++plan.kept;
            continue;
        }
        const u32 before = readable.topology().faceCount();
        plan.changed += Triangulate(tool.commit(), FaceId(f));
        for (u32 added = before; added < readable.topology().faceCount(); ++added) {
            plan.selection.faces.push_back(added);
        }
    }
    plan.selection.normalise();
    plan.renumbers = plan.changed != 0;
    return tool.done();
}

ModelPlan PlanTurnEdge(Mesh& handed, EdgeId edge) {
    ToolScope tool(handed);
    ModelPlan& plan = tool.plan();
    plan.renumbers = true;
    if (!tool.connect()) {
        return tool.done();
    }
    // On a copy, compacted first: it replaces the mesh only when the turn holds.
    Mesh work = tool.mesh();
    if (std::as_const(work).topology().hasDeleted()) {
        const Topology::Remap remap = GarbageCollect(work);
        edge = EdgeId(edge.value() < remap.edges.size() ? remap.edges[edge.value()] : edge.value());
    }
    const Topology& topology = std::as_const(work).topology();
    if (edge.value() >= topology.edgeCount() || topology.isDeleted(edge) ||
        topology.isBoundary(edge)) {
        return tool.refuse(ModelRefusal::EmptySelection);
    }
    // Two triangles (a, b, c) and (b, a, d) about the edge a-b become (a, d, c)
    // and (b, c, d); the general rotation over n-gons is `PlanEditTriangulation`'s
    // business (§3.4).
    const HalfedgeId left = Topology::halfedge(edge, 0);
    const HalfedgeId right = Topology::opposite(left);
    const FaceId leftFace = topology.face(left);
    const FaceId rightFace = topology.face(right);
    if (topology.valence(leftFace) != 3 || topology.valence(rightFace) != 3) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    const std::span<const u32> sections = work.faceSections();
    if (leftFace.value() < sections.size() && rightFace.value() < sections.size() &&
        sections[leftFace.value()] != sections[rightFace.value()]) {
        return tool.refuse(ModelRefusal::CrossesSection);
    }
    const u32 a = topology.from(left).value();
    const u32 b = topology.to(left).value();
    const u32 c = topology.to(topology.next(left)).value();
    const u32 d = topology.to(topology.next(right)).value();
    if (joined(topology, c, d)) {
        return tool.refuse(ModelRefusal::DiagonalExists);
    }
    {
        // Neither new triangle may face away from the pair it replaces.
        const std::span<const Vector3f> p = positionsOf(work);
        const Vector3d was = triangleNormal(p[a], p[b], p[c]) + triangleNormal(p[b], p[a], p[d]);
        for (const Vector3d& made :
             {triangleNormal(p[a], p[d], p[c]), triangleNormal(p[b], p[c], p[d])}) {
            if (!(dotOf(made, was) > 0.0)) {
                return tool.refuse(ModelRefusal::WouldFold);
            }
        }
    }
    // Rebuilt with each corner taking a corner of its own vertex, so every
    // value stays where it was (TRN-1); the new edge is a new edge, its flags
    // the crease rule's.
    const std::vector<u32> snapshot = detail::snapshotCornersBuilt(work);
    std::unordered_map<u32, u32> ordinalOf;
    for (u32 i = 0; i < snapshot.size(); ++i) {
        ordinalOf[snapshot[i]] = i;
    }
    const auto ordinal = [&](HalfedgeId h) {
        const auto at = ordinalOf.find(static_cast<u32>(h.index()));
        return at == ordinalOf.end() ? kInvalidId : at->second;
    };
    const u32 atA = ordinal(left);
    const u32 atB = ordinal(right);
    const u32 atC = ordinal(topology.prev(left));
    const u32 atD = ordinal(topology.prev(right));
    detail::RebuildMapping mapping = detail::identityMapping(work);
    std::vector<u32> base(mapping.faces.faceCount() + 1, 0);
    for (u32 f = 0; f < mapping.faces.faceCount(); ++f) {
        base[f + 1] = base[f] + mapping.faces.faceValence[f];
    }
    const auto put = [&](u32 f, std::array<u32, 3> corners, std::array<u32, 3> sources) {
        for (u32 k = 0; k < 3; ++k) {
            mapping.faces.cornerVertex[base[f] + k] = corners[k];
            mapping.cornerSource[base[f] + k] = sources[k];
        }
    };
    put(leftFace.value(), {a, d, c}, {atA, atD, atC});
    put(rightFace.value(), {b, c, d}, {atB, atC, atD});
    const detail::RebuildResult result = detail::rebuild(work, std::move(mapping), snapshot);
    if (!result.ok || result.repair.changed) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    plan.changed = 1;
    const Topology& built = std::as_const(work).topology();
    const HalfedgeId turned = built.findHalfedge(VertexId(c), VertexId(d));
    if (turned.valid()) {
        plan.touchedEdges.push_back(Topology::edge(turned).value());
        plan.selection.edges.push_back(Topology::edge(turned).value());
    }
    plan.changedFaces = {leftFace.value(), rightFace.value()};
    tool.commit() = std::move(work);
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
