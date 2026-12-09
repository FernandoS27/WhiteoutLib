// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// A Diablo IV animation (`.ani`): its permutations, their timing and
/// blending, and the curves of `Anim_SampleBonePRS`, decoded on first use.

#include <whiteout/sno/d4/common.h>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace whiteout::sno {
struct SnoFile;
}

namespace whiteout::sno::d4 {

class Game;

/// One bone's curve blobs (`ptKeysComp`), empty when the bone has none.
struct BoneCurves {
    std::span<const u8> translation, rotation, scale;
};

struct Permutation {
    u32 id = 0;
    /// 0x10 side, 0x20 never twice, 0x40 slerp rotations, 0x1000 absent = continue to the next.
    u32 flags = 0;
    f32 fps = 30.f;
    f32 blendTime = 0.f; ///< `dwBlendTime`, seconds
    f32 blendOutTime = 0.f;
    i32 blendCurve = 0; ///< 0 linear, 1 quadratic in-out, 2 cubic, 3 exponential
    u32 weight = 0;
    Range speed; ///< base + rand·spread
    /// `unk_536659a`: this permutation following itself does not blend.
    bool noRestartBlend = false;
    i32 boneCount = 0;
    u32 phaseName = 0;
    i32 phasePlaybackMode = 0;
    i32 keyframeCount = 0;
    u8 group = 0;
    i32 effectGroup = -1;
    bool effectGroupUntracked = false;
    HardpointLink hardpointLink;
    Vector3f avgVelocity{0.f, 0.f, 0.f}; ///< m/s; clips play in place
    Prs initialOffset;
    std::vector<u32> boneHashes; ///< Bind against Bone::hash
    std::vector<Vector3f> nonlinearOffset; ///< Per keyframe, the cumulative root offset
    std::vector<f32> facingYaw;            ///< Per keyframe, the cumulative yaw
    std::vector<f32> rootScale;
    std::vector<BoneCurves> curves; ///< By bone, beside boneHashes
    /// The payload has scale curves (one per bone). Without them every bone's
    /// scale is (1, 1, 1); with them a bone with no curve blends (1, 1, 1) with
    /// itself across the clip, as the game does.
    bool scaleTable = false;

    /// (keyframes − 1) / fps.
    f32 duration() const {
        return keyframeCount > 1 && fps > 0.f ? static_cast<f32>(keyframeCount - 1) / fps : 0.f;
    }
};

/// One decoded curve: key frames and their values. Rotations are unit
/// quaternions (x, y, z, w); translation and scale are (x, y, z, 0).
struct AnimCurve {
    std::vector<u32> frames;
    std::vector<Vector4f> values;
    /// The index width w the frames are stored at: the bracket's step-back
    /// test reads a byte of them.
    u8 width = 1;
};

struct DecodedCurves {
    std::vector<AnimCurve> translation, rotation, scale; ///< By bone
};

/// A bone's local transform at a time, as `Anim_SampleBonePRS` writes it for
/// every bone the clip binds, and which channels have a curve. A bone with no
/// rotation curve samples the identity (the game null-checks the curve); with
/// no scale curve, (1, 1, 1).
struct SampledBone {
    Prs prs;
    bool hasRotation = false, hasTranslation = false, hasScale = false;
};

struct Animation {
    std::shared_ptr<const SnoFile> file; ///< Holds the curve bytes
    i32 snoId = -1;
    u32 flags = 0;
    i32 playbackMode = 0;   ///< 0 once, 2 loop
    i32 selectionOrder = 0; ///< 0 weighted random, 1 round robin, 2 by phase name
    bool alternates = false;
    /// `unk_ba85a8e`: this animation following itself does not blend.
    bool noReplayBlend = false;
    i32 appearance = -1;
    std::vector<Permutation> permutations;
    std::vector<i32> permutationIndices;
    bool hasPermutationGroups = false;

    /// Decode a permutation's curves, once; later calls share the result.
    /// Null, with an issue, when a curve runs past its blob.
    std::shared_ptr<const DecodedCurves> curves(size_t permutation,
                                                std::vector<std::string>* issues = nullptr) const;

    struct Cache;
    std::shared_ptr<Cache> cache; ///< Shared by copies
};

std::optional<Animation> readAnimation(const Game& game, std::shared_ptr<const SnoFile> file,
                                       std::vector<std::string>* issues = nullptr);

/// Decode one permutation's curves (`AnimTransCurve_InitHeader` and the key
/// decoders): nullopt, with an issue, when a curve runs past its blob or a
/// value width is unknown.
std::optional<DecodedCurves> decodeCurves(const Permutation& perm, std::vector<std::string>* issues = nullptr);

/// The frame `Anim_SamplePermutationPose` samples at `time` seconds (time·fps)
/// and the key it brackets with: the frame's ceiling.
struct FrameTarget {
    f32 frame = 0.f;
    i32 target = 0;
};
FrameTarget frameAt(const Permutation& perm, f32 time);

/// Sample every bone at `time` seconds as `Anim_SampleBonePRS` does, each
/// channel from a fresh cache: rotations nlerp (slerp with flag 0x40), scale
/// clamped to 0.01..100. `out` gets one entry per bone. Bit for bit the game's
/// (`d4_anim_codec_test`), but where a slerp reaches the C library's sines.
void samplePermutation(const Permutation& perm, const DecodedCurves& curves, f32 time,
                       std::vector<SampledBone>& out);

/// `Anim_BlendCurveWeight`: a switch's weight at progress `x` (clamped to
/// [0, 1]) under `eBlendCurve` 0 linear, 1 quadratic in-out, 2 cubic in-out,
/// 3 exponential in-out (any other value is linear).
f32 blendCurveWeight(f32 x, i32 curve);

/// `PRS_Lerp_q`: a switch's pose, `from` (the frozen last output) toward `to`
/// at weight `t`: `Quat_Slerp` on the rotation, (to − from)·t + from on the rest.
Prs blendPrs(const Prs& from, const Prs& to, f32 t);

/// A bone's world under its parent's, as `Skeleton_BuildWorldPose_q` builds it
/// with `PRS_Compose_q`: the parent's largest scale stands for all three, and
/// the result's scale is clamped to 0.01..100. A root's world is its local.
Prs composeWorld(const Prs& parentWorld, const Prs& local);

/// The one scale the game skins a bone by: its world's largest. Its skin matrix
/// is the world's rotation and translation at this scale, then the bind's inverse.
f32 skinScale(const Prs& world);

} // namespace whiteout::sno::d4
