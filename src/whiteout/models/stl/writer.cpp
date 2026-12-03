// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/stl/writer.h"

#include <algorithm>
#include <cstring>

namespace whiteout {
namespace models {
namespace stl {

namespace {

void PutF32(std::vector<u8>& out, f32 value) {
    u32 bits;
    std::memcpy(&bits, &value, 4);
    out.push_back(static_cast<u8>(bits));
    out.push_back(static_cast<u8>(bits >> 8));
    out.push_back(static_cast<u8>(bits >> 16));
    out.push_back(static_cast<u8>(bits >> 24));
}

void PutVector(std::vector<u8>& out, const Vector3f& v) {
    PutF32(out, v.x);
    PutF32(out, v.y);
    PutF32(out, v.z);
}

} // namespace

std::vector<u8> Writer::ToBinary(const Asset& asset) {
    std::vector<u8> out;
    out.reserve(84 + asset.triangles.size() * 50);
    std::string header = asset.name;
    // A header that begins with "solid" reads as ASCII to a reader that sniffs.
    if (header.rfind("solid", 0) == 0) {
        header.insert(0, "STL ");
    }
    header.resize(80, ' ');
    out.insert(out.end(), header.begin(), header.end());
    const u32 count = static_cast<u32>(std::min<std::size_t>(asset.triangles.size(), 0xFFFFFFFFu));
    out.push_back(static_cast<u8>(count));
    out.push_back(static_cast<u8>(count >> 8));
    out.push_back(static_cast<u8>(count >> 16));
    out.push_back(static_cast<u8>(count >> 24));
    for (u32 i = 0; i < count; ++i) {
        const Triangle& t = asset.triangles[i];
        PutVector(out, t.normal);
        PutVector(out, t.corners[0]);
        PutVector(out, t.corners[1]);
        PutVector(out, t.corners[2]);
        out.push_back(static_cast<u8>(t.attribute));
        out.push_back(static_cast<u8>(t.attribute >> 8));
    }
    return out;
}

} // namespace stl
} // namespace models
} // namespace whiteout
