// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/ow/skeleton.h>

#include "bytes.h"
#include "model_reader.h"

namespace whiteout::models::ow {

std::optional<u32> Skeleton::find(u32 boneId) const {
    for (size_t i = 0; i < bones.size(); ++i) {
        if (bones[i].id == boneId) {
            return static_cast<u32>(i);
        }
    }
    return std::nullopt;
}

namespace detail {

namespace {

// Thirteen table offsets, then the counts.
constexpr u64 kHierarchyAt = 0 * 8;
constexpr u64 kWorldAt = 3 * 8;
constexpr u64 kLocalAt = 4 * 8;
constexpr u64 kIdsAt = 7 * 8;
constexpr u64 kRemapAt = 10 * 8;
constexpr u64 kBoneCount = 108;
constexpr u64 kSimpleCount = 110; ///< The bones clips drive; the cloth's come after them.
constexpr u64 kRemapCount = 114;
constexpr u64 kIdCount = 116;
constexpr u64 kHeaderSize = 118;

constexpr u64 kHierarchyStride = 6;
constexpr u64 kTransformStride = 48;

BoneTransform transformAt(const Bytes& in, u64 at) {
    return {in.quaternion(at), in.vector3(at + 16), in.vector3(at + 32)};
}

} // namespace

bool readSkeleton(std::span<const u8> chunk, Skeleton& skeleton, std::vector<u16>& remap,
                  std::string* why) {
    const Bytes in(chunk);
    const auto broken = [&](const char* what) {
        *why = std::string("skeleton: ") + what;
        return false;
    };
    if (!in.has(0, kHeaderSize)) {
        return broken("no header");
    }
    const u32 boneCount = in.at<u16>(kBoneCount), simpleCount = in.at<u16>(kSimpleCount);
    const u32 remapCount = in.at<u16>(kRemapCount), idCount = in.at<u16>(kIdCount);
    const u64 hierarchy = in.at<u64>(kHierarchyAt), world = in.at<u64>(kWorldAt),
              local = in.at<u64>(kLocalAt);
    const u64 ids = in.at<u64>(kIdsAt), remapAt = in.at<u64>(kRemapAt);
    if (!in.has(hierarchy, boneCount, kHierarchyStride) ||
        !in.has(world, boneCount, kTransformStride) ||
        !in.has(local, boneCount, kTransformStride) || !in.has(ids, idCount, 4) ||
        !in.has(remapAt, remapCount, 2)) {
        return broken("a table is outside the chunk");
    }

    skeleton.bones.resize(boneCount);
    for (u32 i = 0; i < boneCount; ++i) {
        Bone& bone = skeleton.bones[i];
        bone.parent = in.at<i16>(hierarchy + i * kHierarchyStride + 4);
        if (bone.parent >= static_cast<i32>(i)) {
            return broken("a bone comes before its parent");
        }
        if (i < idCount) {
            bone.id = in.at<u32>(ids + i * 4);
        }
        bone.cloth = i >= simpleCount;
        bone.local = transformAt(in, local + i * kTransformStride);
        bone.world = transformAt(in, world + i * kTransformStride);
    }

    remap.resize(remapCount);
    for (u32 i = 0; i < remapCount; ++i) {
        remap[i] = in.at<u16>(remapAt + i * 2);
        if (remap[i] >= boneCount) {
            return broken("the mesh uses a bone it does not have");
        }
    }
    return true;
}

} // namespace detail
} // namespace whiteout::models::ow
