// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "variant_data.h"

#include <cmath>

namespace whiteout::models::d2r::detail {
namespace {

struct VertexMember {
    std::string_view name;
    MemberKind kind;
    u32 width;
};

using MK = MemberKind;

constexpr VertexMember kRigid[] = {{"Position", MK::BinormalInt16, 4},
                                   {"Normal", MK::BinormalInt8, 4},
                                   {"Tangent", MK::BinormalInt8, 4},
                                   {"TextureCoordinates0", MK::Real16, 2}};
constexpr VertexMember kSkinned[] = {{"Position", MK::BinormalInt16, 4},  {"BoneWeights", MK::NormalUInt8, 4},
                                     {"BoneIndices", MK::UInt8, 4},       {"Normal", MK::BinormalInt8, 4},
                                     {"Tangent", MK::BinormalInt8, 4},    {"TextureCoordinates0", MK::Real16, 2}};
constexpr VertexMember kColored[] = {{"Position", MK::BinormalInt16, 4},
                                     {"Normal", MK::BinormalInt8, 4},
                                     {"Tangent", MK::BinormalInt8, 4},
                                     {"DiffuseColor0", MK::NormalUInt8, 4},
                                     {"TextureCoordinates0", MK::Real16, 2}};
constexpr VertexMember kSkinnedColored[] = {
    {"Position", MK::BinormalInt16, 4}, {"BoneWeights", MK::NormalUInt8, 4},   {"BoneIndices", MK::UInt8, 4},
    {"Normal", MK::BinormalInt8, 4},    {"Tangent", MK::BinormalInt8, 4},      {"DiffuseColor0", MK::NormalUInt8, 4},
    {"TextureCoordinates0", MK::Real16, 2}};

template <std::size_t N>
bool matches(const std::vector<Member>& members, const VertexMember (&expected)[N]) {
    if (members.size() != N) {
        return false;
    }
    for (std::size_t i = 0; i < N; ++i) {
        if (members[i].name != expected[i].name || members[i].kind != expected[i].kind ||
            members[i].width != expected[i].width) {
            return false;
        }
    }
    return true;
}

f32 halfToFloat(u16 h) {
    const u32 sign = (h >> 15) & 1;
    const u32 exponent = (h >> 10) & 0x1F;
    const u32 mantissa = h & 0x3FF;
    f32 value;
    if (exponent == 0) {
        value = std::ldexp(static_cast<f32>(mantissa), -24);
    } else if (exponent == 31) {
        value = mantissa ? std::nanf("") : INFINITY;
    } else {
        value = std::ldexp(static_cast<f32>(mantissa | 0x400), static_cast<i32>(exponent) - 25);
    }
    return sign ? -value : value;
}

const char* kindName(MemberKind kind) {
    switch (kind) {
    case MK::Inline: return "Inline";
    case MK::Reference: return "Reference";
    case MK::ReferenceToArray: return "ReferenceToArray";
    case MK::ArrayOfReferences: return "ArrayOfReferences";
    case MK::VariantReference: return "VariantReference";
    case MK::ReferenceToVariantArray: return "ReferenceToVariantArray";
    case MK::String: return "String";
    case MK::Transform: return "Transform";
    case MK::Real32: return "Real32";
    case MK::Int8: return "Int8";
    case MK::UInt8: return "UInt8";
    case MK::BinormalInt8: return "BinormalInt8";
    case MK::NormalUInt8: return "NormalUInt8";
    case MK::Int16: return "Int16";
    case MK::UInt16: return "UInt16";
    case MK::BinormalInt16: return "BinormalInt16";
    case MK::NormalUInt16: return "NormalUInt16";
    case MK::Int32: return "Int32";
    case MK::UInt32: return "UInt32";
    case MK::Real16: return "Real16";
    case MK::EmptyReference: return "EmptyReference";
    default: return "?";
    }
}

} // namespace

VariantReader::VariantReader(const GrannyFile& file, GrannyFile::Variant variant) : file_(file) {
    if (variant.type != GrannyFile::kNull && variant.object != GrannyFile::kNull) {
        object_ = variant.object;
        members_ = file.members(variant.type);
    }
}

const Member* VariantReader::find(std::string_view name) const {
    for (const Member& m : members_) {
        if (m.name == name) {
            return &m;
        }
    }
    return nullptr;
}

std::optional<f32> VariantReader::scalar(const Member& m) const {
    if (m.width != 0) {
        return std::nullopt;
    }
    switch (m.kind) {
    case MK::Real32:
        return file_.get<f32>(object_ + m.offset);
    case MK::Int32:
        return static_cast<f32>(file_.get<i32>(object_ + m.offset));
    case MK::UInt32:
        return static_cast<f32>(file_.get<u32>(object_ + m.offset));
    default:
        return std::nullopt;
    }
}

std::optional<i64> VariantReader::integer(std::string_view name) const {
    const Member* m = find(name);
    if (!m || m->width != 0) {
        return std::nullopt;
    }
    switch (m->kind) {
    case MK::Int32:
        return file_.get<i32>(object_ + m->offset);
    case MK::UInt32:
        return file_.get<u32>(object_ + m->offset);
    case MK::Int16:
        return file_.get<i16>(object_ + m->offset);
    case MK::UInt16:
        return file_.get<u16>(object_ + m->offset);
    case MK::Int8:
        return file_.get<i8>(object_ + m->offset);
    case MK::UInt8:
        return file_.get<u8>(object_ + m->offset);
    default:
        return std::nullopt;
    }
}

std::optional<f32> VariantReader::real(std::string_view name) const {
    const Member* m = find(name);
    if (!m || m->kind != MK::Real32 || m->width != 0) {
        return std::nullopt;
    }
    return file_.get<f32>(object_ + m->offset);
}

std::optional<Vector3f> VariantReader::real3(std::string_view name) const {
    const Member* m = find(name);
    if (!m || m->kind != MK::Real32 || m->width != 3) {
        return std::nullopt;
    }
    const u64 at = object_ + m->offset;
    return Vector3f(file_.get<f32>(at), file_.get<f32>(at + 4), file_.get<f32>(at + 8));
}

std::string_view VariantReader::string(std::string_view name) const {
    const Member* m = find(name);
    if (!m || m->kind != MK::String || m->width != 0) {
        return {};
    }
    return file_.str(object_ + m->offset);
}

GrannyFile::Array VariantReader::array(std::string_view name) const {
    const Member* m = find(name);
    if (!m || (m->kind != MK::ReferenceToArray && m->kind != MK::ArrayOfReferences) || m->width != 0) {
        return {};
    }
    return file_.array(object_ + m->offset);
}

std::string describeType(const GrannyFile& file, u64 type) {
    std::string out;
    for (const Member& m : file.members(type)) {
        if (!out.empty()) {
            out += ", ";
        }
        out += std::string(m.name) + ":" + kindName(m.kind);
        if (m.width) {
            out += "[" + std::to_string(m.width) + "]";
        }
    }
    return out;
}

bool decodeVertices(const GrannyFile& file, GrannyFile::VariantArray vertices, Mesh& mesh, std::string* error) {
    const std::vector<Member> members = file.members(vertices.type);
    u32 stride = 0;
    for (const Member& m : members) {
        stride += m.size;
    }
    if (matches(members, kRigid)) {
        mesh.layout = VertexLayout::Rigid;
    } else if (matches(members, kSkinned)) {
        mesh.layout = VertexLayout::Skinned;
    } else if (matches(members, kColored)) {
        mesh.layout = VertexLayout::Colored;
    } else if (matches(members, kSkinnedColored)) {
        mesh.layout = VertexLayout::SkinnedColored;
    } else {
        if (error) {
            *error = "a vertex layout D2R does not ship: " + describeType(file, vertices.type);
        }
        return false;
    }
    const u32 count = vertices.count;
    if (!file.within(vertices.data, u64{count} * stride)) {
        if (error) {
            *error = "a vertex array runs out of its section";
        }
        return false;
    }
    auto offsetOf = [&](std::string_view name) -> u32 {
        for (const Member& m : members) {
            if (m.name == name) {
                return m.offset;
            }
        }
        return 0;
    };
    const u32 pos = offsetOf("Position");
    const u32 nrm = offsetOf("Normal");
    const u32 tan = offsetOf("Tangent");
    const u32 uv = offsetOf("TextureCoordinates0");
    const bool skinned = mesh.layout == VertexLayout::Skinned || mesh.layout == VertexLayout::SkinnedColored;
    const bool colored = mesh.layout == VertexLayout::Colored || mesh.layout == VertexLayout::SkinnedColored;
    const u32 weights = skinned ? offsetOf("BoneWeights") : 0;
    const u32 bones = skinned ? offsetOf("BoneIndices") : 0;
    const u32 color = colored ? offsetOf("DiffuseColor0") : 0;

    mesh.positions.resize(count);
    mesh.normals.resize(count);
    mesh.tangents.resize(count);
    mesh.uvs.resize(count);
    if (skinned) {
        mesh.boneIndices.resize(count);
        mesh.boneWeights.resize(count);
    }
    if (colored) {
        mesh.colors.resize(count);
    }
    const std::span<const u8> data = file.bytes(vertices.data, u64{count} * stride);
    auto s16 = [&](u64 at) {
        i16 v;
        std::memcpy(&v, data.data() + at, 2);
        return v;
    };
    auto snorm8 = [&](u64 at) { return static_cast<f32>(static_cast<i8>(data[at])) / 127.0f; };
    for (u32 i = 0; i < count; ++i) {
        const u64 v = u64{i} * stride;
        // The fourth component carries the mesh's scale: 2^(13 * w / 32767).
        const f32 scale = std::exp2(13.0f * static_cast<f32>(s16(v + pos + 6)) / 32767.0f);
        mesh.positions[i] = Vector3f(static_cast<f32>(s16(v + pos)) / 32767.0f * scale,
                                     static_cast<f32>(s16(v + pos + 2)) / 32767.0f * scale,
                                     static_cast<f32>(s16(v + pos + 4)) / 32767.0f * scale);
        mesh.normals[i] = Vector3f(snorm8(v + nrm), snorm8(v + nrm + 1), snorm8(v + nrm + 2));
        mesh.tangents[i] = Vector4f(snorm8(v + tan), snorm8(v + tan + 1), snorm8(v + tan + 2),
                                    static_cast<i8>(data[v + tan + 3]) < 0 ? -1.0f : 1.0f);
        u16 h0, h1;
        std::memcpy(&h0, data.data() + v + uv, 2);
        std::memcpy(&h1, data.data() + v + uv + 2, 2);
        mesh.uvs[i] = Vector2f(halfToFloat(h0), halfToFloat(h1));
        if (skinned) {
            mesh.boneIndices[i] = {data[v + bones], data[v + bones + 1], data[v + bones + 2], data[v + bones + 3]};
            mesh.boneWeights[i] = Vector4f(data[v + weights] / 255.0f, data[v + weights + 1] / 255.0f,
                                           data[v + weights + 2] / 255.0f, data[v + weights + 3] / 255.0f);
        }
        if (colored) {
            mesh.colors[i] = Vector4f(data[v + color] / 255.0f, data[v + color + 1] / 255.0f,
                                      data[v + color + 2] / 255.0f, data[v + color + 3] / 255.0f);
        }
    }
    return true;
}

} // namespace whiteout::models::d2r::detail
