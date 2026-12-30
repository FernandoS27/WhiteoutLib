// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/**
 * @file quantize.cpp
 * @brief Wu's optimal color quantization -- implementation
 *
 * Reference: Xiaolin Wu, "Efficient Statistical Computations for Optimal
 * Color Quantization", Graphics Gems II, 1991.
 *
 * Overview of the algorithm:
 *   1. Build a 33x33x33 3D histogram by quantizing each pixel's RGB to 5 bits
 *      (indices 1-32; index 0 is reserved for prefix-sum sentinels).
 *   2. Compute 3D prefix sums of weight, R/G/B first moments, and the second
 *      moment (R^2+G^2+B^2) over the histogram.
 *   3. Start with a single box covering [1,32]^3.
 *   4. Repeatedly find the box with the largest weighted variance and cut it
 *      along the axis/plane that maximally reduces total variance, until the
 *      desired number of boxes (palette entries) is reached.
 *   5. Each box's weighted-mean color becomes its palette entry.
 *   6. A dim picture fills few 5-bit bins, and runs out of boxes to cut long
 *      before it runs out of colors: the entries left go to the colors furthest
 *      from the palette, by how much of the picture they cover.
 *
 * Parallelism strategy:
 *   All parallel work is expressed as a flat DAG of timeline-semaphore-linked
 *   tasks.  No task ever submits sub-tasks and waits -- every fan-out and
 *   serial step is a direct top-level DAG node.  Iterative algorithms
 *   (K-means, dither refine) pre-submit all iteration nodes at once; early
 *   termination is handled via a shared atomic convergence flag that makes
 *   subsequent nodes into cheap no-ops.
 *
 * Performance notes:
 *   - Palette nearest-neighbor search uses SoA (Structure-of-Arrays) layout
 *     with f32 CIELAB components (LabPalette).  The two-pass design (compute
 *     all distances, then argmin) has no loop-carried dependencies in the
 *     first pass, enabling wide SIMD auto-vectorization (8-wide with AVX2).
 *   - K-means runs over the distinct colors, each weighed by its pixels.
 *   - Lab values use f32 (12 bytes vs 24), halving cache pressure
 *     and doubling the effective SIMD throughput.
 */

#include "quantize.h"

#include "blue_noise.h"

#include <whiteout/interfaces.h>
#include <whiteout/utils/task_chain.h>
#include <whiteout/vector_types.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <numeric>
#include <span>

namespace whiteout::textures::wu {

namespace {

// ============================================================================
// Constants
// ============================================================================

constexpr i32 HIST_SIZE = 33;
constexpr u32 HIST_TOTAL = HIST_SIZE * HIST_SIZE * HIST_SIZE; // 35 937
constexpr i32 QUANT_SHIFT = 3; // 8-bit -> 5-bit: >> 3 gives 0-31, +1 -> 1-32

using MomentArray = std::array<f64, HIST_TOTAL>;

// ============================================================================
// CIELAB perceptual color type  (f32 for cache efficiency + wider SIMD)
// ============================================================================

struct Lab {
    f32 L, a, b;
};

/// Squared CIELAB distance.
inline f32 dist_sq(const Lab& x, const Lab& y) {
    const f32 dL = x.L - y.L, da = x.a - y.a, db = x.b - y.b;
    return dL * dL + da * da + db * db;
}

// ============================================================================
// sRGB / CIELAB conversion  (internal math in f64, stored as f32)
// ============================================================================

inline f64 srgb_to_linear(f64 c) {
    c /= 255.0;
    return (c <= 0.04045) ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

inline f64 xyz_to_lab_f(f64 t) {
    constexpr f64 delta = 6.0 / 29.0;
    constexpr f64 delta2 = delta * delta;
    constexpr f64 delta3 = delta * delta * delta;
    return (t > delta3) ? std::cbrt(t) : (t / (3.0 * delta2)) + (4.0 / 29.0);
}

/// Convert linear RGB [0,1] to CIELAB (D65).  Internal f64, result f32.
inline Lab linear_rgb_to_lab(f64 rl, f64 gl, f64 bl) {
    const f64 x = 0.4124564 * rl + 0.3575761 * gl + 0.1804375 * bl;
    const f64 y = 0.2126729 * rl + 0.7151522 * gl + 0.0721750 * bl;
    const f64 z = 0.0193339 * rl + 0.0950227 * gl + 0.8503491 * bl;

    constexpr f64 xn = 0.95047, yn = 1.00000, zn = 1.08883;
    const f64 fx = xyz_to_lab_f(x / xn);
    const f64 fy = xyz_to_lab_f(y / yn);
    const f64 fz = xyz_to_lab_f(z / zn);

    return {static_cast<f32>(116.0 * fy - 16.0), static_cast<f32>(500.0 * (fx - fy)),
            static_cast<f32>(200.0 * (fy - fz))};
}

/// Convert RGB [0,255] to CIELAB.  @p srgb applies gamma decode when true.
inline Lab rgb_to_lab(f64 r, f64 g, f64 b, bool srgb) {
    f64 rl, gl, bl;
    if (srgb) {
        rl = srgb_to_linear(r);
        gl = srgb_to_linear(g);
        bl = srgb_to_linear(b);
    } else {
        rl = r / 255.0;
        gl = g / 255.0;
        bl = b / 255.0;
    }
    return linear_rgb_to_lab(rl, gl, bl);
}

/// Pre-computed [0,255] -> linear LUT (f32 -- sufficient for Lab precision).
struct ToLinearLut {
    std::array<f32, 256> table{};
    explicit ToLinearLut(bool srgb) {
        for (u32 i = 0; i < 256; ++i) {
            if (srgb)
                table[i] = static_cast<f32>(srgb_to_linear(static_cast<f64>(i)));
            else
                table[i] = static_cast<f32>(i) / 255.0f;
        }
    }
};

/// Fast RGB->Lab via pre-computed ->linear LUT.
inline Lab rgb_to_lab_lut(u8 r, u8 g, u8 b, const ToLinearLut& lut) {
    return linear_rgb_to_lab(lut.table[r], lut.table[g], lut.table[b]);
}

/// Read pixel @p i from RGBA8 buffer and convert to CIELAB.
inline Lab pixel_to_lab(const u8* rgba, u32 i, const ToLinearLut& lut) {
    const u32 base = i * 4;
    return rgb_to_lab_lut(rgba[base], rgba[base + 1], rgba[base + 2], lut);
}

// ============================================================================
// Bin index helpers
// ============================================================================

inline u32 idx(i32 r, i32 g, i32 b) {
    return static_cast<u32>((r * HIST_SIZE + g) * HIST_SIZE + b);
}

enum class Axis { R, G, B };

// ============================================================================
// SoA palette for vectorizable nearest-neighbor search
//
// Stores palette Lab components in three separate 64-byte-aligned arrays so
// the distance-computation loop processes contiguous f32 streams.  The two-
// pass design (compute distances, then argmin) eliminates loop-carried deps
// in the hot first pass, enabling 8-wide AVX2 auto-vectorization.
// ============================================================================

struct LabPalette {
    alignas(64) f32 L[MAX_COLORS]{};
    alignas(64) f32 a[MAX_COLORS]{};
    alignas(64) f32 b[MAX_COLORS]{};
    u32 count = 0;

    void set(u32 i, Lab lab) {
        L[i] = lab.L;
        a[i] = lab.a;
        b[i] = lab.b;
    }

    /// Two-pass nearest-neighbor search.
    /// Pass 1: compute all squared distances (no loop-carried deps).
    /// Pass 2: argmin reduction.
    u32 findNearest(Lab target) const {
        alignas(64) f32 dists[MAX_COLORS];
        const f32 tL = target.L, ta = target.a, tb = target.b;

        for (u32 c = 0; c < count; ++c) {
            const f32 dL = tL - L[c];
            const f32 da = ta - a[c];
            const f32 db = tb - b[c];
            dists[c] = dL * dL + da * da + db * db;
        }

        u32 best = 0;
        f32 bestDist = dists[0];
        for (u32 c = 1; c < count; ++c) {
            if (dists[c] < bestDist) {
                bestDist = dists[c];
                best = c;
            }
        }
        return best;
    }

    /// Squared CIELAB distance from @p target to palette entry @p i.
    f32 distSq(u32 i, Lab target) const {
        const f32 dL = target.L - L[i];
        const f32 da = target.a - a[i];
        const f32 db = target.b - b[i];
        return dL * dL + da * da + db * db;
    }
};

// ============================================================================
// Color helpers
// ============================================================================

using ColorF = Vector3d;

inline Lab colorf_to_lab(const ColorF& c, bool srgb) {
    return rgb_to_lab(c.x, c.y, c.z, srgb);
}

inline ColorF unpack_color(u32 packed) {
    return {static_cast<f64>((packed >> 16) & 0xFF), static_cast<f64>((packed >> 8) & 0xFF),
            static_cast<f64>(packed & 0xFF)};
}

inline u32 pack_color(const ColorF& c) {
    const auto ri = static_cast<u8>(std::clamp(c.x + 0.5, 0.0, 255.0));
    const auto gi = static_cast<u8>(std::clamp(c.y + 0.5, 0.0, 255.0));
    const auto bi = static_cast<u8>(std::clamp(c.z + 0.5, 0.0, 255.0));
    return (static_cast<u32>(ri) << 16) | (static_cast<u32>(gi) << 8) | static_cast<u32>(bi);
}

inline ColorF read_pixel_rgb(const u8* rgba, u32 i) {
    const u32 base = i * 4;
    return {static_cast<f64>(rgba[base]), static_cast<f64>(rgba[base + 1]),
            static_cast<f64>(rgba[base + 2])};
}

inline ColorF clamp_color(const ColorF& c) {
    return {std::clamp(c.x, 0.0, 255.0), std::clamp(c.y, 0.0, 255.0), std::clamp(c.z, 0.0, 255.0)};
}

std::vector<ColorF> unpack_palette(const std::array<u32, MAX_COLORS>& palette, u32 count) {
    std::vector<ColorF> colors(count);
    for (u32 i = 0; i < count; ++i)
        colors[i] = unpack_color(palette[i]);
    return colors;
}

void pack_palette(const ColorF* colors, u32 count, std::array<u32, MAX_COLORS>& palette) {
    for (u32 i = 0; i < count; ++i)
        palette[i] = pack_color(colors[i]);
}

/// Build a LabPalette from packed palette entries.
LabPalette make_lab_palette(const std::array<u32, MAX_COLORS>& palette, u32 count, bool srgb) {
    LabPalette pal{};
    pal.count = count;
    for (u32 i = 0; i < count; ++i) {
        const auto c = unpack_color(palette[i]);
        pal.set(i, rgb_to_lab(c.x, c.y, c.z, srgb));
    }
    return pal;
}

/// Build a LabPalette from a ColorF array.
LabPalette make_lab_palette(const ColorF* colors, u32 count, bool srgb) {
    LabPalette pal{};
    pal.count = count;
    for (u32 i = 0; i < count; ++i)
        pal.set(i, rgb_to_lab(colors[i].x, colors[i].y, colors[i].z, srgb));
    return pal;
}

/// Find the pixel with the highest min-distance to any palette entry.
u32 find_worst_error_pixel(const Lab* pixel_labs, u32 pixel_count, const LabPalette& pal) {
    f32 worst_err = -1.0f;
    u32 worst_px = 0;
    for (u32 p = 0; p < pixel_count; ++p) {
        const u32 nearest = pal.findNearest(pixel_labs[p]);
        const f32 err = pal.distSq(nearest, pixel_labs[p]);
        if (err > worst_err) {
            worst_err = err;
            worst_px = p;
        }
    }
    return worst_px;
}

// ============================================================================
// Dither helpers
// ============================================================================

struct DitherParams {
    f64 spread;
    f64 norm;
};

inline DitherParams make_dither_params(f32 strength) {
    return {static_cast<f64>(strength) * 32.0, 1.0 / static_cast<f64>(BLUE_NOISE_TOTAL - 1)};
}

inline f64 dither_offset(u32 x, u32 y, std::span<const u16, BLUE_NOISE_TOTAL> noise,
                         const DitherParams& dp) {
    const u32 nx = x % BLUE_NOISE_SIZE;
    const u32 ny = y % BLUE_NOISE_SIZE;
    return (static_cast<f64>(noise[ny * BLUE_NOISE_SIZE + nx]) * dp.norm - 0.5) * dp.spread;
}

// ============================================================================
// Stages of the quantization
// ============================================================================

/// Fewer items than this are not split.
constexpr u32 kMinItemsToSplit = 1024;

/// fn(begin, end) over the pieces of [0, count) as the chain's next stage.
template <typename Fn>
void parallel_for_chunks(u32 count, utils::TaskChain& chain, Fn&& fn) {
    chain.thenRanges(count, kMinItemsToSplit,
                     [fn = std::forward<Fn>(fn)](size_t begin, size_t end) {
                         fn(static_cast<u32>(begin), static_cast<u32>(end));
                     });
}

// ============================================================================
// Internal structures
// ============================================================================

struct Box {
    i32 r0 = 0, r1 = 0;
    i32 g0 = 0, g1 = 0;
    i32 b0 = 0, b1 = 0;
    i32 vol = 0;
};

struct Moments {
    MomentArray weight;
    MomentArray sum_r;
    MomentArray sum_g;
    MomentArray sum_b;
    MomentArray sum_sq;
};

// ============================================================================
// Step 1 -- Build histogram  (reads each pixel exactly once)
// ============================================================================

void build_histogram(const u8* rgba, u32 pixel_count, Moments& moments) {
    std::memset(&moments, 0, sizeof(Moments));
    for (u32 i = 0; i < pixel_count; ++i) {
        const u32 base = i * 4;
        const u8 r8 = rgba[base + 0];
        const u8 g8 = rgba[base + 1];
        const u8 b8 = rgba[base + 2];

        const f64 r = r8, g = g8, b = b8;
        const u32 bin =
            idx((r8 >> QUANT_SHIFT) + 1, (g8 >> QUANT_SHIFT) + 1, (b8 >> QUANT_SHIFT) + 1);

        moments.weight[bin] += 1.0;
        moments.sum_r[bin] += r;
        moments.sum_g[bin] += g;
        moments.sum_b[bin] += b;
        moments.sum_sq[bin] += r * r + g * g + b * b;
    }
}

void build_histogram_range(const u8* rgba, u32 begin, u32 end, Moments& out) {
    for (u32 i = begin; i < end; ++i) {
        const u32 base = i * 4;
        const u8 r8 = rgba[base + 0];
        const u8 g8 = rgba[base + 1];
        const u8 b8 = rgba[base + 2];

        const f64 r = r8, g = g8, b = b8;
        const u32 bin =
            idx((r8 >> QUANT_SHIFT) + 1, (g8 >> QUANT_SHIFT) + 1, (b8 >> QUANT_SHIFT) + 1);

        out.weight[bin] += 1.0;
        out.sum_r[bin] += r;
        out.sum_g[bin] += g;
        out.sum_b[bin] += b;
        out.sum_sq[bin] += r * r + g * g + b * b;
    }
}

void merge_moments(const std::vector<Moments>& sources, Moments& out) {
    std::memset(&out, 0, sizeof(Moments));
    for (const auto& src : sources) {
        for (u32 i = 0; i < HIST_TOTAL; ++i) {
            out.weight[i] += src.weight[i];
            out.sum_r[i] += src.sum_r[i];
            out.sum_g[i] += src.sum_g[i];
            out.sum_b[i] += src.sum_b[i];
            out.sum_sq[i] += src.sum_sq[i];
        }
    }
}

// ============================================================================
// Step 2 -- 3D prefix sums
// ============================================================================

void compute_cumulative_moments(Moments& moments) {
    for (i32 r = 1; r < HIST_SIZE; ++r) {
        std::array<f64, HIST_SIZE> area_weight{};
        std::array<f64, HIST_SIZE> area_sum_r{};
        std::array<f64, HIST_SIZE> area_sum_g{};
        std::array<f64, HIST_SIZE> area_sum_b{};
        std::array<f64, HIST_SIZE> area_sum_sq{};

        for (i32 g = 1; g < HIST_SIZE; ++g) {
            f64 line_weight = 0, line_sum_r = 0, line_sum_g = 0, line_sum_b = 0, line_sum_sq = 0;
            for (i32 b = 1; b < HIST_SIZE; ++b) {
                const u32 bin = idx(r, g, b);
                line_weight += moments.weight[bin];
                line_sum_r += moments.sum_r[bin];
                line_sum_g += moments.sum_g[bin];
                line_sum_b += moments.sum_b[bin];
                line_sum_sq += moments.sum_sq[bin];

                area_weight[b] += line_weight;
                area_sum_r[b] += line_sum_r;
                area_sum_g[b] += line_sum_g;
                area_sum_b[b] += line_sum_b;
                area_sum_sq[b] += line_sum_sq;

                const u32 prev = idx(r - 1, g, b);
                moments.weight[bin] = moments.weight[prev] + area_weight[b];
                moments.sum_r[bin] = moments.sum_r[prev] + area_sum_r[b];
                moments.sum_g[bin] = moments.sum_g[prev] + area_sum_g[b];
                moments.sum_b[bin] = moments.sum_b[prev] + area_sum_b[b];
                moments.sum_sq[bin] = moments.sum_sq[prev] + area_sum_sq[b];
            }
        }
    }
}

// ============================================================================
// Box volume queries (3D prefix-sum inclusion-exclusion)
// ============================================================================

inline f64 box_sum(const MomentArray& arr, const Box& box) {
    return arr[idx(box.r1, box.g1, box.b1)] - arr[idx(box.r1, box.g1, box.b0)] -
           arr[idx(box.r1, box.g0, box.b1)] + arr[idx(box.r1, box.g0, box.b0)] -
           arr[idx(box.r0, box.g1, box.b1)] + arr[idx(box.r0, box.g1, box.b0)] +
           arr[idx(box.r0, box.g0, box.b1)] - arr[idx(box.r0, box.g0, box.b0)];
}

inline f64 half_box_sum(const MomentArray& arr, const Box& box, Axis axis, i32 pos) {
    Box sub = box;
    switch (axis) {
    case Axis::R:
        sub.r1 = pos;
        break;
    case Axis::G:
        sub.g1 = pos;
        break;
    case Axis::B:
        sub.b1 = pos;
        break;
    }
    return box_sum(arr, sub);
}

// ============================================================================
// Step 3 -- Variance
// ============================================================================

f64 variance(const Moments& moments, const Box& box) {
    const f64 weight = box_sum(moments.weight, box);
    if (weight <= 0.0)
        return 0.0;
    const f64 total_r = box_sum(moments.sum_r, box);
    const f64 total_g = box_sum(moments.sum_g, box);
    const f64 total_b = box_sum(moments.sum_b, box);
    const f64 total_sq = box_sum(moments.sum_sq, box);
    return total_sq - (total_r * total_r + total_g * total_g + total_b * total_b) / weight;
}

// ============================================================================
// Step 4 -- Optimal cut plane
// ============================================================================

i32 maximize_on_axis(const Moments& moments, const Box& box, Axis axis, f64 total_weight,
                     f64 total_r, f64 total_g, f64 total_b, f64* out_max) {
    i32 lo = 0, hi = 0;
    switch (axis) {
    case Axis::R:
        lo = box.r0;
        hi = box.r1;
        break;
    case Axis::G:
        lo = box.g0;
        hi = box.g1;
        break;
    case Axis::B:
        lo = box.b0;
        hi = box.b1;
        break;
    }

    f64 best_score = 0.0;
    i32 best_pos = -1;

    for (i32 pos = lo + 1; pos < hi; ++pos) {
        const f64 lo_weight = half_box_sum(moments.weight, box, axis, pos);
        if (lo_weight <= 0.0)
            continue;
        const f64 lo_r = half_box_sum(moments.sum_r, box, axis, pos);
        const f64 lo_g = half_box_sum(moments.sum_g, box, axis, pos);
        const f64 lo_b = half_box_sum(moments.sum_b, box, axis, pos);

        const f64 hi_weight = total_weight - lo_weight;
        if (hi_weight <= 0.0)
            continue;
        const f64 hi_r = total_r - lo_r;
        const f64 hi_g = total_g - lo_g;
        const f64 hi_b = total_b - lo_b;

        const f64 score = (lo_r * lo_r + lo_g * lo_g + lo_b * lo_b) / lo_weight +
                          (hi_r * hi_r + hi_g * hi_g + hi_b * hi_b) / hi_weight;
        if (score > best_score) {
            best_score = score;
            best_pos = pos;
        }
    }
    *out_max = best_score;
    return best_pos;
}

// ============================================================================
// Step 5 -- Cut box
// ============================================================================

bool cut(const Moments& moments, Box& lower, Box& upper) {
    const f64 weight = box_sum(moments.weight, lower);
    if (weight <= 0.0)
        return false;
    const f64 total_r = box_sum(moments.sum_r, lower);
    const f64 total_g = box_sum(moments.sum_g, lower);
    const f64 total_b = box_sum(moments.sum_b, lower);

    f64 score_r = 0.0, score_g = 0.0, score_b = 0.0;
    const i32 pos_r =
        maximize_on_axis(moments, lower, Axis::R, weight, total_r, total_g, total_b, &score_r);
    const i32 pos_g =
        maximize_on_axis(moments, lower, Axis::G, weight, total_r, total_g, total_b, &score_g);
    const i32 pos_b =
        maximize_on_axis(moments, lower, Axis::B, weight, total_r, total_g, total_b, &score_b);

    Axis best_axis;
    i32 best_pos;

    if (score_r >= score_g && score_r >= score_b) {
        if (pos_r < 0)
            return false;
        best_axis = Axis::R;
        best_pos = pos_r;
    } else if (score_g >= score_r && score_g >= score_b) {
        if (pos_g < 0)
            return false;
        best_axis = Axis::G;
        best_pos = pos_g;
    } else {
        if (pos_b < 0)
            return false;
        best_axis = Axis::B;
        best_pos = pos_b;
    }

    upper = lower;
    switch (best_axis) {
    case Axis::R:
        lower.r1 = best_pos;
        upper.r0 = best_pos;
        break;
    case Axis::G:
        lower.g1 = best_pos;
        upper.g0 = best_pos;
        break;
    case Axis::B:
        lower.b1 = best_pos;
        upper.b0 = best_pos;
        break;
    }
    lower.vol = (lower.r1 - lower.r0) * (lower.g1 - lower.g0) * (lower.b1 - lower.b0);
    upper.vol = (upper.r1 - upper.r0) * (upper.g1 - upper.g0) * (upper.b1 - upper.b0);
    return true;
}

// ============================================================================
// Shared state for the async quantization pipeline
// ============================================================================

/// A color the pixels wear, and how many of them do.
struct UsedColor {
    u32 packed;
    u32 count;
    Lab lab;
};

struct QuantizeState {
    // --- Config (immutable after construction) ---
    const u8* rgba = nullptr;
    u32 pixelCount = 0;
    u32 maxColors = MAX_COLORS;
    u32 kmeansIterations = 10;
    bool srgb = false;
    bool ditherAwareEnabled = false;
    u32 ditherWidth = 0;
    u32 ditherHeight = 0;
    f32 ditherStrength = 0.0f;
    u32 ditherIterations = 5;
    u32 nThreads = 1;

    // --- Histogram ---
    std::unique_ptr<Moments> moments;
    std::vector<Moments> threadMoments;

    // --- Box splitting ---
    std::vector<Box> boxes;
    std::vector<f64> variances;
    u32 boxCount = 0;

    // --- Result ---
    std::array<u32, MAX_COLORS> palette{};
    u32 colorCount = 0;

    // --- K-means ---
    ToLinearLut lut{false};
    std::vector<UsedColor> colors; // each once: a picture has far fewer than pixels
    std::vector<u8> colorClusters;
    std::vector<ColorF> centroids;
    LabPalette centroidPal; // SoA for vectorized nearest search
    u32 kmeansWeightThreshold = 1;
    std::shared_ptr<std::atomic<bool>> kmeansConverged;

    // --- Dither refine ---
    std::vector<Lab> pixelLabs; // f32 per-pixel Labs (12 B each)
    std::vector<u8> assignments;
    std::vector<ColorF> palColors;
    std::vector<f64> ditherOffsets;
    f64 ditherPrevError = std::numeric_limits<f64>::max();
    f64 ditherLr = 1.0;
    u32 ditherStarveThreshold = 1;
    DitherParams ditherParams{};
    std::shared_ptr<std::atomic<bool>> ditherConverged;
};

// ============================================================================
// 3D Hilbert curve -- palette sorting  (Skilling's transpose algorithm)
// ============================================================================

inline u64 hilbert_xyz2d(u32 x, u32 y, u32 z, u32 order) {
    u32 coords[3] = {x, y, z};
    const u32 n = 3;
    const u32 M = 1u << (order - 1);

    for (u32 q = M; q > 1; q >>= 1) {
        const u32 p = q - 1;
        for (u32 i = 0; i < n; ++i) {
            if (coords[i] & q)
                coords[0] ^= p;
            else {
                const u32 t = (coords[0] ^ coords[i]) & p;
                coords[0] ^= t;
                coords[i] ^= t;
            }
        }
    }

    for (u32 i = 1; i < n; ++i)
        coords[i] ^= coords[i - 1];

    u32 t2 = 0;
    for (u32 q = M; q > 1; q >>= 1) {
        if (coords[n - 1] & q)
            t2 ^= q - 1;
    }
    for (u32 i = 0; i < n; ++i)
        coords[i] ^= t2;

    u64 d = 0;
    for (i32 bit = static_cast<i32>(order) - 1; bit >= 0; --bit) {
        for (u32 i = 0; i < n; ++i)
            d = (d << 1) | ((coords[i] >> bit) & 1u);
    }
    return d;
}

void sort_palette_hilbert(std::shared_ptr<QuantizeState> state) {
    const u32 colorCount = state->colorCount;
    if (colorCount <= 1)
        return;

    constexpr u32 kOrder = 8;
    std::vector<u32> order(colorCount);
    std::iota(order.begin(), order.end(), 0u);

    std::vector<u64> hilbertKeys(colorCount);
    for (u32 i = 0; i < colorCount; ++i) {
        const u32 packed = state->palette[i];
        hilbertKeys[i] =
            hilbert_xyz2d((packed >> 16) & 0xFF, (packed >> 8) & 0xFF, packed & 0xFF, kOrder);
    }

    std::sort(order.begin(), order.end(),
              [&](u32 a, u32 b) { return hilbertKeys[a] < hilbertKeys[b]; });

    std::array<u32, MAX_COLORS> newPalette{};
    for (u32 newIdx = 0; newIdx < colorCount; ++newIdx)
        newPalette[newIdx] = state->palette[order[newIdx]];
    state->palette = newPalette;
}

} // anonymous namespace

// ============================================================================
// Quantizer::Impl
// ============================================================================

struct Quantizer::Impl {
    u32 maxColors = MAX_COLORS;
    u32 kmeansIterations = 10;
    bool srgbInput = false;
    bool ditherAware = false;
    u32 ditherWidth = 0;
    u32 ditherHeight = 0;
    f32 ditherStrength = 0.0f;
    u32 ditherIterations = 5;
    interfaces::WorkerPool* pool = nullptr;
};

// ============================================================================
// Quantizer -- construction and builder methods
// ============================================================================

Quantizer::Quantizer() : m_impl(std::make_unique<Impl>()) {}
Quantizer::~Quantizer() = default;
Quantizer::Quantizer(Quantizer&&) noexcept = default;
Quantizer& Quantizer::operator=(Quantizer&&) noexcept = default;

Quantizer& Quantizer::maxColors(u32 count) {
    m_impl->maxColors = std::clamp(count, 1u, MAX_COLORS);
    return *this;
}

Quantizer& Quantizer::kmeansIterations(u32 iterations) {
    m_impl->kmeansIterations = iterations;
    return *this;
}

Quantizer& Quantizer::srgbInput(bool srgb) {
    m_impl->srgbInput = srgb;
    return *this;
}

Quantizer& Quantizer::ditherAware(u32 width, u32 height, f32 strength, u32 iterations) {
    m_impl->ditherAware = true;
    m_impl->ditherWidth = width;
    m_impl->ditherHeight = height;
    m_impl->ditherStrength = strength;
    m_impl->ditherIterations = iterations;
    return *this;
}

Quantizer& Quantizer::workerPool(interfaces::WorkerPool* pool) {
    m_impl->pool = pool;
    return *this;
}

// ============================================================================
// build_quantize_dag -- the full quantization pipeline as DAG nodes
// ============================================================================

namespace {

/// The distinct colors of the picture, their Labs still to be computed.
void gather_colors(QuantizeState& state) {
    std::vector<u32> packed(state.pixelCount);
    for (u32 p = 0; p < state.pixelCount; ++p) {
        const u8* px = state.rgba + static_cast<size_t>(p) * 4;
        packed[p] = (static_cast<u32>(px[0]) << 16) | (static_cast<u32>(px[1]) << 8) | px[2];
    }
    std::sort(packed.begin(), packed.end());
    for (size_t p = 0; p < packed.size();) {
        size_t end = p;
        while (end < packed.size() && packed[end] == packed[p])
            ++end;
        state.colors.push_back({packed[p], static_cast<u32>(end - p), {}});
        p = end;
    }
}

/// Give the entries the box splitting left over to the colors furthest from the
/// palette, weighed by the pixels that wear them.
void fill_palette(QuantizeState& state) {
    const std::vector<UsedColor>& colors = state.colors;
    if (state.colorCount >= state.maxColors || colors.empty())
        return;
    // Few enough to keep each as it is.
    if (colors.size() <= state.maxColors) {
        state.colorCount = static_cast<u32>(colors.size());
        for (u32 c = 0; c < state.colorCount; ++c)
            state.palette[c] = colors[c].packed;
        return;
    }
    const auto pal = make_lab_palette(state.palette, state.colorCount, state.srgb);
    std::vector<f32> errors(colors.size());
    for (size_t i = 0; i < colors.size(); ++i)
        errors[i] = pal.distSq(pal.findNearest(colors[i].lab), colors[i].lab);
    while (state.colorCount < state.maxColors) {
        size_t worst = 0;
        f32 most = 0.0f;
        for (size_t i = 0; i < colors.size(); ++i) {
            const f32 error = errors[i] * static_cast<f32>(colors[i].count);
            if (error > most) {
                most = error;
                worst = i;
            }
        }
        if (most <= 0.0f)
            break;
        state.palette[state.colorCount++] = colors[worst].packed;
        for (size_t i = 0; i < colors.size(); ++i)
            errors[i] = std::min(errors[i], dist_sq(colors[worst].lab, colors[i].lab));
    }
}

/// fn(color) over the colors a chunk of the pixels stands for: the stages are
/// laid out before the colors are counted.
template <typename Fn>
void each_color(const QuantizeState& state, u32 begin, u32 end, Fn&& fn) {
    const auto at = [&](u32 pixel) {
        return static_cast<size_t>(static_cast<u64>(pixel) * state.colors.size() /
                                   state.pixelCount);
    };
    for (size_t i = at(begin); i < at(end); ++i)
        fn(i);
}

void build_quantize_dag(std::shared_ptr<QuantizeState> state, utils::TaskChain& chain) {
    const u32 pixelCount = state->pixelCount;
    const u32 nThreads = state->nThreads;

    // -- 1. Histogram build --
    if (nThreads > 1) {
        state->threadMoments.resize(nThreads);
        for (auto& m : state->threadMoments)
            std::memset(&m, 0, sizeof(Moments));

        const u32 chunk = (pixelCount + nThreads - 1) / nThreads;
        chain.thenEach(nThreads, [state, chunk](size_t t) {
            const u32 begin = std::min(static_cast<u32>(t) * chunk, state->pixelCount);
            const u32 end = std::min(begin + chunk, state->pixelCount);
            build_histogram_range(state->rgba, begin, end, state->threadMoments[t]);
        });

        // -- 2. Histogram merge --
        chain.then([state]() {
            merge_moments(state->threadMoments, *state->moments);
            state->threadMoments.clear();
            state->threadMoments.shrink_to_fit();
        });
    } else {
        chain.then([state]() { build_histogram(state->rgba, state->pixelCount, *state->moments); });
    }

    // -- 3. Prefix sums --
    chain.then([state]() { compute_cumulative_moments(*state->moments); });

    // -- 4. Box splitting + palette extraction --
    chain.then([state]() {
        auto& moments = *state->moments;
        auto& boxes = state->boxes;
        auto& variances = state->variances;
        const u32 maxColors = state->maxColors;

        boxes.resize(maxColors);
        variances.assign(maxColors, 0.0);

        boxes[0].r0 = boxes[0].g0 = boxes[0].b0 = 0;
        boxes[0].r1 = boxes[0].g1 = boxes[0].b1 = HIST_SIZE - 1;
        boxes[0].vol = (HIST_SIZE - 1) * (HIST_SIZE - 1) * (HIST_SIZE - 1);

        u32 boxCount = 1;
        variances[0] = variance(moments, boxes[0]);

        while (boxCount < maxColors) {
            u32 best_idx = 0;
            f64 best_variance = variances[0];
            for (u32 j = 1; j < boxCount; ++j) {
                if (variances[j] > best_variance) {
                    best_variance = variances[j];
                    best_idx = j;
                }
            }

            if (best_variance <= 0.0)
                break;

            // One bin is as small as a box gets; the others may still be cut.
            if (!cut(moments, boxes[best_idx], boxes[boxCount])) {
                variances[best_idx] = 0.0;
                continue;
            }

            variances[best_idx] = variance(moments, boxes[best_idx]);
            variances[boxCount] = variance(moments, boxes[boxCount]);
            ++boxCount;
        }

        for (u32 i = 0; i < boxCount; ++i) {
            const f64 weight = box_sum(moments.weight, boxes[i]);
            if (weight > 0.0) {
                state->palette[i] = pack_color({box_sum(moments.sum_r, boxes[i]) / weight,
                                                box_sum(moments.sum_g, boxes[i]) / weight,
                                                box_sum(moments.sum_b, boxes[i]) / weight});
            }
        }
        state->colorCount = boxCount;
        state->boxCount = boxCount;
        state->moments.reset();
        state->lut = ToLinearLut(state->srgb);
        if (state->kmeansIterations > 0 || boxCount < maxColors)
            gather_colors(*state);
    });

    // -- 5. K-means refinement --

    // 5a. Compute the colors' Labs.
    parallel_for_chunks(pixelCount, chain, [state](u32 begin, u32 end) {
        each_color(*state, begin, end, [&](size_t i) {
            const u32 packed = state->colors[i].packed;
            state->colors[i].lab =
                rgb_to_lab_lut(static_cast<u8>(packed >> 16), static_cast<u8>(packed >> 8),
                               static_cast<u8>(packed), state->lut);
        });
    });

    // 5b. Fill the palette + init buffers.
    chain.then([state]() {
        fill_palette(*state);
        state->kmeansConverged = std::make_shared<std::atomic<bool>>(false);

        const u32 colorCount = state->colorCount;
        if (colorCount <= 1 || state->pixelCount == 0 || state->kmeansIterations == 0) {
            state->kmeansConverged->store(true, std::memory_order_release);
            return;
        }
        state->centroids = unpack_palette(state->palette, colorCount);
        state->centroidPal = make_lab_palette(state->centroids.data(), colorCount, state->srgb);
        state->colorClusters.resize(state->colors.size());
        state->kmeansWeightThreshold = std::max(state->pixelCount / (colorCount * 16u), 1u);
    });

    // 5c. K-means iterations.
    for (u32 iter = 0; iter < state->kmeansIterations; ++iter) {
        // Assignment.
        parallel_for_chunks(pixelCount, chain, [state](u32 begin, u32 end) {
            if (state->kmeansConverged->load(std::memory_order_acquire))
                return;
            const auto& pal = state->centroidPal;
            each_color(*state, begin, end, [&](size_t i) {
                state->colorClusters[i] = static_cast<u8>(pal.findNearest(state->colors[i].lab));
            });
        });

        // Centroid update.
        chain.then([state]() {
            if (state->kmeansConverged->load(std::memory_order_acquire))
                return;

            const u32 colorCount = state->colorCount;
            if (colorCount <= 1)
                return;

            const std::vector<UsedColor>& colors = state->colors;
            const std::vector<u8>& clusters = state->colorClusters;

            std::vector<ColorF> sums(colorCount, ColorF{0, 0, 0});
            std::vector<u32> counts(colorCount, 0u);
            for (size_t i = 0; i < colors.size(); ++i) {
                sums[clusters[i]] +=
                    unpack_color(colors[i].packed) * static_cast<f64>(colors[i].count);
                counts[clusters[i]] += colors[i].count;
            }

            bool changed = false;
            for (u32 c = 0; c < colorCount; ++c) {
                if (counts[c] > 0) {
                    const auto newCentroid = sums[c] / static_cast<f64>(counts[c]);
                    if (pack_color(newCentroid) != pack_color(state->centroids[c]))
                        changed = true;
                    state->centroids[c] = newCentroid;
                    state->centroidPal.set(c, colorf_to_lab(newCentroid, state->srgb));
                }
            }

            // Reinitialize starved clusters from the color furthest off, each
            // from what the ones before it leave.
            std::vector<f32> errors;
            for (u32 c = 0; c < colorCount; ++c) {
                if (counts[c] >= state->kmeansWeightThreshold)
                    continue;
                if (errors.empty()) {
                    errors.resize(colors.size());
                    for (size_t i = 0; i < colors.size(); ++i)
                        errors[i] = state->centroidPal.distSq(clusters[i], colors[i].lab);
                }
                const auto worst = std::max_element(errors.begin(), errors.end());
                if (*worst <= 0.0f)
                    break;
                const UsedColor& color = colors[static_cast<size_t>(worst - errors.begin())];
                state->centroids[c] = unpack_color(color.packed);
                state->centroidPal.set(c, color.lab);
                changed = true;
                for (size_t i = 0; i < colors.size(); ++i)
                    errors[i] = std::min(errors[i], dist_sq(color.lab, colors[i].lab));
            }

            if (!changed)
                state->kmeansConverged->store(true, std::memory_order_release);
        });
    }

    // 5d. Pack K-means result.
    chain.then([state]() {
        const u32 colorCount = state->colorCount;
        if (colorCount > 1 && !state->centroids.empty())
            pack_palette(state->centroids.data(), colorCount, state->palette);
    });

    // -- 6. Dither-aware refinement --
    const bool doDither = state->ditherAwareEnabled && state->ditherWidth > 0 &&
                          state->ditherHeight > 0 && state->ditherStrength > 0.0f;
    if (doDither) {

        const u32 ditherPixelCount =
            std::min(state->ditherWidth * state->ditherHeight, state->pixelCount);

        // 6a. Allocate dither buffers.
        chain.then([state, ditherPixelCount]() {
            state->ditherConverged = std::make_shared<std::atomic<bool>>(false);

            const u32 colorCount = state->colorCount;
            if (colorCount <= 1) {
                state->ditherConverged->store(true, std::memory_order_release);
                return;
            }

            state->palColors = unpack_palette(state->palette, colorCount);
            state->ditherParams = make_dither_params(state->ditherStrength);
            state->ditherOffsets.resize(ditherPixelCount);
            state->ditherStarveThreshold = std::max(ditherPixelCount / (colorCount * 16u), 1u);
            state->ditherPrevError = std::numeric_limits<f64>::max();
            state->ditherLr = 1.0;

            state->pixelLabs.resize(ditherPixelCount);
            state->assignments.resize(ditherPixelCount);
        });

        // 6b. Compute dither offsets + pixel Labs.
        parallel_for_chunks(ditherPixelCount, chain, [state](u32 begin, u32 end) {
            if (state->ditherConverged->load(std::memory_order_acquire))
                return;
            const auto noise = blueNoiseMap();
            const u32 w = state->ditherWidth;
            for (u32 i = begin; i < end; ++i) {
                state->ditherOffsets[i] = dither_offset(i % w, i / w, noise, state->ditherParams);
                state->pixelLabs[i] = pixel_to_lab(state->rgba, i, state->lut);
            }
        });

        // 6c. Dither iterations.
        for (u32 iter = 0; iter < state->ditherIterations; ++iter) {
            // Prepare centroid Labs.
            chain.then([state]() {
                if (state->ditherConverged->load(std::memory_order_acquire))
                    return;
                if (state->colorCount <= 1) {
                    state->ditherConverged->store(true, std::memory_order_release);
                    return;
                }
                state->centroidPal =
                    make_lab_palette(state->palColors.data(), state->colorCount, state->srgb);
            });

            // Assignment with dithering.
            parallel_for_chunks(ditherPixelCount, chain, [state](u32 begin, u32 end) {
                if (state->ditherConverged->load(std::memory_order_acquire))
                    return;
                const auto& pal = state->centroidPal;
                for (u32 i = begin; i < end; ++i) {
                    const auto px = read_pixel_rgb(state->rgba, i);
                    const f64 d = state->ditherOffsets[i];
                    const auto dithered = clamp_color(px + ColorF{d, d, d});
                    state->assignments[i] =
                        static_cast<u8>(pal.findNearest(colorf_to_lab(dithered, state->srgb)));
                }
            });

            // Centroid update + convergence.
            chain.then([state]() {
                if (state->ditherConverged->load(std::memory_order_acquire))
                    return;

                const u32 colorCount = state->colorCount;
                const u32 pc =
                    std::min(state->ditherWidth * state->ditherHeight, state->pixelCount);

                std::vector<ColorF> accum(colorCount, ColorF{0, 0, 0});
                std::vector<u32> counts(colorCount, 0u);
                f64 totalError = 0.0;
                for (u32 i = 0; i < pc; ++i) {
                    const u32 best = state->assignments[i];
                    totalError += state->centroidPal.distSq(best, state->pixelLabs[i]);
                    accum[best] += read_pixel_rgb(state->rgba, i);
                    counts[best]++;
                }

                if (totalError >= state->ditherPrevError) {
                    state->ditherConverged->store(true, std::memory_order_release);
                    return;
                }
                state->ditherPrevError = totalError;

                constexpr f64 lr_decay = 0.7;
                for (u32 c = 0; c < colorCount; ++c) {
                    if (counts[c] == 0)
                        continue;
                    const ColorF target = accum[c] / static_cast<f64>(counts[c]);
                    state->palColors[c] =
                        clamp_color(ColorF::lerp(state->palColors[c], target, state->ditherLr));
                }

                const auto pal = make_lab_palette(state->palColors.data(), colorCount, state->srgb);
                for (u32 c = 0; c < colorCount; ++c) {
                    if (counts[c] >= state->ditherStarveThreshold)
                        continue;
                    const u32 worst_px = find_worst_error_pixel(
                        state->pixelLabs.data(), static_cast<u32>(state->pixelLabs.size()), pal);
                    state->palColors[c] = read_pixel_rgb(state->rgba, worst_px);
                }

                state->ditherLr *= lr_decay;
            });
        }

        // 6d. Pack palette.
        chain.then([state]() {
            if (!state->palColors.empty() && state->colorCount > 1)
                pack_palette(state->palColors.data(), state->colorCount, state->palette);
        });
    } // end doDither

    // -- 7. Hilbert sort --
    chain.then([state]() { sort_palette_hilbert(state); });
}

} // anonymous namespace

// ============================================================================
// Quantizer::quantize -- blocking entry point
// ============================================================================

QuantizeResult Quantizer::quantize(const u8* rgba, u32 pixel_count) const {
    return quantize(rgba, pixel_count, m_impl->pool);
}

QuantizeResult Quantizer::quantize(const u8* rgba, u32 pixel_count,
                                   interfaces::WorkerPool* pool) const {
    if (pixel_count == 0 || m_impl->maxColors == 0) {
        QuantizeResult result;
        result.color_count = 0;
        return result;
    }

    const auto& d = *m_impl;

    auto state = std::make_shared<QuantizeState>();
    state->rgba = rgba;
    state->pixelCount = pixel_count;
    state->maxColors = std::min(d.maxColors, MAX_COLORS);
    state->kmeansIterations = d.kmeansIterations;
    state->srgb = d.srgbInput;
    state->ditherAwareEnabled = d.ditherAware;
    state->ditherWidth = d.ditherWidth;
    state->ditherHeight = d.ditherHeight;
    state->ditherStrength = d.ditherStrength;
    state->ditherIterations = d.ditherIterations;
    state->moments = std::make_unique<Moments>();
    state->nThreads = (pool && pool->threadCount() > 1) ? static_cast<u32>(pool->threadCount()) : 1;

    utils::TaskChain chain(state->nThreads > 1 ? pool : nullptr);
    build_quantize_dag(state, chain);
    chain.wait();

    QuantizeResult result;
    result.palette = state->palette;
    result.color_count = state->colorCount;
    result.srgb_ = state->srgb;
    return result;
}

// ============================================================================
// Quantizer::quantizeAsync -- non-blocking entry point
// ============================================================================

interfaces::TimelineSemaphore::Value Quantizer::quantizeAsync(
    const u8* rgba, u32 pixel_count, interfaces::WorkerPool* pool,
    interfaces::TimelineSemaphore* sem, interfaces::TimelineSemaphore::Value startValue,
    QuantizeResult* outResult) const {

    if (pixel_count == 0 || m_impl->maxColors == 0) {
        outResult->color_count = 0;
        return startValue;
    }

    const auto& d = *m_impl;

    auto state = std::make_shared<QuantizeState>();
    state->rgba = rgba;
    state->pixelCount = pixel_count;
    state->maxColors = std::min(d.maxColors, MAX_COLORS);
    state->kmeansIterations = d.kmeansIterations;
    state->srgb = d.srgbInput;
    state->ditherAwareEnabled = d.ditherAware;
    state->ditherWidth = d.ditherWidth;
    state->ditherHeight = d.ditherHeight;
    state->ditherStrength = d.ditherStrength;
    state->ditherIterations = d.ditherIterations;
    state->moments = std::make_unique<Moments>();
    state->nThreads = (pool && pool->threadCount() > 1) ? static_cast<u32>(pool->threadCount()) : 1;

    utils::TaskChain chain(pool, sem, startValue);
    build_quantize_dag(state, chain);

    chain.then([state, outResult]() {
        outResult->palette = state->palette;
        outResult->color_count = state->colorCount;
        outResult->srgb_ = state->srgb;
    });

    return chain.lastValue();
}

// ============================================================================
// QuantizeResult -- pixel mapping
// ============================================================================

u8 QuantizeResult::mapPixel(u8 r, u8 g, u8 b) const {
    const u8 rgba[4] = {r, g, b, 255};
    u8 index = 0;
    mapPixels(rgba, 1, &index);
    return index;
}

void QuantizeResult::mapPixels(const u8* rgba, u32 pixel_count, u8* out_indices,
                               interfaces::WorkerPool* pool) const {
    if (color_count <= 1) {
        std::memset(out_indices, 0, pixel_count);
        return;
    }
    // Every pixel at its full depth: palette colours sit closer together than
    // any coarser grid's cells, a dim picture's above all.
    const auto pal = make_lab_palette(palette, color_count, srgb_);
    const ToLinearLut lut(srgb_);
    utils::parallelForRanges(pool, pixel_count, kMinItemsToSplit, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            // A flat run is looked up once.
            out_indices[i] = i > begin && std::memcmp(rgba + i * 4, rgba + (i - 1) * 4, 3) == 0
                                 ? out_indices[i - 1]
                                 : static_cast<u8>(pal.findNearest(
                                       pixel_to_lab(rgba, static_cast<u32>(i), lut)));
        }
    });
}

void QuantizeResult::mapPixelsDithered(const u8* rgba, u32 width, u32 height, f32 strength,
                                       u8* out_indices, interfaces::WorkerPool* pool) const {
    if (color_count <= 1 || width == 0 || height == 0) {
        mapPixels(rgba, width * height, out_indices, pool);
        return;
    }

    const auto noise = blueNoiseMap();
    const auto pal = make_lab_palette(palette, color_count, srgb_);
    const auto dp = make_dither_params(strength);

    const u32 pixel_count = width * height;
    utils::parallelForRanges(pool, pixel_count, kMinItemsToSplit, [&](size_t begin, size_t end) {
        for (u32 i = static_cast<u32>(begin); i < end; ++i) {
            const f64 d = dither_offset(i % width, i / width, noise, dp);
            const auto dithered = clamp_color(read_pixel_rgb(rgba, i) + ColorF{d, d, d});
            out_indices[i] = static_cast<u8>(pal.findNearest(colorf_to_lab(dithered, srgb_)));
        }
    });
}

// ============================================================================
// Dither-aware refinement
// ============================================================================

void QuantizeResult::refineDitherAware(const u8* rgba, u32 width, u32 height, f32 strength,
                                       u32 iterations, interfaces::WorkerPool* pool) {
    if (color_count <= 1 || width == 0 || height == 0 || iterations == 0 || strength <= 0.0f)
        return;

    const u32 pixel_count = width * height;
    const auto noise = blueNoiseMap();
    const ToLinearLut lut(srgb_);
    const auto dp = make_dither_params(strength);

    auto pal_colors = unpack_palette(palette, color_count);

    std::vector<Lab> pixel_labs(pixel_count);
    std::vector<f64> offsets(pixel_count);

    utils::parallelForRanges(pool, pixel_count, kMinItemsToSplit, [&](size_t begin, size_t end) {
        for (u32 i = static_cast<u32>(begin); i < end; ++i) {
            pixel_labs[i] = pixel_to_lab(rgba, i, lut);
            offsets[i] = dither_offset(i % width, i / width, noise, dp);
        }
    });

    const u32 starve_threshold = std::max(pixel_count / (color_count * 16u), 1u);
    const bool usePool = pool && pool->threadCount() > 1 && pixel_count >= 1024;
    const u32 nThreads = usePool ? static_cast<u32>(pool->threadCount()) : 1;

    std::vector<std::vector<ColorF>> thread_accum(nThreads, std::vector<ColorF>(color_count));
    std::vector<std::vector<u32>> thread_counts(nThreads, std::vector<u32>(color_count));
    std::vector<f64> thread_errors(nThreads, 0.0);

    f64 lr = 1.0;
    constexpr f64 lr_decay = 0.7;
    f64 prev_error = std::numeric_limits<f64>::max();

    for (u32 iter = 0; iter < iterations; ++iter) {
        const auto pal_lab = make_lab_palette(pal_colors.data(), color_count, srgb_);

        for (u32 t = 0; t < nThreads; ++t) {
            std::fill(thread_accum[t].begin(), thread_accum[t].end(), ColorF{0, 0, 0});
            std::fill(thread_counts[t].begin(), thread_counts[t].end(), 0u);
            thread_errors[t] = 0.0;
        }

        const u32 chunk = (pixel_count + nThreads - 1) / nThreads;
        utils::parallelFor(usePool ? pool : nullptr, nThreads, [&](size_t t) {
            const u32 begin = std::min(static_cast<u32>(t) * chunk, pixel_count);
            const u32 end = std::min(begin + chunk, pixel_count);
            f64 local_error = 0.0;
            for (u32 i = begin; i < end; ++i) {
                const auto px = read_pixel_rgb(rgba, i);
                const auto dithered = clamp_color(px + ColorF{offsets[i], offsets[i], offsets[i]});
                const u32 best = pal_lab.findNearest(colorf_to_lab(dithered, srgb_));
                local_error += pal_lab.distSq(best, pixel_labs[i]);
                thread_accum[t][best] += px;
                thread_counts[t][best]++;
            }
            thread_errors[t] = local_error;
        });

        std::vector<ColorF> accum(color_count, ColorF{0, 0, 0});
        std::vector<u32> counts(color_count, 0u);
        f64 total_error = 0.0;
        for (u32 t = 0; t < nThreads; ++t) {
            total_error += thread_errors[t];
            for (u32 c = 0; c < color_count; ++c) {
                accum[c] += thread_accum[t][c];
                counts[c] += thread_counts[t][c];
            }
        }

        if (total_error >= prev_error)
            break;
        prev_error = total_error;

        for (u32 c = 0; c < color_count; ++c) {
            if (counts[c] == 0)
                continue;
            const ColorF target = accum[c] / static_cast<f64>(counts[c]);
            pal_colors[c] = clamp_color(ColorF::lerp(pal_colors[c], target, lr));
        }

        for (u32 c = 0; c < color_count; ++c) {
            if (counts[c] >= starve_threshold)
                continue;
            const u32 worst_px = find_worst_error_pixel(pixel_labs.data(), pixel_count, pal_lab);
            pal_colors[c] = read_pixel_rgb(rgba, worst_px);
        }

        lr *= lr_decay;
    }

    pack_palette(pal_colors.data(), color_count, palette);

    auto state = std::make_shared<QuantizeState>();
    state->palette = palette;
    state->colorCount = color_count;
    state->srgb = srgb_;
    sort_palette_hilbert(state);
    palette = state->palette;
}

} // namespace whiteout::textures::wu
