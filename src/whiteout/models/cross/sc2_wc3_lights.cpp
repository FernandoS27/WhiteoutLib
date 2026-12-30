// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/cross/sc2_wc3_lights.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <variant>

#include "light_keys.h"

namespace whiteout {
namespace models {
namespace cross {

namespace {

/// The point of [@p lo, @p hi] where @p f, of one valley, is least.
template <class F>
f64 Least(f64 lo, f64 hi, F&& f) {
    constexpr f64 kGolden = 0.6180339887498949;
    f64 a = hi - kGolden * (hi - lo), b = lo + kGolden * (hi - lo);
    f64 fa = f(a), fb = f(b);
    for (int i = 0; i < 32; ++i) {
        if (fa < fb) {
            hi = b;
            b = a;
            fb = fa;
            fa = f(a = hi - kGolden * (hi - lo));
        } else {
            lo = a;
            a = b;
            fa = fb;
            fb = f(b = lo + kGolden * (hi - lo));
        }
    }
    return 0.5 * (lo + hi);
}

/// Whether @p node is a light whose game gives it a range and Warcraft III's
/// falloff nothing.
bool IsRanged(const wem::Node& node) {
    const auto* light = std::get_if<wem::LightPayload>(&node.payload);
    return node.kind == wem::NodeKind::Light && light != nullptr && !node.removed &&
           (light->kind == wem::LightKind::Omni || light->kind == wem::LightKind::Spot) &&
           (light->sc2.has_value() || node.native.find("d3LightType") != nullptr);
}

/// Whether @p light's falloff is still the one a new payload has, at any scale:
/// a rescale divides both terms by its square.
bool HasDefaultFalloff(const wem::LightPayload& light) {
    const wem::LightPayload fresh;
    const f32 ratio = fresh.quadraticFalloff / fresh.damping;
    return light.linearFalloff == 0.0f &&
           std::abs(light.quadraticFalloff - ratio * light.damping) <= 1e-3f * light.quadraticFalloff;
}

} // namespace

std::optional<Wc3Falloff> Wc3FalloffForGamma(f32 start, f32 end) {
    if (!(end > 0.0f)) {
        return std::nullopt;
    }
    // Distances are in ranges, out to twice the light's.
    constexpr int kSteps = 64;
    const f64 flat = std::clamp<f64>(start / end, 0.0, 0.999);
    std::array<f64, kSteps> wanted{};
    const auto at = [](int i) { return (i + 0.5) * 2.0 / kSteps; };
    for (int i = 0; i < kSteps; ++i) {
        const f64 window = std::clamp((1.0 - at(i)) / (1.0 - flat), 0.0, 1.0);
        wanted[i] = window * window;
    }
    const auto apart = [&](f64 damping, f64 linear) {
        f64 sum = 0.0;
        for (int i = 0; i < kSteps; ++i) {
            const f64 d = at(i);
            const f64 falls = -damping * d * d - std::log1p(linear * d);
            const f64 off = std::exp(falls / kSc2LightGamma) - wanted[i];
            sum += d * off * off;
        }
        return sum;
    };
    constexpr f64 kMost = 32.0; // past what a light falling from its centre needs
    const auto dampingFor = [&](f64 linear) {
        return Least(0.0, kMost, [&](f64 damping) { return apart(damping, linear); });
    };
    const f64 linear =
        Least(0.0, kMost, [&](f64 candidate) { return apart(dampingFor(candidate), candidate); });
    const f64 damping = dampingFor(linear);
    Wc3Falloff out;
    out.linear = static_cast<f32>(linear / end);
    out.damping = static_cast<f32>(damping / (static_cast<f64>(end) * end));
    return out;
}

bool CarriesSc2Lights(const wem::Document& document) {
    return std::any_of(document.models.begin(), document.models.end(), [](const wem::Model& model) {
        return std::any_of(model.nodes.nodes.begin(), model.nodes.nodes.end(), IsRanged);
    });
}

Sc2LightReport CrossSc2Lights(wem::Document& document) {
    Sc2LightReport report;
    for (u32 m = 0; m < document.models.size(); ++m) {
        wem::Model& model = document.models[m];
        for (u32 n = 0; n < model.nodes.size(); ++n) {
            wem::Node& node = model.nodes.nodes[n];
            if (!IsRanged(node)) {
                continue;
            }
            auto* light = std::get_if<wem::LightPayload>(&node.payload);
            if (light->sc2) {
                // The game's range is this reference; the plain float beside it
                // is read by nothing.
                if (light->sc2->decay.initValue > 0.0f) {
                    light->attenuationEnd = light->sc2->decay.initValue;
                }
                const bool spot = light->kind == wem::LightKind::Spot;
                const f32 share = spot ? ConeShare(*light) : 1.0f;
                report.spots += spot ? 1u : 0u;
                for (wem::AnimChannel& channel : model.animChannels.channels) {
                    if (channel.target.kind != wem::TrackTarget::Kind::Node ||
                        channel.target.node != n || channel.target.sub != 0) {
                        continue;
                    }
                    if (channel.target.channel == wem::Channel::Color) {
                        RaiseChannel(document, m, channel, 3, kSc2LightGamma);
                    } else if (channel.target.channel == wem::Channel::Intensity) {
                        RaiseChannel(document, m, channel, 1, kSc2LightGamma, share);
                    }
                }
                const auto linear = [](f32 value) {
                    return std::pow(std::max(value, 0.0f), kSc2LightGamma);
                };
                light->color = Vector3f{linear(light->color.x), linear(light->color.y),
                                        linear(light->color.z)};
                light->intensity = linear(light->intensity) * share;
            }
            if (!HasDefaultFalloff(*light)) {
                continue;
            }
            const std::optional<Wc3Falloff> falloff =
                Wc3FalloffForGamma(light->attenuationStart, light->attenuationEnd);
            light->quadraticFalloff = falloff ? falloff->quadratic : 0.0f;
            light->linearFalloff = falloff ? falloff->linear : 0.0f;
            // A light that reaches nothing falls to nothing at once.
            light->damping = falloff ? falloff->damping : 1e20f;
            report.dark += falloff ? 0u : 1u;
            ++report.restated;
        }
    }
    if (report.restated != 0) {
        report.diagnostics.info(wem::DiagCode::LossyKindConversion,
                                std::to_string(report.restated) +
                                    " point light(s) fall off over their own range, in Warcraft III's terms",
                                wem::ElementRef(wem::ElementKind::Document, 0));
    }
    if (report.spots != 0) {
        report.diagnostics.info(wem::DiagCode::LossyKindConversion,
                                std::to_string(report.spots) +
                                    " spot light(s) carry their cone's share of the light into the omni "
                                    "light Warcraft III has instead",
                                wem::ElementRef(wem::ElementKind::Document, 0));
    }
    if (report.dark != 0) {
        report.diagnostics.info(wem::DiagCode::LossyKindConversion,
                                std::to_string(report.dark) + " light(s) reach nothing and fall off at once",
                                wem::ElementRef(wem::ElementKind::Document, 0));
    }
    return report;
}

} // namespace cross
} // namespace models
} // namespace whiteout
