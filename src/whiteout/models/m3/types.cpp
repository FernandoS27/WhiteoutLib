// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <cstring>
#include <stdexcept>
#include <whiteout/models/m3/types.h>
#include <whiteout/models/m3/vertex_layout.h>

namespace whiteout {
namespace m3 {

// ============================================================================
// VertexBuffer Implementation
// ============================================================================

struct VertexBuffer::Impl {
    VertexLayout layout;
    size_t count = 0;
};

VertexBuffer::VertexBuffer() = default;

VertexBuffer::~VertexBuffer() = default;

VertexBuffer::VertexBuffer(const VertexBuffer& other) : flags(other.flags), data(other.data) {
    if (other.impl) {
        impl = std::make_unique<Impl>(*other.impl);
    }
}

VertexBuffer& VertexBuffer::operator=(const VertexBuffer& other) {
    if (this != &other) {
        flags = other.flags;
        data = other.data;
        if (other.impl) {
            impl = std::make_unique<Impl>(*other.impl);
        } else {
            impl.reset();
        }
    }
    return *this;
}

VertexBuffer::VertexBuffer(VertexBuffer&& other) noexcept
    : flags(std::move(other.flags)), data(std::move(other.data)), impl(std::move(other.impl)) {}

VertexBuffer& VertexBuffer::operator=(VertexBuffer&& other) noexcept {
    if (this != &other) {
        flags = std::move(other.flags);
        data = std::move(other.data);
        impl = std::move(other.impl);
    }
    return *this;
}

void VertexBuffer::initialize() {
    impl = std::make_unique<Impl>();
    impl->layout = VertexLayoutOf(flags);
    impl->count = data.size() / impl->layout.stride;
}

size_t VertexBuffer::vertexCount() const {
    if (!impl) {
        return 0;
    }
    return impl->count;
}

size_t VertexBuffer::vertexSize() const {
    if (!impl) {
        return 0;
    }
    return impl->layout.stride;
}

size_t VertexBuffer::UVsNum() const {
    if (!impl) {
        return 0;
    }
    return impl->layout.uvCount;
}

bool VertexBuffer::hasVertexColors() const {
    if (!impl) {
        return false;
    }
    return impl->layout.hasColor;
}

std::vector<Vector3f> VertexBuffer::getPositions() const {
    std::vector<Vector3f> positions;
    if (!impl || impl->count == 0) {
        return positions;
    }

    positions.reserve(impl->count);

    for (size_t i = 0; i < impl->count; ++i) {
        size_t const offset = i * impl->layout.stride;
        Vector3f pos;
        std::memcpy(&pos, &data[offset], sizeof(Vector3f));
        positions.push_back(pos);
    }

    return positions;
}

// The normal and tangent bytes are UNORM — `ubyte4n` in the game's vertex
// declaration, decoded as `2 * v - 1` (vsmodelvertexformat.fx TranslateVert).
// Not SNORM: an i8/127 read of the same bytes gives vectors of length
// 0.73..1.41 pointing the wrong way (measured over the SC2 and HotS corpora:
// 20% of vertices unit-length that way, 100% this way).
static f32 DecodeUnorm8(u8 v) {
    return static_cast<f32>(v) * (2.0f / 255.0f) - 1.0f;
}

std::vector<Vector3f> VertexBuffer::getNormals() const {
    std::vector<Vector3f> normals;
    if (!impl || impl->count == 0) {
        return normals;
    }

    normals.reserve(impl->count);

    for (size_t i = 0; i < impl->count; ++i) {
        size_t const offset = i * impl->layout.stride + impl->layout.normal;

        Vector3f normal;
        normal.x = DecodeUnorm8(data[offset + 0]);
        normal.y = DecodeUnorm8(data[offset + 1]);
        normal.z = DecodeUnorm8(data[offset + 2]);

        normals.push_back(normal);
    }

    return normals;
}

std::vector<Vector4f> VertexBuffer::getTangents() const {
    std::vector<Vector4f> tangents;
    if (!impl || impl->count == 0) {
        return tangents;
    }

    tangents.reserve(impl->count);

    for (size_t i = 0; i < impl->count; ++i) {
        // Tangent xyz, UNORM like the normal.
        size_t const offset = i * impl->layout.stride + impl->layout.tangent;

        Vector4f tangent;
        tangent.x = DecodeUnorm8(data[offset + 0]);
        tangent.y = DecodeUnorm8(data[offset + 1]);
        tangent.z = DecodeUnorm8(data[offset + 2]);
        // The bitangent handedness lives in the NORMAL's fourth byte (0 -> -1,
        // 255 -> +1): binormal = cross(normal, tangent) * sign(normal.w) in
        // model.fx EmitModelBinormal. The tangent's own fourth byte is 255 on
        // every shipped vertex and carries nothing.
        tangent.w = (data[i * impl->layout.stride + impl->layout.normal + 3] >= 128) ? 1.0f : -1.0f;

        tangents.push_back(tangent);
    }

    return tangents;
}

std::vector<Vector2f> VertexBuffer::getUVs(size_t which) const {
    std::vector<Vector2f> uvs;
    if (!impl || impl->count == 0 || which >= impl->layout.uvCount) {
        return uvs;
    }

    uvs.reserve(impl->count);

    size_t const uvLayerOffset = impl->layout.uvs[which]; // 2 x i16

    for (size_t i = 0; i < impl->count; ++i) {
        size_t const offset = i * impl->layout.stride + uvLayerOffset;

        // Read as signed 16-bit integers
        i16 u, v;
        std::memcpy(&u, &data[offset + 0], sizeof(i16));
        std::memcpy(&v, &data[offset + 2], sizeof(i16));

        // Normalize by dividing by 2048.0 (as per spec)
        Vector2f uv;
        uv.x = static_cast<f32>(u) / 2048.0f;
        uv.y = static_cast<f32>(v) / 2048.0f;

        uvs.push_back(uv);
    }

    return uvs;
}

std::vector<Vector2f> VertexBuffer::getUVs(size_t which, f32 uvMultiply, f32 uvOffset) const {
    std::vector<Vector2f> uvs;
    if (!impl || impl->count == 0 || which >= impl->layout.uvCount) {
        return uvs;
    }

    uvs.reserve(impl->count);

    size_t const uvLayerOffset = impl->layout.uvs[which]; // 2 x i16

    for (size_t i = 0; i < impl->count; ++i) {
        size_t const offset = i * impl->layout.stride + uvLayerOffset;

        // Read as signed 16-bit integers
        i16 u, v;
        std::memcpy(&u, &data[offset + 0], sizeof(i16));
        std::memcpy(&v, &data[offset + 2], sizeof(i16));

        // REGN v5+: float_uv = i16_uv * uvMultiply + uvOffset
        Vector2f uv;
        uv.x = static_cast<f32>(u) * uvMultiply + uvOffset;
        uv.y = static_cast<f32>(v) * uvMultiply + uvOffset;

        uvs.push_back(uv);
    }

    return uvs;
}

std::vector<ColorBGRA> VertexBuffer::getColors() const {
    std::vector<ColorBGRA> colors;
    if (!impl || impl->count == 0 || !impl->layout.hasColor) {
        return colors;
    }

    colors.reserve(impl->count);

    for (size_t i = 0; i < impl->count; ++i) {
        size_t const offset = i * impl->layout.stride + impl->layout.color;
        ColorBGRA color;
        std::memcpy(&color, &data[offset], sizeof(ColorBGRA));
        colors.push_back(color);
    }

    return colors;
}

std::vector<std::array<u8, 4>> VertexBuffer::getBoneIndices() const {
    std::vector<std::array<u8, 4>> indices;
    if (!impl || impl->count == 0) {
        return indices;
    }

    indices.reserve(impl->count);

    for (size_t i = 0; i < impl->count; ++i) {
        size_t const offset = i * impl->layout.stride + impl->layout.boneIndices;
        std::array<u8, 4> boneIdx;
        std::memcpy(boneIdx.data(), &data[offset], 4);
        indices.push_back(boneIdx);
    }

    return indices;
}

std::vector<std::array<u8, 4>> VertexBuffer::getBoneWeights() const {
    std::vector<std::array<u8, 4>> weights;
    if (!impl || impl->count == 0) {
        return weights;
    }

    weights.reserve(impl->count);

    for (size_t i = 0; i < impl->count; ++i) {
        size_t const offset = i * impl->layout.stride + impl->layout.boneWeights;
        std::array<u8, 4> boneWeight;
        std::memcpy(boneWeight.data(), &data[offset], 4);
        weights.push_back(boneWeight);
    }

    return weights;
}

} // namespace m3
} // namespace whiteout
