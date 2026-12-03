// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/**
 * @file stl_converter.cpp
 * @brief `Document` ⇄ STL (PRINT_EXPORT_DESIGN §13).
 */

#include "whiteout/models/wem/stl_converter.h"

#include <cmath>
#include <cstring>
#include <unordered_map>

#include "whiteout/models/stl/parser.h"
#include "whiteout/models/stl/writer.h"
#include "whiteout/models/wem/geometry/builder.h"
#include "whiteout/models/wem/geometry/kernel.h"

#include "interchange_mesh.h"

namespace whiteout {
namespace models {
namespace wem {

namespace {

constexpr ProfileId kStlProfiles[] = {ProfileId::Generic};

Vector3f Cross(const Vector3f& a, const Vector3f& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

Vector3f FacetNormal(const Vector3f& a, const Vector3f& b, const Vector3f& c) {
    const Vector3f n = Cross(b - a, c - a);
    const f32 length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    return length > 0.0f ? n * (1.0f / length) : Vector3f{0.0f, 0.0f, 0.0f};
}

struct PointKey {
    u32 x, y, z;
    bool operator==(const PointKey&) const = default;
};

struct PointHash {
    std::size_t operator()(const PointKey& k) const {
        return (static_cast<std::size_t>(k.x) * 0x9E3779B1u) ^
               (static_cast<std::size_t>(k.y) * 0x85EBCA77u) ^ (static_cast<std::size_t>(k.z) * 0xC2B2AE3Du);
    }
};

PointKey KeyOf(Vector3f p) {
    // -0 and +0 are one point.
    p.x = p.x == 0.0f ? 0.0f : p.x;
    p.y = p.y == 0.0f ? 0.0f : p.y;
    p.z = p.z == 0.0f ? 0.0f : p.z;
    PointKey key;
    std::memcpy(&key.x, &p.x, 4);
    std::memcpy(&key.y, &p.y, 4);
    std::memcpy(&key.z, &p.z, 4);
    return key;
}

} // namespace

std::string StlConverter::formatId() const {
    return "stl";
}

std::string StlConverter::formatName() const {
    return "STL";
}

std::span<const ProfileId> StlConverter::profiles() const {
    return kStlProfiles;
}

bool StlConverter::supportsImport() const {
    return true;
}

bool StlConverter::supportsExport() const {
    return true;
}

u32 StlConverter::defaultExportVersion() const {
    return 0;
}

Result<Document> StlConverter::importFromBytes(std::span<const u8> data) const {
    const stl::ParseOutcome parsed = stl::Parser::FromBytes(data);
    if (!parsed.ok()) {
        Result<Document> result;
        result.diagnostics.error(DiagCode::UnsupportedVersion, parsed.error);
        return result;
    }
    Result<Document> result = fromStl(*parsed.asset);
    for (const std::string& warning : parsed.warnings) {
        result.diagnostics.warn(DiagCode::Unspecified, warning);
    }
    return result;
}

Result<std::vector<u8>> StlConverter::exportToBytes(const Document& document, ProfileId profile,
                                                    u32 /*version*/) const {
    Result<stl::Asset> converted = toStl(document, profile);
    Result<std::vector<u8>> result;
    result.diagnostics = std::move(converted.diagnostics);
    if (!converted.ok()) {
        return result;
    }
    result.value = stl::Writer::ToBinary(*converted.value);
    return result;
}

Result<Document> StlConverter::fromStl(const stl::Asset& asset, const StlReadOptions& options) const {
    Result<Document> result;
    const AxisBasis axes = AxisBasis::FromPreset(options.axes);
    const f32 scale = static_cast<f32>(CentimetresPer(options.fileUnit));

    Document document;
    document.declare(ProfileId::Generic);
    document.defaultProfile = ProfileId::Generic;
    document.name = asset.name;

    Model model;
    model.name = asset.name.empty() ? "stl" : asset.name;
    model.nodes.rig = RigConvention::ExplicitBind;
    ProfileMaterialSet set;
    set.profile = ProfileId::Generic;
    set.looks = LookTable::Single();
    Material material;
    material.name = "default";
    material.InitCommon().setKind(MaterialKind::LegacyDeferred);
    set.materials.push_back(std::move(material));
    const u32 slot = model.addSlot("default");

    geom::MeshBuilder builder;
    MeshSection section;
    section.name = "default";
    section.materialSlot = slot;
    const u32 sectionIndex = builder.addSection(std::move(section));
    std::unordered_map<PointKey, u32, PointHash> vertexOf;
    vertexOf.reserve(asset.triangles.size());
    u32 nonFinite = 0;
    u32 collapsed = 0;
    const bool mirrored = axes.determinant() < 0.0f;
    for (const stl::Triangle& triangle : asset.triangles) {
        geom::VertexId ids[3];
        bool finite = true;
        for (u32 k = 0; k < 3; ++k) {
            const Vector3f& p = triangle.corners[k];
            finite = finite && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        }
        if (!finite) {
            ++nonFinite;
            continue;
        }
        for (u32 k = 0; k < 3; ++k) {
            const PointKey key = KeyOf(triangle.corners[k]);
            auto found = vertexOf.find(key);
            if (found == vertexOf.end()) {
                const Vector3f p = axes.fromFile(triangle.corners[k]) * scale;
                found = vertexOf.emplace(key, builder.addVertex(p).value()).first;
            }
            ids[k] = geom::VertexId(found->second);
        }
        if (ids[0] == ids[1] || ids[1] == ids[2] || ids[0] == ids[2]) {
            ++collapsed;
            continue;
        }
        const geom::VertexId corners[3] = {ids[0], mirrored ? ids[2] : ids[1],
                                           mirrored ? ids[1] : ids[2]};
        builder.addFace(corners, sectionIndex);
    }
    geom::MeshBuilder::BuildOutcome outcome = builder.build();
    if (nonFinite != 0) {
        result.diagnostics.warn(DiagCode::Unspecified,
                                std::to_string(nonFinite) +
                                    " triangle(s) with a coordinate that is not a finite number "
                                    "were skipped");
    }
    if (collapsed != 0) {
        result.diagnostics.info(DiagCode::Unspecified,
                                std::to_string(collapsed) +
                                    " triangle(s) with two corners on one point were skipped");
    }
    if (outcome.mesh.faceCount() != 0) {
        Mesh& mesh = outcome.mesh;
        geom::RecomputeNormals(mesh);
        mesh.name = model.name;
        mesh.recomputeBounds();
        model.meshes.push_back(std::move(mesh));
    }

    set.resizeBindings(model.materialSlots.size());
    set.slotBindings[slot].byLook[0] = 0;
    model.profileSets.push_back(std::move(set));
    if (model.meshes.empty()) {
        model.bounds = Extent{};
    } else {
        model.bounds = model.meshes.front().bounds;
    }
    document.bounds = model.bounds;
    document.models.push_back(std::move(model));
    result.value = std::move(document);
    return result;
}

Result<stl::Asset> StlConverter::toStl(const Document& document, ProfileId profile,
                                       const StlWriteOptions& options) const {
    Result<stl::Asset> result;
    if (!document.carries(profile)) {
        result.diagnostics.error(DiagCode::ProfileNotCarried,
                                 "the document does not carry profile " +
                                     std::string(ToString(profile)),
                                 {}, profile);
        return result;
    }
    const AxisBasis axes = AxisBasis::FromPreset(options.axes);
    const bool mirrored = axes.determinant() < 0.0f;
    const f32 scale = static_cast<f32>(CentimetresPer(options.documentUnit) * 10.0);
    stl::Asset asset;
    asset.name = options.header;
    ForEachPosedMesh(document, profile, options.pose, options.bakeChildModels, result.diagnostics,
                     [&](const PosedMesh& posed) {
                         const std::size_t count = posed.triangles.size() / 3;
                         for (std::size_t t = 0; t < count; ++t) {
                             stl::Triangle triangle;
                             for (u32 k = 0; k < 3; ++k) {
                                 const u32 corner = mirrored && k != 0 ? 3 - k : k;
                                 triangle.corners[k] =
                                     axes.toFile(posed.positions[posed.triangles[t * 3 + corner]]) *
                                     scale;
                             }
                             triangle.normal = FacetNormal(triangle.corners[0], triangle.corners[1],
                                                           triangle.corners[2]);
                             asset.triangles.push_back(triangle);
                         }
                     });
    result.value = std::move(asset);
    return result;
}

} // namespace wem
} // namespace models
} // namespace whiteout
