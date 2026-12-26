// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Diablo IV trigger events: what an actor's messages, an effect group's
/// items and a rope's knots start. The subtypes the viewer plays are typed;
/// the rest keep their subtype name.

#include <whiteout/sno/d4/common.h>

#include <array>
#include <string>
#include <variant>
#include <vector>

namespace whiteout::sno::d4 {

struct TriggerConditions {
    f32 chance = 1.f;
    f32 delay = 0.f;
    bool mute = false;
    u32 flags = 0;
    i32 performance = 0; ///< `ePerformanceBehavior`: skipped above the quality setting
};

/// `TriggerCleanup`: per owner event, 0 keep, 1 delete, 2 outro, 3 detach.
struct TriggerCleanup {
    i32 onOwnerDeath = 0, onAnimationEnd = 0, onSequenceEnd = 0;
    i32 onOwnerResurrection = 0, onOwnerDeletion = 0, onOwnerPaused = 0;
};

/// Attach a particle system, light, actor, ... (`snoname` says which group).
struct AddObjectEvent {
    i32 group = -1;
    i32 sno = -1;
    f32 duration = 0.f;
    u32 flags = 0, flagsEx = 0;
    TriggerCleanup cleanup;
    std::array<HardpointLink, 2> links{};
    HardpointLink effectGroupLink;
    Prs transform;
    f32 scale = 1.f;
    Vector2f scalar{1.f, 1.f};
    i32 addType = 0;
    bool doNotParent = false;
    bool billboard = false;
    f32 blendIn = 0.f, blendOut = 0.f;
    u32 seed = 0;
    u32 lookHash = 0;
    i32 appearanceOverride = -1;
    i32 animSetOverride = -1;
    u32 shaderMapOverride = 0xFFFFFFFFu;
    /// Where around `links[1]` a particle system's attractor draws each
    /// particle: 0 the point itself, 1 a ball, 2 a cylinder standing on it.
    i32 attractorVolume = 0;
    f32 attractorRadius = 0.f, attractorHeight = 0.f;
};

/// Place an object once, unparented.
struct SpawnObjectEvent {
    i32 group = -1;
    i32 sno = -1;
    u32 flags = 0, flagsEx = 0;
    std::array<HardpointLink, 2> links{};
    HardpointLink effectGroupLink;
    Prs transform;
    f32 scale = 1.f;
    Vector2f scalar{1.f, 1.f};
    u32 seed = 0;
    u32 lookHash = 0;
    u32 shaderMapOverride = 0xFFFFFFFFu;
    f32 life = 0.f;
};

struct AddEffectGroupEvent {
    i32 effectGroup = -1;
    u32 flags = 0, flagsEx = 0;
    std::array<HardpointLink, 2> links{};
    HardpointLink effectGroupLink;
    Prs transform;
    Vector3f scale{1.f, 1.f, 1.f};
    Vector2f scalar{1.f, 1.f};
    bool playOnOwner = false;
    /// `fOverrideScalarValues`: the group's own events take `scalar` for theirs.
    bool overrideScalars = false;
    /// `fOverrideHardpoint`: the group's own events play on `links` instead of theirs.
    bool overrideHardpoint = false;
};

struct AddTrailEvent {
    i32 trail = -1;
    f32 duration = 0.f;
    u32 flags = 0, flagsEx = 0;
    TriggerCleanup cleanup;
    HardpointLink base;
    std::vector<HardpointLink> extraLinks; ///< At most 7 more
    Vector2f scalar{1.f, 1.f};
    u32 seed = 0;
};

struct RopeAttachPoint {
    HardpointLink link;
    u32 targetLocator = 0;
    i32 targetType = 0;
    Prs offset;
};

struct AddRopeEvent {
    i32 rope = -1;
    f32 duration = 0.f;
    u32 flags = 0, flagsEx = 0;
    TriggerCleanup cleanup;
    std::array<RopeAttachPoint, 2> ends{};
    std::vector<RopeAttachPoint> extra;
    Vector2f scalar{1.f, 1.f};
    u32 seed = 0;
};

struct ChangeLookEvent {
    i32 appearance = -1;
    u32 lookHash = 0;
    bool affectOwner = false;
};

/// A subtype the viewer does not play; TriggerEvent::typeName names it.
struct OtherEvent {};

using TriggerEventData = std::variant<OtherEvent, AddObjectEvent, SpawnObjectEvent, AddEffectGroupEvent,
                                      AddTrailEvent, AddRopeEvent, ChangeLookEvent>;

struct TriggerEvent {
    u32 type = 0;         ///< `dwType`
    std::string typeName; ///< "TriggerEventAddObject", ...
    TriggerConditions conditions;
    TriggerEventData data;
};

/// `MsgTriggeredEvent`: what a message starts. Keys: 5000 play (inside effect
/// groups), 1000 create, 17 death, ...
struct MsgEvent {
    i32 msgKey = 0;
    std::vector<TriggerEvent> events;
    f32 cooldown = 0.f;
    u32 id = 0;
};

} // namespace whiteout::sno::d4
