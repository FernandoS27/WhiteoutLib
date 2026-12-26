// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/d2r/item_colour.h>

#include <algorithm>
#include <cmath>
#include <string>

#include "json_readers.h"

namespace whiteout::models::d2r {

namespace {

Vector4f vectorOf(const detail::json::Value& transform, std::string_view key) {
    const detail::json::Value* v = transform.find(key);
    return v ? Vector4f{v->f32Of("x"), v->f32Of("y"), v->f32Of("z"), v->f32Of("w")} : Vector4f{};
}

f32 sat(f32 v) {
    return std::clamp(v, 0.0f, 1.0f);
}

f32 frac(f32 v) {
    return v - std::floor(v);
}

} // namespace

namespace detail {

bool readItemTransforms(const json::Value& doc, ItemTransforms& out, std::string* error) {
    const json::Value& classes = doc.arrayOf("classes");
    if (classes.size() != ItemTransforms::kClasses) {
        if (error) {
            *error = "not a table of nine item colour classes";
        }
        return false;
    }
    for (size_t c = 0; c < ItemTransforms::kClasses; ++c) {
        const json::Value& rows = classes.at(c).arrayOf("transforms");
        for (size_t t = 0; t < std::min(rows.size(), ItemTransforms::kColours); ++t) {
            const json::Value& row = rows.at(t);
            out.classes[c][t] = {vectorOf(row, "colorAdjustment"), vectorOf(row, "hueAdjustment0"),
                                 vectorOf(row, "hueAdjustment1"),  vectorOf(row, "satAdjustment0"),
                                 vectorOf(row, "satAdjustment1"),  vectorOf(row, "colorTint")};
        }
    }
    return true;
}

} // namespace detail

const ColorTransform* ItemTransforms::find(i32 materialClass, i32 colour) const {
    if (!takesItemColour(materialClass) || colour < 0 || colour >= static_cast<i32>(kColours)) {
        return nullptr;
    }
    return &classes[static_cast<size_t>(materialClass)][static_cast<size_t>(colour)];
}

const std::array<std::string_view, ItemTransforms::kColours>& itemColourCodes() {
    static constexpr std::array<std::string_view, ItemTransforms::kColours> kCodes = {
        "whit", "lgry", "dgry", "blac", "lblu", "dblu", "cblu", "lred", "dred", "cred", "lgrn",
        "dgrn", "cgrn", "lyel", "dyel", "lgld", "dgld", "lpur", "dpur", "oran", "bwht"};
    return kCodes;
}

std::optional<i32> itemColourOf(std::string_view code) {
    const auto& codes = itemColourCodes();
    const auto it = std::find(codes.begin(), codes.end(), code);
    return it == codes.end() ? std::nullopt : std::optional<i32>(static_cast<i32>(it - codes.begin()));
}

Vector3f applyItemColour(const ColorTransform& t, const Vector3f& rgb) {
    const f32 r = rgb.x, g = rgb.y, b = rgb.z;
    const f32 high = std::max({r, g, b});
    const f32 range = high - std::min({r, g, b});
    f32 hue = 0.0f, saturation = 0.0f;
    if (range > 0.0f) {
        saturation = range / high;
        const f32 dr = ((high - r) / 6.0f + range * 0.5f) / range;
        const f32 dg = ((high - g) / 6.0f + range * 0.5f) / range;
        const f32 db = ((high - b) / 6.0f + range * 0.5f) / range;
        hue = frac(r == high ? db - dg : g == high ? 1.0f / 3.0f + dr - db : 2.0f / 3.0f + dg - dr);
    }

    // Six bands of the colour's own hue: the reds about 0, then a triangle's
    // top cut flat about each sixth.
    f32 h = frac(hue + t.color.x);
    f32 s = saturation * (1.0f + t.color.y);
    const f32 v = high * (1.0f + t.color.z);
    const f32 red = frac(hue + 0.125f) * 12.0f;
    const f32 at = hue * 12.0f;
    const f32 band[6] = {
        std::min(red, 1.0f) * sat(3.0f - red), sat(at - 0.5f) * sat(3.5f - at), sat(at - 2.5f) * sat(5.5f - at),
        sat(at - 4.5f) * sat(7.5f - at),       sat(at - 6.5f) * sat(9.5f - at), sat(at - 8.5f) * sat(11.5f - at)};
    const f32 hues[6] = {t.hue0.x, t.hue0.y, t.hue0.z, t.hue1.x, t.hue1.y, t.hue1.z};
    const f32 sats[6] = {t.sat0.x, t.sat0.y, t.sat0.z, t.sat1.x, t.sat1.y, t.sat1.z};
    for (int i = 0; i < 6; ++i) {
        h = frac(h + hues[i] * band[i]);
        s += s * sats[i] * band[i];
    }

    Vector3f out{v, v, v};
    if (s != 0.0f) {
        const f32 sector = std::floor(h * 6.0f);
        const f32 f = h * 6.0f - sector;
        const f32 p = v * (1.0f - s);
        const f32 q = v * (1.0f - s * f);
        const f32 u = v * (1.0f - s * (1.0f - f));
        switch (static_cast<int>(sector)) {
        case 0:
            out = {v, u, p};
            break;
        case 1:
            out = {q, v, p};
            break;
        case 2:
            out = {p, v, u};
            break;
        case 3:
            out = {p, q, v};
            break;
        case 4:
            out = {u, p, v};
            break;
        default:
            out = {v, p, q};
            break;
        }
    }
    const auto finish = [&](f32 c, f32 tint) {
        const f32 raised = std::pow(sat(c), t.color.w);
        return raised + (raised * tint - raised) * t.tint.w;
    };
    return {finish(out.x, t.tint.x), finish(out.y, t.tint.y), finish(out.z, t.tint.z)};
}

} // namespace whiteout::models::d2r
