// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// The curve codec of `Anim_SampleBonePRS` (3.3.0 0x140F659F0),
// `AnimTransCurve_InitHeader` (0x140F65570) and `AnimCurve_FindKeyBracket`
// (0x140F65850). Index width w: 1 below 256 keyframes, 2 below 65,536, else 4.
// - Rotation: [count:w][frames: w·count], keys from (w·(count+1)+1) & ~1 as
//   4 × i16/32767, normalised.
// - Scale: [count:w][elem:u8], frames from 2w, values from alignUp(2w + w·count, elem).
// - Translation: as scale, but with count > 1 a base f32×3 at (w+4) & ~3 and
//   the frames after it; a key is its value plus the base.
// - Value width elem: 1 → u8/127 − 1, 2 → u16/32767 − 1, 4 → f32.
//
// Sampling is the game's, operation for operation, so it matches the oracle's
// goldens (tools/d4_oracle) bit for bit: the reciprocals are multiplied, the
// lerp is a·v1 + (1 − a)·v0, and the sums group as the game's do. CMake builds
// this file with -ffp-contract=off, since a fused multiply-add rounds once
// where the game rounds twice. Each sample is a channel's first, with fresh
// caches; the game's cached bracket can sit on the other side of a key at
// exactly that key's frame.

#include "view_util.h"

#include <whiteout/sno/d4/animation.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace whiteout::sno::d4 {

namespace {

// The game's constants, by bit pattern.
const f32 kInv32767 = std::bit_cast<f32>(0x38000100u); // 1/32767
const f32 kInv127 = std::bit_cast<f32>(0x3C010204u);   // 1/127
const f32 kEpsilon = std::bit_cast<f32>(0x34000000u);  // FLT_EPSILON
const f32 kScaleMin = std::bit_cast<f32>(0x3C23D70Au); // 0.01
const f32 kSlerpNlerp = std::bit_cast<f32>(0x3F733333u); // 0.95
const f32 kPi = std::bit_cast<f32>(0x40490FDBu);

struct Blob {
    std::span<const u8> b;
    bool ok = true;

    u32 index(size_t off, u32 w) {
        if (off + w > b.size()) {
            ok = false;
            return 0;
        }
        u32 v = 0;
        std::memcpy(&v, b.data() + off, w);
        return v;
    }
    template <typename T>
    T load(size_t off) {
        T v{};
        if (off + sizeof(T) > b.size())
            ok = false;
        else
            std::memcpy(&v, b.data() + off, sizeof(T));
        return v;
    }
};

u32 widthFor(i32 keyframes) {
    return keyframes < 256 ? 1u : keyframes < 65536 ? 2u : 4u;
}

size_t alignUp(size_t x, size_t a) {
    return (x + a - 1) & ~(a - 1);
}

f32 dequant(Blob& blob, size_t off, u32 elem) {
    switch (elem) {
    case 1:
        return static_cast<f32>(blob.load<u8>(off)) * kInv127 - 1.f;
    case 2:
        return static_cast<f32>(blob.load<u16>(off)) * kInv32767 - 1.f;
    default:
        return blob.load<f32>(off);
    }
}

bool readFrames(Blob& blob, size_t at, u32 w, u32 n, AnimCurve& out) {
    out.width = static_cast<u8>(w);
    out.frames.resize(n);
    for (u32 i = 0; i < n; ++i)
        out.frames[i] = blob.index(at + static_cast<size_t>(w) * i, w);
    return blob.ok;
}

/// A rotation key as the sampler loads it: i16·(1/32767), times one over its length.
Vector4f rotationKey(i16 x, i16 y, i16 z, i16 w) {
    Vector4f q{static_cast<f32>(x) * kInv32767, static_cast<f32>(y) * kInv32767, static_cast<f32>(z) * kInv32767,
               static_cast<f32>(w) * kInv32767};
    f32 const r = 1.f / std::sqrt((q.w * q.w + q.z * q.z) + (q.x * q.x + q.y * q.y));
    return {q.x * r, q.y * r, q.z * r, q.w * r};
}

std::optional<AnimCurve> decodeRotation(std::span<const u8> bytes, u32 w) {
    AnimCurve out;
    out.width = static_cast<u8>(w);
    if (bytes.empty())
        return out;
    Blob blob{bytes};
    u32 const n = blob.index(0, w);
    if (!readFrames(blob, w, w, n, out))
        return std::nullopt;
    size_t const keys = (static_cast<size_t>(w) * (n + 1) + 1) & ~size_t{1};
    out.values.resize(n);
    for (u32 i = 0; i < n; ++i) {
        size_t const at = keys + 8 * static_cast<size_t>(i);
        out.values[i] = rotationKey(blob.load<i16>(at), blob.load<i16>(at + 2), blob.load<i16>(at + 4),
                                    blob.load<i16>(at + 6));
    }
    return blob.ok ? std::optional(out) : std::nullopt;
}

std::optional<AnimCurve> decodeVector(std::span<const u8> bytes, u32 w, bool translation) {
    AnimCurve out;
    out.width = static_cast<u8>(w);
    if (bytes.empty())
        return out;
    Blob blob{bytes};
    u32 const n = blob.index(0, w);
    u32 const elem = blob.load<u8>(w);
    if (elem != 1 && elem != 2 && elem != 4)
        return std::nullopt;
    Vector3f base{0.f, 0.f, 0.f};
    size_t frames = 2 * static_cast<size_t>(w);
    if (translation && n > 1) {
        size_t const at = (w + 4) & ~size_t{3};
        base = {blob.load<f32>(at), blob.load<f32>(at + 4), blob.load<f32>(at + 8)};
        frames = at + 12;
    }
    if (!readFrames(blob, frames, w, n, out))
        return std::nullopt;
    size_t const values = alignUp(frames + static_cast<size_t>(w) * n, elem);
    out.values.resize(n);
    for (u32 i = 0; i < n; ++i) {
        size_t const at = values + static_cast<size_t>(3) * elem * i;
        // A translation key adds its base even when the base is 0 (-0 + 0 is +0).
        Vector4f& v = out.values[i];
        v = {dequant(blob, at, elem), dequant(blob, at + elem, elem), dequant(blob, at + 2 * elem, elem), 0.f};
        if (translation)
            v = {v.x + base.x, v.y + base.y, v.z + base.z, 0.f};
    }
    return blob.ok ? std::optional(out) : std::nullopt;
}

struct Bracket {
    i32 i0 = -1, i1 = -1;
    i32 f0 = 0, f1 = 0;
    bool found = false;
};

/// Byte @p k of the frame array as the file stores it.
u32 frameByte(const AnimCurve& c, size_t k) {
    size_t const w = c.width ? c.width : 1;
    return (c.frames[k / w] >> (8 * (k % w))) & 0xFFu;
}

/// `AnimCurve_FindKeyBracket` from a fresh cache. With no keys it finds none and
/// spans the clip; with one, key 0 spans it.
Bracket findKeyBracket(const AnimCurve& c, i32 keyframes, i32 target) {
    i32 const n = static_cast<i32>(c.frames.size());
    if (n == 0)
        return {-1, -1, 0, keyframes - 1, false};
    if (n == 1)
        return {0, 0, 0, keyframes - 1, true};
    i32 j = 1;
    while (j < n - 1 && static_cast<i32>(c.frames[static_cast<size_t>(j)]) < target)
        ++j;
    // A repeated key steps back one. The game tests the byte at frames + j − 2
    // whatever the index width, so at w 2 and 4 that is part of a frame.
    if (j > 1 && static_cast<i32>(frameByte(c, static_cast<size_t>(j - 2))) == target - 1)
        --j;
    return {j - 1, j, static_cast<i32>(c.frames[static_cast<size_t>(j - 1)]),
            static_cast<i32>(c.frames[static_cast<size_t>(j)]), true};
}

f32 alphaOf(const Bracket& b, f32 frame) {
    i32 const span = b.f1 - b.f0;
    f32 const inv = span != 0 ? 1.f / static_cast<f32>(span) : 0.f;
    return (frame - static_cast<f32>(b.f0)) * inv;
}

Vector4f lerp(const Vector4f& v0, const Vector4f& v1, f32 a) {
    f32 const b = 1.f - a;
    return {a * v1.x + b * v0.x, a * v1.y + b * v0.y, a * v1.z + b * v0.z, a * v1.w + b * v0.w};
}

/// `Math_AcosApprox` (0x1419B90A0): a cubic in x times sqrt(1 − x), x clamped to [0, 1].
f32 acosApprox(f32 x) {
    f32 const c = x >= 0.f ? (x < 1.f ? x : 1.f) : 0.f;
    f32 const s = std::sqrt(1.f - c);
    f32 p = std::bit_cast<f32>(0x3D981627u) - c * std::bit_cast<f32>(0x3C996E30u);
    p = p * c - std::bit_cast<f32>(0x3E593484u);
    p = p * c + std::bit_cast<f32>(0x3FC90DA4u);
    return s * p;
}

Quaternion asQuat(const Vector4f& v) {
    return {v.x, v.y, v.z, v.w};
}

/// The nlerp Quat_Slerp falls back on (0x1407D0BA0): q1 flipped to q0's side,
/// (q1 − q0)·t + q0, normalised without an epsilon.
Quaternion nlerpShortest(const Vector4f& q0, const Vector4f& q1, f32 t) {
    f32 const dot = (q1.w * q0.w + q1.z * q0.z) + (q1.x * q0.x + q1.y * q0.y);
    Vector4f const b = dot >= 0.f ? q1 : Vector4f{-q1.x, -q1.y, -q1.z, -q1.w};
    Vector4f const r{(b.x - q0.x) * t + q0.x, (b.y - q0.y) * t + q0.y, (b.z - q0.z) * t + q0.z,
                     (b.w - q0.w) * t + q0.w};
    f32 const inv = 1.f / std::sqrt((r.w * r.w + r.z * r.z) + (r.y * r.y + r.x * r.x));
    return {r.x * inv, r.y * inv, r.z * inv, r.w * inv};
}

/// `Quat_Slerp` (0x1407D0D10). The sines are the C library's, so a sample that
/// reaches them agrees with the game to a few ulps, not bit for bit.
Quaternion quatSlerp(const Vector4f& q0, const Vector4f& q1, f32 t) {
    f32 dot = (q0.y * q1.y + q1.x * q0.x) + (q0.w * q1.w + q0.z * q1.z);
    Vector4f a = q0;
    if (!(dot >= 0.f)) {
        a = {-q0.x, -q0.y, -q0.z, -q0.w};
        dot = -dot;
    }
    if (dot >= kSlerpNlerp)
        return nlerpShortest(q0, q1, t);
    f32 const theta = dot >= 0.f ? acosApprox(dot) : kPi - acosApprox(-dot);
    f32 const inv = 1.f / std::sin(theta);
    f32 const wa = std::sin((1.f - t) * theta) * inv;
    f32 const wb = std::sin(theta * t) * inv;
    return {q1.x * wb + a.x * wa, wb * q1.y + a.y * wa, wb * q1.z + a.z * wa, wb * q1.w + a.w * wa};
}

Quaternion sampleRotation(const AnimCurve& c, i32 keyframes, f32 frame, i32 target, bool slerp) {
    Bracket const br = findKeyBracket(c, keyframes, target);
    // No curve samples the key (0, 0, 0, 32767), loaded as any key is.
    static const Vector4f kNone = rotationKey(0, 0, 0, 32767);
    Vector4f const q0 = br.found ? c.values[static_cast<size_t>(br.i0)] : kNone;
    Vector4f const q1 = br.found ? c.values[static_cast<size_t>(br.i1)] : kNone;
    if (c.frames.size() == 1)
        return asQuat(q0);
    f32 const a = alphaOf(br, frame);
    if (slerp)
        return quatSlerp(q0, q1, a);
    Vector4f const q = lerp(q0, q1, a);
    f32 const len2 = (q.x * q.x + q.y * q.y) + (q.w * q.w + q.z * q.z);
    if (!(len2 >= kEpsilon))
        return {0.f, 0.f, 0.f, 1.f};
    f32 const r = 1.f / std::sqrt(len2);
    return {q.x * r, q.y * r, q.z * r, q.w * r};
}

Vector3f sampleTranslation(const AnimCurve& c, i32 keyframes, f32 frame, i32 target) {
    Bracket const br = findKeyBracket(c, keyframes, target);
    if (!br.found)
        return {0.f, 0.f, 0.f}; // The game would read before the blob; no shipped curve is empty.
    const Vector4f& v0 = c.values[static_cast<size_t>(br.i0)];
    if (c.frames.size() == 1)
        return {v0.x, v0.y, v0.z};
    Vector4f const v = lerp(v0, c.values[static_cast<size_t>(br.i1)], alphaOf(br, frame));
    return {v.x, v.y, v.z};
}

f32 clampScale(f32 v) {
    return v >= kScaleMin ? (v < 100.f ? v : 100.f) : kScaleMin;
}

/// A permutation with a scale table blends (1, 1, 1) with itself for a bone
/// without a curve, across the whole clip; a one-key curve is not clamped.
Vector3f sampleScale(const AnimCurve& c, i32 keyframes, f32 frame, i32 target) {
    Bracket const br = findKeyBracket(c, keyframes, target);
    static const Vector4f kOne{1.f, 1.f, 1.f, 0.f};
    Vector4f const s0 = br.found ? c.values[static_cast<size_t>(br.i0)] : kOne;
    Vector4f const s1 = br.found ? c.values[static_cast<size_t>(br.i1)] : kOne;
    if (c.frames.size() == 1)
        return {s0.x, s0.y, s0.z};
    f32 const a = alphaOf(br, frame);
    f32 const b = 1.f - a;
    return {clampScale(b * s0.x + a * s1.x), clampScale(b * s0.y + a * s1.y), clampScale(b * s0.z + a * s1.z)};
}

} // namespace

std::optional<DecodedCurves> decodeCurves(const Permutation& perm, std::vector<std::string>* issueList) {
    views::Issues issues(issueList);
    u32 const w = widthFor(perm.keyframeCount);
    DecodedCurves out;
    out.translation.resize(perm.curves.size());
    out.rotation.resize(perm.curves.size());
    out.scale.resize(perm.curves.size());
    for (size_t b = 0; b < perm.curves.size(); ++b) {
        auto t = decodeVector(perm.curves[b].translation, w, true);
        auto r = decodeRotation(perm.curves[b].rotation, w);
        auto s = decodeVector(perm.curves[b].scale, w, false);
        if (!t || !r || !s) {
            issues.add("permutation " + std::to_string(perm.id) + ": bone " + std::to_string(b) +
                       "'s curve runs past its blob or has an unknown value width");
            return std::nullopt;
        }
        out.translation[b] = std::move(*t);
        out.rotation[b] = std::move(*r);
        out.scale[b] = std::move(*s);
    }
    return out;
}

FrameTarget frameAt(const Permutation& perm, f32 time) {
    // Anim_SamplePermutationPose: frame = time·fps; the target is its truncation,
    // plus one when the frame lies above it.
    f32 const frame = time * perm.fps;
    i32 target = static_cast<i32>(frame);
    if (frame > std::trunc(frame))
        ++target;
    return {frame, target};
}

void samplePermutation(const Permutation& perm, const DecodedCurves& curves, f32 time,
                       std::vector<SampledBone>& out) {
    FrameTarget const ft = frameAt(perm, time);
    bool const slerp = (perm.flags & 0x40u) != 0;
    out.assign(curves.rotation.size(), SampledBone{});
    for (size_t b = 0; b < out.size(); ++b) {
        SampledBone& s = out[b];
        s.hasRotation = !curves.rotation[b].frames.empty();
        s.hasTranslation = !curves.translation[b].frames.empty();
        s.hasScale = perm.scaleTable && b < curves.scale.size() && !curves.scale[b].frames.empty();
        s.prs.q = sampleRotation(curves.rotation[b], perm.keyframeCount, ft.frame, ft.target, slerp);
        s.prs.translation = sampleTranslation(curves.translation[b], perm.keyframeCount, ft.frame, ft.target);
        s.prs.scale = perm.scaleTable ? sampleScale(curves.scale[b], perm.keyframeCount, ft.frame, ft.target)
                                      : Vector3f{1.f, 1.f, 1.f};
    }
}

f32 blendCurveWeight(f32 x, i32 curve) {
    // Anim_BlendCurveWeight (0x140F64870): x clamped to [0, 1], then in-out
    // halves over t = 2x. Exponential calls the C library's powf.
    f32 const v = x >= 0.f ? (x < 1.f ? x : 1.f) : 0.f;
    switch (curve) {
    case 1: {
        f32 const t = v + v;
        f32 const r = t >= 1.f ? 1.f - (t - 1.f) * (t - 3.f) : t * t;
        return r * 0.5f;
    }
    case 2: {
        f32 const t = v + v;
        if (t >= 1.f) {
            f32 const u = t - 2.f;
            return u * u * (u * 0.5f) + 1.f;
        }
        return t * v * t;
    }
    case 3: {
        if (v == 0.f)
            return 0.f;
        if (v == 1.f)
            return 1.f;
        f32 const t = v + v;
        f32 const u = t - 1.f;
        if (t >= 1.f)
            return (2.f - std::pow(2.f, u * -10.f)) * 0.5f;
        return std::pow(2.f, u * 10.f) * 0.5f;
    }
    default:
        return v;
    }
}

namespace {

Vector4f asVec(const Quaternion& q) {
    return {q.x, q.y, q.z, q.w};
}

/// maxss: the first unless the second is larger.
f32 maxss(f32 a, f32 b) {
    return a > b ? a : b;
}

f32 largestScale(const Prs& p) {
    return maxss(maxss(p.scale.y, p.scale.x), p.scale.z);
}

/// `Quat_RotateVector_q` (0x14067EC00): v + 2·q×(w·v + q×v).
Vector3f rotateVector(const Quaternion& q, const Vector3f& v) {
    f32 const a = (v.z * q.y - v.y * q.z) + v.x * q.w;
    f32 const b = (v.x * q.z - v.z * q.x) + v.y * q.w;
    f32 const c = (v.y * q.x - v.x * q.y) + v.z * q.w;
    f32 const x = c * q.y - b * q.z;
    f32 const y = a * q.z - c * q.x;
    f32 const z = b * q.x - a * q.y;
    return {(x + x) + v.x, (y + y) + v.y, (z + z) + v.z};
}

/// `Quat_Mul_q` (0x1407D0F20): the Hamilton product a·b.
Quaternion quatMul(const Quaternion& a, const Quaternion& b) {
    return {((a.x * b.w + b.x * a.w) + a.y * b.z) - a.z * b.y, ((b.y * a.w - b.z * a.x) + a.y * b.w) + a.z * b.x,
            ((b.y * a.x + b.z * a.w) - a.y * b.x) + a.z * b.w, ((b.w * a.w - a.x * b.x) - b.y * a.y) - a.z * b.z};
}

} // namespace

Prs blendPrs(const Prs& from, const Prs& to, f32 t) {
    // PRS_Lerp_q (0x1419B8340).
    const auto mix = [t](const Vector3f& a, const Vector3f& b) {
        return Vector3f{(b.x - a.x) * t + a.x, (b.y - a.y) * t + a.y, (b.z - a.z) * t + a.z};
    };
    Prs out;
    out.q = quatSlerp(asVec(from.q), asVec(to.q), t);
    out.translation = mix(from.translation, to.translation);
    out.scale = mix(from.scale, to.scale);
    return out;
}

Prs composeWorld(const Prs& parentWorld, const Prs& local) {
    // PRS_Compose_q (0x1407CF670), its parent's scale one number.
    f32 const s = largestScale(parentWorld);
    Vector3f const r = rotateVector(parentWorld.q, {s * local.translation.x, s * local.translation.y,
                                                    s * local.translation.z});
    Prs out;
    out.translation = {r.x + parentWorld.translation.x, r.y + parentWorld.translation.y,
                       r.z + parentWorld.translation.z};
    out.q = quatMul(parentWorld.q, local.q);
    out.scale = {clampScale(s * local.scale.x), clampScale(s * local.scale.y), clampScale(s * local.scale.z)};
    return out;
}

f32 skinScale(const Prs& world) {
    return largestScale(world);
}

} // namespace whiteout::sno::d4
