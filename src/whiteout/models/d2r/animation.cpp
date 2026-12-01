// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/d2r/animation.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <vector>

#include "animation_data.h"
#include "curves.h"

namespace whiteout::models::d2r {
namespace {

bool equalsIgnoringCase(std::string_view a, std::string_view b) {
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return lower(x) == lower(y); });
}

const std::vector<Clip> kNoClips;

} // namespace

AnimationSet::AnimationSet() = default;
AnimationSet::AnimationSet(std::shared_ptr<AnimationData> data) : data_(std::move(data)) {}
AnimationSet::~AnimationSet() = default;
AnimationSet::AnimationSet(const AnimationSet&) = default;
AnimationSet& AnimationSet::operator=(const AnimationSet&) = default;
AnimationSet::AnimationSet(AnimationSet&&) noexcept = default;
AnimationSet& AnimationSet::operator=(AnimationSet&&) noexcept = default;

const std::vector<Clip>& AnimationSet::clips() const {
    return data_ ? data_->clips : kNoClips;
}

std::optional<u32> AnimationSet::find(std::string_view name) const {
    const std::vector<Clip>& all = clips();
    for (u32 i = 0; i < all.size(); ++i) {
        if (all[i].name == name) {
            return i;
        }
    }
    for (u32 i = 0; i < all.size(); ++i) {
        if (equalsIgnoringCase(all[i].name, name)) {
            return i;
        }
    }
    return std::nullopt;
}

std::vector<std::string> AnimationSet::boneTracks(u32 clip) const {
    std::vector<std::string> out;
    if (data_ && clip < data_->tracks.size()) {
        for (const AnimationData::Track& t : data_->tracks[clip].tracks) {
            out.push_back(t.bone);
        }
    }
    return out;
}

std::vector<i32> AnimationSet::bind(u32 clip, std::span<const std::string> boneNames) const {
    std::vector<i32> out(boneNames.size(), -1);
    if (!data_ || clip >= data_->tracks.size()) {
        return out;
    }
    const auto& tracks = data_->tracks[clip].tracks;
    for (std::size_t b = 0; b < boneNames.size(); ++b) {
        for (std::size_t t = 0; t < tracks.size(); ++t) {
            if (tracks[t].bone == boneNames[b]) {
                out[b] = static_cast<i32>(t);
                break;
            }
        }
    }
    return out;
}

const AnimationData::Unpacked& AnimationData::unpack(u32 clip) const {
    Unpacked& u = unpacked[clip];
    std::call_once(u.once, [&] {
        const std::vector<Track>& list = tracks[clip].tracks;
        u.tracks.resize(list.size());
        for (std::size_t t = 0; t < list.size(); ++t) {
            std::string why;
            if (!detail::decodeTrack(file, list[t].at, u.tracks[t], &why)) {
                u.error = clips[clip].name + ", track " + list[t].bone + ": " + why;
                u.tracks.clear();
                return;
            }
        }
        u.ok = true;
    });
    return u;
}

void AnimationSet::sample(u32 clip, f32 seconds, bool looping, std::span<const i32> binding,
                          std::span<BoneTransform> pose) const {
    if (!data_ || !data_->unpacked || clip >= data_->clips.size()) {
        return;
    }
    const AnimationData::Unpacked& u = data_->unpack(clip);
    if (!u.ok) {
        return;
    }
    const Clip& c = data_->clips[clip];
    const detail::SampleParams params =
        detail::sampleParams(c.duration, c.timeStep, seconds, looping);
    const std::size_t n = std::min(binding.size(), pose.size());
    for (std::size_t b = 0; b < n; ++b) {
        const i32 track = binding[b];
        if (track >= 0 && static_cast<std::size_t>(track) < u.tracks.size()) {
            detail::sampleTrack(params, u.tracks[track], pose[b]);
        }
    }
}

bool AnimationSet::prepare(u32 clip, std::string* error) const {
    if (!data_ || !data_->unpacked || clip >= data_->clips.size()) {
        if (error) {
            *error = "no such clip";
        }
        return false;
    }
    const AnimationData::Unpacked& u = data_->unpack(clip);
    if (!u.ok && error) {
        *error = u.error;
    }
    return u.ok;
}

} // namespace whiteout::models::d2r
