// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <algorithm>
#include <array>
#include <iterator>
#include <map>

#include "bytes.h"
#include "model_reader.h"
#include "structured_data.h"

namespace whiteout::models::ow {

namespace {

/// Counts the indices of each level and gives the fullest one, the more detailed
/// of two that are equal.
class LevelCount {
public:
    void add(LodMask lods, u64 indices) {
        for (size_t bit = 0; bit < indices_.size(); ++bit) {
            indices_[bit] += (lods >> bit & 1) != 0 ? indices : 0;
        }
    }
    LodMask fullest() const {
        const auto most = std::max_element(indices_.begin(), indices_.end());
        return *most == 0 ? LodMask{0} : static_cast<LodMask>(1u << (most - indices_.begin()));
    }

private:
    std::array<u64, 8> indices_{};
};

} // namespace

LodMask Model::mostDetailed() const {
    LevelCount levels;
    for (const Submesh& submesh : submeshes) {
        levels.add(submesh.lods, submesh.indices.size());
    }
    return levels.fullest();
}

std::vector<u32> Model::partsOf(const Submesh& submesh) const {
    std::vector<u32> ids;
    if (submesh.parts != Submesh::kNoPart) {
        for (size_t i = 0; i < partIds.size() && i < 64; ++i) {
            if ((submesh.parts >> i & 1) != 0) {
                ids.push_back(partIds[i]);
            }
        }
    }
    return ids;
}

u64 Model::partBits(std::span<const u32> ids) const {
    u64 bits = 0;
    for (size_t i = 0; i < partIds.size() && i < 64; ++i) {
        if (std::find(ids.begin(), ids.end(), partIds[i]) != ids.end()) {
            bits |= u64{1} << i;
        }
    }
    return bits;
}

void Model::setFinestLevel(const Model& finest) {
    std::vector<u32> keys;
    for (const u64 key : finest.materialKeys) {
        const auto it = std::find(materialKeys.begin(), materialKeys.end(), key);
        keys.push_back(static_cast<u32>(it - materialKeys.begin()));
        if (it == materialKeys.end()) {
            materialKeys.push_back(key);
        }
    }
    std::erase_if(submeshes, [](const Submesh& mesh) { return (mesh.lods & kFinestLod) == 0; });
    for (const Submesh& from : finest.submeshes) {
        Submesh& mesh = submeshes.emplace_back(from);
        mesh.material = from.material < keys.size() ? keys[from.material] : from.material;
    }
}

namespace detail {

namespace {

constexpr u64 kMeshHeaderSize = 40;
constexpr u64 kVertexBufferSize = 96;
constexpr u64 kIndexBufferSize = 16;
constexpr u64 kSubmeshSize = 128;
constexpr u64 kElementSize = 8;

/// The two streams are files of their own, named where their offsets would be.
constexpr u8 kExternalStreams = 0x10;

enum Semantic : u8 {
    Position = 0,
    Normal = 1,
    Tangent = 3,
    BoneIndices = 4,
    BoneWeights = 5,
    Color = 8,
    Uv = 9,
};

enum Format : u8 {
    Float3 = 2,
    Half2 = 4,
    UShort4 = 7,
    UNorm8x4 = 8,
    SNorm8x4 = 9,
};

/// Where one vertex attribute is: @c stride bytes from vertex to vertex.
struct Attribute {
    Bytes stream;
    u64 offset = 0;
    u32 stride = 0;
    bool present = false;

    u64 at(u32 vertex) const {
        return offset + u64(vertex) * stride;
    }
};

struct VertexBuffer {
    u32 count = 0;
    Attribute position, normal, tangent, color;
    std::array<Attribute, 2> bones, weights;
    std::array<Attribute, kMaxUvSets> uvs;
    std::array<std::vector<u8>, 2>
        external;         ///< What the attributes read, when it is not the chunk.
    bool missing = false; ///< Its external streams could not be read.
};

Vector4f snorm4(const Attribute& a, u32 vertex) {
    const auto unit = [](i8 v) { return std::max(static_cast<f32>(v) / 127.0f, -1.0f); };
    const u64 at = a.at(vertex);
    return {unit(a.stream.at<i8>(at)), unit(a.stream.at<i8>(at + 1)), unit(a.stream.at<i8>(at + 2)),
            unit(a.stream.at<i8>(at + 3))};
}

Vector4f unorm4(const Attribute& a, u32 vertex) {
    const u64 at = a.at(vertex);
    return {static_cast<f32>(a.stream.at<u8>(at)) / 255.0f,
            static_cast<f32>(a.stream.at<u8>(at + 1)) / 255.0f,
            static_cast<f32>(a.stream.at<u8>(at + 2)) / 255.0f,
            static_cast<f32>(a.stream.at<u8>(at + 3)) / 255.0f};
}

class MeshReader {
public:
    MeshReader(std::span<const u8> chunk, const std::vector<u16>& meshBones,
               const FetchFile& fetch, Model& model, std::vector<std::string>& issues, std::string* why)
        : in_(chunk), meshBones_(meshBones), fetch_(fetch), model_(model), issues_(issues), why_(why) {}

    bool read(LodMask lods) {
        if (!in_.has(0, kMeshHeaderSize)) {
            return broken("no header");
        }
        vertexBuffers_ = in_.at<u64>(0);
        indexBuffers_ = in_.at<u64>(8);
        const u64 submeshes = in_.at<u64>(16);
        const u32 submeshCount = in_.at<u32>(28);
        vertexBufferCount_ = in_.at<u8>(34);
        indexBufferCount_ = in_.at<u8>(35);
        if (!in_.has(vertexBuffers_, vertexBufferCount_, kVertexBufferSize) ||
            !in_.has(indexBuffers_, indexBufferCount_, kIndexBufferSize) ||
            !in_.has(submeshes, submeshCount, kSubmeshSize)) {
            return broken("a table is outside the chunk");
        }
        if (lods == kMostDetailed) {
            LevelCount levels;
            for (u32 i = 0; i < submeshCount; ++i) {
                const u64 at = submeshes + u64(i) * kSubmeshSize;
                levels.add(in_.at<u8>(at + 120), in_.at<u32>(at + 100));
            }
            lods = levels.fullest();
        }
        for (u32 i = 0; i < submeshCount; ++i) {
            const u64 at = submeshes + u64(i) * kSubmeshSize;
            if ((in_.at<u8>(at + 120) & lods) != 0 && !readSubmesh(at)) {
                return false;
            }
        }
        return true;
    }

private:
    bool broken(std::string what) {
        *why_ = "mesh: " + std::move(what);
        return false;
    }

    /// Buffer @p index, read once; null when the file is broken.
    const VertexBuffer* buffer(u32 index) {
        if (const auto it = buffers_.find(index); it != buffers_.end()) {
            return &it->second;
        }
        if (index >= vertexBufferCount_) {
            broken("a submesh names a vertex buffer that is not there");
            return nullptr;
        }
        const u64 at = vertexBuffers_ + u64(index) * kVertexBufferSize;
        VertexBuffer& vb = buffers_[index];
        vb.count = in_.at<u32>(at);
        const std::array<u32, 2> strides{in_.at<u8>(at + 8), in_.at<u8>(at + 9)};
        const u32 elementCount = in_.at<u8>(at + 10);
        const u64 elements = in_.at<u64>(at + 16);
        if (!in_.has(elements, elementCount, kElementSize)) {
            broken("a vertex layout is outside the chunk");
            return nullptr;
        }

        std::array<Bytes, 2> streams;
        std::array<u64, 2> starts{};
        for (u32 s = 0; s < 2; ++s) {
            const u64 source = in_.at<u64>(at + 80 + s * 8);
            if ((in_.at<u8>(at + 11) & kExternalStreams) != 0) {
                if (strides[s] != 0) {
                    vb.external[s] = fetch_ ? fetch_(source) : std::vector<u8>{};
                    vb.missing = vb.missing || vb.external[s].empty();
                }
                streams[s] = Bytes(vb.external[s]);
            } else {
                streams[s] = in_;
                starts[s] = source;
            }
            if (!vb.missing && !streams[s].has(starts[s], vb.count, strides[s])) {
                broken("a vertex stream is outside its data");
                return nullptr;
            }
        }
        for (u32 e = 0; e < elementCount; ++e) {
            const u64 row = elements + u64(e) * kElementSize;
            const u32 stream = in_.at<u8>(row + 3);
            const u32 offset = (in_.at<u32>(row + 4) >> 12) & 0x3FF;
            if (stream > 1) {
                broken("a vertex layout names a third stream");
                return nullptr;
            }
            const Attribute attribute{streams[stream], starts[stream] + offset, strides[stream],
                                      true};
            if (!place(vb, in_.at<u8>(row), in_.at<u8>(row + 1), in_.at<u8>(row + 2), offset,
                       attribute)) {
                return nullptr;
            }
        }
        return &vb;
    }

    /// Puts an element where its semantic belongs. Semantics nothing here uses
    /// are passed over, whatever their format.
    bool place(VertexBuffer& vb, u8 semantic, u8 index, u8 format, u32 offset,
               const Attribute& attribute) {
        Attribute* target = nullptr;
        u8 expected = 0;
        u32 size = 4;
        switch (semantic) {
        case Position:
            target = index == 0 ? &vb.position : nullptr, expected = Float3, size = 12;
            break;
        case Normal:
            target = index == 0 ? &vb.normal : nullptr, expected = SNorm8x4;
            break;
        case Tangent:
            target = index == 0 ? &vb.tangent : nullptr, expected = SNorm8x4;
            break;
        case BoneIndices:
            target = index < 2 ? &vb.bones[index] : nullptr, expected = UShort4, size = 8;
            break;
        case BoneWeights:
            target = index < 2 ? &vb.weights[index] : nullptr, expected = UNorm8x4;
            break;
        case Color:
            target = index == 0 ? &vb.color : nullptr, expected = UNorm8x4;
            break;
        case Uv:
            target = index < kMaxUvSets ? &vb.uvs[index] : nullptr, expected = Half2;
            break;
        default:
            break;
        }
        if (target == nullptr) {
            return true;
        }
        if (format != expected || offset + size > attribute.stride) {
            return broken("vertex semantic " + std::to_string(semantic) + " has format " +
                          std::to_string(format));
        }
        *target = attribute;
        return true;
    }

    bool readSubmesh(u64 at) {
        const u32 firstVertex = in_.at<u32>(at + 60);
        const u32 firstIndex = in_.at<u32>(at + 64);
        const u32 indexCount = in_.at<u32>(at + 100);
        const u32 boneOffset = in_.at<u16>(at + 106);
        const u32 indexBuffer = in_.at<u8>(at + 110);
        const VertexBuffer* vb = buffer(in_.at<u8>(at + 118));
        if (vb == nullptr) {
            return false;
        }
        Submesh mesh;
        mesh.flags = in_.at<u16>(at + 108);
        mesh.material = in_.at<u8>(at + 119);
        mesh.lods = in_.at<u8>(at + 120);
        mesh.parts = in_.at<u64>(at + 40);
        mesh.neededParts = in_.at<u64>(at + 48);
        mesh.views = in_.at<u8>(at + 123);
        if (vb->missing) {
            issues_.push_back("mesh: the external vertices of submesh " +
                              std::to_string(model_.submeshes.size()) + " cannot be read");
            return true;
        }
        if (indexBuffer >= indexBufferCount_ || indexCount % 3 != 0 || !vb->position.present) {
            return broken("a submesh is not a triangle list");
        }
        const u64 ib = indexBuffers_ + u64(indexBuffer) * kIndexBufferSize;
        const u64 indices = in_.at<u64>(ib + 8) + u64(firstIndex) * 2;
        if (u64(firstIndex) + indexCount > in_.at<u32>(ib) || !in_.has(indices, indexCount, 2)) {
            return broken("a submesh is outside its index buffer");
        }

        // Levels of detail share vertices, so the drawn ones are picked out in
        // stored order.
        std::vector<u32> placeOf(0x10000, 0);
        std::vector<u32> used;
        for (u32 i = 0; i < indexCount; ++i) {
            u32& place = placeOf[in_.at<u16>(indices + u64(i) * 2)];
            place = 1;
        }
        for (u32 v = 0; v < placeOf.size(); ++v) {
            if (placeOf[v] != 0) {
                placeOf[v] = static_cast<u32>(used.size());
                used.push_back(firstVertex + v);
            }
        }
        if (!used.empty() && used.back() >= vb->count) {
            return broken("a submesh is outside its vertex buffer");
        }
        mesh.indices.reserve(indexCount);
        for (u32 i = 0; i < indexCount; ++i) {
            mesh.indices.push_back(placeOf[in_.at<u16>(indices + u64(i) * 2)]);
        }
        if (!readVertices(*vb, used, boneOffset, mesh)) {
            return false;
        }
        model_.submeshes.push_back(std::move(mesh));
        return true;
    }

    bool readVertices(const VertexBuffer& vb, const std::vector<u32>& used, u32 boneOffset,
                      Submesh& mesh) {
        const auto fill = [&](const Attribute& a, auto& out, auto&& decode) {
            if (a.present) {
                out.reserve(used.size());
                for (const u32 v : used) {
                    out.push_back(decode(a, v));
                }
            }
        };
        fill(vb.position, mesh.positions,
             [](const Attribute& a, u32 v) { return a.stream.vector3(a.at(v)); });
        fill(vb.normal, mesh.normals, [](const Attribute& a, u32 v) {
            const Vector4f n = snorm4(a, v);
            return Vector3f{n.x, n.y, n.z};
        });
        fill(vb.tangent, mesh.tangents, snorm4);
        fill(vb.color, mesh.colors, unorm4);
        for (u32 set = 0; set < kMaxUvSets; ++set) {
            fill(vb.uvs[set], mesh.uvs[set], [](const Attribute& a, u32 v) {
                return Vector2f{halfToFloat(a.stream.at<u16>(a.at(v))),
                                halfToFloat(a.stream.at<u16>(a.at(v) + 2))};
            });
        }
        // A rigid model can carry bone lanes it has no skeleton for.
        if (!vb.bones[0].present || !vb.weights[0].present || meshBones_.empty()) {
            return true;
        }
        mesh.influences.reserve(used.size());
        for (const u32 v : used) {
            Influence& influence = mesh.influences.emplace_back();
            f32 total = 0.0f;
            for (u32 lane = 0; lane < 8; ++lane) {
                const Attribute& weights = vb.weights[lane / 4];
                const Attribute& bones = vb.bones[lane / 4];
                if (!weights.present || !bones.present) {
                    break;
                }
                const u8 weight = weights.stream.at<u8>(weights.at(v) + lane % 4);
                if (weight == 0) {
                    continue;
                }
                const u32 bone = bones.stream.at<u16>(bones.at(v) + (lane % 4) * 2) + boneOffset;
                if (bone >= meshBones_.size()) {
                    return broken("a vertex uses a bone the skeleton does not have");
                }
                influence.bones[lane] = meshBones_[bone];
                influence.weights[lane] = static_cast<f32>(weight);
                total += influence.weights[lane];
            }
            for (f32& weight : influence.weights) {
                weight = total > 0.0f ? weight / total : 0.0f;
            }
        }
        return true;
    }

    const Bytes in_;
    const std::vector<u16>& meshBones_;
    const FetchFile& fetch_;
    Model& model_;
    std::vector<std::string>& issues_;
    std::string* why_;

    u64 vertexBuffers_ = 0;
    u64 indexBuffers_ = 0;
    u32 vertexBufferCount_ = 0;
    u32 indexBufferCount_ = 0;
    std::map<u32, VertexBuffer> buffers_; ///< A map: the attributes point into its values.
};

// The hardpoints among the model's structured data.
constexpr u32 kHardpointTypes[] = {0xCB79EE74, 0xBE9DDFDF};
constexpr u32 kHardpointId = 0xEDF0511C;
constexpr u32 kHardpointBone = 0xFF592924; ///< 64-bit; the low half is a bone id.
constexpr u32 kHardpointPosition = 0x7DC1550F;
constexpr u32 kHardpointRotation = 0xAF9D3A0C;

} // namespace

bool readModelLists(std::span<const u8> modelChunk, Model& model, std::string* why) {
    const Bytes in(modelChunk);
    const u64 parts = in.at<u64>(0), keys = in.at<u64>(8);
    const u32 keyCount = in.at<u16>(104), partCount = in.at<u8>(106);
    if (!in.has(0, 107) || !in.has(keys, keyCount, 8) || !in.has(parts, partCount, 4)) {
        *why = "model: the material keys or the parts are outside the chunk";
        return false;
    }
    model.materialKeys.reserve(keyCount);
    for (u32 i = 0; i < keyCount; ++i) {
        model.materialKeys.push_back(in.at<u64>(keys + u64(i) * 8));
    }
    model.partIds.reserve(partCount);
    for (u32 i = 0; i < partCount; ++i) {
        model.partIds.push_back(in.at<u32>(parts + u64(i) * 4));
    }
    return true;
}

bool readMeshes(std::span<const u8> chunk, const Skeleton& skeleton, const FetchFile& fetch,
                LodMask lods, Model& model, std::vector<std::string>& issues, std::string* why) {
    return MeshReader(chunk, skeleton.meshBones, fetch, model, issues, why).read(lods);
}

bool readHardpoints(std::span<const u8> chunk, Model& model, std::string* why) {
    const Bytes in(chunk);
    if (chunk.empty()) {
        return true;
    }
    StructuredData data;
    if (!data.read(in.sub(in.at<u64>(0), in.at<u64>(8)), why)) {
        return false;
    }
    for (const u32 type : kHardpointTypes) {
        for (const Instance& item : data.all(type)) {
            Hardpoint& hardpoint = model.hardpoints.emplace_back();
            hardpoint.id = item.raw(kHardpointId);
            hardpoint.bone = model.skeleton.find(static_cast<u32>(item.raw(kHardpointBone)));
            hardpoint.position = item.vector3(kHardpointPosition);
            hardpoint.rotation = item.quaternion(kHardpointRotation);
        }
    }
    return true;
}

} // namespace detail
} // namespace whiteout::models::ow
