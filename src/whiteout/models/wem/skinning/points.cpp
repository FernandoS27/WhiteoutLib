// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/skinning/points.h>

#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace whiteout {
namespace models {
namespace wem {
namespace skinning {

namespace {

/// Union-find over vertices, path-halving.
struct Unions {
    std::vector<u32> parent;

    explicit Unions(u32 count) : parent(count) {
        for (u32 i = 0; i < count; ++i) {
            parent[i] = i;
        }
    }
    u32 find(u32 a) {
        while (parent[a] != a) {
            parent[a] = parent[parent[a]];
            a = parent[a];
        }
        return a;
    }
    void join(u32 a, u32 b) {
        a = find(a);
        b = find(b);
        if (a != b) {
            // The lower index wins, so a point's id is its lowest vertex and the
            // table is the same whatever order the joins came in.
            (a < b ? parent[b] : parent[a]) = a < b ? a : b;
        }
    }
};

/// The CSR of a set of (key, value) pairs, sorted and de-duplicated per key.
void BuildCsr(u32 keys, std::vector<std::pair<u32, u32>>& pairs, std::vector<u32>& offsets,
              std::vector<u32>& values) {
    std::sort(pairs.begin(), pairs.end());
    pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
    offsets.assign(static_cast<std::size_t>(keys) + 1, 0);
    for (const auto& [key, value] : pairs) {
        ++offsets[key + 1];
    }
    for (u32 k = 0; k < keys; ++k) {
        offsets[k + 1] += offsets[k];
    }
    values.resize(pairs.size());
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        values[i] = pairs[i].second;
    }
}

} // namespace

std::span<const u32> PointTable::membersOf(u32 point) const {
    if (point + 1 >= memberOffsets.size()) {
        return {};
    }
    return std::span<const u32>(members.data() + memberOffsets[point],
                                memberOffsets[point + 1] - memberOffsets[point]);
}

std::span<const u32> PointTable::ringOf(u32 point) const {
    if (point + 1 >= ringOffsets.size()) {
        return {};
    }
    return std::span<const u32>(ring.data() + ringOffsets[point],
                                ringOffsets[point + 1] - ringOffsets[point]);
}

u32 PointTable::pointOfVertex(u32 vertex) const {
    return vertex < pointOf.size() ? pointOf[vertex] : kInvalidIndex;
}

// --- the grid ----------------------------------------------------------------
//
// Cells four tolerances wide, chained through two flat arrays. A vertex within
// two tolerances of another is then in its cell or in the neighbour on the side
// it lies nearer to: eight cells instead of twenty-seven.

void PointJoins::lay(std::span<const Vector3f> positions, f32 tolerance) {
    cell_ = static_cast<f64>(tolerance) * 4.0;
    first_.assign(std::bit_ceil(positions.size()), kInvalidIndex);
    next_.assign(positions.size(), kInvalidIndex);
    farthestJoined_ = 0.0f;
    // Pairs past twice the tolerance are not looked at, so nothing is known of them.
    nearestApart_ = tolerance * tolerance * 3.9f;
}

u32 PointJoins::bucketOf(i64 x, i64 y, i64 z) const {
    u64 h = 1469598103934665603ull;
    for (const i64 word : {x, y, z}) {
        h = (h ^ static_cast<u64>(word)) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    }
    return static_cast<u32>(h & (first_.size() - 1));
}

u32 PointJoins::bucketAt(const Vector3f& p) const {
    const auto cell = [&](f32 value) { return static_cast<i64>(std::floor(value / cell_)); };
    return bucketOf(cell(p.x), cell(p.y), cell(p.z));
}

void PointJoins::put(u32 vertex, const Vector3f& p) {
    u32& first = first_[bucketAt(p)];
    next_[vertex] = first;
    first = vertex;
}

void PointJoins::take(u32 vertex, const Vector3f& p) {
    u32* at = &first_[bucketAt(p)];
    while (*at != vertex) {
        at = &next_[*at];
    }
    *at = next_[vertex];
}

template <class Visit>
void PointJoins::visitNear(std::span<const Vector3f> positions, const Vector3f& p, Visit&& visit) const {
    i64 base[3];
    i64 side[3];
    const f32 at[3] = {p.x, p.y, p.z};
    for (int axis = 0; axis < 3; ++axis) {
        const f64 scaled = at[axis] / cell_;
        const f64 floor = std::floor(scaled);
        base[axis] = static_cast<i64>(floor);
        side[axis] = scaled - floor < 0.5 ? -1 : 1;
    }
    for (u32 corner = 0; corner < 8; ++corner) {
        const u32 bucket = bucketOf(base[0] + ((corner & 1) != 0 ? side[0] : 0), base[1] + ((corner & 2) != 0 ? side[1] : 0),
                                    base[2] + ((corner & 4) != 0 ? side[2] : 0));
        for (u32 other = first_[bucket]; other != kInvalidIndex; other = next_[other]) {
            const f32 dx = p.x - positions[other].x;
            const f32 dy = p.y - positions[other].y;
            const f32 dz = p.z - positions[other].z;
            visit(other, dx * dx + dy * dy + dz * dz);
        }
    }
}

void PointJoins::note(f32 apart2, bool joined) {
    if (joined) {
        farthestJoined_ = std::max(farthestJoined_, apart2);
    } else {
        nearestApart_ = std::min(nearestApart_, apart2);
    }
}

bool PointJoins::follow(PointTable& table, const Mesh& mesh) {
    const auto positionsOf = [](const Mesh& of) {
        return of.attributes.get<const Vector3f>(geom::names::kPosition, geom::Domain::Vertex);
    };
    const std::span<const Vector3f> was = positionsOf(of_);
    const std::span<const Vector3f> now = positionsOf(mesh);
    if (now.empty() || now.size() != was.size() || next_.size() != now.size()) {
        return false;
    }
    // --- the joins at another tolerance ---
    const f32 tolerance = geom::CoincidenceTolerance(now);
    const f32 reach = tolerance * tolerance;
    if (!(tolerance > 0.0f) || !(farthestJoined_ <= reach && reach < nearestApart_)) {
        return false;
    }
    // --- everything else a table is made of ---
    const auto sameLayer = [&](const char* name) {
        const geom::AttrLayer* a = of_.attributes.layer(name, geom::Domain::Vertex);
        const geom::AttrLayer* b = mesh.attributes.layer(name, geom::Domain::Vertex);
        return (a == nullptr) == (b == nullptr) && (a == nullptr || (a->type == b->type && a->data == b->data));
    };
    const geom::FaceSet& faces = mesh.faceSet();
    if (!sameLayer(geom::names::kApart) || !sameLayer(geom::names::kMergeGroup) ||
        !(faces.faceValence == of_.faceSet().faceValence) || !(faces.cornerVertex == of_.faceSet().cornerVertex) ||
        !(mesh.triangulation.offsets == of_.triangulation.offsets) ||
        !(mesh.triangulation.vertices == of_.triangulation.vertices)) {
        return false;
    }
    std::vector<u32> moved;
    std::vector<u8> isMoved(now.size(), 0);
    for (u32 v = 0; v < now.size(); ++v) {
        if (std::memcmp(&was[v], &now[v], sizeof(Vector3f)) != 0) {
            moved.push_back(v);
            isMoved[v] = 1;
        }
    }
    // Asking of every vertex costs what building does.
    if (moved.size() > now.size() / 2) {
        return false;
    }
    // --- the cuts of the polygons that moved: their diagonals are ring edges ---
    const std::vector<u32> slots = geom::FaceSetSlots(mesh);
    if (!mesh.triangulation.empty() && slots != geom::FaceSetSlots(of_)) {
        return false;
    }
    std::vector<u32> cutWas;
    std::vector<u32> cutNow;
    u32 corner = 0;
    for (u32 f = 0; f < faces.faceCount() && !moved.empty(); ++f) {
        const u32 valence = faces.faceValence[f];
        const std::span<const u32> loop(faces.cornerVertex.data() + corner, valence);
        corner += valence;
        if (valence <= 3 || std::none_of(loop.begin(), loop.end(),
                                         [&](u32 v) { return v < isMoved.size() && isMoved[v] != 0; })) {
            continue;
        }
        const std::span<const u32> row = mesh.triangulation.row(f < slots.size() ? slots[f] : f);
        cutWas.clear();
        cutNow.clear();
        geom::TriangulateFace(loop, was, row, cutWas);
        geom::TriangulateFace(loop, now, row, cutNow);
        if (cutWas != cutNow) {
            return false;
        }
    }
    // --- do the moved vertices still join the same ones? ---
    const std::span<const u32> apart = mesh.attributes.get<const u32>(geom::names::kApart, geom::Domain::Vertex);
    const auto together = [&](u32 a, u32 b) { return apart.size() != now.size() || apart[a] == apart[b]; };
    std::vector<u32> joined;
    std::vector<u32> firstJoined{0};
    const auto gather = [&](std::span<const Vector3f> positions, u32 v, std::vector<u32>& into, bool noted) {
        const std::size_t from = into.size();
        visitNear(positions, positions[v], [&](u32 other, f32 apart2) {
            if (other == v || !together(v, other)) {
                return;
            }
            if (noted) {
                note(apart2, apart2 <= reach);
            }
            if (apart2 <= reach) {
                into.push_back(other);
            }
        });
        std::sort(into.begin() + static_cast<std::ptrdiff_t>(from), into.end());
        into.erase(std::unique(into.begin() + static_cast<std::ptrdiff_t>(from), into.end()), into.end());
    };
    for (const u32 v : moved) {
        gather(was, v, joined, false);
        firstJoined.push_back(static_cast<u32>(joined.size()));
    }
    for (const u32 v : moved) {
        take(v, was[v]);
        put(v, now[v]);
    }
    std::vector<u32> joins;
    for (std::size_t i = 0; i < moved.size(); ++i) {
        joins.clear();
        gather(now, moved[i], joins, true);
        if (!std::equal(joins.begin(), joins.end(), joined.begin() + firstJoined[i], joined.begin() + firstJoined[i + 1])) {
            next_.clear(); // what is laid is neither mesh's: only a build uses this again
            return false;
        }
    }
    table.weldTolerance = tolerance;
    of_ = mesh;
    return true;
}

PointTable BuildPointTable(const Mesh& mesh, PointJoins* joins) {
    PointJoins own;
    PointJoins& grid = joins != nullptr ? *joins : own;
    grid = PointJoins{};
    PointTable table;
    const std::span<const Vector3f> positions =
        mesh.attributes.get<Vector3f>(geom::names::kPosition, geom::Domain::Vertex);
    table.vertexCount = static_cast<u32>(positions.size());
    if (table.vertexCount == 0) {
        return table;
    }

    // --- the joins: seam twins, then repair twins ----------------------------
    //
    // Never across two `apart` stamps: a copy a tool made apart from its source
    // is its own point however close it lies (Q8).
    table.weldTolerance = geom::CoincidenceTolerance(positions);
    Unions unions(table.vertexCount);
    const std::span<const u32> apart = mesh.attributes.get<const u32>(geom::names::kApart, geom::Domain::Vertex);
    const auto together = [&](u32 a, u32 b) {
        return apart.size() != table.vertexCount || apart[a] == apart[b];
    };
    if (table.weldTolerance > 0.0f) {
        const f32 reach = table.weldTolerance * table.weldTolerance;
        grid.lay(positions, table.weldTolerance);
        for (u32 v = 0; v < table.vertexCount; ++v) {
            grid.visitNear(positions, positions[v], [&](u32 other, f32 apart2) {
                if (!together(v, other)) {
                    return;
                }
                grid.note(apart2, apart2 <= reach);
                if (apart2 <= reach) {
                    unions.join(v, other);
                }
            });
            grid.put(v, positions[v]);
        }
        if (joins != nullptr) {
            joins->of_ = mesh;
        }
    }
    const std::span<const u32> mergeGroups =
        mesh.attributes.get<u32>(geom::names::kMergeGroup, geom::Domain::Vertex);
    if (mergeGroups.size() == table.vertexCount) {
        std::unordered_map<u32, u32> firstOfGroup;
        firstOfGroup.reserve(table.vertexCount);
        for (u32 v = 0; v < table.vertexCount; ++v) {
            const auto [entry, added] = firstOfGroup.try_emplace(mergeGroups[v], v);
            if (!added && together(v, entry->second)) {
                unions.join(v, entry->second);
            }
        }
    }

    // --- number the points ---------------------------------------------------
    table.pointOf.assign(table.vertexCount, kInvalidIndex);
    std::vector<std::pair<u32, u32>> memberPairs;
    memberPairs.reserve(table.vertexCount);
    for (u32 v = 0; v < table.vertexCount; ++v) {
        const u32 root = unions.find(v);
        if (table.pointOf[root] == kInvalidIndex) {
            table.pointOf[root] = table.pointCount++;
        }
        table.pointOf[v] = table.pointOf[root];
        memberPairs.emplace_back(table.pointOf[v], v);
    }
    BuildCsr(table.pointCount, memberPairs, table.memberOffsets, table.members);

    // --- the welded ring, and the islands ------------------------------------
    //
    // Both come off the face set: a face's corners are ring neighbours of each
    // other, and the faces that share a point are one island. Neither needs the
    // half-edge arrays, which is why a table can be built for a mesh nobody has
    // asked for connectivity on. A polygon's drawn diagonals are ring edges too,
    // so joining triangles into quads changes no neighbourhood Grow and Smooth
    // see (EDIT_MODE_MODELLING_DESIGN.md §2.3).
    const geom::FaceSet& faces = mesh.faceSet();
    const std::vector<u32> slots = geom::FaceSetSlots(mesh);
    std::vector<std::pair<u32, u32>> ringPairs;
    Unions faceUnions(static_cast<u32>(faces.faceCount()));
    std::vector<u32> firstFaceOfPoint(table.pointCount, kInvalidIndex);
    std::vector<u32> cut;
    u32 corner = 0;
    for (u32 f = 0; f < faces.faceCount(); ++f) {
        const u32 valence = faces.faceValence[f];
        if (valence > 3) {
            const std::span<const u32> loop(faces.cornerVertex.data() + corner, valence);
            cut.clear();
            geom::TriangulateFace(loop, positions,
                                  mesh.triangulation.row(f < slots.size() ? slots[f] : f), cut);
            for (std::size_t t = 0; t + 2 < cut.size(); t += 3) {
                for (u32 side = 0; side < 3; ++side) {
                    const u32 a = loop[cut[t + side]];
                    const u32 b = loop[cut[t + (side + 1) % 3]];
                    if (a < table.vertexCount && b < table.vertexCount &&
                        table.pointOf[a] != table.pointOf[b]) {
                        ringPairs.emplace_back(table.pointOf[a], table.pointOf[b]);
                    }
                }
            }
        }
        for (u32 k = 0; k < valence; ++k) {
            const u32 vertex = faces.cornerVertex[corner + k];
            const u32 next = faces.cornerVertex[corner + (k + 1) % valence];
            if (vertex >= table.vertexCount || next >= table.vertexCount) {
                continue;
            }
            const u32 point = table.pointOf[vertex];
            const u32 other = table.pointOf[next];
            if (point != other) {
                ringPairs.emplace_back(point, other);
                ringPairs.emplace_back(other, point);
            }
            if (firstFaceOfPoint[point] == kInvalidIndex) {
                firstFaceOfPoint[point] = f;
            } else {
                faceUnions.join(f, firstFaceOfPoint[point]);
            }
        }
        corner += valence;
    }
    BuildCsr(table.pointCount, ringPairs, table.ringOffsets, table.ring);

    table.faceIsland.assign(faces.faceCount(), kInvalidIndex);
    std::vector<u32> islandOfRoot(faces.faceCount(), kInvalidIndex);
    for (u32 f = 0; f < faces.faceCount(); ++f) {
        const u32 root = faceUnions.find(f);
        if (islandOfRoot[root] == kInvalidIndex) {
            islandOfRoot[root] = table.islandCount++;
        }
        table.faceIsland[f] = islandOfRoot[root];
    }
    // A point takes the island of the first face that holds it; a point no face
    // holds has none.
    table.islandOf.assign(table.pointCount, kInvalidIndex);
    for (u32 p = 0; p < table.pointCount; ++p) {
        if (firstFaceOfPoint[p] != kInvalidIndex) {
            table.islandOf[p] = table.faceIsland[firstFaceOfPoint[p]];
        }
    }
    return table;
}

std::vector<u32> DisagreeingPoints(const Mesh& mesh, const PointTable& points) {
    std::vector<u32> out;
    if (mesh.skin.empty()) {
        return out;
    }
    const auto same = [&](u32 a, u32 b) {
        const std::span<const geom::Influence> left = mesh.skin.forVertex(a);
        const std::span<const geom::Influence> right = mesh.skin.forVertex(b);
        if (left.size() != right.size()) {
            return false;
        }
        for (std::size_t i = 0; i < left.size(); ++i) {
            if (left[i].bone != right[i].bone ||
                std::abs(left[i].weight - right[i].weight) > geom::kSkinWeightTolerance) {
                return false;
            }
        }
        return true;
    };
    for (u32 p = 0; p < points.pointCount; ++p) {
        const std::span<const u32> members = points.membersOf(p);
        for (std::size_t i = 1; i < members.size(); ++i) {
            if (!same(members[0], members[i])) {
                out.push_back(p);
                break;
            }
        }
    }
    return out;
}

std::vector<u32> GrowPoints(const PointTable& points, std::span<const u32> seed, u32 rings) {
    std::vector<u8> inside(points.pointCount, 0);
    std::vector<u32> front;
    for (const u32 point : seed) {
        if (point < points.pointCount && inside[point] == 0) {
            inside[point] = 1;
            front.push_back(point);
        }
    }
    for (u32 ring = 0; ring < rings && !front.empty(); ++ring) {
        std::vector<u32> next;
        for (const u32 point : front) {
            for (const u32 neighbour : points.ringOf(point)) {
                if (inside[neighbour] == 0) {
                    inside[neighbour] = 1;
                    next.push_back(neighbour);
                }
            }
        }
        front = std::move(next);
    }
    std::vector<u32> out;
    for (u32 p = 0; p < points.pointCount; ++p) {
        if (inside[p] != 0) {
            out.push_back(p);
        }
    }
    return out;
}

} // namespace skinning
} // namespace wem
} // namespace models
} // namespace whiteout
