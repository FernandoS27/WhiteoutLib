// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/geometry/print/surface.h"

#include <algorithm>
#include <cmath>

#include "whiteout/models/wem/geometry/builder.h"
#include "whiteout/models/wem/geometry/triangulation.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {
namespace print {

namespace {

constexpr const char* kPartLayer = "print.part";
constexpr const char* kMadeLayer = "print.made";

template <class T>
void CopyCorners(std::vector<T>& to, const std::vector<T>& from, u32 fromTriangle,
                 const std::array<u32, 3>& corners, bool sourceHas) {
    if (to.empty() && !sourceHas) {
        return;
    }
    for (u32 k = 0; k < 3; ++k) {
        to.push_back(sourceHas ? from[fromTriangle * 3 + corners[k]] : T{});
    }
}

Vector3f Cross(const Vector3f& a, const Vector3f& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

template <class T>
void Compact(std::vector<T>& values, std::span<const u8> keep, u32 per) {
    if (values.empty()) {
        return;
    }
    std::size_t out = 0;
    for (std::size_t t = 0; t < keep.size(); ++t) {
        if (keep[t] == 0) {
            continue;
        }
        for (u32 k = 0; k < per; ++k) {
            values[out * per + k] = values[t * per + k];
        }
        ++out;
    }
    values.resize(out * per);
}

} // namespace

u32 Surface::add(const std::array<u32, 3>& v, u32 partIndex, Made how, const Surface* source,
                 u32 from, std::array<u32, 3> corners) {
    // Copy from the source before growing: it may be this surface.
    std::array<Vector2f, 3> uvCopy[kUvSets];
    std::array<std::array<u8, 4>, 3> colourCopy{};
    std::array<Vector3f, 3> normalCopy{};
    for (u32 k = 0; k < 3; ++k) {
        for (u32 s = 0; s < kUvSets; ++s) {
            uvCopy[s][k] = source != nullptr && source->hasUv(s) ? source->uv[s][from * 3 + corners[k]]
                                                                 : Vector2f{0.0f, 0.0f};
        }
        colourCopy[k] = source != nullptr && !source->colour.empty()
                            ? source->colour[from * 3 + corners[k]]
                            : std::array<u8, 4>{255, 255, 255, 255};
        normalCopy[k] = source != nullptr && !source->normal.empty() ? source->normal[from * 3 + corners[k]]
                                                                     : Vector3f{0.0f, 0.0f, 0.0f};
    }
    triangles.push_back(v);
    part.push_back(partIndex);
    made.push_back(how);
    for (u32 s = 0; s < kUvSets; ++s) {
        if (!uv[s].empty()) {
            uv[s].insert(uv[s].end(), uvCopy[s].begin(), uvCopy[s].end());
        }
    }
    if (!colour.empty()) {
        colour.insert(colour.end(), colourCopy.begin(), colourCopy.end());
    }
    if (!normal.empty()) {
        normal.insert(normal.end(), normalCopy.begin(), normalCopy.end());
    }
    return static_cast<u32>(triangles.size() - 1);
}

void Surface::blendCorner(u32 t, u32 k, u32 ta, u32 ka, u32 tb, u32 kb, f32 w) {
    const auto lerp2 = [w](const Vector2f& a, const Vector2f& b) {
        return Vector2f{a.x + (b.x - a.x) * w, a.y + (b.y - a.y) * w};
    };
    for (u32 s = 0; s < kUvSets; ++s) {
        if (!uv[s].empty()) {
            uv[s][t * 3 + k] = lerp2(uv[s][ta * 3 + ka], uv[s][tb * 3 + kb]);
        }
    }
    if (!colour.empty()) {
        const std::array<u8, 4> a = colour[ta * 3 + ka];
        const std::array<u8, 4> b = colour[tb * 3 + kb];
        std::array<u8, 4> c{};
        for (u32 i = 0; i < 4; ++i) {
            c[i] = static_cast<u8>(std::lround(a[i] + (static_cast<f32>(b[i]) - a[i]) * w));
        }
        colour[t * 3 + k] = c;
    }
    if (!normal.empty()) {
        const Vector3f a = normal[ta * 3 + ka];
        const Vector3f b = normal[tb * 3 + kb];
        normal[t * 3 + k] = a + (b - a) * w;
    }
}

void Surface::meanCorners(u32 t, std::span<const std::pair<u32, u32>> corners) {
    if (corners.empty()) {
        return;
    }
    const f32 n = 1.0f / static_cast<f32>(corners.size());
    for (u32 s = 0; s < kUvSets; ++s) {
        if (uv[s].empty()) {
            continue;
        }
        Vector2f sum{0.0f, 0.0f};
        for (const auto& [tri, k] : corners) {
            sum = sum + uv[s][tri * 3 + k];
        }
        for (u32 k = 0; k < 3; ++k) {
            uv[s][t * 3 + k] = sum * n;
        }
    }
    if (!colour.empty()) {
        f32 sum[4] = {0, 0, 0, 0};
        for (const auto& [tri, k] : corners) {
            for (u32 i = 0; i < 4; ++i) {
                sum[i] += colour[tri * 3 + k][i];
            }
        }
        std::array<u8, 4> mean{};
        for (u32 i = 0; i < 4; ++i) {
            mean[i] = static_cast<u8>(std::lround(sum[i] * n));
        }
        for (u32 k = 0; k < 3; ++k) {
            colour[t * 3 + k] = mean;
        }
    }
}

void Surface::keepTriangles(std::span<const u8> keep) {
    Compact(triangles, keep, 1);
    Compact(part, keep, 1);
    Compact(made, keep, 1);
    for (u32 s = 0; s < kUvSets; ++s) {
        Compact(uv[s], keep, 3);
    }
    Compact(colour, keep, 3);
    Compact(normal, keep, 3);
}

void Surface::dropUnusedPoints() {
    std::vector<u32> remap(points.size(), kNoPart);
    std::vector<Vector3f> kept;
    kept.reserve(points.size());
    for (std::array<u32, 3>& t : triangles) {
        for (u32& v : t) {
            if (remap[v] == kNoPart) {
                remap[v] = static_cast<u32>(kept.size());
                kept.push_back(points[v]);
            }
            v = remap[v];
        }
    }
    points = std::move(kept);
}

void Surface::append(const Surface& other) {
    const u32 base = static_cast<u32>(points.size());
    const u32 before = triangleCount();
    points.insert(points.end(), other.points.begin(), other.points.end());
    // A layer one side has and the other lacks is filled with defaults.
    const auto grow = [&](auto& mine, const auto& theirs, auto fill) {
        if (mine.empty() && theirs.empty()) {
            return;
        }
        if (mine.empty()) {
            mine.assign(static_cast<std::size_t>(before) * 3, fill);
        }
        if (theirs.empty()) {
            mine.insert(mine.end(), static_cast<std::size_t>(other.triangleCount()) * 3, fill);
        } else {
            mine.insert(mine.end(), theirs.begin(), theirs.end());
        }
    };
    for (u32 s = 0; s < kUvSets; ++s) {
        grow(uv[s], other.uv[s], Vector2f{0.0f, 0.0f});
    }
    grow(colour, other.colour, std::array<u8, 4>{255, 255, 255, 255});
    grow(normal, other.normal, Vector3f{0.0f, 0.0f, 0.0f});
    for (const std::array<u32, 3>& t : other.triangles) {
        triangles.push_back({t[0] + base, t[1] + base, t[2] + base});
    }
    part.insert(part.end(), other.part.begin(), other.part.end());
    made.insert(made.end(), other.made.begin(), other.made.end());
}

Vector3f Surface::areaNormal(u32 t) const {
    const Vector3f& a = points[triangles[t][0]];
    const Vector3f& b = points[triangles[t][1]];
    const Vector3f& c = points[triangles[t][2]];
    return Cross(b - a, c - a);
}

f32 WeldTolerance(const Surface& surface) {
    if (surface.points.empty()) {
        return 1e-6f;
    }
    Vector3f low = surface.points.front();
    Vector3f high = low;
    for (const Vector3f& p : surface.points) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
    }
    const f32 extent = std::max({high.x - low.x, high.y - low.y, high.z - low.z});
    return std::max(extent * 1e-6f, 1e-6f);
}

Mesh ToMesh(const Surface& surface) {
    MeshBuilder builder;
    MeshSection section;
    section.name = "print";
    section.materialSlot = 0;
    builder.addSection(std::move(section));
    std::vector<VertexId> vertices;
    vertices.reserve(surface.points.size());
    for (const Vector3f& p : surface.points) {
        vertices.push_back(builder.addVertex(p));
    }
    for (u32 t = 0; t < surface.triangleCount(); ++t) {
        const VertexId corners[3] = {vertices[surface.triangles[t][0]], vertices[surface.triangles[t][1]],
                                     vertices[surface.triangles[t][2]]};
        const FaceId face = builder.addFace(corners, 0);
        for (u32 k = 0; k < 3; ++k) {
            for (u32 s = 0; s < kUvSets; ++s) {
                if (surface.hasUv(s)) {
                    builder.setCornerAttr(face, k, names::uv(s), surface.uv[s][t * 3 + k]);
                }
            }
            if (!surface.colour.empty()) {
                builder.setCornerAttr(face, k, names::color(0), surface.colour[t * 3 + k]);
            }
            if (!surface.normal.empty()) {
                builder.setCornerAttr(face, k, names::kNormal, surface.normal[t * 3 + k]);
            }
        }
    }
    MeshBuilder::BuildOutcome built = builder.build();
    Mesh& mesh = built.mesh;
    // The repair drops faces with no area; the survivors keep their order.
    std::vector<u8> dropped(surface.triangleCount(), 0);
    for (const FaceRecord& record : mesh.repairLog.droppedFaces) {
        if (record.index < dropped.size()) {
            dropped[record.index] = 1;
        }
    }
    std::vector<u32> survivors;
    for (u32 t = 0; t < surface.triangleCount(); ++t) {
        if (dropped[t] == 0) {
            survivors.push_back(t);
        }
    }
    std::span<u32> part = mesh.attributes.getOrCreate<u32>(kPartLayer, Domain::Face, AttrType::U32);
    std::span<u32> made = mesh.attributes.getOrCreate<u32>(kMadeLayer, Domain::Face, AttrType::U32);
    for (std::size_t f = 0; f < survivors.size() && f < part.size(); ++f) {
        part[f] = surface.part[survivors[f]];
        made[f] = static_cast<u32>(surface.made[survivors[f]]);
    }
    return std::move(mesh);
}

Surface FromMesh(const Mesh& mesh, bool withNormals) {
    Surface surface;
    const std::span<const Vector3f> positions =
        mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
    surface.points.assign(positions.begin(), positions.end());
    std::span<const Vector2f> uvs[kUvSets];
    for (u32 s = 0; s < kUvSets; ++s) {
        uvs[s] = mesh.attributes.get<Vector2f>(names::uv(s), Domain::Halfedge);
    }
    const std::span<const std::array<u8, 4>> colours =
        mesh.attributes.get<std::array<u8, 4>>(names::color(0), Domain::Halfedge);
    const std::span<const Vector3f> normals =
        withNormals ? mesh.attributes.get<Vector3f>(names::kNormal, Domain::Halfedge)
                    : std::span<const Vector3f>();
    const std::span<const u32> parts = mesh.attributes.get<u32>(kPartLayer, Domain::Face);
    const std::span<const u32> mades = mesh.attributes.get<u32>(kMadeLayer, Domain::Face);

    if (!mesh.hasConnectivity()) {
        // Corner values live on halfedges, which only the connectivity numbers.
        Mesh copy = mesh;
        if (!copy.ensureConnectivity().ok()) {
            return surface;
        }
        return FromMesh(copy, withNormals);
    }
    const Topology* topology = &mesh.topology();
    std::vector<u32> triangles;
    std::vector<u32> triangleFace;
    TriangulateMesh(mesh, triangles, &triangleFace);
    for (std::size_t t = 0; t < triangleFace.size(); ++t) {
        const FaceId face(triangleFace[t]);
        if (face.value() >= topology->faceCount() || topology->isDeleted(face)) {
            continue;
        }
        std::array<u32, 3> v{};
        std::array<u32, 3> h{};
        bool whole = true;
        for (u32 k = 0; k < 3; ++k) {
            v[k] = triangles[t * 3 + k];
            h[k] = kNoPart;
            for (HalfedgeId he : topology->fh(face)) {
                if (topology->from(he).value() == v[k]) {
                    h[k] = he.value();
                    break;
                }
            }
            whole = whole && h[k] != kNoPart;
        }
        if (!whole) {
            continue;
        }
        const u32 slot = face.value();
        surface.triangles.push_back(v);
        surface.part.push_back(slot < parts.size() ? parts[slot] : kNoPart);
        surface.made.push_back(slot < mades.size() ? static_cast<Made>(mades[slot]) : Made::Source);
        for (u32 k = 0; k < 3; ++k) {
            for (u32 s = 0; s < kUvSets; ++s) {
                if (!uvs[s].empty()) {
                    surface.uv[s].push_back(h[k] < uvs[s].size() ? uvs[s][h[k]] : Vector2f{0.0f, 0.0f});
                }
            }
            if (!colours.empty()) {
                surface.colour.push_back(h[k] < colours.size() ? colours[h[k]]
                                                               : std::array<u8, 4>{255, 255, 255, 255});
            }
            if (!normals.empty()) {
                surface.normal.push_back(h[k] < normals.size() ? normals[h[k]] : Vector3f{0.0f, 0.0f, 0.0f});
            }
        }
    }
    surface.dropUnusedPoints();
    return surface;
}

} // namespace print
} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
