// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// Vertex elements by `eFormat` (the game's DXGI table), and the SpeedTree
// packing of formats 29 and 30 (`speed_tree_8/9_opaque_pbr` vertex shaders).

#include "view_util.h"

#include <whiteout/sno/d4/appearance.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace whiteout::sno::d4 {

namespace {

template <typename T>
T load(const u8* p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}

f32 snorm(i32 v, f32 max) {
    return std::max(static_cast<f32>(v) / max, -1.f);
}

/// Bytes per element of a format, 0 when unknown.
u32 formatSize(u32 format) {
    switch (static_cast<VertexFormat>(format)) {
    case VertexFormat::Rgba32F:
        return 16;
    case VertexFormat::Rgb32F:
        return 12;
    case VertexFormat::Rg32F:
    case VertexFormat::Rgba16Snorm:
    case VertexFormat::Rgba16F:
        return 8;
    case VertexFormat::Rgba8Uint:
    case VertexFormat::Rgba8Unorm:
    case VertexFormat::R32F:
    case VertexFormat::Rg16F:
    case VertexFormat::Rgba8Snorm:
    case VertexFormat::R32Uint:
        return 4;
    default:
        return 0;
    }
}

Vector4f decodeElement(const u8* p, u32 format) {
    Vector4f v{0.f, 0.f, 0.f, 1.f};
    auto half = [](const u8* h) { return f16::from_raw(load<u16>(h)).to_float(); };
    switch (static_cast<VertexFormat>(format)) {
    case VertexFormat::Rgba32F:
        v = {load<f32>(p), load<f32>(p + 4), load<f32>(p + 8), load<f32>(p + 12)};
        break;
    case VertexFormat::Rgb32F:
        v = {load<f32>(p), load<f32>(p + 4), load<f32>(p + 8), 1.f};
        break;
    case VertexFormat::Rg32F:
        v = {load<f32>(p), load<f32>(p + 4), 0.f, 1.f};
        break;
    case VertexFormat::Rgba16Snorm:
        v = {snorm(load<i16>(p), 32767.f), snorm(load<i16>(p + 2), 32767.f), snorm(load<i16>(p + 4), 32767.f),
             snorm(load<i16>(p + 6), 32767.f)};
        break;
    case VertexFormat::Rgba8Uint:
        v = {static_cast<f32>(p[0]), static_cast<f32>(p[1]), static_cast<f32>(p[2]), static_cast<f32>(p[3])};
        break;
    case VertexFormat::Rgba8Unorm:
        v = {p[0] / 255.f, p[1] / 255.f, p[2] / 255.f, p[3] / 255.f};
        break;
    case VertexFormat::R32F:
        v = {load<f32>(p), 0.f, 0.f, 1.f};
        break;
    case VertexFormat::Rg16F:
        v = {half(p), half(p + 2), 0.f, 1.f};
        break;
    case VertexFormat::Rgba8Snorm:
        v = {snorm(static_cast<i8>(p[0]), 127.f), snorm(static_cast<i8>(p[1]), 127.f),
             snorm(static_cast<i8>(p[2]), 127.f), snorm(static_cast<i8>(p[3]), 127.f)};
        break;
    case VertexFormat::R32Uint:
        v = {static_cast<f32>(load<u32>(p)), 0.f, 0.f, 1.f};
        break;
    case VertexFormat::Rgba16F:
        v = {half(p), half(p + 2), half(p + 4), half(p + 6)};
        break;
    }
    return v;
}

bool inRange(const VertexBuffer& vb, const VertexElement* e, u32 first, u32 count) {
    if (!e || !vb.stride || e->offset + formatSize(e->format) > vb.stride || !formatSize(e->format))
        return false;
    return static_cast<u64>(first) + count <= vb.vertexCount();
}

/// Four bytes as stored for 8-bit formats; other formats converted.
std::vector<std::array<u8, 4>> bytes4(const VertexBuffer& vb, VertexSemantic s, u32 first, u32 count) {
    std::vector<std::array<u8, 4>> out;
    const VertexElement* e = vb.element(s);
    if (!inRange(vb, e, first, count))
        return out;
    out.resize(count);
    bool const raw = formatSize(e->format) == 4 && e->format != static_cast<u32>(VertexFormat::R32F) &&
                     e->format != static_cast<u32>(VertexFormat::Rg16F) &&
                     e->format != static_cast<u32>(VertexFormat::R32Uint);
    for (u32 i = 0; i < count; ++i) {
        const u8* p = vb.bytes.data() + static_cast<size_t>(first + i) * vb.stride + e->offset;
        if (raw) {
            std::memcpy(out[i].data(), p, 4);
            continue;
        }
        Vector4f const v = decodeElement(p, e->format);
        bool const unit = e->format != static_cast<u32>(VertexFormat::Rgba8Uint) &&
                          e->format != static_cast<u32>(VertexFormat::R32Uint);
        for (int k = 0; k < 4; ++k) {
            long const n = unit ? std::lround(v.data[k] * 255.f) : std::lround(v.data[k]);
            out[i][k] = static_cast<u8>(std::clamp(n, 0L, 255L));
        }
    }
    return out;
}

} // namespace

std::vector<Vector4f> decodeSemantic(const VertexBuffer& vb, VertexSemantic semantic, u32 first, u32 count) {
    std::vector<Vector4f> out;
    const VertexElement* e = vb.element(semantic);
    if (!inRange(vb, e, first, count))
        return out;
    out.reserve(count);
    for (u32 i = 0; i < count; ++i)
        out.push_back(decodeElement(vb.bytes.data() + static_cast<size_t>(first + i) * vb.stride + e->offset,
                                    e->format));
    return out;
}

Vector3f speedTreeDirection(u8 i) {
    f32 const z = 0.996094f - static_cast<f32>(i) * 0.0078125f;
    f32 const r = std::sqrt(std::max(1.f - z * z, 0.f));
    f32 const phi = static_cast<f32>(i) * 2.39996f;
    return {r * std::cos(phi), r * std::sin(phi), z};
}

std::optional<Vertices> decodeVertices(const VertexBuffer& vb, u32 first, u32 count,
                                       std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    std::vector<Vector4f> const pos = decodeSemantic(vb, VertexSemantic::Position, first, count);
    if (pos.size() != count) {
        issues.add("vertex format " + std::to_string(vb.format) + ": no readable POSITION for vertices " +
                   std::to_string(first) + "+" + std::to_string(count));
        return std::nullopt;
    }
    Vertices out;
    out.positions.reserve(count);
    for (const Vector4f& p : pos)
        out.positions.push_back({p.x, p.y, p.z});

    if (vb.format == 29 || vb.format == 30) {
        // SpeedTree: UV = (POSITION.w, UV0.w); UV1 bytes x and z name the
        // normal and tangent; UV0.xyz is the LOD-collapse target, not drawn.
        std::vector<Vector4f> const uv0 = decodeSemantic(vb, VertexSemantic::Uv0, first, count);
        std::vector<std::array<u8, 4>> const dirs = bytes4(vb, VertexSemantic::Uv1, first, count);
        if (uv0.size() != count || dirs.size() != count) {
            issues.add("SpeedTree vertex format " + std::to_string(vb.format) + " lacks UV0 or UV1");
            return std::nullopt;
        }
        for (u32 i = 0; i < count; ++i) {
            out.uv0.push_back({pos[i].w, uv0[i].w});
            out.normals.push_back(speedTreeDirection(dirs[i][0]));
            Vector3f const t = speedTreeDirection(dirs[i][2]);
            out.tangents.push_back({t.x, t.y, t.z, 1.f});
        }
        out.uv1 = out.uv0;
        return out;
    }

    for (const Vector4f& n : decodeSemantic(vb, VertexSemantic::Normal, first, count))
        out.normals.push_back({n.x, n.y, n.z});
    for (const Vector4f& t : decodeSemantic(vb, VertexSemantic::Tangent, first, count))
        out.tangents.push_back({t.x, t.y, t.z, t.w < 0.f ? -1.f : 1.f});
    for (const Vector4f& t : decodeSemantic(vb, VertexSemantic::Uv0, first, count))
        out.uv0.push_back({t.x, t.y});
    for (const Vector4f& t : decodeSemantic(vb, VertexSemantic::Uv1, first, count))
        out.uv1.push_back({t.x, t.y});
    out.colors = bytes4(vb, VertexSemantic::Color0, first, count);
    out.blendIndices = bytes4(vb, VertexSemantic::BlendIndices, first, count);
    out.blendWeights = bytes4(vb, VertexSemantic::BlendWeight, first, count);
    return out;
}

} // namespace whiteout::sno::d4
