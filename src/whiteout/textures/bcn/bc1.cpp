// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file bc1.cpp
/// @brief BC1 (DXT1) encode and decode implementation.

#include "bc1.h"

#include <array>
#include <cmath>
#include <limits>

namespace whiteout::textures {
namespace bc1 {

/// Alpha value below which a pixel is considered transparent in punch-through mode.
static constexpr u8 ALPHA_TRANSPARENT_THRESHOLD = 128;

// ============================================================================
// Decode
// ============================================================================

namespace {

/// The block's 16 texels; @p four_colour picks the palette's mode.
void decode_palette_block(const u8* block, u8* out, bool four_colour) {
    const u16 c0_raw = static_cast<u16>(block[0]) | (static_cast<u16>(block[1]) << 8);
    const u16 c1_raw = static_cast<u16>(block[2]) | (static_cast<u16>(block[3]) << 8);

    u32 const r0 = expand5_to_8((c0_raw >> 11) & 0x1F);
    u32 const g0 = expand6_to_8((c0_raw >> 5) & 0x3F);
    u32 const b0 = expand5_to_8(c0_raw & 0x1F);

    u32 const r1 = expand5_to_8((c1_raw >> 11) & 0x1F);
    u32 const g1 = expand6_to_8((c1_raw >> 5) & 0x3F);
    u32 const b1 = expand5_to_8(c1_raw & 0x1F);

    std::array<std::array<u8, 4>, 4> palette{}; // [index][RGBA]

    palette[0][0] = static_cast<u8>(r0);
    palette[0][1] = static_cast<u8>(g0);
    palette[0][2] = static_cast<u8>(b0);
    palette[0][3] = 255;

    palette[1][0] = static_cast<u8>(r1);
    palette[1][1] = static_cast<u8>(g1);
    palette[1][2] = static_cast<u8>(b1);
    palette[1][3] = 255;

    if (four_colour) {
        // 4-colour opaque mode
        palette[2][0] = static_cast<u8>((2 * r0 + r1 + 1) / 3);
        palette[2][1] = static_cast<u8>((2 * g0 + g1 + 1) / 3);
        palette[2][2] = static_cast<u8>((2 * b0 + b1 + 1) / 3);
        palette[2][3] = 255;

        palette[3][0] = static_cast<u8>((r0 + 2 * r1 + 1) / 3);
        palette[3][1] = static_cast<u8>((g0 + 2 * g1 + 1) / 3);
        palette[3][2] = static_cast<u8>((b0 + 2 * b1 + 1) / 3);
        palette[3][3] = 255;
    } else {
        // 3-colour + transparent mode
        palette[2][0] = static_cast<u8>((r0 + r1) / 2);
        palette[2][1] = static_cast<u8>((g0 + g1) / 2);
        palette[2][2] = static_cast<u8>((b0 + b1) / 2);
        palette[2][3] = 255;

        palette[3][0] = 0;
        palette[3][1] = 0;
        palette[3][2] = 0;
        palette[3][3] = 0; // transparent black
    }

    // Unpack 16 × 2-bit indices from bytes 4..7
    u32 const bits = static_cast<u32>(block[4]) | (static_cast<u32>(block[5]) << 8) |
                     (static_cast<u32>(block[6]) << 16) | (static_cast<u32>(block[7]) << 24);

    for (u32 i = 0; i < 16; ++i) {
        u32 const idx = (bits >> (i * 2)) & 3;
        out[i * 4 + 0] = palette[idx][0];
        out[i * 4 + 1] = palette[idx][1];
        out[i * 4 + 2] = palette[idx][2];
        out[i * 4 + 3] = palette[idx][3];
    }
}

} // anonymous namespace

void decode_block(const u8* block, u8* out) {
    const u16 c0_raw = static_cast<u16>(block[0]) | (static_cast<u16>(block[1]) << 8);
    const u16 c1_raw = static_cast<u16>(block[2]) | (static_cast<u16>(block[3]) << 8);
    decode_palette_block(block, out, c0_raw > c1_raw);
}

void decode_colour_block(const u8* block, u8* out) {
    decode_palette_block(block, out, true);
}

std::optional<Texture> decodeTexture(const Texture& src, std::string* out_error,
                                     interfaces::WorkerPool* pool) {
    return transform_texture_impl(
        src, PixelFormat::BC1, PixelFormat::RGBA8, "bc1::decodeTexture",
        [pool](std::span<const u8> data, u32 w, u32 h) {
            return decode_image_rgba8<8>(data, w, h, decode_block, pool);
        },
        out_error);
}

// ============================================================================
// Encode
// ============================================================================

namespace {

struct RGB {
    i32 r = 0;
    i32 g = 0;
    i32 b = 0;
};

/// The RGB565 value nearest an 8-bit RGB triple. Nearest, not truncated: a
/// truncated endpoint is darker than its colour by up to 7 (4 on green).
inline u16 pack_565(i32 r, i32 g, i32 b) {
    u32 const r5 = (static_cast<u32>(std::clamp(r, 0, 255)) * 31 + 127) / 255;
    u32 const g6 = (static_cast<u32>(std::clamp(g, 0, 255)) * 63 + 127) / 255;
    u32 const b5 = (static_cast<u32>(std::clamp(b, 0, 255)) * 31 + 127) / 255;
    return static_cast<u16>((r5 << 11) | (g6 << 5) | b5);
}

/// Unpack a RGB565 value to 8-bit RGB.
inline RGB unpack_565(u16 c) {
    return {static_cast<i32>(expand5_to_8((c >> 11) & 0x1F)),
            static_cast<i32>(expand6_to_8((c >> 5) & 0x3F)),
            static_cast<i32>(expand5_to_8(c & 0x1F))};
}

inline u64 colour_dist(RGB a, RGB b) {
    return bcn_sq(a.r - b.r) + bcn_sq(a.g - b.g) + bcn_sq(a.b - b.b);
}

/// Build a 4-entry palette from two 565 endpoints, as the decoder does.
void build_palette_4c(u16 c0_565, u16 c1_565, std::array<RGB, 4>& palette) {
    palette[0] = unpack_565(c0_565);
    palette[1] = unpack_565(c1_565);
    palette[2] = {(2 * palette[0].r + palette[1].r + 1) / 3,
                  (2 * palette[0].g + palette[1].g + 1) / 3,
                  (2 * palette[0].b + palette[1].b + 1) / 3};
    palette[3] = {(palette[0].r + 2 * palette[1].r + 1) / 3,
                  (palette[0].g + 2 * palette[1].g + 1) / 3,
                  (palette[0].b + 2 * palette[1].b + 1) / 3};
}

/// Build a 3-entry palette + transparent (c0 <= c1 — punch-through mode).
void build_palette_3c(u16 c0_565, u16 c1_565, std::array<RGB, 4>& palette) {
    palette[0] = unpack_565(c0_565);
    palette[1] = unpack_565(c1_565);
    palette[2] = {(palette[0].r + palette[1].r) / 2, (palette[0].g + palette[1].g) / 2,
                  (palette[0].b + palette[1].b) / 2};
    palette[3] = {0, 0, 0}; // transparent black
}

/// Pack a BC1 block: two u16 endpoints + 16 × 2-bit indices.
void pack_block(u16 c0, u16 c1, const std::array<u32, 16>& indices, u8* out) {
    out[0] = static_cast<u8>(c0);
    out[1] = static_cast<u8>(c0 >> 8);
    out[2] = static_cast<u8>(c1);
    out[3] = static_cast<u8>(c1 >> 8);

    u32 bits = 0;
    for (u32 i = 0; i < 16; ++i)
        bits |= (indices[i] & 3u) << (i * 2);
    out[4] = static_cast<u8>(bits);
    out[5] = static_cast<u8>(bits >> 8);
    out[6] = static_cast<u8>(bits >> 16);
    out[7] = static_cast<u8>(bits >> 24);
}

// ============================================================================
// Block encoder (4-colour opaque mode)
// ============================================================================

/// One fit of a block: its endpoints, the index each texel takes and what
/// that costs, as the sum of squared channel errors.
struct Fit {
    u16 c0 = 0;
    u16 c1 = 0;
    std::array<u32, 16> indices{};
    u64 error = std::numeric_limits<u64>::max();
};

/// The fit @p c0 and @p c1 give: every texel at its nearest palette entry.
Fit fit_endpoints(const u8* rgba, u16 c0, u16 c1) {
    Fit fit;
    fit.c0 = c0;
    fit.c1 = c1;
    std::array<RGB, 4> palette{};
    build_palette_4c(c0, c1, palette);
    fit.error = 0;
    for (u32 i = 0; i < 16; ++i) {
        RGB const pixel = {rgba[i * 4 + 0], rgba[i * 4 + 1], rgba[i * 4 + 2]};
        u64 best_err = std::numeric_limits<u64>::max();
        u32 best_idx = 0;
        for (u32 j = 0; j < 4; ++j) {
            u64 const distance = colour_dist(pixel, palette[j]);
            if (distance < best_err) {
                best_err = distance;
                best_idx = j;
            }
        }
        fit.indices[i] = best_idx;
        fit.error += best_err;
    }
    return fit;
}

/// For a value all 16 texels share: the endpoint pair whose two-thirds
/// palette entry lands nearest it. Two endpoints a step apart reach values no
/// single 5- or 6-bit endpoint holds.
struct SingleMatch {
    u8 hi = 0;
    u8 lo = 0;
};

template <u32 Levels>
std::array<SingleMatch, 256> build_single_match() {
    std::array<SingleMatch, 256> table{};
    for (u32 value = 0; value < 256; ++value) {
        u32 best = std::numeric_limits<u32>::max();
        for (u32 hi = 0; hi < Levels; ++hi) {
            for (u32 lo = 0; lo < Levels; ++lo) {
                u32 const e_hi = Levels == 32 ? expand5_to_8(hi) : expand6_to_8(hi);
                u32 const e_lo = Levels == 32 ? expand5_to_8(lo) : expand6_to_8(lo);
                u32 const made = (2 * e_hi + e_lo + 1) / 3;
                // A wide pair reads differently on hardware that interpolates
                // at another precision; a small penalty keeps the pair close.
                u32 const gap = e_hi > e_lo ? e_hi - e_lo : e_lo - e_hi;
                u32 const cost = (made > value ? made - value : value - made) * 32 + gap;
                if (cost < best) {
                    best = cost;
                    table[value] = {static_cast<u8>(hi), static_cast<u8>(lo)};
                }
            }
        }
    }
    return table;
}

/// A block of one colour: every texel at the two-thirds entry (index 2).
Fit fit_single_colour(const u8* rgba, RGB colour) {
    static const std::array<SingleMatch, 256> match5 = build_single_match<32>();
    static const std::array<SingleMatch, 256> match6 = build_single_match<64>();
    SingleMatch const r = match5[static_cast<u32>(colour.r)];
    SingleMatch const g = match6[static_cast<u32>(colour.g)];
    SingleMatch const b = match5[static_cast<u32>(colour.b)];
    u16 const c0 = static_cast<u16>((r.hi << 11) | (g.hi << 5) | b.hi);
    u16 const c1 = static_cast<u16>((r.lo << 11) | (g.lo << 5) | b.lo);
    return fit_endpoints(rgba, c0, c1);
}

/// The endpoints at the two ends of the block's principal axis: the line the
/// 16 colours spread along, which a bounding box's diagonal is only when every
/// channel rises together. A block that runs from one hue to another came out
/// of the diagonal grey.
void principal_endpoints(const u8* rgba, u16& c0, u16& c1) {
    f32 mean[3] = {0.0f, 0.0f, 0.0f};
    for (u32 i = 0; i < 16; ++i)
        for (u32 c = 0; c < 3; ++c)
            mean[c] += static_cast<f32>(rgba[i * 4 + c]);
    for (f32& m : mean)
        m /= 16.0f;

    f32 cov[3][3] = {};
    for (u32 i = 0; i < 16; ++i) {
        f32 d[3];
        for (u32 c = 0; c < 3; ++c)
            d[c] = static_cast<f32>(rgba[i * 4 + c]) - mean[c];
        for (u32 a = 0; a < 3; ++a)
            for (u32 b = 0; b < 3; ++b)
                cov[a][b] += d[a] * d[b];
    }

    // Power iteration from the widest channel's row, which is never at right
    // angles to the axis it has the largest share of.
    u32 widest = 0;
    for (u32 c = 1; c < 3; ++c)
        if (cov[c][c] > cov[widest][widest])
            widest = c;
    f32 axis[3] = {cov[widest][0], cov[widest][1], cov[widest][2]};
    for (u32 iteration = 0; iteration < 6; ++iteration) {
        f32 next[3];
        for (u32 a = 0; a < 3; ++a)
            next[a] = cov[a][0] * axis[0] + cov[a][1] * axis[1] + cov[a][2] * axis[2];
        f32 const largest = std::max({std::abs(next[0]), std::abs(next[1]), std::abs(next[2])});
        if (largest < 1e-6f)
            break;
        for (u32 a = 0; a < 3; ++a)
            axis[a] = next[a] / largest;
    }
    f32 const length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (length < 1e-6f) {
        c0 = c1 = pack_565(static_cast<i32>(mean[0] + 0.5f), static_cast<i32>(mean[1] + 0.5f),
                           static_cast<i32>(mean[2] + 0.5f));
        return;
    }
    for (f32& a : axis)
        a /= length;

    f32 low = std::numeric_limits<f32>::max();
    f32 high = std::numeric_limits<f32>::lowest();
    for (u32 i = 0; i < 16; ++i) {
        f32 t = 0.0f;
        for (u32 c = 0; c < 3; ++c)
            t += (static_cast<f32>(rgba[i * 4 + c]) - mean[c]) * axis[c];
        low = std::min(low, t);
        high = std::max(high, t);
    }
    const auto at = [&](f32 t) {
        return pack_565(static_cast<i32>(std::lround(mean[0] + axis[0] * t)),
                        static_cast<i32>(std::lround(mean[1] + axis[1] * t)),
                        static_cast<i32>(std::lround(mean[2] + axis[2] * t)));
    };
    c0 = at(high);
    c1 = at(low);
}

/// The endpoints that fit @p fit's indices best, by least squares: each
/// texel is `(w * c0 + (3 - w) * c1) / 3` for its index's weight. False when
/// the indices do not pin both endpoints down.
bool refit_endpoints(const u8* rgba, const Fit& fit, u16& c0, u16& c1) {
    static constexpr i32 kWeightOfIndex[4] = {3, 0, 2, 1};
    i32 aa = 0;
    i32 bb = 0;
    i32 ab = 0;
    i32 at[3] = {0, 0, 0};
    i32 bt[3] = {0, 0, 0};
    for (u32 i = 0; i < 16; ++i) {
        i32 const w = kWeightOfIndex[fit.indices[i]];
        aa += w * w;
        bb += (3 - w) * (3 - w);
        ab += w * (3 - w);
        for (u32 c = 0; c < 3; ++c) {
            at[c] += w * rgba[i * 4 + c];
            bt[c] += (3 - w) * rgba[i * 4 + c];
        }
    }
    i32 const det = aa * bb - ab * ab;
    if (det == 0)
        return false;
    f32 const scale = 3.0f / static_cast<f32>(det);
    i32 e0[3];
    i32 e1[3];
    for (u32 c = 0; c < 3; ++c) {
        e0[c] = static_cast<i32>(std::lround(static_cast<f32>(at[c] * bb - bt[c] * ab) * scale));
        e1[c] = static_cast<i32>(std::lround(static_cast<f32>(bt[c] * aa - at[c] * ab) * scale));
    }
    c0 = pack_565(e0[0], e0[1], e0[2]);
    c1 = pack_565(e1[0], e1[1], e1[2]);
    return true;
}

/// How many times the endpoints are fitted again to the indices they gave.
constexpr u32 kRefitRounds = 3;

/// The four-colour fit of a block: from the principal axis and from the
/// bounding box's diagonal, the better of the two fitted again until it stops
/// improving.
Fit fit_four_colour(const u8* rgba) {
    RGB min_color = {255, 255, 255};
    RGB max_color = {0, 0, 0};
    RGB sum = {0, 0, 0};
    for (u32 i = 0; i < 16; ++i) {
        RGB const pixel = {rgba[i * 4 + 0], rgba[i * 4 + 1], rgba[i * 4 + 2]};
        min_color = {std::min(min_color.r, pixel.r), std::min(min_color.g, pixel.g),
                     std::min(min_color.b, pixel.b)};
        max_color = {std::max(max_color.r, pixel.r), std::max(max_color.g, pixel.g),
                     std::max(max_color.b, pixel.b)};
        sum = {sum.r + pixel.r, sum.g + pixel.g, sum.b + pixel.b};
    }
    if (min_color.r == max_color.r && min_color.g == max_color.g && min_color.b == max_color.b)
        return fit_single_colour(rgba, min_color);

    u16 c0 = 0;
    u16 c1 = 0;
    principal_endpoints(rgba, c0, c1);
    Fit best = fit_endpoints(rgba, c0, c1);
    Fit const boxed = fit_endpoints(rgba, pack_565(max_color.r, max_color.g, max_color.b),
                                    pack_565(min_color.r, min_color.g, min_color.b));
    if (boxed.error < best.error)
        best = boxed;

    for (u32 round = 0; round < kRefitRounds && best.error != 0; ++round) {
        if (!refit_endpoints(rgba, best, c0, c1))
            break;
        Fit const refit = fit_endpoints(rgba, c0, c1);
        if (refit.error >= best.error)
            break;
        best = refit;
    }
    // A block too even for two distinct endpoints: the pair around its mean
    // still gives it four steps, where one endpoint twice gives it one.
    if (best.c0 == best.c1) {
        Fit const around = fit_single_colour(rgba, {(sum.r + 8) / 16, (sum.g + 8) / 16, (sum.b + 8) / 16});
        if (around.error < best.error)
            best = around;
    }
    return best;
}

/// Find the bounding box of the block's opaque texels; false when it has none.
bool find_opaque_bbox(const u8* rgba, RGB& min_color, RGB& max_color) {
    min_color = {255, 255, 255};
    max_color = {0, 0, 0};
    bool any = false;
    for (u32 i = 0; i < 16; ++i) {
        if (rgba[i * 4 + 3] < ALPHA_TRANSPARENT_THRESHOLD)
            continue;
        any = true;
        i32 const r = rgba[i * 4 + 0];
        i32 const g = rgba[i * 4 + 1];
        i32 const b = rgba[i * 4 + 2];
        min_color.r = std::min(min_color.r, r);
        min_color.g = std::min(min_color.g, g);
        min_color.b = std::min(min_color.b, b);
        max_color.r = std::max(max_color.r, r);
        max_color.g = std::max(max_color.g, g);
        max_color.b = std::max(max_color.b, b);
    }
    return any;
}

/// Assign 2-bit indices to 16 pixels using 3-colour palette + transparent.
/// Pixels with alpha below the threshold are assigned index 3 (transparent).
u64 assign_indices_3c(const u8* rgba, const std::array<RGB, 4>& palette,
                      std::array<u32, 16>& indices) {
    u64 total_err = 0;
    for (u32 i = 0; i < 16; ++i) {
        if (rgba[i * 4 + 3] < ALPHA_TRANSPARENT_THRESHOLD) {
            indices[i] = 3; // transparent
            continue;
        }
        RGB const pixel = {rgba[i * 4 + 0], rgba[i * 4 + 1], rgba[i * 4 + 2]};
        u64 best_err = std::numeric_limits<u64>::max();
        u32 best_idx = 0;
        for (u32 j = 0; j < 3; ++j) { // only 3 opaque colours
            u64 const distance = colour_dist(pixel, palette[j]);
            if (distance < best_err) {
                best_err = distance;
                best_idx = j;
            }
        }
        indices[i] = best_idx;
        total_err += best_err;
    }
    return total_err;
}

} // anonymous namespace

void encode_block(const u8* rgba, u8* out, bool alpha) {
    // Check if any pixel is transparent (for punch-through mode).
    bool has_transparent = false;
    if (alpha) {
        for (u32 i = 0; i < 16; ++i) {
            if (rgba[i * 4 + 3] < ALPHA_TRANSPARENT_THRESHOLD) {
                has_transparent = true;
                break;
            }
        }
    }

    if (!has_transparent) {
        Fit fit = fit_four_colour(rgba);
        if (fit.c0 == fit.c1) {
            // One palette colour. Index 0 holds it in either mode, and a BC1
            // decoder reads equal endpoints as the 3-colour mode, where index
            // 3 would be transparent.
            fit.indices.fill(0);
        } else if (fit.c0 < fit.c1) {
            // 4-colour mode is c0 > c1: swap the endpoints and each index's
            // side with them (0 <-> 1, 2 <-> 3).
            std::swap(fit.c0, fit.c1);
            for (u32& index : fit.indices)
                index ^= 1u;
        }
        pack_block(fit.c0, fit.c1, fit.indices, out);
        return;
    }

    // 3-colour + transparent mode: ensure c0 <= c1. The endpoints span the
    // opaque texels alone; what a transparent texel holds is never shown.
    RGB min_color, max_color;
    if (!find_opaque_bbox(rgba, min_color, max_color))
        min_color = max_color = {0, 0, 0};
    u16 c0 = pack_565(max_color.r, max_color.g, max_color.b);
    u16 c1 = pack_565(min_color.r, min_color.g, min_color.b);
    if (c0 > c1)
        std::swap(c0, c1);

    std::array<RGB, 4> palette{};
    build_palette_3c(c0, c1, palette);

    std::array<u32, 16> indices{};
    assign_indices_3c(rgba, palette, indices);
    pack_block(c0, c1, indices, out);
}

std::optional<Texture> encodeTexture(const Texture& src, bool alpha, std::string* out_error,
                                     interfaces::WorkerPool* pool) {
    return transform_texture_impl(
        src, PixelFormat::RGBA8, PixelFormat::BC1, "bc1::encodeTexture",
        [alpha, pool](std::span<const u8> data, u32 w, u32 h) {
            return encode_image_rgba8<8>(
                data, w, h, [alpha](const u8* b, u8* o) { encode_block(b, o, alpha); }, pool);
        },
        out_error);
}

} // namespace bc1
} // namespace whiteout::textures
