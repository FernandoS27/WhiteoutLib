// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "json_readers.h"

namespace whiteout::models::d2r {
namespace detail {
namespace {

bool fail(std::string* error, std::string why) {
    if (error) {
        *error = std::move(why);
    }
    return false;
}

} // namespace

bool readStateMachine(const json::Value& doc, StateMachine& out, std::string* error) {
    if (doc.stringOf("type") != "AnimationStateMachine") {
        return fail(error, "not an animation state machine");
    }
    out.name = doc.stringOf("name");
    out.unitType = doc.stringOf("unitType");

    const json::Value& animations = doc.arrayOf("animations");
    for (std::size_t i = 0; i < animations.size(); ++i) {
        const json::Value& a = animations.at(i);
        StateMachineClip clip;
        clip.name = a.stringOf("name");
        clip.path = a.stringOf("filename");
        // `<folder>/<clip>.animation`: the clip of that file name in the folder's
        // combined.animations. The item's own name is what states bind to.
        const std::size_t slash = clip.path.find_last_of("/\\");
        clip.folder = slash == std::string::npos ? std::string() : clip.path.substr(0, slash);
        std::string file = slash == std::string::npos ? clip.path : clip.path.substr(slash + 1);
        if (const std::size_t dot = file.rfind('.'); dot != std::string::npos) {
            file.resize(dot);
        }
        clip.animation = file.empty() ? clip.name : file;
        clip.timeline = a.stringOf("timeline");
        out.clips.push_back(std::move(clip));
    }

    const json::Value& states = doc.arrayOf("states");
    for (std::size_t i = 0; i < states.size(); ++i) {
        const json::Value& s = states.at(i);
        AnimationState state;
        state.name = s.stringOf("_name");
        state.entryName = s.stringOf("name");
        state.stateId = static_cast<i32>(s.numberOf("stateId"));
        state.modeId = static_cast<i32>(s.numberOf("modeId"));
        state.loopCount = static_cast<i32>(s.numberOf("loopCount"));
        if (const json::Value* bindings = s.find("animationBindings"); bindings && bindings->isObject()) {
            for (std::size_t k = 0; k < bindings->size(); ++k) {
                const json::Member& m = bindings->memberAt(k);
                std::vector<std::string> names;
                for (std::size_t n = 0; n < m.value.size(); ++n) {
                    names.push_back(m.value.at(n).asString());
                }
                state.bindings[m.key] = std::move(names);
            }
        }
        out.states.push_back(std::move(state));
    }

    const json::Value& transitions = doc.arrayOf("transitions");
    for (std::size_t i = 0; i < transitions.size(); ++i) {
        const json::Value& group = transitions.at(i);
        const i32 from = static_cast<i32>(group.numberOf("from"));
        const json::Value& settings = group.arrayOf("settings");
        for (std::size_t k = 0; k < settings.size(); ++k) {
            const json::Value& t = settings.at(k);
            out.transitions.push_back({from, static_cast<i32>(t.numberOf("to")), t.f32Of("crossfadeSeconds")});
        }
    }
    return true;
}

} // namespace detail

std::string StateMachineClip::animationsPath() const {
    return folder.empty() ? std::string("combined.animations") : folder + "/combined.animations";
}

std::string StateMachineClip::timelinesPath() const {
    return folder.empty() ? std::string("combined.timelines") : folder + "/combined.timelines";
}

std::string StateMachineClip::timelineName() const {
    if (timeline.empty()) {
        return animation;
    }
    const std::size_t slash = timeline.find_last_of("/\\");
    std::string stem = slash == std::string::npos ? timeline : timeline.substr(slash + 1);
    if (const std::size_t dot = stem.rfind('.'); dot != std::string::npos) {
        stem.resize(dot);
    }
    return stem;
}

const std::vector<std::string>* AnimationState::clipsFor(std::string_view weaponClass) const {
    auto it = bindings.find(std::string(weaponClass));
    return it == bindings.end() || it->second.empty() ? nullptr : &it->second;
}

const StateMachineClip* StateMachine::clip(std::string_view clipName) const {
    for (const StateMachineClip& c : clips) {
        if (c.name == clipName) {
            return &c;
        }
    }
    return nullptr;
}

const AnimationState* StateMachine::state(std::string_view stateName) const {
    for (const AnimationState& s : states) {
        if (s.name == stateName) {
            return &s;
        }
    }
    return nullptr;
}

const AnimationState* StateMachine::stateById(i32 stateId) const {
    for (const AnimationState& s : states) {
        if (s.stateId == stateId) {
            return &s;
        }
    }
    return nullptr;
}

std::optional<f32> StateMachine::crossfade(i32 fromStateId, i32 toStateId) const {
    for (const StateTransition& t : transitions) {
        if (t.from == fromStateId && t.to == toStateId) {
            return t.crossfadeSeconds;
        }
    }
    return std::nullopt;
}

std::vector<std::string> StateMachine::animationsPaths() const {
    std::vector<std::string> out;
    for (const StateMachineClip& c : clips) {
        std::string p = c.animationsPath();
        bool seen = false;
        for (const std::string& o : out) {
            seen = seen || detail::lowerPath(o) == detail::lowerPath(p);
        }
        if (!seen) {
            out.push_back(std::move(p));
        }
    }
    return out;
}

} // namespace whiteout::models::d2r
