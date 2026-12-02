// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "json_readers.h"

namespace whiteout::models::d2r {
namespace detail {
namespace {

Vector3f readVector(const json::Value& v) {
    return {v.f32Of("x"), v.f32Of("y"), v.f32Of("z")};
}

// A `SpawnVFX` event's parameters, each named by its `parameterName`.
TimelineVfx readVfx(const json::Value& event) {
    TimelineVfx vfx;
    vfx.time = event.f32Of("eventTimestamp");
    const json::Value& params = event.arrayOf("eventParams");
    for (std::size_t i = 0; i < params.size(); ++i) {
        const json::Value& p = params.at(i);
        const std::string& name = p.stringOf("parameterName");
        const json::Value* value = p.find("value");
        if (!value) {
            continue;
        }
        if (name == "filename") {
            vfx.file = value->asString();
        } else if (name == "boneName") {
            vfx.bone = value->asString();
        } else if (name == "orientationBoneName") {
            vfx.orientationBone = value->asString();
        } else if (name == "attachToEntity") {
            vfx.attachToEntity = value->asBool();
        } else if (name == "attachToDeadBody") {
            vfx.attachToDeadBody = value->asBool();
        } else if (name == "hardKillOnTimeout") {
            vfx.hardKillOnTimeout = value->asBool();
        } else if (name == "translationOffset") {
            vfx.translation = readVector(*value);
        } else if (name == "rotationOffset") {
            vfx.rotation = readVector(*value);
        }
    }
    return vfx;
}

} // namespace

bool readTimelines(const json::Value& doc, AnimationTimelines& out, std::string* error) {
    if (doc.stringOf("type") != "AnimationTimelines") {
        if (error) {
            *error = "not animation timelines";
        }
        return false;
    }
    const json::Value* timelines = doc.find("timelines");
    if (!timelines || !timelines->isObject()) {
        return true;
    }
    for (std::size_t i = 0; i < timelines->size(); ++i) {
        const json::Member& m = timelines->memberAt(i);
        AnimationTimeline timeline;
        timeline.name = m.key;
        timeline.duration = m.value.f32Of("duration");
        const json::Value& events = m.value.arrayOf("animationEvents");
        for (std::size_t e = 0; e < events.size(); ++e) {
            const json::Value& event = events.at(e);
            if (event.stringOf("type") == "SpawnVFX") {
                timeline.vfx.push_back(readVfx(event));
            }
        }
        out.timelines.push_back(std::move(timeline));
    }
    return true;
}

} // namespace detail

const AnimationTimeline* AnimationTimelines::find(std::string_view name) const {
    const std::string key = detail::lowerPath(name);
    for (const AnimationTimeline& t : timelines) {
        if (detail::lowerPath(t.name) == key) {
            return &t;
        }
    }
    return nullptr;
}

} // namespace whiteout::models::d2r
