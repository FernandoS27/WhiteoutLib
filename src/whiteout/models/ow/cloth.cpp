// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <algorithm>

#include "bytes.h"
#include "model_reader.h"
#include "structured_data.h"

namespace whiteout::models::ow::detail {

namespace {

constexpr u64 kClothSize = 0x158;

/// A cloth's record starts with the offsets of its tables, in this order.
enum Table : u32 {
    Rest,
    AttachNormals,
    InverseMasses,
    Densities, ///< May be absent.
    PullWeights,
    Frames,
    Levels,
    TetherLengths,
    Parents,
    TetherRoots,
    Neighbours,
    Weights,
    Holders,
    Drives,
    Triangles,
    LinkEnds,
    LinkLengths,
    BendParticles,
    BendWeights,
    Phases, ///< The first of four.
    Capsules = Phases + 4,
    Planes,
    Binds,
    BoneMap, ///< Per bone of the skeleton its place in the cloth's list, or kNone.
    TableCount,
};

// Then its name, and what it counts.
constexpr u64 kNameAt = 0xD8;
constexpr u64 kNameSize = 32;
constexpr u64 kDensityAt = 0xF8;
constexpr u64 kParticleCount = 0xFC;
constexpr u64 kPaddedCount = 0xFE;
constexpr u64 kHeldCount = 0x100;
constexpr u64 kTriangleCount = 0x102;
constexpr u64 kBatchCounts = 0x104; ///< Of the four phases.
constexpr u64 kLinkCount = 0x10C;
constexpr u64 kBendCount = 0x10E;
constexpr u64 kLevelCount = 0x110;
constexpr u64 kMappedCount = 0x112;
constexpr u64 kBoneCount = 0x114;
constexpr u64 kCapsuleCount = 0x116;
constexpr u64 kPlaneCount = 0x118;
constexpr u64 kSettingsAt = 0x128;

constexpr u64 kCapsuleSize = 80;
constexpr u64 kPlaneSize = 48;
constexpr u64 kBindSize = 48;

Vector4f vector4(const Bytes& in, u64 at) {
    return {in.at<f32>(at), in.at<f32>(at + 4), in.at<f32>(at + 8), in.at<f32>(at + 12)};
}

template <size_t N>
std::array<u16, N> indices(const Bytes& in, u64 at) {
    std::array<u16, N> out{};
    for (size_t i = 0; i < N; ++i) {
        out[i] = in.at<u16>(at + i * 2);
    }
    return out;
}

/// The record at @p at; false when a table is outside the chunk.
bool readRecord(const Bytes& in, u64 at, Cloth& cloth) {
    const auto count = [&](u64 field) { return u32(in.at<u16>(at + field)); };
    const auto table = [&](u32 which) { return in.at<u64>(at + which * 8); };
    const auto has = [&](u32 which, u64 items, u64 stride) {
        return items == 0 || in.has(table(which), items, stride);
    };
    const u32 padded = count(kPaddedCount), triangles = count(kTriangleCount);
    const u32 links = count(kLinkCount), bends = count(kBendCount);
    const u32 mapped = count(kMappedCount), bones = count(kBoneCount);
    const u32 capsules = count(kCapsuleCount), planes = count(kPlaneCount);
    cloth.particleCount = count(kParticleCount);
    cloth.heldCount = count(kHeldCount);
    cloth.levelCount = count(kLevelCount);
    if (cloth.particleCount > padded || cloth.heldCount > cloth.particleCount ||
        !has(Rest, padded, 16) || !has(AttachNormals, padded, 16) ||
        !has(InverseMasses, padded, 4) || !has(Densities, padded, 4) ||
        !has(PullWeights, padded, 4) || !has(Frames, padded, 64) || !has(Levels, padded, 2) ||
        !has(TetherLengths, padded, 4) || !has(Parents, padded, 2) ||
        !has(TetherRoots, padded, 2) || !has(Neighbours, padded, 2) || !has(Weights, padded, 16) ||
        !has(Holders, padded, 8) || !has(Drives, cloth.particleCount, 2) ||
        !has(Triangles, triangles, 6) || !has(LinkEnds, links, 4) || !has(LinkLengths, links, 4) ||
        !has(BendParticles, bends, 6) || !has(BendWeights, bends, 12) ||
        !has(Capsules, capsules, kCapsuleSize) || !has(Planes, planes, kPlaneSize) ||
        !has(Binds, bones, kBindSize) || !has(BoneMap, mapped, 2)) {
        return false;
    }

    const auto name = in.sub(at + kNameAt, kNameSize);
    cloth.name.assign(name.begin(), std::find(name.begin(), name.end(), u8{0}));
    cloth.settings = in.at<u64>(at + kSettingsAt);
    cloth.density = in.at<f32>(at + kDensityAt);
    cloth.particles.resize(padded);
    for (u32 i = 0; i < padded; ++i) {
        Cloth::Particle& p = cloth.particles[i];
        p.rest = vector4(in, table(Rest) + i * 16);
        p.attachNormal = vector4(in, table(AttachNormals) + i * 16);
        p.inverseMass = in.at<f32>(table(InverseMasses) + i * 4);
        p.pullWeight = in.at<f32>(table(PullWeights) + i * 4);
        if (table(Densities) != 0) {
            p.density = in.at<f32>(table(Densities) + i * 4);
        }
        for (u32 row = 0; row < 4; ++row) {
            p.frame[row] = vector4(in, table(Frames) + i * 64 + row * 16);
        }
        p.level = in.at<u16>(table(Levels) + i * 2);
        p.tetherLength = in.at<f32>(table(TetherLengths) + i * 4);
        p.parent = in.at<u16>(table(Parents) + i * 2);
        p.tetherRoot = in.at<u16>(table(TetherRoots) + i * 2);
        p.neighbour = in.at<u16>(table(Neighbours) + i * 2);
        const Vector4f weights = vector4(in, table(Weights) + i * 16);
        p.weights = {weights.x, weights.y, weights.z, weights.w};
        p.holders = indices<4>(in, table(Holders) + i * 8);
        p.drives = i < cloth.particleCount ? in.at<u16>(table(Drives) + i * 2) : Cloth::kNone;
    }
    for (u32 i = 0; i < triangles; ++i) {
        cloth.triangles.push_back(indices<3>(in, table(Triangles) + i * 6));
    }
    for (u32 i = 0; i < links; ++i) {
        const u64 ends = table(LinkEnds) + i * 4;
        cloth.links.push_back(
            {in.at<u16>(ends), in.at<u16>(ends + 2), in.at<f32>(table(LinkLengths) + i * 4)});
    }
    for (u32 i = 0; i < bends; ++i) {
        const Vector3f weights = in.vector3(table(BendWeights) + i * 12);
        cloth.bends.push_back({indices<3>(in, table(BendParticles) + i * 6),
                               {weights.x, weights.y, weights.z}});
    }
    for (u32 phase = 0; phase < 4; ++phase) {
        const u32 batches = count(kBatchCounts + phase * 2);
        const u64 first = table(Phases + phase);
        if (batches != 0 && !in.has(first, batches, 4)) {
            return false;
        }
        for (u32 i = 0; i < batches; ++i) {
            cloth.phases[phase].push_back(
                {in.at<u16>(first + i * 4), in.at<u16>(first + i * 4 + 2)});
        }
    }
    for (u32 i = 0; i < capsules; ++i) {
        const u64 from = table(Capsules) + i * kCapsuleSize;
        cloth.capsules.push_back({vector4(in, from), vector4(in, from + 16),
                                  vector4(in, from + 32),
                                  {in.at<f32>(from + 48), in.at<f32>(from + 52)},
                                  in.at<f32>(from + 56), in.at<f32>(from + 60),
                                  in.at<u16>(from + 64), in.at<u8>(from + 66)});
    }
    for (u32 i = 0; i < planes; ++i) {
        const u64 from = table(Planes) + i * kPlaneSize;
        cloth.planes.push_back({vector4(in, from), vector4(in, from + 16), in.at<f32>(from + 32),
                                in.at<f32>(from + 36), in.at<u16>(from + 40)});
    }
    for (u32 i = 0; i < bones; ++i) {
        const u64 from = table(Binds) + i * kBindSize;
        cloth.binds.push_back(
            {in.quaternion(from + 16), in.vector3(from + 32), in.vector3(from)});
    }
    cloth.bones.assign(bones, Cloth::kNone);
    for (u32 bone = 0; bone < mapped; ++bone) {
        if (const u16 place = in.at<u16>(table(BoneMap) + bone * 2); place < bones) {
            cloth.bones[place] = static_cast<u16>(bone);
        }
    }
    return true;
}

/// Gives the bones @p cloth drives what holds their particles.
bool hold(const Cloth& cloth, Skeleton& skeleton, std::string* why) {
    for (const Cloth::Particle& particle : cloth.particles) {
        if (particle.drives == Cloth::kNone) {
            continue;
        }
        if (particle.drives >= skeleton.bones.size() || !skeleton.bones[particle.drives].cloth) {
            *why = "cloth: a particle moves a bone that is not cloth";
            return false;
        }
        ClothHold held;
        f32 total = 0.0f;
        for (u32 lane = 0; lane < 4; ++lane) {
            if (particle.weights[lane] <= 0.0f) {
                continue;
            }
            const u16 place = particle.holders[lane];
            const u16 holder = place < cloth.bones.size() ? cloth.bones[place] : Cloth::kNone;
            if (holder >= skeleton.bones.size() || skeleton.bones[holder].cloth) {
                *why = "cloth: a particle hangs from no bone";
                return false;
            }
            held.bones[lane] = holder;
            held.weights[lane] = particle.weights[lane];
            total += particle.weights[lane];
        }
        // They are as an artist painted them: some add to no more than 0.76.
        for (f32& weight : held.weights) {
            weight = total > 0.0f ? weight / total : 0.0f;
        }
        skeleton.bones[particle.drives].hold = held;
    }
    return true;
}

// The settings' type and its fields, which are left out where they are as the
// game has them by default.
constexpr u32 kSettingsType = 0x51B148E0;
constexpr u32 kGravity = 0x599AB8D7;
constexpr u32 kWind = 0x7678809E;
constexpr u32 kWarpStiffness = 0xE8EDB42A;
constexpr u32 kWeftStiffness = 0x063FEDA8;
constexpr u32 kShearStiffness = 0xC71F0E0B;
constexpr u32 kBendStiffness = 0x78C93748;
constexpr u32 kTetherStiffness = 0x1C104CD0;
constexpr u32 kAttachStiffness = 0x5D2F5028;
constexpr u32 kAttachScale = 0x95FAD56E;
constexpr u32 kAttachExponent = 0x220419F3;
constexpr u32 kFrameInertia = 0xCD3FF4A9;
constexpr u32 kParentInertia = 0x45D3BE3D;
constexpr u32 kImpulseScale = 0xCC99A0E8;
constexpr u32 kImpulseLimit = 0x6CC45E85;
constexpr u32 kWindGain = 0xE3C86D07;
constexpr u32 kAirResistance = 0xF1028BDB;
constexpr u32 kLift = 0x9F2D1AC3;
constexpr u32 kDamping = 0x14F95E1B;
constexpr u32 kPullFrequency = 0x7011550F;
constexpr u32 kPullDamping = 0xDACA8FED;
constexpr u32 kIterations = 0x81759372;
constexpr u32 kBendModel = 0x7D559DEA; ///< 1 is by centroid.
constexpr u32 kCapsuleMode = 0xD9A4139C;
constexpr u32 kCollides = 0x5086AFCC;

} // namespace

bool readCloth(std::span<const u8> chunk, Model& model, std::string* why) {
    const Bytes in(chunk);
    const u64 count = in.at<u64>(0), first = in.at<u64>(8);
    if (!in.has(first, count, kClothSize)) {
        *why = "cloth: no header";
        return false;
    }
    for (u64 c = 0; c < count; ++c) {
        Cloth cloth;
        if (!readRecord(in, first + c * kClothSize, cloth)) {
            *why = "cloth: a table is outside the chunk";
            return false;
        }
        if (!hold(cloth, model.skeleton, why)) {
            return false;
        }
        model.cloths.push_back(std::move(cloth));
    }
    return true;
}

bool readClothSettings(const StructuredData& data, ClothSettings& settings, std::string* why) {
    const std::vector<Instance> found = data.all(kSettingsType);
    if (found.empty()) {
        *why = "cloth settings: none in the file";
        return false;
    }
    const Instance& from = found.front();
    const auto number = [&](u32 field, f32& value) { value = from.f32At(field).value_or(value); };
    if (from.has(kGravity)) {
        settings.gravity = from.vector3(kGravity);
    }
    if (from.has(kWind)) {
        settings.wind = from.vector3(kWind);
    }
    number(kWarpStiffness, settings.warpStiffness);
    number(kWeftStiffness, settings.weftStiffness);
    number(kShearStiffness, settings.shearStiffness);
    number(kBendStiffness, settings.bendStiffness);
    number(kTetherStiffness, settings.tetherStiffness);
    number(kAttachStiffness, settings.attachStiffness);
    number(kAttachScale, settings.attachScale);
    number(kAttachExponent, settings.attachExponent);
    number(kFrameInertia, settings.frameInertia);
    number(kParentInertia, settings.parentInertia);
    number(kImpulseScale, settings.impulseScale);
    number(kImpulseLimit, settings.impulseLimit);
    number(kWindGain, settings.windGain);
    number(kAirResistance, settings.airResistance);
    number(kLift, settings.lift);
    number(kDamping, settings.damping);
    number(kPullFrequency, settings.pullFrequency);
    number(kPullDamping, settings.pullDamping);
    settings.iterations = from.u32At(kIterations).value_or(settings.iterations);
    settings.bendByCentroid = from.u8At(kBendModel).value_or(1) == 1;
    settings.capsuleMode = from.u8At(kCapsuleMode).value_or(settings.capsuleMode);
    settings.collides = from.u8At(kCollides).value_or(1) != 0;
    return true;
}

} // namespace whiteout::models::ow::detail
