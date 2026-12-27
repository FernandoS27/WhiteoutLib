// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// Where an `.m3` vertex record keeps each element (`vertex_layout.h`), and that
/// `VertexBuffer` reads it from there. The strides are the ones shipped models
/// have: their blob is exactly that many bytes for every vertex their regions
/// name.

#include <array>
#include <cstring>
#include <utility>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/m3/types.h>
#include <whiteout/models/m3/vertex_encoding.h>
#include <whiteout/models/m3/vertex_layout.h>

using namespace whiteout;
using namespace whiteout::m3;

namespace {

constexpr VertexLayout layoutOf(u32 flags) {
    return VertexLayoutOf(static_cast<VertexFormatFlag>(flags));
}

/// slayn_elementalex3.m3: two UV sets and the custom element.
constexpr u32 kCustomFlags = 0x41860061u;

} // namespace

TEST_CASE("m3 vertex strides are the shipped ones", "[m3][vertex]") {
    const std::pair<u32, std::size_t> shipped[] = {
        {0x01800061u, 28}, {0x01820061u, 32}, {0x0182007Du, 32}, {0x01820261u, 36},
        {0x01860061u, 36}, {0x01860261u, 40}, {0x019E027Du, 48}, {kCustomFlags, 40},
    };
    for (const auto& [flags, stride] : shipped) {
        INFO("flags " << std::hex << flags);
        CHECK(layoutOf(flags).stride == stride);
    }
    // Files this library once wrote name their UV bits alone; the record is whole.
    CHECK(layoutOf(0x00020000u).stride == 32);
}

TEST_CASE("m3 custom data follows the tangent", "[m3][vertex]") {
    constexpr VertexLayout layout = layoutOf(kCustomFlags);
    CHECK(layout.boneWeights == 12);
    CHECK(layout.boneIndices == 16);
    CHECK(layout.normal == 20);
    CHECK_FALSE(layout.hasColor);
    REQUIRE(layout.uvCount == 2);
    CHECK(layout.uvs[0] == 24);
    CHECK(layout.uvs[1] == 28);
    CHECK(layout.tangent == 32);
    REQUIRE(layout.hasCustomData);
    CHECK(layout.customData == 36);

    constexpr VertexLayout colored = layoutOf(kCustomFlags | 0x200u);
    CHECK(colored.color == 24);
    CHECK(colored.uvs[0] == 28);
    CHECK(colored.tangent == 36);
    CHECK(colored.customData == 40);
}

TEST_CASE("m3 vertex bits no shipped model sets keep the game's place", "[m3][vertex]") {
    // Bytes a bit adds, and whether they come before the tangent.
    struct Extra {
        u32 bit;
        std::size_t size;
        bool beforeTangent;
    };
    const Extra extras[] = {
        {0x4u, 0, true},          {0x8u, 0, true},         {0x10u, 0, true},
        {0x2u, 16, true},         {0x80000000u, 16, true}, {0x100u, 4, true},
        {0x400u, 4, true},        {0x800u, 4, true},       {0x1000u, 4, true},
        {0x2000000u, 4, false},   {0x400000u, 12, false},  {0x4000000u, 12, false},
        {0x8000000u, 12, false},  {0x10000000u, 4, false}, {0x20000000u, 4, false},
    };
    constexpr u32 kPlain = 0x01820061u | 0x40000000u;
    constexpr VertexLayout plain = layoutOf(kPlain);
    for (const Extra& extra : extras) {
        INFO("bit " << std::hex << extra.bit);
        const VertexLayout layout = layoutOf(kPlain | extra.bit);
        CHECK(layout.stride == plain.stride + extra.size);
        CHECK(layout.tangent == plain.tangent + (extra.beforeTangent ? extra.size : 0));
        CHECK(layout.customData == plain.customData + extra.size);
        // 0x20000000 was once read as a fifth UV set.
        CHECK(layout.uvCount == 1);
    }
    // The float forms, each in its packed form's place.
    CHECK(layoutOf(kPlain | 0x80u).stride == plain.stride + 8);
    CHECK(layoutOf(kPlain | 0x200000u).stride == plain.stride + 8);
    CHECK(layoutOf(kPlain | 0x2000u).stride == plain.stride + 4);
    CHECK(layoutOf(kPlain | 0x2000u).uvCount == 1);
}

TEST_CASE("m3 vertices with custom data decode", "[m3][vertex]") {
    constexpr std::size_t kStride = 40;
    const std::array<Vector3f, 3> positions = {{{1, 2, 3}, {-4, 5, 6}, {7, 8, -9}}};
    const Vector3f normal{0, 0, 1};
    const Vector3f tangent{0, 1, 0};

    VertexBuffer vertices;
    vertices.flags = static_cast<VertexFormatFlag>(kCustomFlags);
    vertices.data.resize(positions.size() * kStride);
    for (std::size_t v = 0; v < positions.size(); ++v) {
        u8* const out = vertices.data.data() + v * kStride;
        std::memcpy(out, &positions[v], sizeof(Vector3f));
        out[12] = 255;
        out[16] = static_cast<u8>(v + 1);
        EncodeNormal(out + 20, normal, -1.0f);
        EncodeStockUv(out + 24, Vector2f{0.25f, 0.5f});
        EncodeStockUv(out + 28, Vector2f{static_cast<f32>(v), 0.75f});
        EncodeTangent(out + 32, tangent);
        std::memset(out + 36, 0xFF, 4);
    }
    vertices.initialize();

    REQUIRE(vertices.vertexSize() == kStride);
    REQUIRE(vertices.vertexCount() == positions.size());
    CHECK(vertices.UVsNum() == 2);
    const auto readPositions = vertices.getPositions();
    const auto normals = vertices.getNormals();
    const auto tangents = vertices.getTangents();
    const auto uv1 = vertices.getUVs(1);
    const auto weights = vertices.getBoneWeights();
    const auto indices = vertices.getBoneIndices();
    for (std::size_t v = 0; v < positions.size(); ++v) {
        INFO("vertex " << v);
        CHECK(readPositions[v].x == positions[v].x);
        CHECK(readPositions[v].y == positions[v].y);
        CHECK(readPositions[v].z == positions[v].z);
        CHECK(normals[v].z == Catch::Approx(1.0f));
        CHECK(tangents[v].y == Catch::Approx(1.0f));
        CHECK(tangents[v].x == Catch::Approx(0.0f).margin(0.01));
        CHECK(tangents[v].w == -1.0f);
        CHECK(uv1[v].x == static_cast<f32>(v));
        CHECK(weights[v][0] == 255);
        CHECK(indices[v][0] == v + 1);
    }
}
