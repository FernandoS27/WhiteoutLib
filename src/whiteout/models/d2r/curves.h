// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Animation curves as D2R.exe decodes and samples them, ported bit for bit: the
/// 19 formats of its curve table (0x1419BD180), the evaluator (sub_140E1B3C0)
/// with its knot window (sub_140E1DAC0) and B-spline samplers (sub_140E1A090),
/// and the transform track sampler (sub_140E1BDA0). The goldens in
/// tests/data/d2r/curve_golden.json were recorded from those functions.

#include <string>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/d2r/skeleton.h>

namespace whiteout::models::d2r::detail {

class GrannyFile;

/// The formats in the order of D2R.exe's table; a curve's first byte indexes it.
enum class CurveFormat : u8 {
    DaKeyframes32f,
    DaK32fC32f,
    DaIdentity,
    DaConstant32f,
    D3Constant32f,
    D4Constant32f,
    DaK16uC16u,
    DaK8uC8u,
    D4nK16uC15u,
    D4nK8uC7u,
    D3K16uC16u,
    D3K8uC8u,
    D9I1K16uC16u,
    D9I3K16uC16u,
    D9I1K8uC8u,
    D9I3K8uC8u,
    D3I1K32fC32f,
    D3I1K16uC16u,
    D3I1K8uC8u,
};
inline constexpr u32 kCurveFormatCount = 19;

std::string_view curveFormatName(u32 format);

/// A curve unpacked once. `knots` and `controls` hold what the format's
/// ExtractKnotValues gives for every knot; FindKnot searches the knots as
/// stored, so quantized ones are kept too.
struct Curve {
    CurveFormat format = CurveFormat::DaIdentity;
    u8 degree = 0;
    i32 dimension = 0; ///< The table's Dimension callback.
    i32 knotCount = 0; ///< The table's KnotCount callback.
    /// DaK32fC32f's two array counts, which the evaluator's shortcuts test.
    i32 storedKnots = 0;
    i32 storedControls = 0;
    /// How FindKnot compares: 0 knots by float bits, 1 bytes, 2 u16s; `timeScale`
    /// takes a time to the stored scale.
    u8 knotWidth = 0;
    f32 timeScale = 0.0f;
    std::vector<u16> storedKnotValues;
    std::vector<f32> knots;
    std::vector<f32> controls; ///< knotCount * dimension
};

/// Reads the curve whose variant reference is at `slot`. Fails for a format or
/// degree D2R does not sample, or data that runs out of the file.
bool decodeCurve(const GrannyFile& file, u64 slot, Curve& out, std::string* error);

/// The table's FindKnot: the first knot after `t`, or the last.
i32 findKnot(const Curve& curve, f32 t);

/// The table's ExtractKnotValues for `count` knots from `first`. A knot outside
/// the curve gives zeros, where D2R.exe would read past its buffers.
void extractKnotValues(const Curve& curve, i32 first, i32 count, f32* knots, f32* controls,
                       const f32* identity);

/// What D2R.exe passes the evaluator for one sample (sub_140DFED50 builds it).
struct SampleParams {
    f32 time = 0.0f;
    f32 duration = 0.0f;
    bool underflowLoop = false; ///< The curve wraps before its first knot.
    bool overflowLoop = false;  ///< ... and after its last.
    i32 frameIndex = 0;
};

/// A clip's sample at `seconds`, clamped to the clip, the way D2R.exe's control
/// builds it; `looping` is an endlessly looping control.
SampleParams sampleParams(f32 duration, f32 timeStep, f32 seconds, bool looping);

/// sub_140E1B3C0: the curve's value at `params.time` into `dimension` floats.
void evaluateCurve(const SampleParams& params, i32 dimension, const Curve& curve, f32* result,
                   const f32* identity, bool normalize);

/// How a bound track uses each curve (sub_140E16880).
enum class ChannelMode : u8 { Identity = 0, Constant = 1, Keyframed = 2, General = 3 };

ChannelMode channelMode(const Curve& curve);

/// A transform track's three curves, unpacked, with what binding works out.
struct TrackCurves {
    Curve position, orientation, scaleShear;
    ChannelMode positionMode = ChannelMode::Identity;
    ChannelMode orientationMode = ChannelMode::Identity;
    ChannelMode scaleShearMode = ChannelMode::Identity;
    BoneTransform constant; ///< Knot 0 of each channel, orientation normalised (sub_140E1C2D0).
};

/// Reads the 60-byte transform track at `track`.
bool decodeTrack(const GrannyFile& file, u64 track, TrackCurves& out, std::string* error);

/// sub_140E1BDA0: one transform track's sample.
void sampleTrack(const SampleParams& params, const TrackCurves& track, BoneTransform& out);

} // namespace whiteout::models::d2r::detail
