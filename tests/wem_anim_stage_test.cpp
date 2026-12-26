// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// G-C (WEM_ANIMATION_RUNTIME_PLAN.md §9-§11): a pose stage baked into keys
/// plays what the stage played. Each fixture is posed by the `Animator` and the
/// `StageRunner`, baked as an export bakes it, and the baked clip — no stage
/// left — posed again: the driven nodes must stand where they stood.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <set>
#include <span>
#include <sstream>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/wem/anim/animator.h>
#include <whiteout/models/wem/anim/stage_bake.h>
#include <whiteout/models/wem/anim/stages.h>
#include <whiteout/models/wem/document.h>
#include <whiteout/models/wem/nodes/remove.h>
#include <whiteout/models/wem/rigging/ik.h>
#include <whiteout/models/wem/validate.h>

#include "whiteout/common/binary_reader.h"
#include "whiteout/common/binary_writer.h"
#include "whiteout/common/streams.h"
#include "whiteout/models/wem/binary_read_visitor.h"
#include "whiteout/models/wem/binary_write_visitor.h"

using namespace whiteout;
using namespace whiteout::models;
using namespace whiteout::models::wem;

namespace {

template <class T>
void Append(std::vector<u8>& bytes, const T& value) {
    const u8* at = reinterpret_cast<const u8*>(&value);
    bytes.insert(bytes.end(), at, at + sizeof(T));
}

Quaternion AboutZ(f32 degrees) {
    const f32 half = degrees * 3.14159265f / 360.0f;
    return Quaternion{0, 0, std::sin(half), std::cos(half)};
}

/// A pivot rig: a root turning about z, a head on it, and a target helper
/// that travels in a loop around the head.
struct Rig {
    Document document;
    u32 root = 0, head = 1, target = 2, tip = 3;
    u32 clip = 0;

    u32 channel(u32 node, Channel kind) {
        Model& model = document.models[0];
        AnimChannel entry;
        entry.id = model.animChannels.nextFreeId();
        entry.target.kind = TrackTarget::Kind::Node;
        entry.target.node = node;
        entry.target.channel = kind;
        entry.valueType = kind == Channel::Rotation ? geom::AttrType::Quat : geom::AttrType::F32x3;
        return model.animChannels.add(entry);
    }

    Rig() {
        document.profiles = {ProfileId::Wc3Reforged, ProfileId::Sc2};
        document.defaultProfile = ProfileId::Wc3Reforged;
        Model& model = document.models.emplace_back();
        const auto node = [&](const char* name, u32 parent, Vector3f pivot, NodeKind kind) {
            Node made;
            made.name = name;
            made.parent = parent;
            made.pivot = pivot;
            made.kind = kind;
            return model.nodes.add(made);
        };
        root = node("root", kInvalidNode, Vector3f{0, 0, 0}, NodeKind::Bone);
        head = node("head", root, Vector3f{0, 0, 10}, NodeKind::Bone);
        target = node("target", kInvalidNode, Vector3f{0, 0, 0}, NodeKind::Helper);
        tip = node("tip", head, Vector3f{5, 0, 10}, NodeKind::Bone);

        Clip made;
        made.name = "Stand";
        made.model = 0;
        made.duration = 2.0f;
        made.looping = true;
        SubTrackContainer& body = made.containers.emplace_back();
        // The root sways, and the target circles, both looping.
        SubTrack sway;
        sway.channel = channel(root, Channel::Rotation);
        sway.interp = Interpolation::Linear;
        sway.times = {0.0f, 1.0f, 2.0f};
        for (const f32 deg : {0.0f, 25.0f, 0.0f}) {
            Append(sway.values, AboutZ(deg));
        }
        body.subTracks.push_back(sway);
        SubTrack circle;
        circle.channel = channel(target, Channel::Translation);
        circle.interp = Interpolation::Linear;
        for (int k = 0; k <= 8; ++k) {
            const f32 a = static_cast<f32>(k) / 8.0f * 6.2831853f;
            circle.times.push_back(static_cast<f32>(k) * 0.25f);
            Append(circle.values, Vector3f{30.0f * std::cos(a), 30.0f * std::sin(a), 12.0f});
        }
        body.subTracks.push_back(circle);
        document.clips.push_back(made);
    }

    /// A stage reading @p nodes: a constraint's sources, numbered from 1 at
    /// full weight (a Link's disabled), or an IK stage's goal and pole.
    PoseStage& stage(StageKind kind, std::vector<u32> driven, std::vector<u32> nodes) {
        PoseStage made;
        made.id = static_cast<u32>(document.models[0].poseStages.size()) + 1;
        made.name = ToString(kind);
        made.kind = kind;
        made.driven = std::move(driven);
        if (IsConstraint(kind)) {
            for (const u32 node : nodes) {
                made.sources.push_back(StageSource{static_cast<u32>(made.sources.size()) + 1, node,
                                                   kind == StageKind::Link ? 0.0f : 1.0f});
            }
        } else {
            made.targets = std::move(nodes);
        }
        CaptureStageOffset(document, 0, made);
        document.models[0].poseStages.push_back(made);
        return document.models[0].poseStages.back();
    }

    /// @p stage's source @p source's channel, keyed at @p times to @p values;
    /// stepped for a Link, whose values are its shares.
    void key(const PoseStage& stage, u32 source, std::vector<f32> times, std::vector<f32> values) {
        Model& model = document.models[0];
        AnimChannel entry;
        entry.id = model.animChannels.nextFreeId();
        entry.target.kind = TrackTarget::Kind::Node;
        entry.target.node = stage.driven.front();
        entry.target.channel =
            stage.kind == StageKind::Link ? Channel::StageSourceEnabled : Channel::StageSourceWeight;
        entry.target.sub = StageSub(stage.id, source);
        entry.valueType = geom::AttrType::F32;
        model.animChannels.add(entry);
        SubTrack track;
        track.channel = entry.id;
        track.interp = stage.kind == StageKind::Link ? Interpolation::Step : Interpolation::Linear;
        track.times = std::move(times);
        for (const f32 value : values) {
            Append(track.values, value);
        }
        document.clips[clip].containers[0].subTracks.push_back(track);
    }
};

/// Every node's frame at @p seconds, staged or not.
std::vector<Matrix44f> Frames(const Document& document, f32 seconds, bool staged) {
    const Animator animator(document, 0);
    Mix mix;
    mix.plays.push_back(Play{0, seconds, 1.0f, true});
    mix.worldSeconds = seconds;
    Pose pose;
    animator.evaluate(mix, pose);
    if (staged) {
        StageRunner runner(document, 0);
        runner.run(animator, mix, pose, seconds, document.clips[0].looping ? document.clips[0].duration : 0.0f,
                   nullptr);
    }
    return pose.frame;
}

f32 Worst(const Matrix44f& a, const Matrix44f& b) {
    f32 worst = 0;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            worst = std::max(worst, std::fabs(a.data[i][j] - b.data[i][j]));
        }
    }
    return worst;
}

Vector3f OriginOf(const Matrix44f& m) {
    return Vector3f{m.data[3][0], m.data[3][1], m.data[3][2]};
}

/// The stage's pose against the bake's, for @p target, at a spread of times;
/// and the key counts the bake wrote. A loop whose stage changes over it (a
/// Link that switches) need not meet its own start.
void CheckBake(const Document& staged, u32 node, ProfileId target, f32 tolerance, bool seamless = true) {
    Document baked = staged;
    Diagnostics report;
    BakeStages(baked, target, nullptr, report);
    CHECK(baked.models[0].poseStages.empty());
    CHECK(report.countOf(DiagCode::AnimStageBaked) == staged.models[0].poseStages.size());
    for (const f32 at : {0.0f, 0.1f, 0.37f, 0.8f, 1.25f, 1.6f, 1.99f}) {
        INFO("at " << at);
        CHECK(Worst(Frames(staged, at, true)[node], Frames(baked, at, false)[node]) < tolerance);
    }
    // At most one key per sixtieth of a second on each channel it wrote.
    for (const SubTrack& track : baked.clips[0].containers[0].subTracks) {
        CHECK(track.times.size() <= static_cast<std::size_t>(std::ceil(staged.clips[0].duration * 60.0f)) + 1);
    }
    // A loop with looping inputs is seamless.
    if (seamless) {
        CHECK(Worst(Frames(baked, 0.0f, false)[node], Frames(baked, staged.clips[0].duration, false)[node]) <
              tolerance);
    }
}

} // namespace

TEST_CASE("wem a Look At turns its node toward the source and bakes to the same pose",
          "[wem][anim][stages]") {
    Rig rig;
    rig.stage(StageKind::LookAt, {rig.head}, {rig.target});
    // Aimed: the head's x axis runs from the head to the target.
    for (const f32 at : {0.3f, 1.1f}) {
        const std::vector<Matrix44f> frames = Frames(rig.document, at, true);
        const Vector3f head{frames[rig.head].data[3][0], frames[rig.head].data[3][1], frames[rig.head].data[3][2]};
        const Vector3f target{frames[rig.target].data[3][0], frames[rig.target].data[3][1],
                              frames[rig.target].data[3][2]};
        const Vector3f axis = Vector3f{frames[rig.head].data[0][0], frames[rig.head].data[0][1],
                                       frames[rig.head].data[0][2]}
                                  .normalized();
        CHECK(axis.dot((target - head).normalized()) > 0.9999f);
    }
    CheckBake(rig.document, rig.head, ProfileId::Wc3Reforged, 0.02f);
    CheckBake(rig.document, rig.head, ProfileId::Sc2, 0.02f);
}

TEST_CASE("wem a loop that ends elsewhere than it starts is baked to its own end", "[wem][anim][stages]") {
    // The target goes half round: at the end the head looks the other way from
    // the start. A clip read by StarCraft II's rule plays its first pose at its
    // duration, and the bake's last key took that (the zergling's scythes, over
    // the last 16 ms of Flail).
    for (const ReadRule rule : {ReadRule::Wc3, ReadRule::Sc2}) {
        Rig rig;
        Clip& clip = rig.document.clips[0];
        clip.readRule = rule;
        SubTrack& half = clip.containers[0].subTracks.back();
        half.values.clear();
        for (int k = 0; k <= 8; ++k) {
            const f32 a = static_cast<f32>(k) / 8.0f * 3.14159265f;
            Append(half.values, Vector3f{30.0f * std::cos(a), 30.0f * std::sin(a), 12.0f});
        }
        rig.stage(StageKind::LookAt, {rig.head}, {rig.target});
        INFO("rule " << static_cast<int>(rule));
        CheckBake(rig.document, rig.head, ProfileId::Sc2, 0.02f, false);
        Document baked = rig.document;
        Diagnostics report;
        BakeStages(baked, ProfileId::Sc2, nullptr, report);
        for (const f32 at : {1.985f, 1.991f, 1.996f, 1.999f}) {
            INFO("at " << at);
            CHECK(Worst(Frames(rig.document, at, true)[rig.head], Frames(baked, at, false)[rig.head]) < 0.02f);
        }
    }
}

TEST_CASE("wem a Look At keeps its up axis toward the up node", "[wem][anim][stages]") {
    Rig rig;
    PoseStage& look = rig.stage(StageKind::LookAt, {rig.head}, {rig.target});
    look.up = Vector3f{0, 1, 0};
    look.upNode = rig.root;
    for (const f32 at : {0.3f, 1.1f}) {
        const std::vector<Matrix44f> frames = Frames(rig.document, at, true);
        const Vector3f head = OriginOf(frames[rig.head]);
        const Vector3f forward = (OriginOf(frames[rig.target]) - head).normalized();
        const Vector3f up =
            Vector3f{frames[rig.head].data[1][0], frames[rig.head].data[1][1], frames[rig.head].data[1][2]}.normalized();
        const Vector3f hint = OriginOf(frames[rig.root]) - head;
        const Vector3f square = (hint - forward * hint.dot(forward)).normalized();
        CHECK(up.dot(square) > 0.999f);
    }
}

TEST_CASE("wem a Position stands at its sources' weighted place", "[wem][anim][stages]") {
    Rig rig;
    PoseStage& position = rig.stage(StageKind::Position, {rig.tip}, {rig.target, rig.root});
    position.sources[0].weight = 0.25f;
    position.sources[1].weight = 0.75f;
    for (const f32 at : {0.2f, 0.9f}) {
        const std::vector<Matrix44f> frames = Frames(rig.document, at, true);
        const Vector3f want = OriginOf(frames[rig.target]) * 0.25f + OriginOf(frames[rig.root]) * 0.75f;
        CHECK((OriginOf(frames[rig.tip]) - want).length() < 1e-3f);
    }
    CheckBake(rig.document, rig.tip, ProfileId::Wc3Reforged, 0.02f);
}

TEST_CASE("wem a Position that keeps its offset starts where the node stood", "[wem][anim][stages]") {
    Rig rig;
    PoseStage& position = rig.stage(StageKind::Position, {rig.tip}, {rig.target});
    position.keepOffset = true;
    CaptureStageOffset(rig.document, 0, position);
    Mix rest;
    rest.globals = false;
    const Animator animator(rig.document, 0);
    Pose free;
    animator.evaluate(rest, free);
    Pose held = free;
    StageRunner(rig.document, 0).constrain(animator, rest, held);
    CHECK((OriginOf(held.frame[rig.tip]) - OriginOf(free.frame[rig.tip])).length() < 1e-3f);
}

TEST_CASE("wem a source's weight is keyed like any node channel", "[wem][anim][stages]") {
    Rig rig;
    const PoseStage& position = rig.stage(StageKind::Position, {rig.tip}, {rig.target, rig.root});
    // The target's share runs from all of it to none over the clip.
    rig.key(position, 1, {0.0f, 2.0f}, {1.0f, 0.0f});
    const std::vector<Matrix44f> early = Frames(rig.document, 0.0f, true);
    CHECK((OriginOf(early[rig.tip]) - (OriginOf(early[rig.target]) + OriginOf(early[rig.root])) * 0.5f).length() <
          1e-3f);
    const std::vector<Matrix44f> late = Frames(rig.document, 1.999f, true);
    CHECK((OriginOf(late[rig.tip]) - OriginOf(late[rig.root])).length() < 0.05f);
}

TEST_CASE("wem an Orientation turns its node as its source turns", "[wem][anim][stages]") {
    Rig rig;
    rig.stage(StageKind::Orientation, {rig.target}, {rig.head});
    const std::vector<Matrix44f> frames = Frames(rig.document, 0.7f, true);
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            CHECK(std::fabs(frames[rig.target].data[r][c] - frames[rig.head].data[r][c]) < 1e-4f);
        }
    }
    CheckBake(rig.document, rig.target, ProfileId::Wc3Reforged, 0.02f);
}

namespace {

/// An explicit-bind rig, as StarCraft II's: a root scaled by @p rootScale, an
/// arm on it whose rotation plays a BONE value off its bind, and a free helper
/// turned about z. An Orientation drives the arm by the helper.
struct ExplicitRig {
    Document document;
    u32 root = 0, arm = 1, aim = 2;

    ExplicitRig(Vector3f rootScale, bool keepOffset) {
        document.profiles = {ProfileId::Sc2};
        document.defaultProfile = ProfileId::Sc2;
        Model& model = document.models.emplace_back();
        model.nodes.rig = RigConvention::ExplicitBind;
        const auto node = [&](const char* name, u32 parent, const Transform& local) {
            Node made;
            made.name = name;
            made.parent = parent;
            made.kind = NodeKind::Bone;
            made.local = local;
            return model.nodes.add(made);
        };
        root = node("root", kInvalidNode, Transform{Vector3f{0, 0, 0}, Quaternion{0, 0, 0, 1}, rootScale});
        arm = node("arm", root, Transform{Vector3f{0, 0, 4}, AboutZ(30), Vector3f{1, 1, 1}});
        aim = node("aim", kInvalidNode, Transform{Vector3f{5, 0, 0}, AboutZ(-50), Vector3f{1, 1, 1}});
        AnimChannel bone;
        bone.id = model.animChannels.nextFreeId();
        bone.target.kind = TrackTarget::Kind::Node;
        bone.target.node = arm;
        bone.target.channel = Channel::Rotation;
        bone.valueType = geom::AttrType::Quat;
        Append(bone.initValue, AboutZ(80));
        model.animChannels.add(bone);

        PoseStage stage;
        stage.id = 1;
        stage.kind = StageKind::Orientation;
        stage.driven = {arm};
        stage.sources = {StageSource{1, aim, 1.0f}};
        stage.keepOffset = keepOffset;
        CaptureStageOffset(document, 0, stage);
        model.poseStages.push_back(stage);
    }

    /// The rest a host draws, the bind, and the same with the stages run.
    std::pair<Pose, Pose> rest() const {
        const Animator animator(document, 0);
        Mix none;
        none.globals = false;
        Pose bind;
        animator.evaluate(none, bind);
        animator.standAtBind(bind);
        Pose held = bind;
        StageRunner(document, 0).constrain(animator, none, held);
        return {bind, held};
    }
};

} // namespace

TEST_CASE("wem an Orientation that keeps its offset leaves an explicit rig at its bind", "[wem][anim][stages]") {
    // The offset is taken where a host draws the rest, not at the BONE value.
    const ExplicitRig rig(Vector3f{1, 1, 1}, true);
    Mix none;
    none.globals = false;
    Pose played;
    Animator(rig.document, 0).evaluate(none, played);
    CHECK(std::fabs(played.local[rig.arm].rotation.dot(AboutZ(80))) > 0.9999f);
    const auto [bind, held] = rig.rest();
    CHECK(std::fabs(bind.local[rig.arm].rotation.dot(AboutZ(30))) > 0.9999f);
    CHECK(Worst(held.frame[rig.arm], bind.frame[rig.arm]) < 1e-4f);
}

TEST_CASE("wem an Orientation turns an explicit rig's bone and leaves its scale", "[wem][anim][stages]") {
    {
        const ExplicitRig rig(Vector3f{2, 2, 2}, false);
        const auto [bind, held] = rig.rest();
        const Vector3f arm = Vector3f{held.frame[rig.arm].data[0][0], held.frame[rig.arm].data[0][1],
                                      held.frame[rig.arm].data[0][2]}
                                 .normalized();
        const Vector3f aim = Vector3f{held.frame[rig.aim].data[0][0], held.frame[rig.aim].data[0][1],
                                      held.frame[rig.aim].data[0][2]}
                                 .normalized();
        CHECK(arm.dot(aim) > 0.9999f);
    }
    // Under an unevenly scaled parent no local rotation matches the frame
    // exactly; the bone turns, and its scale and place stay as keyed.
    const ExplicitRig rig(Vector3f{1, 2, 0.5f}, false);
    const auto [bind, held] = rig.rest();
    const Transform& before = bind.local[rig.arm];
    const Transform& after = held.local[rig.arm];
    CHECK((after.scale - before.scale).length() < 1e-5f);
    CHECK((after.translation - before.translation).length() < 1e-5f);
    CHECK(std::fabs(after.rotation.dot(before.rotation)) < 0.99f);
}

namespace {

Quaternion AboutY(f32 degrees) {
    const f32 half = degrees * 3.14159265f / 360.0f;
    return Quaternion{0, std::sin(half), 0, std::cos(half)};
}

/// A leg on an explicit-bind rig under a root scaled by @p rootScale: the knee
/// rests bent @p restDeg about y (positive: forward, toward +x) and a clip
/// plays it at @p playDeg; a goal helper stands @p lift above the played foot.
struct ExplicitLeg {
    Document document;
    u32 root = 0, hip = 1, knee = 2, foot = 3, goal = 4;

    ExplicitLeg(Vector3f rootScale, f32 restDeg, f32 playDeg, StageKind kind, Vector3f lift) {
        document.profiles = {ProfileId::Sc2};
        document.defaultProfile = ProfileId::Sc2;
        Model& model = document.models.emplace_back();
        model.nodes.rig = RigConvention::ExplicitBind;
        const auto node = [&](const char* name, u32 parent, const Vector3f& at, const Quaternion& turn,
                              const Vector3f& scale) {
            Node made;
            made.name = name;
            made.parent = parent;
            made.kind = NodeKind::Bone;
            made.local = Transform{at, turn, scale};
            return model.nodes.add(made);
        };
        root = node("root", kInvalidNode, Vector3f{0, 0, 0}, Quaternion{0, 0, 0, 1}, rootScale);
        hip = node("hip", root, Vector3f{0, 0, 4}, AboutZ(20), Vector3f{1, 1, 1});
        knee = node("knee", hip, Vector3f{0, 0, -2}, AboutY(restDeg), Vector3f{1, 1, 1});
        foot = node("foot", knee, Vector3f{0, 0, -2}, Quaternion{0, 0, 0, 1}, Vector3f{1, 1, 1});
        model.nodes.nodes[foot].rig.limb = RigLimb::Leg;
        AnimChannel bone;
        bone.id = model.animChannels.nextFreeId();
        bone.target.kind = TrackTarget::Kind::Node;
        bone.target.node = knee;
        bone.target.channel = Channel::Rotation;
        bone.valueType = geom::AttrType::Quat;
        Append(bone.initValue, AboutY(playDeg));
        model.animChannels.add(bone);
        const Pose played = posed();
        goal = node("goal", kInvalidNode, Origin(played.frame[foot]) + lift, Quaternion{0, 0, 0, 1},
                    Vector3f{1, 1, 1});
        model.nodes.nodes[goal].kind = NodeKind::Helper;
        PoseStage stage;
        stage.id = 1;
        stage.kind = kind;
        stage.driven = {hip, knee, foot};
        stage.targets = {goal};
        model.poseStages.push_back(stage);
    }

    static Vector3f Origin(const Matrix44f& m) { return Vector3f{m.data[3][0], m.data[3][1], m.data[3][2]}; }

    /// The clip's pose, and the same with the stages run when @p staged.
    Pose posed(bool staged = false) const {
        const Animator animator(document, 0);
        Mix none;
        none.globals = false;
        Pose pose;
        animator.evaluate(none, pose);
        if (staged)
            StageRunner(document, 0).constrain(animator, none, pose);
        return pose;
    }

    /// How far forward (+x, as the hip's turn carries it) the knee stands off
    /// the hip-to-foot line.
    f32 kneeForward(const Pose& pose) const {
        const Vector3f top = Origin(pose.frame[hip]);
        const Vector3f line = (Origin(pose.frame[foot]) - top).normalized();
        const Vector3f off = Origin(pose.frame[knee]) - top;
        const Vector3f across = off - line * off.dot(line);
        const Vector3f forward = AboutZ(20).rotate_vector(Vector3f{1, 0, 0});
        return across.dot(forward);
    }
};

} // namespace

TEST_CASE("wem IK on an explicit rig reaches its goal under an unevenly scaled root and keeps each bone's "
          "scale and place",
          "[wem][anim][stages]") {
    for (const StageKind kind : {StageKind::LimbIk, StageKind::ChainIk}) {
        INFO("kind " << static_cast<int>(kind));
        const ExplicitLeg leg(Vector3f{1, 1.25f, 0.8f}, 25.0f, 25.0f, kind, Vector3f{0.3f, 0.2f, 0.5f});
        const Pose before = leg.posed();
        const Pose after = leg.posed(true);
        CHECK((ExplicitLeg::Origin(after.frame[leg.foot]) - ExplicitLeg::Origin(after.frame[leg.goal])).length() <
              1e-3f);
        for (const u32 node : {leg.hip, leg.knee}) {
            CHECK((after.local[node].scale - before.local[node].scale).length() < 1e-5f);
            CHECK((after.local[node].translation - before.local[node].translation).length() < 1e-5f);
        }
    }
}

TEST_CASE("wem a Limb stage bends a knee the way it rests, whichever way a clip leans it near straight",
          "[wem][anim][stages]") {
    // A walk passes its knee through straight and leans it a degree backward:
    // the solve must not flip the knee there.
    for (const f32 lean : {-1.0f, -0.2f, 0.0f, 0.2f, 1.0f}) {
        INFO("lean " << lean);
        const ExplicitLeg leg(Vector3f{1, 1, 1}, 25.0f, lean, StageKind::LimbIk, Vector3f{0, 0, 0.8f});
        const Pose solved = leg.posed(true);
        CHECK(leg.kneeForward(solved) > 0.3f);
    }
    // A rest that is straight too: a leg bends forward.
    const ExplicitLeg straight(Vector3f{1, 1, 1}, 0.0f, -1.0f, StageKind::LimbIk, Vector3f{0, 0, 0.8f});
    CHECK(straight.kneeForward(straight.posed(true)) > 0.3f);
    // A knee the clip bends clearly backward, as a reverse-jointed leg's, keeps
    // that side.
    const ExplicitLeg reverse(Vector3f{1, 1, 1}, 25.0f, -30.0f, StageKind::LimbIk, Vector3f{0, 0, 0.3f});
    CHECK(reverse.kneeForward(reverse.posed(true)) < -0.3f);
}

TEST_CASE("wem a stage's weight may be any number a file or a script holds", "[wem][anim][stages]") {
    const f32 nan = std::nanf("");
    const f32 inf = HUGE_VALF;
    const auto finite = [](const Pose& pose) {
        return std::all_of(pose.frame.begin(), pose.frame.end(), [](const Matrix44f& m) {
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    if (!std::isfinite(m.data[r][c]))
                        return false;
            return true;
        });
    };
    const auto same = [](const Pose& a, const Pose& b) {
        f32 worst = 0;
        for (std::size_t i = 0; i < a.frame.size(); ++i)
            worst = std::max(worst, Worst(a.frame[i], b.frame[i]));
        return worst == 0.0f;
    };
    for (const RigConvention rig : {RigConvention::ExplicitBind, RigConvention::PivotRelative}) {
        for (u32 k = 0; k < static_cast<u32>(StageKind::Count); ++k) {
            const StageKind kind = static_cast<StageKind>(k);
            if (IsPhysicsStage(kind))
                continue;
            INFO("kind " << ToString(kind) << ", rig " << static_cast<int>(rig));
            // As the stage's own weight, then keyed over it by a clip or a host.
            for (const bool keyed : {false, true}) {
                const auto posed = [&](f32 weight, f32 source) {
                    ExplicitLeg leg(Vector3f{1, 1.25f, 0.8f}, 25.0f, 25.0f, kind, Vector3f{0.3f, 0.2f, 0.5f});
                    Model& model = leg.document.models[0];
                    model.nodes.rig = rig;
                    PoseStage& stage = model.poseStages[0];
                    if (IsConstraint(kind)) {
                        stage.driven = {leg.knee};
                        stage.targets.clear();
                        stage.sources = {StageSource{1, leg.goal, source}};
                    }
                    if (!keyed) {
                        stage.restWeight = weight;
                        return leg.posed(true);
                    }
                    AnimChannel entry;
                    entry.id = model.animChannels.nextFreeId();
                    entry.target.kind = TrackTarget::Kind::Node;
                    entry.target.node = stage.driven.front();
                    entry.target.channel = Channel::StageWeight;
                    entry.target.sub = stage.id;
                    entry.valueType = geom::AttrType::F32;
                    Append(entry.initValue, weight);
                    model.animChannels.add(entry);
                    return leg.posed(true);
                };
                const Pose none = posed(0.0f, 1.0f);
                const Pose whole = posed(1.0f, 1.0f);
                CHECK(finite(none));
                CHECK(finite(whole));
                CHECK(finite(posed(0.5f, 1.0f)));
                for (const f32 weight : {nan, inf, -inf, -1.0f})
                    CHECK(same(posed(weight, 1.0f), none));
                CHECK(same(posed(2.0f, 1.0f), whole));
                for (const f32 source : {nan, inf, -1.0f})
                    CHECK(finite(posed(0.5f, source)));
            }
        }
    }
}

namespace {

/// @p leg given a fifth of a second read by StarCraft II's rule, @p node's
/// @p kind keyed at @p times.
template <class T>
void KeyLeg(ExplicitLeg& leg, u32 node, Channel kind, const std::vector<f32>& times, const std::vector<T>& values) {
    Model& model = leg.document.models[0];
    if (leg.document.clips.empty()) {
        Clip clip;
        clip.name = "Walk";
        clip.model = 0;
        clip.duration = 0.2f;
        clip.readRule = ReadRule::Sc2;
        clip.containers.emplace_back();
        leg.document.clips.push_back(clip);
    }
    AnimChannel entry;
    entry.id = model.animChannels.nextFreeId();
    entry.target.kind = TrackTarget::Kind::Node;
    entry.target.node = node;
    entry.target.channel = kind;
    entry.valueType = kind == Channel::Rotation ? geom::AttrType::Quat : geom::AttrType::F32x3;
    SubTrack track;
    track.channel = model.animChannels.add(entry);
    track.interp = Interpolation::Linear;
    track.times = times;
    for (const T& value : values)
        Append(track.values, value);
    leg.document.clips[0].containers[0].subTracks.push_back(std::move(track));
}

} // namespace

TEST_CASE("wem a leg that comes straight and bends again inside a frame is baked as it plays",
          "[wem][anim][stages]") {
    // SC2_CURVE_LIFT_DESIGN.md §15.8: the zergling's rear leg in Walk. The knee
    // leaves the line by the square root of what the goal is short of the reach,
    // so a line across the last sixtieth of a second before straight cuts it off.
    ExplicitLeg leg(Vector3f{1, 1, 1}, 25.0f, 1.0f, StageKind::LimbIk, Vector3f{0, 0, 0});
    const Vector3f down = leg.document.models[0].nodes.nodes[leg.goal].local.translation;
    const Vector3f lifted = down + Vector3f{0, 0, 0.6f};
    KeyLeg<Vector3f>(leg, leg.goal, Channel::Translation, {0.0f, 0.1f, 0.2f}, {lifted, down, lifted});
    Document baked = leg.document;
    Diagnostics report;
    BakeStages(baked, ProfileId::Sc2, nullptr, report);
    REQUIRE(baked.models[0].poseStages.empty());
    f32 worst = 0.0f;
    for (int ms = 0; ms <= 200; ++ms) {
        const f32 at = static_cast<f32>(ms) / 1000.0f;
        worst = std::max(worst, (ExplicitLeg::Origin(Frames(leg.document, at, true)[leg.knee]) -
                                 ExplicitLeg::Origin(Frames(baked, at, false)[leg.knee]))
                                    .length());
    }
    INFO("knee off by " << worst);
    CHECK(worst < 0.01f);
}

TEST_CASE("wem many clips baked side by side are each clip baked alone", "[wem][anim][stages]") {
    Rig rig;
    rig.stage(StageKind::LookAt, {rig.head}, {rig.target});
    rig.stage(StageKind::Position, {rig.tip}, {rig.target});
    for (int k = 1; k < 9; ++k) {
        Clip more = rig.document.clips[rig.clip];
        const f32 slower = 1.0f + 0.15f * static_cast<f32>(k);
        more.name += std::to_string(k);
        more.duration *= slower;
        for (SubTrack& track : more.containers[0].subTracks) {
            for (f32& t : track.times) {
                t *= slower;
            }
        }
        rig.document.clips.push_back(std::move(more));
    }
    const u32 clips = static_cast<u32>(rig.document.clips.size());
    for (const ProfileId target : {ProfileId::Wc3Reforged, ProfileId::Wow}) {
        INFO("target " << static_cast<int>(target));
        StageBakeWatch watch;
        std::vector<u32> told;
        watch.progress = [&](u32 done, u32 total) {
            told.push_back(done);
            CHECK(total == clips);
        };
        Document all = rig.document;
        Diagnostics report;
        CHECK(BakeStages(all, target, nullptr, report, &watch) == clips);
        REQUIRE(told.size() == clips);
        CHECK(std::is_sorted(told.begin(), told.end()));
        CHECK(told.back() == clips);
        for (u32 c = 0; c < clips; ++c) {
            INFO("clip " << c);
            Document one = rig.document;
            for (u32 other = 0; other < clips; ++other) {
                if (other != c) {
                    one.clips[other].containers.clear();
                }
            }
            Diagnostics ignored;
            CHECK(BakeStages(one, target, nullptr, ignored) == 1u);
            const std::vector<SubTrack>& mine = all.clips[c].containers[0].subTracks;
            const std::vector<SubTrack>& alone = one.clips[c].containers[0].subTracks;
            REQUIRE(mine.size() == alone.size());
            for (std::size_t t = 0; t < mine.size(); ++t) {
                CHECK(mine[t].channel == alone[t].channel);
                CHECK(mine[t].times == alone[t].times);
                CHECK(mine[t].values == alone[t].values);
            }
        }
    }
    // Told to stop, it runs no clip.
    StageBakeWatch halt;
    bool ran = false;
    halt.progress = [&](u32, u32) { ran = true; };
    halt.cancelled = [] { return true; };
    Document stopped = rig.document;
    Diagnostics ignored;
    BakeStages(stopped, ProfileId::Wc3Reforged, nullptr, ignored, &halt);
    CHECK_FALSE(ran);
}

TEST_CASE("wem an IK stage solves a joint lerped short of unit length as it writes it", "[wem][anim][stages]") {
    // StarCraft II's lerp between two far keys shrinks the turn and skews the
    // joint; the turn written is whole. The zergling's claw, its target beside
    // it, aimed 16 degrees elsewhere.
    for (const StageKind kind : {StageKind::AimIk, StageKind::LimbIk}) {
        INFO("kind " << static_cast<int>(kind));
        ExplicitLeg leg(Vector3f{1, 1, 1}, 25.0f, 25.0f, kind, Vector3f{0.3f, 0.2f, 0.3f});
        KeyLeg<Quaternion>(leg, leg.hip, Channel::Rotation, {0.0f, 0.2f}, {AboutZ(20), AboutZ(20) * AboutY(70)});
        for (const f32 at : {0.03f, 0.05f, 0.15f}) {
            Mix mix;
            mix.plays.push_back(Play{0, at, 1.0f, false});
            Pose solved[2];
            for (int unit = 0; unit < 2; ++unit) {
                Animator animator(leg.document, 0);
                if (unit != 0)
                    animator.normaliseRotations();
                animator.evaluate(mix, solved[unit]);
                if (unit == 0)
                    CHECK(solved[unit].local[leg.hip].rotation.length() < 0.9999f);
                StageRunner(leg.document, 0).constrain(animator, mix, solved[unit]);
            }
            INFO("at " << at);
            for (const u32 node : {leg.hip, leg.knee, leg.foot})
                CHECK(Worst(solved[0].frame[node], solved[1].frame[node]) < 1e-3f);
        }
    }
}

TEST_CASE("wem a leg whose goal stands on it as a lerp sags it plays as its clip has it", "[wem][anim][stages]") {
    // A rebuilt StarCraft II leg's goal is keyed where the shipped keys stand
    // the foot, bones shrunk between two far ones and all: whole, Thor's knee
    // stood 12 % of the height from it.
    ExplicitLeg leg(Vector3f{1, 1, 1}, 25.0f, 25.0f, StageKind::LimbIk, Vector3f{0, 0, 0});
    KeyLeg<Quaternion>(leg, leg.hip, Channel::Rotation, {0.0f, 0.2f}, {AboutZ(20), AboutZ(20) * AboutY(28)});
    KeyLeg<Quaternion>(leg, leg.knee, Channel::Rotation, {0.0f, 0.2f}, {AboutY(25), AboutY(53)});
    Mix mix;
    mix.plays.push_back(Play{0, 0.1f, 1.0f, false});
    const auto played = [&](bool whole, bool staged) {
        Animator animator(leg.document, 0);
        if (whole)
            animator.normaliseRotations();
        Pose pose;
        animator.evaluate(mix, pose);
        if (staged)
            StageRunner(leg.document, 0).constrain(animator, mix, pose);
        return pose;
    };
    const Vector3f own = ExplicitLeg::Origin(played(false, false).frame[leg.foot]);
    const Vector3f whole = ExplicitLeg::Origin(played(true, false).frame[leg.foot]);
    const f32 sag = (whole - own).length();
    REQUIRE(sag > 0.02f);
    std::vector<Pose> along;
    for (int step = 0; step <= 40; ++step) {
        const f32 at = 0.05f * static_cast<f32>(step);
        const Vector3f goal = own + (whole - own) * at;
        leg.document.models[0].nodes.nodes[leg.goal].local.translation = goal;
        along.push_back(played(false, true));
        INFO("goal " << at << " of the way to the whole leg's foot");
        const f32 miss = (ExplicitLeg::Origin(along.back().frame[leg.foot]) - goal).length();
        CHECK(miss < 0.3f * sag);
        if (at > 0.4f)
            CHECK(miss < 1e-3f);
        // Eased from the one to the other, not switched.
        if (step > 0)
            for (const u32 node : {leg.knee, leg.foot})
                CHECK((ExplicitLeg::Origin(along[step].frame[node]) - ExplicitLeg::Origin(along[step - 1].frame[node]))
                          .length() < 0.4f * sag);
    }
    const Pose clip = played(false, false);
    for (const u32 node : {leg.hip, leg.knee, leg.foot})
        CHECK(Worst(along[0].frame[node], clip.frame[node]) < 1e-4f);
}

namespace {

Quaternion AboutX(f32 degrees) {
    const f32 half = degrees * 3.14159265f / 360.0f;
    return Quaternion{std::sin(half), 0, 0, std::cos(half)};
}

/// A figure on an explicit-bind rig, a leg and an arm with IK goals, a weapon,
/// and helpers a constraint reads.
struct Figure {
    Document document;
    u32 pelvis = 0, hip = 0, knee = 0, foot = 0, spine = 0, head = 0, shoulder = 0, elbow = 0, hand = 0;
    u32 weapon = 0, footGoal = 0, handGoal = 0, prop = 0, turner = 0;

    Figure() {
        document.profiles = {ProfileId::Sc2};
        document.defaultProfile = ProfileId::Sc2;
        document.models.emplace_back().nodes.rig = RigConvention::ExplicitBind;
        const u32 root = add("root", kInvalidNode, Vector3f{0, 0, 0});
        pelvis = add("pelvis", root, Vector3f{0, 0, 4});
        hip = add("hip", pelvis, Vector3f{0, 0.5f, 0}, AboutZ(10));
        knee = add("knee", hip, Vector3f{0, 0, -2}, AboutY(25));
        foot = add("foot", knee, Vector3f{0, 0, -2});
        spine = add("spine", pelvis, Vector3f{0, 0, 1});
        head = add("head", spine, Vector3f{0, 0, 1.2f});
        shoulder = add("shoulder", spine, Vector3f{0, -0.8f, 0.5f});
        elbow = add("elbow", shoulder, Vector3f{0, -1.5f, 0}, AboutZ(-25));
        hand = add("hand", elbow, Vector3f{0, -1.5f, 0});
        NodeTree& tree = document.models[0].nodes;
        tree.nodes[foot].rig.limb = RigLimb::Leg;
        tree.nodes[hand].rig.limb = RigLimb::Arm;
        const Pose rest = posed();
        weapon = add("weapon", root, OriginOf(rest.frame[hand]) + Vector3f{0.2f, 0, 0.3f});
        footGoal = add("footGoal", kInvalidNode, OriginOf(rest.frame[foot]) + Vector3f{0.3f, 0.2f, 0.5f});
        handGoal = add("handGoal", kInvalidNode, OriginOf(rest.frame[hand]) + Vector3f{0.5f, 0.3f, 0.4f});
        prop = add("prop", kInvalidNode, Vector3f{0.8f, 0.9f, 0.6f});
        turner = add("turner", kInvalidNode, Vector3f{0, 0, 0}, AboutZ(30));
        for (const u32 control : {footGoal, handGoal, prop, turner}) {
            tree.nodes[control].kind = NodeKind::Helper;
        }
        tree.nodes[footGoal].rig.role = RigRole::Goal;
        tree.nodes[handGoal].rig.role = RigRole::Goal;
    }

    u32 add(const char* name, u32 parent, const Vector3f& at, const Quaternion& turn = Quaternion{0, 0, 0, 1}) {
        Node made;
        made.name = name;
        made.parent = parent;
        made.kind = NodeKind::Bone;
        made.local = Transform{at, turn, Vector3f{1, 1, 1}};
        return document.models[0].nodes.add(made);
    }

    PoseStage& stage(StageKind kind, std::vector<u32> driven, std::vector<u32> targets, std::vector<u32> sources) {
        std::vector<PoseStage>& stages = document.models[0].poseStages;
        PoseStage& made = stages.emplace_back();
        made.id = static_cast<u32>(stages.size());
        made.kind = kind;
        made.driven = std::move(driven);
        made.targets = std::move(targets);
        for (const u32 source : sources) {
            made.sources.push_back(StageSource{static_cast<u32>(made.sources.size() + 1), source, 1.0f});
        }
        return made;
    }
    void legIk() { stage(StageKind::LimbIk, {hip, knee, foot}, {footGoal}, {}); }
    void armIk() { stage(StageKind::LimbIk, {shoulder, elbow, hand}, {handGoal}, {}); }

    /// The pose with both goals moved by @p shift from where they rest, and
    /// with the stages run when @p staged.
    Pose posed(bool staged = false, const Vector3f& shift = Vector3f{0, 0, 0}) const {
        const Animator animator(document, 0);
        Mix none;
        none.globals = false;
        Pose pose;
        animator.evaluate(none, pose);
        if (shift.length() > 0.0f) {
            pose.local[footGoal].translation = pose.local[footGoal].translation + shift;
            pose.local[handGoal].translation = pose.local[handGoal].translation + shift;
            animator.compose(pose);
        }
        if (staged) {
            StageRunner(document, 0).constrain(animator, none, pose);
        }
        return pose;
    }

    f32 apart(const Pose& pose, u32 a, u32 b) const {
        return (OriginOf(pose.frame[a]) - OriginOf(pose.frame[b])).length();
    }
    /// How far the head's x axis is off the hand, in degrees.
    f32 headOffHand(const Pose& pose) const {
        const Matrix44f& frame = pose.frame[head];
        const Vector3f aim = Vector3f{frame.data[0][0], frame.data[0][1], frame.data[0][2]}.normalized();
        const Vector3f want = (OriginOf(pose.frame[hand]) - OriginOf(frame)).normalized();
        return std::acos(std::clamp(aim.dot(want), -1.0f, 1.0f)) * 57.29578f;
    }
    Matrix44f grip(const Pose& pose) const { return pose.frame[weapon] * Matrix44f::inverse(pose.frame[hand]); }
};

/// A ragdoll host that turns each node its stage drives 50 degrees about x.
StageHooks TurningHost() {
    StageHooks hooks;
    hooks.step = [](const Document&, u32, const PoseStage& stage, Pose& pose, f32) {
        for (const u32 node : stage.driven) {
            pose.local[node].rotation = (AboutX(50.0f) * pose.local[node].rotation).normalized();
        }
        return true;
    };
    return hooks;
}

/// @p figure under its ragdoll, by the live runner (@p live) or around three
/// steps as a bake and the Physics Test run them.
Pose UnderRagdoll(const Figure& figure, bool live) {
    const Document& document = figure.document;
    const Animator animator(document, 0);
    Mix none;
    none.globals = false;
    Pose pose = figure.posed();
    const StageHooks hooks = TurningHost();
    if (live) {
        StageRunner(document, 0).run(animator, none, pose, 0.1f, 0.0f, &hooks);
        return pose;
    }
    const PoseStage& ragdoll = document.models[0].poseStages.back();
    std::vector<u8> simulated(document.models[0].nodes.size(), 0);
    for (const u32 node : ragdoll.driven) {
        simulated[node] = 1;
    }
    SimulatedSteps steps;
    SimulatedStages around(document, 0, steps);
    const Pose animated = pose;
    for (u32 k = 1; k <= 3; ++k) {
        const f32 seconds = static_cast<f32>(k) / 60.0f;
        pose = animated;
        around.before(animator, none, seconds, pose, simulated);
        hooks.step(document, 0, ragdoll, pose, 1.0f / 60.0f);
        animator.compose(pose);
        around.after(animator, none, seconds, pose, simulated);
    }
    return pose;
}

} // namespace

TEST_CASE("wem a constraint and an IK run after what moves what they read, whichever was made first",
          "[wem][anim][stages]") {
    for (const bool ikFirst : {true, false}) {
        INFO("IK made first " << ikFirst);
        const auto made = [&](const std::function<void()>& ik, const std::function<void()>& constraint) {
            (ikFirst ? ik : constraint)();
            (ikFirst ? constraint : ik)();
        };
        {
            // A Position stands the foot's goal on a prop: the foot reaches the prop.
            Figure figure;
            made([&] { figure.legIk(); },
                 [&] { figure.stage(StageKind::Position, {figure.footGoal}, {}, {figure.prop}); });
            CHECK(figure.apart(figure.posed(true), figure.foot, figure.prop) < 1e-3f);
        }
        {
            // An Orientation turns the pelvis above the leg: the foot stays on its goal.
            Figure figure;
            made([&] { figure.legIk(); },
                 [&] { figure.stage(StageKind::Orientation, {figure.pelvis}, {}, {figure.turner}); });
            CHECK(figure.apart(figure.posed(true), figure.foot, figure.footGoal) < 1e-3f);
        }
        {
            // A head looks at the hand the IK placed.
            Figure figure;
            made([&] { figure.armIk(); },
                 [&] { figure.stage(StageKind::LookAt, {figure.head}, {}, {figure.hand}); });
            CHECK(figure.headOffHand(figure.posed(true)) < 0.05f);
        }
        {
            // A weapon linked to the hand keeps its grip as the goal moves.
            Figure figure;
            made([&] { figure.armIk(); },
                 [&] { figure.stage(StageKind::Link, {figure.weapon}, {}, {figure.hand}); });
            const Matrix44f rest = figure.grip(figure.posed(true));
            const Pose moved = figure.posed(true, Vector3f{0.3f, -0.2f, 0.25f});
            REQUIRE(figure.apart(moved, figure.hand, figure.handGoal) < 1e-3f);
            CHECK(Worst(figure.grip(moved), rest) < 1e-3f);
        }
    }
}

TEST_CASE("wem an IK that is off leaves a goal a constraint holds where it holds it", "[wem][anim][stages]") {
    for (const bool ikFirst : {true, false}) {
        INFO("IK made first " << ikFirst);
        Figure figure;
        if (ikFirst) {
            figure.legIk();
        }
        figure.stage(StageKind::Position, {figure.footGoal}, {}, {figure.prop});
        if (!ikFirst) {
            figure.legIk();
        }
        for (PoseStage& stage : figure.document.models[0].poseStages) {
            if (stage.kind == StageKind::LimbIk) {
                stage.restWeight = 0.0f;
            }
        }
        CHECK(figure.apart(figure.posed(true), figure.footGoal, figure.prop) < 1e-4f);
    }
}

TEST_CASE("wem the constraints and IK read a ragdoll where it lays its nodes, live as in a bake",
          "[wem][anim][stages]") {
    for (const bool live : {true, false}) {
        INFO("live " << live);
        {
            Figure figure;
            figure.stage(StageKind::Link, {figure.weapon}, {}, {figure.hand});
            figure.stage(StageKind::Ragdoll, {figure.shoulder, figure.elbow, figure.hand}, {}, {});
            const Pose pose = UnderRagdoll(figure, live);
            REQUIRE((OriginOf(pose.frame[figure.hand]) - OriginOf(figure.posed().frame[figure.hand])).length() > 1.0f);
            CHECK(Worst(figure.grip(pose), figure.grip(figure.posed())) < 1e-3f);
        }
        {
            Figure figure;
            figure.stage(StageKind::LookAt, {figure.head}, {}, {figure.hand});
            figure.stage(StageKind::Ragdoll, {figure.shoulder, figure.elbow, figure.hand}, {}, {});
            CHECK(figure.headOffHand(UnderRagdoll(figure, live)) < 0.05f);
        }
        {
            // A leg's IK under a ragdolled pelvis still reaches its goal.
            Figure figure;
            figure.legIk();
            figure.stage(StageKind::Ragdoll, {figure.pelvis}, {}, {});
            CHECK(figure.apart(UnderRagdoll(figure, live), figure.foot, figure.footGoal) < 1e-3f);
        }
        {
            // A chain the ragdoll took a joint of: the hand rides the elbow on
            // its keys, not on a turn solved for an arm that is not there.
            Figure figure;
            figure.armIk();
            figure.stage(StageKind::Ragdoll, {figure.shoulder, figure.elbow}, {}, {});
            const Pose pose = UnderRagdoll(figure, live);
            const Pose keys = figure.posed();
            CHECK(Worst(pose.frame[figure.hand] * Matrix44f::inverse(pose.frame[figure.elbow]),
                        keys.frame[figure.hand] * Matrix44f::inverse(keys.frame[figure.elbow])) < 1e-4f);
        }
    }
}

TEST_CASE("wem a Link keeps its node in place at a switch and then rides the source",
          "[wem][anim][stages]") {
    Rig rig;
    const PoseStage& link = rig.stage(StageKind::Link, {rig.tip}, {rig.target});
    // Its own parent until 1 s, the target after: the target's Enabled off,
    // then on.
    rig.key(link, 1, {0.0f, 1.0f}, {0.0f, 1.0f});
    const Matrix44f before = Frames(rig.document, 0.999f, false)[rig.tip];
    const Matrix44f unlinked = Frames(rig.document, 1.0f, false)[rig.tip];
    const std::vector<Matrix44f> at = Frames(rig.document, 1.0f, true);
    CHECK(Worst(at[rig.tip], unlinked) < 1e-3f);
    CHECK(Worst(Frames(rig.document, 0.999f, true)[rig.tip], before) < 1e-4f);
    // Riding the target: where it stands relative to it does not change.
    const std::vector<Matrix44f> later = Frames(rig.document, 1.6f, true);
    const Matrix44f was = at[rig.tip] * Matrix44f::inverse(at[rig.target]);
    const Matrix44f is = later[rig.tip] * Matrix44f::inverse(later[rig.target]);
    CHECK(Worst(was, is) < 1e-3f);
    CheckBake(rig.document, rig.tip, ProfileId::Wc3Reforged, 0.02f, false);
}

TEST_CASE("wem a Link rides its first enabled source, and none is its own parent", "[wem][anim][stages]") {
    Rig rig;
    PoseStage& link = rig.stage(StageKind::Link, {rig.tip}, {rig.target, rig.root});
    // Both enabled where nothing keys them: the first wins.
    link.sources[0].weight = 1.0f;
    link.sources[1].weight = 1.0f;
    const auto relative = [&](f32 at, u32 to) {
        const std::vector<Matrix44f> frames = Frames(rig.document, at, true);
        return frames[rig.tip] * Matrix44f::inverse(frames[to]);
    };
    CHECK(Worst(relative(0.3f, rig.target), relative(1.4f, rig.target)) < 1e-3f);
    // None enabled: the animation as it is.
    link.sources[0].weight = 0.0f;
    link.sources[1].weight = 0.0f;
    CHECK(Worst(Frames(rig.document, 0.6f, true)[rig.tip], Frames(rig.document, 0.6f, false)[rig.tip]) < 1e-5f);
}

TEST_CASE("wem a Link blends its sources by share, and its own parent takes what they leave",
          "[wem][anim][stages]") {
    // Half the target and half the root, which carries the tip as its own
    // parent does; and half the target alone.
    const auto linked = [](bool both) {
        Rig rig;
        const PoseStage& link = rig.stage(StageKind::Link, {rig.tip}, {rig.target, rig.root});
        rig.key(link, 1, {0.0f}, {0.5f});
        if (both) {
            rig.key(link, 2, {0.0f}, {0.5f});
        }
        return rig;
    };
    const Rig halves = linked(true);
    const Rig half = linked(false);
    const Rig& rig = halves;
    CHECK(Worst(Frames(halves.document, 1.4f, true)[rig.tip], Frames(half.document, 1.4f, true)[rig.tip]) < 1e-3f);
    // Where the keys switch it on it keeps its place, and then it moves.
    CHECK(Worst(Frames(halves.document, 0.0f, true)[rig.tip], Frames(halves.document, 0.0f, false)[rig.tip]) < 1e-3f);
    const std::vector<Matrix44f> free = Frames(halves.document, 1.4f, false);
    const std::vector<Matrix44f> staged = Frames(halves.document, 1.4f, true);
    CHECK((OriginOf(staged[rig.tip]) - OriginOf(free[rig.tip])).length() > 1.0f);
    // Its carrier stands halfway between the parent and where the target alone
    // would carry it.
    Rig whole;
    whole.key(whole.stage(StageKind::Link, {whole.tip}, {whole.target}), 1, {0.0f}, {1.0f});
    const Matrix44f local = free[rig.tip] * Matrix44f::inverse(free[rig.head]);
    const Matrix44f riding = Matrix44f::inverse(local) * Frames(whole.document, 1.4f, true)[rig.tip];
    const Matrix44f carrier = Matrix44f::inverse(local) * staged[rig.tip];
    CHECK((OriginOf(carrier) - (OriginOf(riding) + OriginOf(free[rig.head])) * 0.5f).length() < 1e-2f);
    CheckBake(halves.document, rig.tip, ProfileId::Wc3Reforged, 0.02f, false);
}

TEST_CASE("wem a Link's shares add up to 1 at most, the first sources first", "[wem][anim][stages]") {
    // The target, then the world.
    const auto tip = [](f32 target, f32 world) {
        Rig rig;
        PoseStage& link = rig.stage(StageKind::Link, {rig.tip}, {rig.target});
        link.sources.push_back(StageSource{2, kInvalidNode, 0.0f});
        rig.key(link, 1, {0.0f}, {target});
        rig.key(link, 2, {0.0f}, {world});
        return Frames(rig.document, 1.4f, true)[rig.tip];
    };
    CHECK(Worst(tip(1.0f, 1.0f), tip(1.0f, 0.0f)) < 1e-4f);
    CHECK(Worst(tip(0.7f, 0.5f), tip(0.7f, 0.3f)) < 1e-4f);
    CHECK(Worst(tip(0.7f, 0.3f), tip(0.7f, 0.0f)) > 1e-2f);
}

TEST_CASE("wem a Link keyed Linear hands its node over without a jump", "[wem][anim][stages]") {
    Rig rig;
    PoseStage& link = rig.stage(StageKind::Link, {rig.tip}, {rig.target});
    link.sources.push_back(StageSource{2, kInvalidNode, 0.0f});
    // From the target to the world over the first second.
    rig.key(link, 1, {0.0f, 1.0f}, {1.0f, 0.0f});
    rig.key(link, 2, {0.0f, 1.0f}, {0.0f, 1.0f});
    for (SubTrack& track : rig.document.clips[0].containers[0].subTracks) {
        if (track.interp == Interpolation::Step) {
            track.interp = Interpolation::Linear;
        }
    }
    const auto at = [&](f32 seconds) { return OriginOf(Frames(rig.document, seconds, true)[rig.tip]); };
    CHECK((at(0.999f) - at(1.0f)).length() < 1.0f);
    CHECK((at(1.0f) - at(1.001f)).length() < 1.0f);
    // Then the world holds it.
    CHECK((at(1.0f) - at(1.5f)).length() < 1e-2f);
}

TEST_CASE("wem a Link to the world holds its node still", "[wem][anim][stages]") {
    Rig rig;
    PoseStage& link = rig.stage(StageKind::Link, {rig.tip}, {});
    link.sources.push_back(StageSource{1, kInvalidNode, 0.0f});
    rig.key(link, 1, {0.0f, 0.5f}, {0.0f, 1.0f});
    const Vector3f held = OriginOf(Frames(rig.document, 0.5f, true)[rig.tip]);
    CHECK((OriginOf(Frames(rig.document, 1.4f, true)[rig.tip]) - held).length() < 1e-3f);
    // Before the switch it swings with its parent.
    CHECK((OriginOf(Frames(rig.document, 0.1f, true)[rig.tip]) - OriginOf(Frames(rig.document, 0.1f, false)[rig.tip]))
              .length() < 1e-4f);
}

TEST_CASE("wem many Links cost a Link each, and each rides as it would alone", "[wem][anim][stages]") {
    // Forty loose bones, each linked to the head: off, switched on at the
    // clip's start, and switched on a second in. Reading a Link's carry runs
    // the stages before it, so worked out afresh a Link doubles the work: the
    // fortieth would be a million million poses.
    const auto linked = [](u32 count, int keyed) {
        Rig rig;
        for (u32 n = 0; n < count; ++n) {
            Node made;
            made.name = "loose " + std::to_string(n);
            made.pivot = Vector3f{static_cast<f32>(n), 3.0f, 12.0f};
            made.kind = NodeKind::Bone;
            const u32 loose = rig.document.models[0].nodes.add(made);
            const PoseStage link = rig.stage(StageKind::Link, {loose}, {rig.head});
            if (keyed == 1) {
                rig.key(link, 1, {0.0f}, {1.0f});
            } else if (keyed == 2) {
                rig.key(link, 1, {0.0f, 1.0f}, {0.0f, 1.0f});
            }
        }
        return rig;
    };
    for (const int keyed : {0, 1, 2}) {
        INFO("keyed " << keyed);
        const Rig many = linked(40, keyed);
        const Rig one = linked(1, keyed);
        const u32 first = one.tip + 1;
        for (const f32 at : {0.0f, 0.4f, 1.0f, 1.6f}) {
            INFO("at " << at);
            const std::vector<Matrix44f> frames = Frames(many.document, at, true);
            // The first of the forty is the one alone.
            CHECK(Worst(frames[first], Frames(one.document, at, true)[first]) < 1e-4f);
            // Off, each stands where the animation has it; on, each keeps its
            // place under the head from its switch on.
            const std::vector<Matrix44f> free = Frames(many.document, at, false);
            const f32 since = keyed == 1 ? 0.0f : 1.0f;
            const std::vector<Matrix44f> then = Frames(many.document, since, false);
            for (u32 n = 0; n < 40; ++n) {
                const u32 loose = first + n;
                if (keyed == 0 || at < since) {
                    CHECK(Worst(frames[loose], free[loose]) < 1e-4f);
                } else {
                    CHECK(Worst(frames[loose] * Matrix44f::inverse(free[many.head]),
                                then[loose] * Matrix44f::inverse(then[many.head])) < 1e-3f);
                }
            }
        }
    }
}

TEST_CASE("wem a Link reads its source as the Links before it leave it", "[wem][anim][stages]") {
    // The tip rides the target, and a loose bone rides the tip: it goes
    // where the first Link takes the tip, not where the animation has it.
    Rig rig;
    Node made;
    made.name = "loose";
    made.pivot = Vector3f{2, 3, 12};
    made.kind = NodeKind::Bone;
    const u32 loose = rig.document.models[0].nodes.add(made);
    const PoseStage first = rig.stage(StageKind::Link, {rig.tip}, {rig.target});
    const PoseStage second = rig.stage(StageKind::Link, {loose}, {rig.tip});
    rig.key(first, 1, {0.0f}, {1.0f});
    rig.key(second, 1, {0.0f, 0.5f}, {0.0f, 1.0f});
    const std::vector<Matrix44f> at = Frames(rig.document, 0.5f, true);
    const std::vector<Matrix44f> later = Frames(rig.document, 1.4f, true);
    CHECK(Worst(at[loose], Frames(rig.document, 0.5f, false)[loose]) < 1e-3f);
    CHECK(Worst(later[loose] * Matrix44f::inverse(later[rig.tip]), at[loose] * Matrix44f::inverse(at[rig.tip])) < 1e-3f);
    // The tip is off where the animation has it by then, and the bone with it.
    CHECK((OriginOf(later[rig.tip]) - OriginOf(Frames(rig.document, 1.4f, false)[rig.tip])).length() > 1.0f);
    CHECK((OriginOf(later[loose]) - OriginOf(Frames(rig.document, 1.4f, false)[loose])).length() > 1.0f);
}

TEST_CASE("wem a Link replays its switches along a host's timeline as along a clip", "[wem][anim][stages]") {
    // The clip handed over as a timeline of the host's own, the same poses and
    // the same keys: the stages leave each node where the mix leaves it. The
    // tip rides the target for a while and a loose bone rides the tip, so the
    // second Link reads the first at a moment of the timeline too.
    Rig rig;
    Node made;
    made.name = "loose";
    made.pivot = Vector3f{2, 3, 12};
    made.kind = NodeKind::Bone;
    const u32 loose = rig.document.models[0].nodes.add(made);
    const PoseStage first = rig.stage(StageKind::Link, {rig.tip}, {rig.target});
    const PoseStage second = rig.stage(StageKind::Link, {loose}, {rig.tip});
    rig.key(first, 1, {0.0f, 0.3f, 1.2f}, {0.0f, 1.0f, 0.0f});
    rig.key(second, 1, {0.0f, 0.5f}, {0.0f, 1.0f});
    const Animator animator(rig.document, 0);
    StageTimeline timeline;
    timeline.sample = [&](f32 seconds, Pose& out) {
        Mix mix;
        mix.plays.push_back(Play{0, seconds, 1.0f, true});
        mix.worldSeconds = seconds;
        animator.sample(mix, out, true);
    };
    timeline.keys = [&](std::span<const u32> channels, f32 seconds) {
        std::set<f32> times;
        for (const u32 id : channels) {
            if (const SubTrack* track = FindSubTrack(rig.document.clips[0], id)) {
                for (const f32 t : track->times) {
                    if (Milliseconds(t) <= Milliseconds(seconds)) {
                        times.insert(t);
                    }
                }
            }
        }
        return std::vector<f32>(times.begin(), times.end());
    };
    const StageRunner runner(rig.document, 0);
    const auto staged = [&](f32 seconds) {
        Pose pose;
        timeline.sample(seconds, pose);
        animator.compose(pose);
        runner.constrain(animator, timeline, seconds, pose);
        return pose.frame;
    };
    for (const f32 at : {0.0f, 0.2f, 0.3f, 0.7f, 1.2f, 1.9f}) {
        INFO("at " << at);
        const std::vector<Matrix44f> frames = staged(at);
        const std::vector<Matrix44f> played = Frames(rig.document, at, true);
        CHECK(Worst(frames[rig.tip], played[rig.tip]) < 1e-4f);
        CHECK(Worst(frames[loose], played[loose]) < 1e-4f);
    }
    // Kept from one pose to the next, whatever order they come in, each
    // switch is replayed once and leaves what it left.
    StageCarries kept;
    timeline.carries = &kept;
    for (const f32 at : {1.9f, 0.7f, 0.2f, 1.2f, 0.7f, 1.9f}) {
        INFO("kept, at " << at);
        const std::vector<Matrix44f> frames = staged(at);
        const std::vector<Matrix44f> played = Frames(rig.document, at, true);
        CHECK(Worst(frames[rig.tip], played[rig.tip]) < 1e-4f);
        CHECK(Worst(frames[loose], played[loose]) < 1e-4f);
    }
    CHECK(kept.offsets.size() == 5u);
    timeline.carries = nullptr;
    // The switches are the timeline's: with none on it the tip rides the
    // target from its rest, not from where it stood 0.3 s in.
    timeline.keys = [](std::span<const u32>, f32) { return std::vector<f32>{}; };
    CHECK((OriginOf(staged(0.7f)[rig.tip]) - OriginOf(Frames(rig.document, 0.7f, true)[rig.tip])).length() > 1.0f);
}

TEST_CASE("wem a constraint reads a held node where it is held, and leaves a held node alone",
          "[wem][anim][stages]") {
    Rig rig;
    // The tip rides the target by a Link that is on.
    PoseStage& link = rig.stage(StageKind::Link, {rig.tip}, {rig.target});
    link.sources[0].weight = 1.0f;
    const Animator animator(rig.document, 0);
    const StageRunner runner(rig.document, 0);
    Mix mix;
    mix.plays.push_back(Play{0, 0.6f, 1.0f, true});
    Pose keys;
    animator.evaluate(mix, keys);
    Pose plain = keys;
    runner.constrain(animator, mix, plain);
    // Something else stands the target 20 units along x: the tip goes with it.
    Matrix44f moved = plain.frame[rig.target];
    moved.data[3][0] += 20.0f;
    const StageHold held[] = {StageHold{rig.target, moved}};
    Pose read = keys;
    runner.constrain(animator, mix, read, StageHolds{held, nullptr});
    CHECK(Worst(read.frame[rig.target], moved) < 1e-3f);
    CHECK((OriginOf(read.frame[rig.tip]) - OriginOf(plain.frame[rig.tip]) - Vector3f{20, 0, 0}).length() < 1e-3f);
    // A held tip is its holder's: the Link does not carry it.
    Matrix44f stood = keys.frame[rig.tip];
    stood.data[3][2] += 7.0f;
    const StageHold own[] = {StageHold{rig.tip, stood}};
    Pose kept = keys;
    runner.constrain(animator, mix, kept, StageHolds{own, nullptr});
    CHECK(Worst(kept.frame[rig.tip], stood) < 1e-3f);
}

TEST_CASE("wem the stages around a step read what the step wrote", "[wem][anim][stages]") {
    Rig rig;
    PoseStage& link = rig.stage(StageKind::Link, {rig.tip}, {rig.target});
    link.sources[0].weight = 1.0f;
    const Animator animator(rig.document, 0);
    const StageRunner runner(rig.document, 0);
    const NodeTree& tree = rig.document.models[0].nodes;
    SimulatedSteps steps;
    SimulatedStages around(rig.document, 0, steps);
    REQUIRE_FALSE(around.empty());
    // A simulation that takes the target and drops it further every step.
    std::vector<u8> simulated(tree.size(), 0);
    simulated[rig.target] = 1;
    Matrix44f left = Matrix44f::identity();
    for (u32 k = 0; k < 4; ++k) {
        INFO("step " << k);
        const f32 seconds = static_cast<f32>(k) / 60.0f;
        Mix mix;
        mix.plays.push_back(Play{0, seconds, 1.0f, true});
        mix.worldSeconds = seconds;
        Pose pose;
        animator.evaluate(mix, pose);
        Pose plain = pose;
        runner.constrain(animator, mix, plain);
        // The tip as the Link carries it by a target standing at a frame.
        const auto carried = [&](const Matrix44f& target) {
            return plain.frame[rig.tip] * Matrix44f::inverse(plain.frame[rig.target]) * target;
        };
        around.before(animator, mix, seconds, pose, simulated);
        // The step runs on the animation's target, and on the tip standing by
        // where the last step left it.
        CHECK(Worst(pose.frame[rig.target], plain.frame[rig.target]) < 1e-3f);
        CHECK(Worst(pose.frame[rig.tip], k == 0 ? plain.frame[rig.tip] : carried(left)) < 1e-3f);
        Matrix44f dropped = plain.frame[rig.target];
        dropped.data[3][2] -= 5.0f * static_cast<f32>(k + 1);
        const Transform local = StageLocalFor(tree, pose, rig.target, dropped);
        pose.local[rig.target].translation = local.translation;
        pose.local[rig.target].rotation = local.rotation;
        animator.compose(pose);
        around.after(animator, mix, seconds, pose, simulated);
        // What it leaves: the target where it wrote it, the tip by it there.
        CHECK(Worst(pose.frame[rig.target], dropped) < 1e-3f);
        CHECK(Worst(pose.frame[rig.tip], carried(dropped)) < 1e-3f);
        left = dropped;
    }
}

TEST_CASE("wem a Link switches at the millisecond its key is read", "[wem][anim][stages]") {
    Rig rig;
    PoseStage& link = rig.stage(StageKind::Link, {rig.tip}, {rig.target});
    link.sources[0].weight = 1.0f;
    // Off the target at 0.517 s. A sample at 31/60 s reads that key, the tracks
    // being read by the millisecond, so the Link has switched there too.
    rig.key(link, 1, {0.0f, 0.517f}, {1.0f, 0.0f});
    const Vector3f before = OriginOf(Frames(rig.document, 0.516f, true)[rig.tip]);
    CHECK((before - OriginOf(Frames(rig.document, 0.516f, false)[rig.tip])).length() > 3.0f);
    CHECK((OriginOf(Frames(rig.document, 31.0f / 60.0f, true)[rig.tip]) - before).length() < 0.5f);
}

TEST_CASE("wem a stage's weight is a node channel no exporter writes", "[wem][anim][stages]") {
    Rig rig;
    rig.stage(StageKind::LookAt, {rig.head}, {rig.target});
    const u32 weight = rig.channel(rig.head, Channel::StageWeight);
    rig.document.models[0].animChannels.find(weight)->target.sub = rig.document.models[0].poseStages[0].id;
    rig.document.models[0].animChannels.find(weight)->valueType = geom::AttrType::F32;
    SubTrack half;
    half.channel = weight;
    half.times = {0.0f};
    Append(half.values, 0.0f);
    rig.document.clips[0].containers[0].subTracks.push_back(half);
    // Weight 0: the stage does nothing.
    CHECK(Worst(Frames(rig.document, 0.5f, true)[rig.head], Frames(rig.document, 0.5f, false)[rig.head]) < 1e-5f);
    // Baked away with its stage.
    Document baked = rig.document;
    Diagnostics report;
    BakeStages(baked, ProfileId::Wc3Reforged, nullptr, report);
    CHECK(baked.models[0].animChannels.find(weight) == nullptr);
}

TEST_CASE("wem a stage that loses its driven node goes with it, and one that loses a source keeps the rest",
          "[wem][anim][stages]") {
    Rig rig;
    rig.stage(StageKind::LookAt, {rig.target}, {rig.head});
    rig.stage(StageKind::Position, {rig.tip}, {rig.target, rig.root});
    Model& model = rig.document.models[0];
    NodeReferencers referencers;
    referencers.channels = &model.animChannels;
    referencers.clips = std::span<Clip>(rig.document.clips);
    referencers.stages = &model.poseStages;
    Diagnostics report;
    RemoveNode(model.nodes, rig.target, RemovePolicy::ReparentChildren, SkinPolicy::Refuse, true, referencers);
    CompactNodes(model.nodes, referencers, report);
    REQUIRE(model.poseStages.size() == 1);
    CHECK(model.poseStages[0].kind == StageKind::Position);
    REQUIRE(model.poseStages[0].sources.size() == 1);
    CHECK(model.poseStages[0].sources[0].node == rig.root);
    CHECK(model.poseStages[0].sources[0].id == 2u);
}

TEST_CASE("wem a physics stage leaves a force field where the animation has it", "[wem][anim][stages]") {
    // A field on the head, which the host's ragdoll turns a quarter turn: the
    // field rides the head's animation, never the ragdoll.
    Rig rig;
    Model& model = rig.document.models[0];
    Node made;
    made.name = "field";
    made.kind = NodeKind::ForceField;
    made.resetPayloadForKind();
    made.parent = rig.head;
    made.pivot = Vector3f{0, 5, 10};
    const u32 field = model.nodes.add(made);
    rig.stage(StageKind::Ragdoll, {rig.head}, {});
    StageHooks hooks;
    hooks.step = [&](const Document&, u32, const PoseStage&, Pose& pose, f32) {
        pose.local[rig.head].rotation = AboutZ(90.0f);
        return true;
    };
    const Animator animator(rig.document, 0);
    Mix mix;
    mix.plays.push_back(Play{0, 0.5f, 1.0f, true});
    mix.worldSeconds = 0.5f;
    Pose pose;
    animator.evaluate(mix, pose);
    const std::vector<Matrix44f> animated = pose.frame;
    StageRunner runner(rig.document, 0);
    runner.run(animator, mix, pose, 0.5f, 0.0f, &hooks);
    REQUIRE(Worst(pose.frame[rig.tip], animated[rig.tip]) > 1.0f);
    CHECK(Worst(pose.frame[field], animated[field]) < 1e-4f);
}

TEST_CASE("wem Validate runs constraints before physics", "[wem][anim][stages]") {
    Rig rig;
    rig.stage(StageKind::Spring, {rig.tip}, {});
    rig.stage(StageKind::LookAt, {rig.head}, {rig.target});
    CHECK(Validate(rig.document, ValidateLevel::Profile).hasErrors());
    std::swap(rig.document.models[0].poseStages[0], rig.document.models[0].poseStages[1]);
    CHECK_FALSE(Validate(rig.document, ValidateLevel::Profile).hasErrors());
}

TEST_CASE("wem pose stages survive a written file, and a MODL v6 reads with none", "[wem][anim][stages]") {
    Rig rig;
    PoseStage& look = rig.stage(StageKind::LookAt, {rig.head}, {rig.target, rig.root});
    look.axis = Vector3f{0, 1, 0};
    look.upNode = rig.tip;
    look.sources[1].weight = 0.4f;
    std::vector<u8> bytes;
    {
        common::vector_streambuf streambuf(bytes);
        std::ostream out(&streambuf);
        common::BinaryWriter writer(out);
        BinaryWriteVisitor visitor(writer);
        visitor.write(rig.document, kCurrentVersion, {});
    }
    common::span_streambuf streambuf(std::span<const u8>(bytes.data(), bytes.size()));
    std::istream in(&streambuf);
    common::BinaryReader reader(in);
    BinaryReadVisitor visitor(reader);
    Document read;
    visitor.read(read, kCurrentVersion);
    REQUIRE(read.models.size() == 1);
    REQUIRE(read.models[0].poseStages.size() == 1);
    const PoseStage& stage = read.models[0].poseStages[0];
    CHECK(stage.kind == StageKind::LookAt);
    CHECK(stage.driven == std::vector<u32>{rig.head});
    REQUIRE(stage.sources.size() == 2);
    CHECK(stage.sources[1].node == rig.root);
    CHECK(stage.sources[1].id == 2u);
    CHECK(stage.sources[1].weight == 0.4f);
    CHECK(stage.upNode == rig.tip);
    CHECK(stage.axis.y == 1.0f);
}
