// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/selection.h>

#include <algorithm>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../disjoint_set.h"
#include "../modelling_common.h"
#include "../weld.h"
#include "kit.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using namespace welddetail;
using modellingdetail::liveEdges;
using modellingdetail::liveFaces;
using modellingdetail::liveVertices;
using modellingdetail::membersOfPoint;
using modellingdetail::pointClosed;
using modellingdetail::sortedUnique;
using modellingdetail::verticesOf;

} // namespace

namespace modellingdetail {

/// @p faces that exist in @p topology, ascending, each once.
std::vector<u32> liveFaces(const Topology& topology, std::vector<u32> faces) {
    faces = sortedUnique(std::move(faces));
    std::erase_if(
        faces, [&](u32 f) { return f >= topology.faceCount() || topology.isDeleted(FaceId(f)); });
    return faces;
}

/// @p edges that exist in @p topology, ascending, each once.
std::vector<u32> liveEdges(const Topology& topology, std::vector<u32> edges) {
    edges = sortedUnique(std::move(edges));
    std::erase_if(
        edges, [&](u32 e) { return e >= topology.edgeCount() || topology.isDeleted(EdgeId(e)); });
    return edges;
}

/// @p vertices that exist in @p topology, ascending, each once.
std::vector<u32> liveVertices(const Topology& topology, std::vector<u32> vertices) {
    vertices = sortedUnique(std::move(vertices));
    std::erase_if(vertices, [&](u32 v) {
        return v >= topology.vertexCount() || topology.isDeleted(VertexId(v));
    });
    return vertices;
}

/// Whether @p chosen, live faces each once, is every live face there is.
bool everyFace(const Topology& topology, const std::vector<u32>& chosen) {
    u32 live = 0;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        live += topology.isDeleted(FaceId(f)) ? 0u : 1u;
    }
    return !chosen.empty() && chosen.size() == live;
}

/// A mask over @p count slots, set at each of @p ids (all under @p count).
std::vector<u8> maskOf(const std::vector<u32>& ids, std::size_t count) {
    std::vector<u8> mask(count, 0);
    for (const u32 id : ids) {
        mask[id] = 1;
    }
    return mask;
}

/// @p points when it is the table of a mesh of @p vertexCount vertices, else
/// one naming no point: a table made for another mesh names the wrong ones.
const PointTable& tableFor(const PointTable& points, u32 vertexCount) {
    static const PointTable none{};
    return points.pointOf.size() == vertexCount ? points : none;
}

/// Every vertex @p selection names -- an edge's ends, a face's corners -- whole
/// points, live and ascending.
std::vector<u32> verticesOf(const Mesh& mesh, const PointTable& points,
                            const ElementSet& selection) {
    const Topology& topology = mesh.topology();
    std::vector<u32> out = selection.vertices;
    for (const u32 e : liveEdges(topology, selection.edges)) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        out.push_back(topology.from(h).value());
        out.push_back(topology.to(h).value());
    }
    for (const u32 f : liveFaces(topology, selection.faces)) {
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            out.push_back(topology.from(h).value());
        }
    }
    return pointClosed(mesh, points, liveVertices(topology, std::move(out)));
}

} // namespace modellingdetail

ElementSet PointClosed(const Mesh& mesh, const PointTable& points, const ElementSet& selection) {
    ElementSet out = selection;
    if (!mesh.hasConnectivity()) {
        return out;
    }
    const Topology& topology = mesh.topology();
    for (const u32 v : liveVertices(topology, selection.vertices)) {
        const std::vector<u32> members = membersOfPoint(mesh, points, v);
        out.vertices.insert(out.vertices.end(), members.begin(), members.end());
    }
    for (const u32 e : liveEdges(topology, selection.edges)) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        const std::vector<u32> from = membersOfPoint(mesh, points, topology.from(h).value());
        const std::vector<u32> to = membersOfPoint(mesh, points, topology.to(h).value());
        for (const u32 a : from) {
            for (const u32 b : to) {
                const HalfedgeId twin = topology.findHalfedge(VertexId(a), VertexId(b));
                if (twin.valid()) {
                    out.edges.push_back(Topology::edge(twin).value());
                }
            }
        }
    }
    out.normalise();
    return out;
}

std::vector<std::vector<u32>> SelectionParts(const Mesh& mesh, const PointTable& points,
                                             const ElementSet& selection) {
    if (!mesh.hasConnectivity()) {
        return {};
    }
    // Joined across what was selected, not across any edge between two of its
    // points: two groups of polygons with an unselected one between them are
    // two parts, though that polygon's edges run from one to the other.
    const Topology& topology = mesh.topology();
    const std::vector<u32> chosen = verticesOf(mesh, points, selection);
    DisjointSet sets(topology.vertexCount());
    std::vector<u8> listed(topology.vertexCount(), 0);
    for (const u32 v : chosen) {
        listed[v] = 1;
    }
    const auto join = [&](u32 a, u32 b) {
        if (listed[a] != 0 && listed[b] != 0) {
            sets.attach(b, a);
        }
    };
    for (const u32 f : liveFaces(topology, selection.faces)) {
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            join(topology.from(h).value(), topology.to(h).value());
        }
    }
    for (const u32 e : liveEdges(topology, selection.edges)) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        join(topology.from(h).value(), topology.to(h).value());
    }
    // Vertices picked as vertices are joined by the mesh's own edges.
    const std::vector<u32> picked = liveVertices(topology, selection.vertices);
    for (const u32 v : picked) {
        for (const HalfedgeId h : topology.voh(VertexId(v))) {
            if (std::binary_search(picked.begin(), picked.end(), topology.to(h).value())) {
                join(v, topology.to(h).value());
            }
        }
    }
    for (const u32 v : chosen) {
        for (const u32 member : membersOfPoint(mesh, points, v)) {
            join(v, member);
        }
    }
    std::unordered_map<u32, std::vector<u32>> groups;
    for (const u32 v : chosen) {
        groups[sets.find(v)].push_back(v);
    }
    std::vector<std::vector<u32>> parts;
    for (auto& entry : groups) {
        parts.push_back(sortedUnique(std::move(entry.second)));
    }
    std::sort(parts.begin(), parts.end());
    return parts;
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
