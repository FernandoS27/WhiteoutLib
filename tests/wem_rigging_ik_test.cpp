// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// The IK solvers (`rigging/ik.h`), pinned on fixtures before a pose stage
/// wraps them (WEM_ANIMATION_RUNTIME_PLAN.md §10), and G-C's IK half: a limb
/// stage reaching a keyed goal, baked, plays what the stage played.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/wem/anim/animator.h>
#include <whiteout/models/wem/anim/ik_kinds.h>
#include <whiteout/models/wem/anim/stage_bake.h>
#include <whiteout/models/wem/anim/stages.h>
#include <whiteout/models/wem/document.h>
#include <whiteout/models/wem/parser.h>
#include <whiteout/models/wem/rigging/ik.h>
#include <whiteout/models/wem/rigging/followers.h>
#include <whiteout/models/wem/rigging/limb_setup.h>
#include <whiteout/models/wem/writer.h>

#include "whiteout/models/wem/chunk_tags.h"

using namespace whiteout;
using namespace whiteout::models;
using namespace whiteout::models::wem;

namespace {

f32 Distance(const Vector3f& a, const Vector3f& b) {
    return (a - b).length();
}

template <class T>
void Append(std::vector<u8>& bytes, const T& value) {
    const u8* at = reinterpret_cast<const u8*>(&value);
    bytes.insert(bytes.end(), at, at + sizeof(T));
}

Vector3f OriginOf(const Matrix44f& m) {
    return Vector3f{m.data[3][0], m.data[3][1], m.data[3][2]};
}

Quaternion AboutZ(f32 degrees) {
    const f32 half = degrees * 3.14159265f / 360.0f;
    return Quaternion{0, 0, std::sin(half), std::cos(half)};
}

/// The angle between two rotations, degrees.
f32 Apart(const Quaternion& a, const Quaternion& b) {
    const f32 dot = std::fabs(a.normalized().dot(b.normalized()));
    return 2.0f * std::acos(std::min(1.0f, dot)) * 180.0f / 3.14159265f;
}

/// A pivot-rig leg with its rig roles: hip, knee, an optional hock, an ankle;
/// a goal and a pole helper, both roots; one clip; and a limb stage reading
/// the goal (EDIT_MODE_ANIMATION_NEXT_PLAN.md K1).
struct Leg {
    Document document;
    u32 hip = 0, knee = 0, hock = kInvalidNode, ankle = 0, goal = 0, pole = 0;

    explicit Leg(bool threeJoint) {
        document.profiles = {ProfileId::Wc3Reforged};
        document.defaultProfile = ProfileId::Wc3Reforged;
        Model& model = document.models.emplace_back();
        const auto node = [&](const char* name, u32 parent, Vector3f pivot, NodeKind kind, RigRole role) {
            Node made;
            made.name = name;
            made.parent = parent;
            made.pivot = pivot;
            made.kind = kind;
            made.rig.role = role;
            made.rig.limb = role == RigRole::None ? RigLimb::Other : RigLimb::Leg;
            return model.nodes.add(made);
        };
        hip = node("hip", kInvalidNode, Vector3f{0, 0, 20}, NodeKind::Bone, RigRole::Upper);
        knee = node("knee", hip, Vector3f{0, 2, 10}, NodeKind::Bone, RigRole::Lower);
        if (threeJoint) {
            hock = node("hock", knee, Vector3f{0, -1, 4}, NodeKind::Bone, RigRole::Hock);
            ankle = node("ankle", hock, Vector3f{0, 0, 0}, NodeKind::Bone, RigRole::End);
        } else {
            ankle = node("ankle", knee, Vector3f{0, 0, 0}, NodeKind::Bone, RigRole::End);
        }
        goal = node("goal", kInvalidNode, Vector3f{0, 0, 0}, NodeKind::Helper, RigRole::None);
        pole = node("pole", kInvalidNode, Vector3f{0, 0, 0}, NodeKind::Helper, RigRole::None);
        Clip clip;
        clip.name = "Walk";
        clip.model = 0;
        clip.duration = 1.0f;
        clip.looping = true;
        clip.containers.emplace_back();
        document.clips.push_back(clip);
        PoseStage stage;
        stage.id = 1;
        stage.name = "leg";
        stage.kind = StageKind::LimbIk;
        stage.driven = {hip, knee, ankle};
        stage.targets = {goal};
        model.poseStages.push_back(stage);
    }

    PoseStage& stage() {
        return document.models[0].poseStages[0];
    }

    /// @p node's @p kind held at @p value through the clip.
    template <class T>
    void hold(u32 node, Channel kind, const T& value) {
        Model& model = document.models[0];
        AnimChannel channel;
        channel.id = model.animChannels.nextFreeId();
        channel.target.kind = TrackTarget::Kind::Node;
        channel.target.node = node;
        channel.target.channel = kind;
        channel.valueType = kind == Channel::Rotation ? geom::AttrType::Quat : geom::AttrType::F32x3;
        model.animChannels.add(channel);
        SubTrack track;
        track.channel = channel.id;
        track.times = {0.0f};
        Append(track.values, value);
        document.clips[0].containers[0].subTracks.push_back(track);
    }

    std::vector<Matrix44f> frames(f32 at, bool staged) const {
        const Animator animator(document, 0);
        Mix mix;
        mix.plays.push_back(Play{0, at, 1.0f, true});
        Pose pose;
        animator.evaluate(mix, pose);
        if (staged) {
            StageRunner(document, 0).constrain(animator, mix, pose);
        }
        return pose.frame;
    }
};

} // namespace

TEST_CASE("wem SolveLimb lands the end on a goal in reach and keeps the bones' lengths",
          "[wem][rigging][ik]") {
    LimbPress press;
    press.upper = Vector3f{0, 0, 20};
    press.lower = Vector3f{0, 2, 10};
    press.end = Vector3f{0, 0, 0};
    LimbSetup setup;
    setup.hinge = cross(press.lower - press.upper, press.end - press.lower).normalized();
    IkGoal goal;
    goal.position = Vector3f{3, 4, 6};
    const LimbSolve solve = SolveLimb(press, setup, goal);
    REQUIRE(solve.ok);
    CHECK(solve.reached);
    CHECK(Distance(solve.end, goal.position) < 1e-3f);
    CHECK(std::fabs(Distance(solve.lower, press.upper) - Distance(press.lower, press.upper)) < 1e-3f);
    CHECK(std::fabs(Distance(solve.end, solve.lower) - Distance(press.end, press.lower)) < 1e-3f);
    // The turns do what the points say: the upper turned about its pivot takes
    // the lower where the solve put it.
    CHECK(Distance(press.upper + Rotate(solve.upperDelta, press.lower - press.upper), solve.lower) < 1e-3f);

    // Out of reach: pointing there, short of it.
    goal.position = Vector3f{0, 0, -30};
    const LimbSolve far = SolveLimb(press, setup, goal);
    REQUIRE(far.ok);
    CHECK_FALSE(far.reached);
    CHECK(Distance(far.end, goal.position) > 1.0f);
}

TEST_CASE("wem SolveChain reaches a goal and keeps every segment's length", "[wem][rigging][ik]") {
    const std::vector<Vector3f> press = {Vector3f{0, 0, 0}, Vector3f{0, 0, 5}, Vector3f{0, 1, 10},
                                         Vector3f{0, 3, 14}};
    IkGoal goal;
    goal.position = Vector3f{6, 2, 9};
    const ChainSolve solve = SolveChain(press, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    REQUIRE(solve.points.size() == press.size());
    CHECK(solve.reached);
    CHECK(Distance(solve.points.back(), goal.position) < 1e-2f);
    for (std::size_t k = 0; k + 1 < press.size(); ++k) {
        CHECK(std::fabs(Distance(solve.points[k + 1], solve.points[k]) - Distance(press[k + 1], press[k])) < 1e-3f);
    }
    CHECK(Distance(solve.points.front(), press.front()) < 1e-5f);
}

TEST_CASE("wem a limb IK stage reaches its goal and bakes to the same pose", "[wem][anim][stages][ik]") {
    // A pivot rig: hip, knee, ankle down a bent leg, and a goal helper that
    // travels a loop in front of it.
    Document document;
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
    const u32 hip = node("hip", kInvalidNode, Vector3f{0, 0, 20}, NodeKind::Bone);
    const u32 knee = node("knee", hip, Vector3f{0, 2, 10}, NodeKind::Bone);
    const u32 ankle = node("ankle", knee, Vector3f{0, 0, 0}, NodeKind::Bone);
    const u32 goal = node("goal", kInvalidNode, Vector3f{0, 0, 0}, NodeKind::Helper);
    AnimChannel channel;
    channel.id = 1;
    channel.target.kind = TrackTarget::Kind::Node;
    channel.target.node = goal;
    channel.target.channel = Channel::Translation;
    channel.valueType = geom::AttrType::F32x3;
    model.animChannels.add(channel);
    Clip clip;
    clip.name = "Walk";
    clip.model = 0;
    clip.duration = 1.0f;
    clip.looping = true;
    SubTrack path;
    path.channel = 1;
    for (int k = 0; k <= 4; ++k) {
        const f32 a = static_cast<f32>(k) / 4.0f * 6.2831853f;
        path.times.push_back(static_cast<f32>(k) * 0.25f);
        Append(path.values, Vector3f{3.0f * std::cos(a), 2.0f + 3.0f * std::sin(a), 4.0f});
    }
    clip.containers.emplace_back().subTracks.push_back(path);
    document.clips.push_back(clip);
    PoseStage stage;
    stage.id = 1;
    stage.name = "leg";
    stage.kind = StageKind::LimbIk;
    stage.driven = {hip, knee, ankle};
    stage.targets = {goal};
    model.poseStages.push_back(stage);

    const auto frames = [&](const Document& doc, f32 at, bool staged) {
        const Animator animator(doc, 0);
        Mix mix;
        mix.plays.push_back(Play{0, at, 1.0f, true});
        Pose pose;
        animator.evaluate(mix, pose);
        if (staged) {
            StageRunner(doc, 0).constrain(animator, mix, pose);
        }
        return pose.frame;
    };
    for (const f32 at : {0.0f, 0.3f, 0.61f}) {
        const std::vector<Matrix44f> posed = frames(document, at, true);
        CHECK(Distance(OriginOf(posed[ankle]), OriginOf(posed[goal])) < 1e-2f);
    }
    for (const ProfileId target : {ProfileId::Wc3Reforged, ProfileId::Sc2}) {
        Document baked = document;
        Diagnostics report;
        BakeStages(baked, target, nullptr, report);
        REQUIRE(baked.models[0].poseStages.empty());
        for (const f32 at : {0.0f, 0.13f, 0.3f, 0.61f, 0.88f}) {
            INFO("at " << at);
            const std::vector<Matrix44f> want = frames(document, at, true);
            const std::vector<Matrix44f> have = frames(baked, at, false);
            for (const u32 joint : {hip, knee, ankle}) {
                CHECK(Distance(OriginOf(want[joint]), OriginOf(have[joint])) < 0.05f);
            }
        }
        // Seamless: the goal loops, so the leg does.
        const std::vector<Matrix44f> first = frames(baked, 0.0f, false);
        const std::vector<Matrix44f> last = frames(baked, 1.0f, false);
        CHECK(Distance(OriginOf(first[ankle]), OriginOf(last[ankle])) < 0.05f);
    }
}

TEST_CASE("wem LimbSetupOf reads the knee's joint, and a three-joint press carries its Hock",
          "[wem][rigging][ik][limb-setup]") {
    Leg leg(true);
    NodeTree& tree = leg.document.models[0].nodes;
    Joint knee;
    knee.motion = JointMotion::Bend;
    knee.axis = JointAxis::X;
    knee.low = -20.0f;
    knee.high = 35.0f;
    tree.nodes[leg.knee].skin.joint = knee;
    const std::vector<Matrix44f> rest = leg.frames(0.0f, false);
    const std::optional<Limb> limb = LimbOf(tree, leg.ankle);
    REQUIRE(limb.has_value());
    CHECK(limb->hock == leg.hock);
    const LimbPress press = LimbPressOf(rest, *limb);
    REQUIRE(press.hock.has_value());
    CHECK(Distance(*press.hock, Vector3f{0, -1, 4}) < 1e-5f);
    // At rest the hinge is the record's axis exactly: Flex's.
    const LimbSetup setup = LimbSetupOf(tree, rest, *limb, press);
    CHECK(Distance(setup.hinge, Vector3f{1, 0, 0}) < 1e-6f);
    REQUIRE(setup.bendLimitsDeg.has_value());
    CHECK(setup.bendLimitsDeg->first == -20.0f);
    CHECK(setup.bendLimitsDeg->second == 35.0f);
    CHECK(std::fabs(setup.bendDeg) < 1e-4f);
    // No record: the plane the leg bends in.
    tree.nodes[leg.knee].skin.joint.reset();
    const LimbSetup plain = LimbSetupOf(tree, rest, *limb, press);
    const Vector3f plane = cross(press.lower - press.upper, press.end - press.lower).normalized();
    CHECK(Distance(plain.hinge, plane) < 1e-6f);
    CHECK_FALSE(plain.bendLimitsDeg.has_value());
}

TEST_CASE("wem PoleSwivel swings the knee to the pole's side and leaves the End", "[wem][rigging][ik][limb-setup]") {
    LimbPress press;
    press.upper = Vector3f{0, 0, 20};
    press.lower = Vector3f{0, 2, 10};
    press.end = Vector3f{0, 0, 0};
    LimbSetup setup;
    setup.hinge = cross(press.lower - press.upper, press.end - press.lower).normalized();
    IkGoal goal;
    goal.position = Vector3f{1, 0, 4};
    const LimbSolve solve = SolveLimb(press, setup, goal);
    REQUIRE(solve.ok);
    LimbPress solved = press;
    solved.lower = solve.lower;
    solved.end = solve.end;
    const Vector3f pole{0, -30, 10};
    const std::optional<f32> angle = PoleSwivel(solved, pole);
    REQUIRE(angle.has_value());
    const LimbSolve swung = SwungSolve(press, solve, *angle);
    REQUIRE(swung.ok);
    CHECK(Distance(swung.end, solve.end) < 1e-4f);
    const Vector3f line = (swung.end - press.upper).normalized();
    const auto across = [&](const Vector3f& p) {
        const Vector3f d = p - press.upper;
        return d - line * d.dot(line);
    };
    CHECK(across(swung.lower).dot(across(pole)) > 0.0f);
    CHECK(std::fabs(Distance(swung.lower, press.upper) - Distance(press.lower, press.upper)) < 1e-3f);
    // The turns do what the points say, and the End keeps the solve's rotation.
    CHECK(Distance(press.upper + Rotate(swung.upperDelta, press.lower - press.upper), swung.lower) < 1e-3f);
    const Quaternion endBefore = solve.endDelta * solve.lowerDelta * solve.upperDelta;
    const Quaternion endAfter = swung.endDelta * swung.lowerDelta * swung.upperDelta;
    CHECK(Apart(endBefore, endAfter) < 1e-2f);
}

TEST_CASE("wem a limb stage bends about the knee's joint and stops at its limits", "[wem][anim][stages][ik]") {
    Leg leg(false);
    leg.hold(leg.goal, Channel::Translation, Vector3f{0, 0, 8});
    // Free, it reaches.
    const std::vector<Matrix44f> free = leg.frames(0.3f, true);
    CHECK(Distance(OriginOf(free[leg.ankle]), Vector3f{0, 0, 8}) < 1e-2f);
    Joint knee;
    knee.motion = JointMotion::Bend;
    knee.axis = JointAxis::X;
    knee.low = -20.0f;
    knee.high = 20.0f;
    leg.document.models[0].nodes.nodes[leg.knee].skin.joint = knee;
    const std::vector<Matrix44f> held = leg.frames(0.3f, true);
    const f32 bend = JointBendDeg(leg.document.models[0].nodes, held, leg.knee);
    CHECK(std::fabs(bend) <= 20.01f);
    CHECK(std::fabs(bend) >= 19.99f);
    CHECK(Distance(OriginOf(held[leg.ankle]), Vector3f{0, 0, 8}) > 1.0f);
    // No bone stretched.
    CHECK(std::fabs(Distance(OriginOf(held[leg.knee]), OriginOf(held[leg.hip])) - std::sqrt(104.0f)) < 1e-3f);
    CHECK(std::fabs(Distance(OriginOf(held[leg.ankle]), OriginOf(held[leg.knee])) - std::sqrt(104.0f)) < 1e-3f);
}

TEST_CASE("wem a limb stage's pole takes the knee across, bent or straight", "[wem][anim][stages][ik]") {
    for (const f32 side : {-30.0f, 30.0f}) {
        Leg leg(false);
        leg.stage().targets = {leg.goal, leg.pole};
        leg.hold(leg.goal, Channel::Translation, Vector3f{0, 0, 4});
        leg.hold(leg.pole, Channel::Translation, Vector3f{0, side, 10});
        const std::vector<Matrix44f> posed = leg.frames(0.3f, true);
        INFO("pole at y " << side);
        CHECK(Distance(OriginOf(posed[leg.ankle]), Vector3f{0, 0, 4}) < 1e-2f);
        CHECK(OriginOf(posed[leg.knee]).y * side > 0.0f);
        CHECK(std::fabs(Distance(OriginOf(posed[leg.knee]), OriginOf(posed[leg.hip])) - std::sqrt(104.0f)) < 1e-3f);
    }
}

TEST_CASE("wem a three-joint leg's Hock keeps its bend and the foot lands", "[wem][anim][stages][ik]") {
    Leg leg(true);
    leg.hold(leg.goal, Channel::Translation, Vector3f{0, 1, 5});
    const std::vector<Matrix44f> rest = leg.frames(0.3f, false);
    const std::vector<Matrix44f> posed = leg.frames(0.3f, true);
    CHECK(Distance(OriginOf(posed[leg.ankle]), Vector3f{0, 1, 5}) < 1e-2f);
    const auto bendAt = [&](const std::vector<Matrix44f>& f) {
        const Vector3f a = (OriginOf(f[leg.hock]) - OriginOf(f[leg.knee])).normalized();
        const Vector3f b = (OriginOf(f[leg.ankle]) - OriginOf(f[leg.hock])).normalized();
        return std::acos(std::clamp(a.dot(b), -1.0f, 1.0f));
    };
    CHECK(std::fabs(bendAt(posed) - bendAt(rest)) < 1e-3f);
    CHECK(Distance(OriginOf(rest[leg.hip]), OriginOf(posed[leg.hip])) < 1e-5f);
}

TEST_CASE("wem a limb stage with orient turns the End with its goal; without, keeps the animation's",
          "[wem][anim][stages][ik]") {
    Leg leg(false);
    leg.hold(leg.goal, Channel::Translation, Vector3f{0, 0, 6});
    leg.hold(leg.goal, Channel::Rotation, AboutZ(40.0f));
    leg.hold(leg.ankle, Channel::Rotation, AboutZ(-15.0f));
    const auto endAt = [&] { return FromMatrix(leg.frames(0.3f, true)[leg.ankle]).rotation; };
    const Quaternion unstaged = FromMatrix(leg.frames(0.3f, false)[leg.ankle]).rotation;
    CHECK(Apart(endAt(), unstaged) < 1e-2f);
    leg.stage().orient = true;
    CHECK(Apart(endAt(), AboutZ(40.0f)) < 1e-2f);
    CHECK(Distance(OriginOf(leg.frames(0.3f, true)[leg.ankle]), Vector3f{0, 0, 6}) < 1e-2f);
}

namespace {

/// @p bytes with their one pose stage's chunk as an older writer made it: its
/// last @p cut bytes taken off, the fill slid in behind them, the chunk
/// stamped @p version. The bytes cut start with @p first.
std::vector<u8> OlderStageChunk(const std::vector<u8>& bytes, u32 version, u32 cut, std::span<const u8> first) {
    std::vector<u8> old = bytes;
    WEMHeader header{};
    std::memcpy(&header, old.data(), sizeof(header));
    bool done = false;
    for (u32 i = 0; i < header.indexCount; ++i) {
        IndexEntry entry{};
        const std::size_t at = header.indexOffset + i * sizeof(IndexEntry);
        std::memcpy(&entry, old.data() + at, sizeof(entry));
        if (entry.tag != ChunkTagTraits<PoseStage>::value) {
            continue;
        }
        REQUIRE(entry.count == 1u);
        REQUIRE(entry.version == 9u);
        u32 end = header.indexOffset > entry.offset ? header.indexOffset : static_cast<u32>(old.size());
        for (u32 j = 0; j < header.indexCount; ++j) {
            IndexEntry other{};
            std::memcpy(&other, old.data() + header.indexOffset + j * sizeof(IndexEntry), sizeof(other));
            if (other.offset > entry.offset && other.offset < end) {
                end = other.offset;
            }
        }
        u32 last = end;
        while (last > entry.offset && old[last - 1] == 0xAA) {
            --last;
        }
        REQUIRE(last >= entry.offset + cut);
        for (std::size_t k = 0; k < first.size(); ++k) {
            REQUIRE(old[last - cut + k] == first[k]);
        }
        std::memmove(old.data() + last - cut, old.data() + last, end - last);
        std::fill(old.begin() + (end - cut), old.begin() + end, u8{0xAA});
        entry.version = version;
        std::memcpy(old.data() + at, &entry, sizeof(entry));
        done = true;
    }
    REQUIRE(done);
    return old;
}

/// The tail a v9 stage writes after `give`: `steadyFacing`.
constexpr u32 kV9Tail = 1;

/// The tail a v8 stage writes after `alongCurve`: `give`, its mode and four
/// values, then v9's.
constexpr u32 kV8Tail = 1 + 4 * sizeof(f32) + kV9Tail;

/// The tail a v7 stage writes after `aimLimit`: `alongCurve`, then v8's.
constexpr u32 kV7Tail = 1 + kV8Tail;

/// The tail a stage writes after `jointStiffness`: v6's empty `holds` as a
/// null reference and `aimLimit`, then v7's.
constexpr u32 kV6Tail = sizeof(Reference) + sizeof(f32) + kV7Tail;

/// The tail a stage writes after `orient`: v5's `restWeight` and an empty
/// `jointStiffness` as a null reference, then v6's.
constexpr u32 kV5Tail = sizeof(f32) + sizeof(Reference) + kV6Tail;

} // namespace

TEST_CASE("wem a limb stage written as PSTG v3 reads with orient off", "[wem][anim][stages][ik]") {
    Leg leg(false);
    leg.stage().orient = true;
    const std::vector<u8> bytes = Writer().write(leg.document);
    const std::optional<Document> read = Parser().parse(std::span<const u8>(bytes.data(), bytes.size()));
    REQUIRE(read.has_value());
    REQUIRE(read->models[0].poseStages.size() == 1u);
    CHECK(read->models[0].poseStages[0].orient);

    const u8 on[] = {1};
    const std::vector<u8> old = OlderStageChunk(bytes, 3, 1 + kV5Tail, on);
    const std::optional<Document> older = Parser().parse(std::span<const u8>(old.data(), old.size()));
    REQUIRE(older.has_value());
    REQUIRE(older->models[0].poseStages.size() == 1u);
    CHECK_FALSE(older->models[0].poseStages[0].orient);
    CHECK(older->models[0].poseStages[0].restWeight == 1.0f);
    CHECK(older->models[0].poseStages[0].driven == leg.stage().driven);
}

TEST_CASE("wem a limb stage written as PSTG v4 reads restWeight 1 and plays as before",
          "[wem][anim][stages][ik][limb-ik]") {
    // EDIT_MODE_LIMB_IK_DESIGN.md L1: a stage a file already holds keeps IK on
    // where nothing keys its weight.
    Leg leg(false);
    leg.hold(leg.goal, Channel::Translation, Vector3f{0, 1, 6});
    leg.stage().restWeight = 0.25f;
    leg.stage().jointStiffness = {0.0f, 0.5f, 1.0f};
    const std::vector<u8> bytes = Writer().write(leg.document);
    const std::optional<Document> read = Parser().parse(std::span<const u8>(bytes.data(), bytes.size()));
    REQUIRE(read.has_value());
    CHECK(read->models[0].poseStages[0].restWeight == 0.25f);
    CHECK(read->models[0].poseStages[0].jointStiffness == std::vector<f32>{0.0f, 0.5f, 1.0f});

    leg.stage().jointStiffness.clear();
    const std::vector<u8> plain = Writer().write(leg.document);
    u8 quarter[sizeof(f32)];
    const f32 value = 0.25f;
    std::memcpy(quarter, &value, sizeof(f32));
    const std::vector<u8> old = OlderStageChunk(plain, 4, kV5Tail, quarter);
    std::optional<Document> older = Parser().parse(std::span<const u8>(old.data(), old.size()));
    REQUIRE(older.has_value());
    REQUIRE(older->models[0].poseStages.size() == 1u);
    CHECK(older->models[0].poseStages[0].restWeight == 1.0f);
    CHECK(older->models[0].poseStages[0].jointStiffness.empty());
    // Frame for frame what a stage on everywhere plays.
    leg.stage().restWeight = 1.0f;
    Leg replay(false);
    replay.document = std::move(*older);
    for (const f32 at : {0.0f, 0.3f, 0.7f}) {
        const std::vector<Matrix44f> want = leg.frames(at, true);
        const std::vector<Matrix44f> have = replay.frames(at, true);
        for (const u32 joint : {leg.hip, leg.knee, leg.ankle})
            CHECK(Distance(OriginOf(want[joint]), OriginOf(have[joint])) < 1e-6f);
    }
    CHECK(Distance(OriginOf(replay.frames(0.3f, true)[leg.ankle]), Vector3f{0, 1, 6}) < 1e-2f);
}

namespace {

/// @p leg's stage weight declared on its Upper, keyed to @p keys in its clip
/// (none: declared, never keyed).
void DeclareWeight(Leg& leg, std::span<const std::pair<f32, f32>> keys) {
    Model& model = leg.document.models[0];
    AnimChannel channel;
    channel.id = model.animChannels.nextFreeId();
    channel.target.kind = TrackTarget::Kind::Node;
    channel.target.node = leg.hip;
    channel.target.channel = Channel::StageWeight;
    channel.target.sub = leg.stage().id;
    channel.valueType = geom::AttrType::F32;
    model.animChannels.add(channel);
    if (keys.empty())
        return;
    SubTrack track;
    track.channel = channel.id;
    for (const auto& [at, value] : keys) {
        track.times.push_back(at);
        Append(track.values, value);
    }
    leg.document.clips[0].containers[0].subTracks.push_back(track);
}

/// The leg's goal and pole as the editor makes them: authoring controls.
void Authored(Leg& leg) {
    NodeTree& tree = leg.document.models[0].nodes;
    tree.nodes[leg.goal].rig.role = RigRole::Goal;
    tree.nodes[leg.pole].rig.role = RigRole::Pole;
    leg.stage().targets = {leg.goal, leg.pole};
}

} // namespace

TEST_CASE("wem an IK stage at restWeight 0 plays nothing where unkeyed, its goal and pole on the limb",
          "[wem][anim][stages][ik][limb-ik]") {
    for (const bool declared : {false, true}) {
        INFO((declared ? "a weight channel declared, never keyed" : "no weight channel"));
        Leg leg(false);
        Authored(leg);
        leg.hold(leg.goal, Channel::Translation, Vector3f{0, 6, 4});
        leg.hold(leg.pole, Channel::Translation, Vector3f{0, -9, 10});
        leg.hold(leg.hip, Channel::Rotation, AboutZ(10.0f));
        leg.stage().restWeight = 0.0f;
        if (declared)
            DeclareWeight(leg, {});
        const std::vector<Matrix44f> own = leg.frames(0.3f, false);
        const std::vector<Matrix44f> posed = leg.frames(0.3f, true);
        for (const u32 joint : {leg.hip, leg.knee, leg.ankle})
            CHECK(Distance(OriginOf(posed[joint]), OriginOf(own[joint])) < 1e-6f);
        CHECK(Distance(OriginOf(posed[leg.goal]), OriginOf(posed[leg.ankle])) < 1e-5f);
        const IkControls controls = IkControlsFor(leg.document.models[0].nodes, own, leg.stage());
        REQUIRE(controls.pole.has_value());
        CHECK(Distance(OriginOf(posed[leg.pole]), *controls.pole) < 1e-5f);
        // Off the knee by half the leg's length, on the side it bends.
        const Vector3f top = OriginOf(own[leg.hip]);
        const Vector3f line = (OriginOf(own[leg.ankle]) - top).normalized();
        const auto across = [&](const Vector3f& p) { return (p - top) - line * (p - top).dot(line); };
        CHECK(across(OriginOf(posed[leg.pole])).dot(across(OriginOf(own[leg.knee]))) > 0.0f);
        const f32 reach = Distance(OriginOf(own[leg.hip]), OriginOf(own[leg.knee])) +
                          Distance(OriginOf(own[leg.knee]), OriginOf(own[leg.ankle]));
        CHECK(std::fabs(Distance(OriginOf(posed[leg.pole]), OriginOf(own[leg.knee])) - 0.5f * reach) < 1e-4f);
    }
}

TEST_CASE("wem an IK stage at restWeight 0 turns on where its clip keys the weight",
          "[wem][anim][stages][ik][limb-ik]") {
    Leg leg(false);
    Authored(leg);
    leg.hold(leg.goal, Channel::Translation, Vector3f{0, 1, 6});
    leg.hold(leg.pole, Channel::Translation, Vector3f{0, 9, 10});
    leg.stage().restWeight = 0.0f;
    const std::pair<f32, f32> on[] = {{0.0f, 1.0f}};
    DeclareWeight(leg, on);
    const std::vector<Matrix44f> posed = leg.frames(0.3f, true);
    CHECK(Distance(OriginOf(posed[leg.ankle]), Vector3f{0, 1, 6}) < 1e-2f);
    CHECK(Distance(OriginOf(posed[leg.goal]), Vector3f{0, 1, 6}) < 1e-5f);
}

TEST_CASE("wem a goal that is a plain helper is never moved where IK is off", "[wem][anim][stages][ik][limb-ik]") {
    Leg leg(false);
    leg.stage().targets = {leg.goal, leg.pole};
    leg.hold(leg.goal, Channel::Translation, Vector3f{0, 6, 4});
    leg.hold(leg.pole, Channel::Translation, Vector3f{0, -9, 10});
    leg.stage().restWeight = 0.0f;
    const std::vector<Matrix44f> own = leg.frames(0.3f, false);
    const std::vector<Matrix44f> posed = leg.frames(0.3f, true);
    for (const u32 node : {leg.goal, leg.pole, leg.hip, leg.knee, leg.ankle})
        CHECK(Distance(OriginOf(posed[node]), OriginOf(own[node])) < 1e-6f);
}

TEST_CASE("wem a straight limb's pole stands on the side its knee bends", "[wem][anim][stages][ik][limb-ik]") {
    for (const bool bentForward : {true, false}) {
        INFO((bentForward ? "a leg" : "an arm"));
        Leg leg(false);
        Authored(leg);
        NodeTree& tree = leg.document.models[0].nodes;
        // Straight down, along -z.
        tree.nodes[leg.knee].pivot = Vector3f{0, 0, 10};
        if (!bentForward)
            for (const u32 n : {leg.hip, leg.knee, leg.ankle})
                tree.nodes[n].rig.limb = RigLimb::Arm;
        leg.stage().restWeight = 0.0f;
        const std::vector<Matrix44f> off = leg.frames(0.3f, true);
        // Then IK on with the goal pulled in: the knee goes where the pole stood.
        leg.stage().restWeight = 1.0f;
        leg.stage().targets = {leg.goal};
        leg.hold(leg.goal, Channel::Translation, Vector3f{0, 0, 8});
        const std::vector<Matrix44f> bent = leg.frames(0.3f, true);
        const Vector3f kneeSide = OriginOf(bent[leg.knee]) - Vector3f{0, 0, OriginOf(bent[leg.knee]).z};
        const Vector3f poleSide = OriginOf(off[leg.pole]) - Vector3f{0, 0, OriginOf(off[leg.pole]).z};
        REQUIRE(kneeSide.length() > 1.0f);
        REQUIRE(poleSide.length() > 1.0f);
        CHECK(kneeSide.normalized().dot(poleSide.normalized()) > 0.99f);
    }
}

TEST_CASE("wem the export's bake leaves a clip alone where IK is off from end to end",
          "[wem][anim][stages][ik][limb-ik]") {
    // EDIT_MODE_LIMB_IK_DESIGN.md F10: three clips, IK on in the first alone.
    for (const ProfileId target : {ProfileId::Wc3Reforged, ProfileId::Sc2}) {
        INFO("target " << static_cast<int>(target));
        Leg leg(false);
        Authored(leg);
        leg.document.profiles = {ProfileId::Wc3Reforged, ProfileId::Sc2};
        leg.hold(leg.goal, Channel::Translation, Vector3f{0, 1, 6});
        leg.hold(leg.hip, Channel::Rotation, AboutZ(10.0f));
        leg.stage().restWeight = 0.0f;
        const std::pair<f32, f32> on[] = {{0.0f, 1.0f}};
        DeclareWeight(leg, on);
        for (const char* name : {"Stand", "Death"}) {
            Clip more = leg.document.clips[0];
            more.name = name;
            // Its own keys: the hip turned another way, no weight key.
            for (SubTrack& track : more.containers[0].subTracks) {
                const AnimChannel* channel = leg.document.models[0].animChannels.find(track.channel);
                if (channel->target.channel == Channel::StageWeight) {
                    track.values.clear();
                    Append(track.values, 0.0f);
                } else if (channel->target.node == leg.hip) {
                    track.values.clear();
                    Append(track.values, AboutZ(-25.0f));
                }
            }
            leg.document.clips.push_back(more);
        }
        // The third with no weight track at all.
        std::erase_if(leg.document.clips[2].containers[0].subTracks, [&](const SubTrack& track) {
            return leg.document.models[0].animChannels.find(track.channel)->target.channel == Channel::StageWeight;
        });
        const Document before = leg.document;
        Document baked = leg.document;
        Diagnostics report;
        BakeStages(baked, target, nullptr, report);
        REQUIRE(baked.models[0].poseStages.empty());
        for (const u32 c : {1u, 2u}) {
            INFO("clip " << before.clips[c].name);
            const auto sorted = [](std::vector<SubTrack> tracks) {
                std::sort(tracks.begin(), tracks.end(),
                          [](const SubTrack& a, const SubTrack& b) { return a.channel < b.channel; });
                return tracks;
            };
            // The stage's own weight goes with the stage, as every stage's does.
            std::vector<SubTrack> own = before.clips[c].containers[0].subTracks;
            std::erase_if(own, [&](const SubTrack& track) {
                return before.models[0].animChannels.find(track.channel)->target.channel == Channel::StageWeight;
            });
            const std::vector<SubTrack> was = sorted(own);
            const std::vector<SubTrack> now = sorted(baked.clips[c].containers[0].subTracks);
            REQUIRE(was.size() == now.size());
            for (std::size_t k = 0; k < was.size(); ++k) {
                CHECK(was[k].channel == now[k].channel);
                CHECK(was[k].times == now[k].times);
                CHECK(was[k].values == now[k].values);
            }
        }
        // The first is baked: the leg reaches the goal with no stage left.
        Leg played(false);
        played.document = baked;
        CHECK(Distance(OriginOf(played.frames(0.3f, false)[leg.ankle]), Vector3f{0, 1, 6}) < 0.05f);
    }
}

TEST_CASE("wem a hand's twist is shared by its twist bones, and a share is measured from poses",
          "[wem][rigging][followers]") {
    // EDIT_MODE_ANIMATION_NEXT_PLAN.md K5. An arm along -z: the elbow, two
    // twist bones beside the hand under it, and the hand.
    NodeTree tree;
    const auto node = [&](const char* name, u32 parent, Vector3f pivot, RigRole role) {
        Node made;
        made.name = name;
        made.parent = parent;
        made.pivot = pivot;
        made.kind = NodeKind::Bone;
        made.rig.role = role;
        made.rig.limb = RigLimb::Arm;
        return tree.add(made);
    };
    const u32 shoulder = node("shoulder", kInvalidNode, Vector3f{0, 0, 20}, RigRole::Upper);
    const u32 elbow = node("elbow", shoulder, Vector3f{0, 0, 10}, RigRole::Lower);
    const u32 near = node("twist1", elbow, Vector3f{0, 0, 7}, RigRole::Twist);
    const u32 far = node("twist2", elbow, Vector3f{0, 0, 3}, RigRole::Twist);
    const u32 hand = node("hand", elbow, Vector3f{0, 0, 0}, RigRole::End);
    const std::optional<Limb> limb = LimbOf(tree, hand);
    REQUIRE(limb.has_value());
    const std::vector<Matrix44f> rest = RestFrames(tree);
    CHECK(ForearmTwists(tree, *limb, rest) == std::vector<u32>{near, far});

    // The hand turned 90° about the forearm; the twist bones follow by a
    // third and two thirds.
    const auto turned = [&](const Matrix44f& frame, f32 degrees) {
        const Vector3f origin = OriginOf(frame);
        const Quaternion q = Quaternion::from_axis_angle(Vector3f{0, 0, -1}, degrees * 3.14159265f / 180.0f);
        return frame * (Matrix44f::translation(-origin) * Matrix44f::rotation(q).transpose() *
                        Matrix44f::translation(origin));
    };
    std::vector<Matrix44f> frames = rest;
    frames[hand] = turned(rest[hand], 90.0f);
    const Quaternion handBefore = FromMatrix(frames[hand]).rotation;
    const f32 endTwist = ForearmTwist(frames, rest, *limb, hand);
    for (const auto& [bone, share] : {std::pair{near, 1.0f / 3.0f}, std::pair{far, 2.0f / 3.0f}}) {
        const Quaternion turn = TwistFollowTurn(frames, rest, *limb, bone, share, endTwist);
        const Vector3f origin = OriginOf(frames[bone]);
        frames[bone] = frames[bone] * Matrix44f::translation(-origin) * Matrix44f::rotation(turn).transpose() *
                       Matrix44f::translation(origin);
    }
    CHECK(std::fabs(ForearmTwist(frames, rest, *limb, near) * 180.0f / 3.14159265f - 30.0f) < 0.01f);
    CHECK(std::fabs(ForearmTwist(frames, rest, *limb, far) * 180.0f / 3.14159265f - 60.0f) < 0.01f);
    CHECK(Apart(FromMatrix(frames[hand]).rotation, handBefore) < 0.01f);

    // HD's own arm: the twist bones in a line, the hand riding the second. A
    // turn of the first carries the second and the hand, so each share is of
    // the twist read before any of them turns.
    {
        NodeTree chain;
        const auto link = [&](const char* name, u32 parent, Vector3f pivot, RigRole role) {
            Node made;
            made.name = name;
            made.parent = parent;
            made.pivot = pivot;
            made.kind = NodeKind::Bone;
            made.rig.role = role;
            made.rig.limb = RigLimb::Arm;
            return chain.add(made);
        };
        const u32 top = link("shoulder", kInvalidNode, Vector3f{0, 0, 20}, RigRole::Upper);
        const u32 bend = link("elbow", top, Vector3f{0, 0, 10}, RigRole::Lower);
        const u32 first = link("twist1", bend, Vector3f{0, 0, 7}, RigRole::Twist);
        const u32 second = link("twist2", first, Vector3f{0, 0, 3}, RigRole::Twist);
        const u32 wrist = link("hand", second, Vector3f{0, 0, 0}, RigRole::End);
        const std::optional<Limb> arm = LimbOf(chain, wrist);
        REQUIRE(arm.has_value());
        const std::vector<Matrix44f> at = RestFrames(chain);
        REQUIRE(ForearmTwists(chain, *arm, at) == std::vector<u32>{first, second});
        std::vector<Matrix44f> posed = at;
        posed[wrist] = turned(at[wrist], 90.0f);
        const f32 whole = ForearmTwist(posed, at, *arm, wrist);
        // A turn carries every node below the one turned.
        const auto below = [&](u32 node) {
            std::vector<u32> out{node};
            for (size_t i = 0; i < out.size(); ++i)
                for (u32 n = 0; n < chain.size(); ++n)
                    if (chain.nodes[n].parent == out[i])
                        out.push_back(n);
            return out;
        };
        for (const auto& [bone, share] : {std::pair{first, 1.0f / 3.0f}, std::pair{second, 2.0f / 3.0f}}) {
            const Quaternion turn = TwistFollowTurn(posed, at, *arm, bone, share, whole);
            const Vector3f origin = OriginOf(posed[bone]);
            const Matrix44f about = Matrix44f::translation(-origin) * Matrix44f::rotation(turn).transpose() *
                                    Matrix44f::translation(origin);
            for (const u32 n : below(bone))
                posed[n] = posed[n] * about;
        }
        CHECK(std::fabs(ForearmTwist(posed, at, *arm, first) * 180.0f / 3.14159265f - 30.0f) < 0.01f);
        CHECK(std::fabs(ForearmTwist(posed, at, *arm, second) * 180.0f / 3.14159265f - 60.0f) < 0.01f);
    }

    // Measured: poses where the bones take a half and a quarter.
    std::vector<std::vector<Matrix44f>> poses;
    for (const f32 degrees : {-40.0f, -10.0f, 0.0f, 25.0f, 60.0f}) {
        std::vector<Matrix44f> pose = rest;
        pose[hand] = turned(rest[hand], degrees);
        pose[near] = turned(rest[near], degrees * 0.5f);
        pose[far] = turned(rest[far], degrees * 0.25f);
        poses.push_back(pose);
    }
    const std::vector<TwistMeasure> measured = MeasureTwistShares(tree, *limb, poses, rest, 0.05f);
    REQUIRE(measured.size() == 2u);
    CHECK(measured[0].measured);
    CHECK(std::fabs(measured[0].share - 0.5f) < 1e-3f);
    CHECK(measured[0].steadiness > 0.999f);
    CHECK(std::fabs(measured[1].share - 0.25f) < 1e-3f);
    // A hand that never turns gives nothing to measure against.
    const std::vector<std::vector<Matrix44f>> still(3, rest);
    CHECK_FALSE(MeasureTwistShares(tree, *limb, still, rest, 0.05f)[0].measured);
}

// ---- Chains past two bones (EDIT_MODE_LIMB_IK_DESIGN.md §6.2, L2) ----------------

namespace {

constexpr f32 kRad = 3.14159265f / 180.0f;

/// A chain from the origin down -z, each inner joint turning it about +x by
/// its entry of @p turnsDeg.
std::vector<Vector3f> PlanarChain(std::span<const f32> lengths, std::span<const f32> turnsDeg) {
    std::vector<Vector3f> points{Vector3f{0, 0, 0}};
    f32 heading = 0.0f;
    for (std::size_t i = 0; i < lengths.size(); ++i) {
        if (i > 0)
            heading += turnsDeg[i - 1] * kRad;
        points.push_back(points.back() + Vector3f{0, std::sin(heading), -std::cos(heading)} * lengths[i]);
    }
    return points;
}

/// @p press turned by @p solve's deltas, each about where the turns before it
/// left its joint.
std::vector<Vector3f> Applied(std::span<const Vector3f> press, const ChainSolve& solve) {
    std::vector<Vector3f> points(press.begin(), press.end());
    for (std::size_t i = 0; i < solve.deltas.size() && i < points.size(); ++i)
        for (std::size_t k = i + 1; k < points.size(); ++k)
            points[k] = points[i] + Rotate(solve.deltas[i], points[k] - points[i]);
    return points;
}

/// The turn at inner joint @p i of @p points, degrees.
f32 TurnAt(std::span<const Vector3f> points, std::size_t i) {
    const Vector3f u = points[i] - points[i - 1];
    const Vector3f v = points[i + 1] - points[i];
    return std::atan2(cross(u, v).length(), u.dot(v)) / kRad;
}

f32 LengthOf(std::span<const Vector3f> points) {
    f32 sum = 0.0f;
    for (std::size_t i = 0; i + 1 < points.size(); ++i)
        sum += Distance(points[i + 1], points[i]);
    return sum;
}

/// @p turnsDeg about +x, as PlanarChain lays them.
BendSetup Profile(std::span<const f32> turnsDeg, const Vector3f& side) {
    BendSetup setup;
    for (const f32 turn : turnsDeg)
        setup.profile.push_back(turn * kRad);
    setup.normal = Vector3f{1, 0, 0};
    setup.side = side;
    return setup;
}

struct BendCase {
    std::vector<f32> lengths;
    std::vector<f32> turns;
};

/// Three, four and five bones; the four a zigzag.
const std::vector<BendCase>& BendCases() {
    static const std::vector<BendCase> cases = {
        {{6, 5, 4}, {20, 25}},
        {{5, 5, 4, 3}, {15, 30, -20}},
        {{4, 4, 4, 3, 2}, {10, 20, 20, 15}},
    };
    return cases;
}

/// A pivot-rig tail of five bones bent at rest, its six joints top first, a
/// goal and a pole helper, one clip, and a Limb stage over the whole tail.
struct Tail {
    Document document;
    std::vector<u32> joints;
    u32 goal = 0, pole = 0;
    static constexpr f32 kRestTurns[] = {8, 10, 12, 6};

    Tail() {
        document.profiles = {ProfileId::Wc3Reforged};
        document.defaultProfile = ProfileId::Wc3Reforged;
        Model& model = document.models.emplace_back();
        const f32 lengths[] = {4, 4, 4, 3, 2};
        u32 parent = kInvalidNode;
        for (const Vector3f& point : PlanarChain(lengths, kRestTurns)) {
            Node made;
            made.name = "tail" + std::to_string(joints.size());
            made.parent = parent;
            made.pivot = point + Vector3f{0, 0, 20};
            made.kind = NodeKind::Bone;
            parent = model.nodes.add(made);
            joints.push_back(parent);
        }
        for (u32* helper : {&goal, &pole}) {
            Node made;
            made.name = helper == &goal ? "goal" : "pole";
            made.parent = kInvalidNode;
            made.kind = NodeKind::Helper;
            *helper = model.nodes.add(made);
        }
        Clip clip;
        clip.name = "Wag";
        clip.model = 0;
        clip.duration = 1.0f;
        clip.containers.emplace_back();
        document.clips.push_back(clip);
        PoseStage stage;
        stage.id = 1;
        stage.name = "tail";
        stage.kind = StageKind::LimbIk;
        stage.driven = joints;
        stage.targets = {goal, pole};
        model.poseStages.push_back(stage);
    }

    template <class T>
    void hold(u32 node, Channel kind, const T& value) {
        Model& model = document.models[0];
        AnimChannel channel;
        channel.id = model.animChannels.nextFreeId();
        channel.target.kind = TrackTarget::Kind::Node;
        channel.target.node = node;
        channel.target.channel = kind;
        channel.valueType = kind == Channel::Rotation ? geom::AttrType::Quat : geom::AttrType::F32x3;
        model.animChannels.add(channel);
        SubTrack track;
        track.channel = channel.id;
        track.times = {0.0f};
        Append(track.values, value);
        document.clips[0].containers[0].subTracks.push_back(track);
    }

    std::vector<Vector3f> points(bool staged) const {
        const Animator animator(document, 0);
        Mix mix;
        mix.plays.push_back(Play{0, 0.3f, 1.0f, true});
        Pose pose;
        animator.evaluate(mix, pose);
        if (staged)
            StageRunner(document, 0).constrain(animator, mix, pose);
        std::vector<Vector3f> out;
        for (const u32 joint : joints)
            out.push_back(OriginOf(pose.frame[joint]));
        return out;
    }
};

} // namespace

TEST_CASE("wem SolveBend reaches a goal with three, four and five bones and keeps every length",
          "[wem][rigging][ik][bend]") {
    f32 worstLength = 0.0f;
    for (const BendCase& chain : BendCases()) {
        const std::vector<Vector3f> press = PlanarChain(chain.lengths, chain.turns);
        const f32 total = LengthOf(press);
        for (const Vector3f& toward : {Vector3f{0, 0.3f, -1}, Vector3f{0.5f, 0.4f, -0.8f}, Vector3f{-0.6f, 0.2f, -0.5f}}) {
            for (const f32 share : {0.7f, 0.85f}) {
                IkGoal goal;
                goal.position = toward.normalized() * (share * total);
                const ChainSolve solve =
                    SolveBend(press, Profile(chain.turns, Vector3f{0, 1, 0}), Quaternion{0, 0, 0, 1}, goal);
                INFO(chain.lengths.size() << " bones, " << share << " of the reach toward " << toward.x << ", "
                                          << toward.y << ", " << toward.z);
                REQUIRE(solve.ok);
                REQUIRE(solve.points.size() == press.size());
                REQUIRE(solve.deltas.size() == press.size() - 1);
                CHECK(solve.reached);
                CHECK(Distance(solve.points.back(), goal.position) < 1e-4f);
                CHECK(Distance(solve.points.front(), press.front()) < 1e-6f);
                for (std::size_t k = 0; k + 1 < press.size(); ++k) {
                    const f32 was = Distance(press[k + 1], press[k]);
                    worstLength = std::max(worstLength, std::fabs(Distance(solve.points[k + 1], solve.points[k]) - was) / was);
                }
                // The turns do what the points say.
                const std::vector<Vector3f> applied = Applied(press, solve);
                for (std::size_t k = 0; k < press.size(); ++k)
                    CHECK(Distance(applied[k], solve.points[k]) < 1e-4f);
            }
        }
    }
    WARN("Lengths within " << worstLength << " of each bone");
    CHECK(worstLength < 1e-6f);
}

TEST_CASE("wem SolveBend keeps a stiff joint's turn and bends the free ones", "[wem][rigging][ik][bend]") {
    const f32 lengths[] = {5, 5, 4, 3};
    const f32 turns[] = {20, 30, 25};
    const std::vector<Vector3f> press = PlanarChain(lengths, turns);
    BendSetup setup = Profile(turns, Vector3f{0, 1, 0});
    setup.stiffness = {0.0f, 1.0f, 0.0f};
    for (const f32 share : {0.6f, 0.75f, 0.9f}) {
        IkGoal goal;
        goal.position = Vector3f{0, 0.4f, -1}.normalized() * (share * LengthOf(press));
        const ChainSolve solve = SolveBend(press, setup, Quaternion{0, 0, 0, 1}, goal);
        INFO(share << " of the reach");
        REQUIRE(solve.ok);
        CHECK(solve.reached);
        CHECK(std::fabs(TurnAt(solve.points, 2) - 30.0f) < 1e-2f);
        // The free joints share the rest of the bend as the profile has them.
        CHECK(std::fabs(TurnAt(solve.points, 1) / TurnAt(solve.points, 3) - 20.0f / 25.0f) < 1e-3f);
    }
}

TEST_CASE("wem SolveBend faces its bend to the side asked, and straightens toward a goal out of reach",
          "[wem][rigging][ik][bend]") {
    const f32 lengths[] = {4, 4, 4, 4};
    const f32 turns[] = {20, 20, 20};
    const std::vector<Vector3f> press = PlanarChain(lengths, turns);
    IkGoal goal;
    goal.position = Vector3f{0, 3, -11};
    const Vector3f line = goal.position.normalized();
    const auto across = [&](const Vector3f& p) { return p - line * p.dot(line); };
    for (const Vector3f& side : {Vector3f{1, 0, 0}, Vector3f{-1, 0, 0}, Vector3f{0, 1, 0}, Vector3f{0, -1, 0}}) {
        const ChainSolve solve = SolveBend(press, Profile(turns, side), Quaternion{0, 0, 0, 1}, goal);
        INFO("side " << side.x << ", " << side.y);
        REQUIRE(solve.ok);
        CHECK(solve.reached);
        // Swivelled, not bent backward: each joint turns about the press's
        // normal as the top carried it, the way it turned at the press.
        const std::vector<Vector3f> applied = Applied(press, solve);
        const Vector3f normal = Rotate(solve.deltas[0], Vector3f{1, 0, 0});
        for (std::size_t i = 1; i + 1 < press.size(); ++i) {
            CHECK(across(solve.points[i]).dot(side) > 0.1f);
            CHECK(Distance(applied[i], solve.points[i]) < 1e-4f);
            CHECK(cross(solve.points[i] - solve.points[i - 1], solve.points[i + 1] - solve.points[i]).dot(normal) > 0.0f);
        }
    }

    // Out of reach: straight, toward the goal, short of it.
    goal.position = Vector3f{10, 10, -40};
    const Vector3f far = goal.position.normalized();
    const ChainSolve straight = SolveBend(press, Profile(turns, Vector3f{1, 0, 0}), Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(straight.ok);
    CHECK_FALSE(straight.reached);
    for (const Vector3f& p : straight.points) {
        CHECK((p - far * p.dot(far)).length() < 1e-3f);
        CHECK(p.dot(far) > -1e-5f);
    }
    CHECK(std::fabs(straight.points.back().length() - 16.0f) < 1e-3f);
}

TEST_CASE("wem SolveBend over two bones lands where SolveLimb does", "[wem][rigging][ik][bend]") {
    LimbPress press;
    press.upper = Vector3f{0, 0, 20};
    press.lower = Vector3f{0, 2, 10};
    press.end = Vector3f{0, 0, 0};
    LimbSetup limb;
    limb.hinge = cross(press.lower - press.upper, press.end - press.lower).normalized();
    IkGoal goal;
    goal.position = Vector3f{3, 4, 6};
    const LimbSolve two = SolveLimb(press, limb, goal);
    REQUIRE(two.ok);
    const std::vector<Vector3f> points = {press.upper, press.lower, press.end};
    const f32 knee = std::atan2(cross(press.lower - press.upper, press.end - press.lower).dot(limb.hinge),
                                (press.lower - press.upper).dot(press.end - press.lower));
    BendSetup setup;
    setup.profile = {knee};
    setup.normal = limb.hinge;
    const Vector3f line = (goal.position - press.upper).normalized();
    setup.side = (two.lower - press.upper) - line * (two.lower - press.upper).dot(line);
    const ChainSolve bend = SolveBend(points, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(bend.ok);
    CHECK(Distance(bend.points[1], two.lower) < 1e-3f);
    CHECK(Distance(bend.points[2], two.end) < 1e-3f);
}

TEST_CASE("wem a limb stage of two bones, or a named leg at its default length, solves as it did",
          "[wem][anim][stages][ik][bend]") {
    for (const bool threeJoint : {false, true}) {
        Leg leg(threeJoint);
        leg.hold(leg.goal, Channel::Translation, Vector3f{0, 1, 5});
        const NodeTree& tree = leg.document.models[0].nodes;
        const std::vector<Matrix44f> frames = leg.frames(0.3f, false);
        const IkGoal goal = IkGoalAt(tree, frames, leg.stage());
        const IkTurns turns = SolveIk(tree, frames, leg.stage(), goal, std::nullopt);
        const Limb limb = IkLimbOf(tree, leg.stage());
        const LimbPress press = LimbPressOf(frames, limb);
        const LimbSolve today = SolveLimb(press, LimbSetupOf(tree, frames, limb, press), goal);
        INFO((threeJoint ? "three-joint leg" : "two bones"));
        REQUIRE(turns.ok);
        REQUIRE(turns.deltas.size() == 3u);
        CHECK(std::memcmp(&turns.deltas[0], &today.upperDelta, sizeof(Quaternion)) == 0);
        CHECK(std::memcmp(&turns.deltas[1], &today.lowerDelta, sizeof(Quaternion)) == 0);
        CHECK(std::memcmp(&turns.deltas[2], &today.endDelta, sizeof(Quaternion)) == 0);
    }
}

TEST_CASE("wem a limb stage over a whole leg keeps its Hock's bend and lands the foot",
          "[wem][anim][stages][ik][bend]") {
    Leg leg(true);
    leg.stage().driven = {leg.hip, leg.knee, leg.hock, leg.ankle};
    leg.hold(leg.goal, Channel::Translation, Vector3f{0, 1, 5});
    const std::vector<Matrix44f> rest = leg.frames(0.3f, false);
    const std::vector<Matrix44f> posed = leg.frames(0.3f, true);
    const auto chain = [&](const std::vector<Matrix44f>& f) {
        return std::vector<Vector3f>{OriginOf(f[leg.hip]), OriginOf(f[leg.knee]), OriginOf(f[leg.hock]),
                                     OriginOf(f[leg.ankle])};
    };
    CHECK(Distance(OriginOf(posed[leg.ankle]), Vector3f{0, 1, 5}) < 1e-3f);
    CHECK(std::fabs(TurnAt(chain(posed), 2) - TurnAt(chain(rest), 2)) < 1e-2f);
    CHECK(Distance(OriginOf(rest[leg.hip]), OriginOf(posed[leg.hip])) < 1e-5f);
    for (std::size_t k = 0; k < 3; ++k)
        CHECK(std::fabs(Distance(chain(posed)[k + 1], chain(posed)[k]) - Distance(chain(rest)[k + 1], chain(rest)[k])) < 1e-4f);
    // Where the named leg's own solve, its Hock riding, puts it.
    leg.stage().driven = {leg.hip, leg.knee, leg.ankle};
    const std::vector<Matrix44f> named = leg.frames(0.3f, true);
    for (std::size_t k = 0; k < 4; ++k)
        CHECK(Distance(chain(posed)[k], chain(named)[k]) < 1e-3f);
}

TEST_CASE("wem SolveBend moves a little for a goal that moves a little", "[wem][rigging][ik][bend]") {
    const f32 lengths[] = {4, 4, 4, 3, 2};
    struct Shape {
        std::vector<f32> turns;
        std::vector<f32> stiffness;
    };
    const Shape shapes[] = {
        {{10, 20, 20, 15}, {}},
        {{25, -40, 30, -10}, {}},
        {{10, 20, 20, 15}, {0, 1, 0, 0}},
    };
    for (const Shape& shape : shapes) {
        const std::vector<Vector3f> press = PlanarChain(lengths, shape.turns);
        BendSetup setup = Profile(shape.turns, Vector3f{1, 0, 0});
        setup.stiffness = shape.stiffness;
        const f32 total = LengthOf(press);
        const Vector3f toward = press.back().normalized();
        std::vector<Vector3f> last;
        f32 worst = 0.0f;
        for (int step = 100; step >= 10; --step) {
            IkGoal goal;
            goal.position = toward * (total * static_cast<f32>(step) / 100.0f);
            const ChainSolve solve = SolveBend(press, setup, Quaternion{0, 0, 0, 1}, goal);
            REQUIRE(solve.ok);
            if (!last.empty())
                for (std::size_t k = 0; k + 1 < press.size(); ++k) {
                    const Vector3f a = (solve.points[k + 1] - solve.points[k]).normalized();
                    const Vector3f b = (last[k + 1] - last[k]).normalized();
                    worst = std::max(worst, std::atan2(cross(a, b).length(), a.dot(b)) / kRad);
                }
            last = solve.points;
        }
        INFO("turns " << shape.turns[0] << ", " << shape.turns[1] << ", " << shape.turns[2] << ", " << shape.turns[3]);
        WARN("Swept from full reach to a tenth: at most " << worst << " deg in a step");
        CHECK(worst < 5.0f);
    }
}

TEST_CASE("wem SolveBend folded as far as it goes moves a little for a shape that moves a little",
          "[wem][rigging][ik][bend]") {
    // The tightest fold was the nearest of 64 steps over the bend's range, and
    // hopped to the next one as the shape changed. A zigzag's lies inside the range.
    const f32 lengths[] = {4, 4, 4, 3};
    std::vector<Vector3f> last;
    f32 worst = 0.0f;
    for (int step = 0; step <= 200; ++step) {
        const std::vector<f32> turns{40.0f + 0.05f * static_cast<f32>(step), 20.0f, -15.0f};
        const std::vector<Vector3f> press = PlanarChain(lengths, turns);
        IkGoal goal;
        goal.position = press.back().normalized() * 0.05f;
        const ChainSolve solve = SolveBend(press, Profile(turns, Vector3f{0, 1, 0}), Quaternion{0, 0, 0, 1}, goal);
        REQUIRE(solve.ok);
        for (std::size_t k = 0; !last.empty() && k + 1 < press.size(); ++k) {
            const Vector3f a = (solve.points[k + 1] - solve.points[k]).normalized();
            const Vector3f b = (last[k + 1] - last[k]).normalized();
            worst = std::max(worst, std::atan2(cross(a, b).length(), a.dot(b)) / kRad);
        }
        last = solve.points;
    }
    INFO("at most " << worst << " degrees in a step");
    CHECK(worst < 0.5f);
}

TEST_CASE("wem a limb stage over a chain within a degree of straight solves to one shape, however its angles fall",
          "[wem][anim][stages][ik][bend]") {
    // The clip straightens the rest's bend and leaves a few tenths of a degree
    // at each joint, shuffled from run to run.
    const f32 noises[][4] = {
        {0.0f, 0.0f, 0.0f, 0.0f},
        {0.3f, -0.2f, 0.25f, 0.1f},
        {-0.2f, 0.1f, 0.3f, 0.25f},
        {0.25f, 0.3f, 0.1f, -0.2f},
    };
    std::vector<Vector3f> first;
    f32 worst = 0.0f;
    for (const auto& noise : noises) {
        Tail tail;
        for (std::size_t i = 0; i < 4; ++i)
            tail.hold(tail.joints[i + 1], Channel::Rotation,
                      Quaternion::from_axis_angle(Vector3f{1, 0, 0}, (noise[i] - Tail::kRestTurns[i]) * kRad));
        tail.hold(tail.goal, Channel::Translation, Vector3f{0, 5, 8});
        tail.hold(tail.pole, Channel::Translation, Vector3f{0, 20, 14});
        const std::vector<Vector3f> fk = tail.points(false);
        f32 bend = 0.0f;
        for (std::size_t i = 1; i + 1 < fk.size(); ++i)
            bend += TurnAt(fk, i);
        REQUIRE(bend < 1.0f);
        const std::vector<Vector3f> solved = tail.points(true);
        CHECK(Distance(solved.back(), Vector3f{0, 5, 8}) < 1e-3f);
        if (first.empty())
            first = solved;
        for (std::size_t k = 0; k < solved.size(); ++k)
            worst = std::max(worst, Distance(solved[k], first[k]));
    }
    WARN("One shape: within " << worst);
    CHECK(worst < 1e-3f);
}

TEST_CASE("wem a limb stage past two bones bends no joint past its record's limits", "[wem][anim][stages][ik][bend]") {
    // The middle joint turns 10° at rest and may bend 5° less or 15° more.
    for (const bool near : {true, false}) {
        Tail tail;
        NodeTree& tree = tail.document.models[0].nodes;
        Joint middle;
        middle.motion = JointMotion::Bend;
        middle.axis = JointAxis::X;
        middle.low = -5.0f;
        middle.high = 15.0f;
        tree.nodes[tail.joints[2]].skin.joint = middle;
        const Vector3f goal = near ? Vector3f{0, 5, 8} : Vector3f{0, 0, -30};
        tail.hold(tail.goal, Channel::Translation, goal);
        tail.hold(tail.pole, Channel::Translation, Vector3f{0, 20, 14});
        const Animator animator(tail.document, 0);
        Mix mix;
        mix.plays.push_back(Play{0, 0.3f, 1.0f, true});
        Pose pose;
        animator.evaluate(mix, pose);
        StageRunner(tail.document, 0).constrain(animator, mix, pose);
        const f32 bend = JointBendDeg(tree, pose.frame, tail.joints[2]);
        INFO((near ? "a goal past the bend's reach" : "a goal past the chain's length") << ": bent " << bend);
        // Held at the limit, the tip short.
        CHECK(std::fabs(bend - (near ? 15.0f : -5.0f)) < 1e-2f);
        CHECK(Distance(OriginOf(pose.frame[tail.joints.back()]), goal) > 0.1f);
    }
}

// ---- N-Chain and Aim (EDIT_MODE_IK_SOLVERS_DESIGN.md S2, A1) ----------------------

namespace {

/// A chain of @p joints joints from the origin, each bone @p bone long, every
/// inner joint turned @p bendDeg: about one axis when @p flat, else about two
/// in turn, so it leaves one plane.
std::vector<Vector3f> SnakePoints(u32 joints, f32 bone, f32 bendDeg, bool flat) {
    std::vector<Vector3f> out{Vector3f{0, 0, 0}};
    Vector3f dir{1, 0, 0};
    for (u32 i = 1; i < joints; ++i) {
        if (i > 1 && bendDeg != 0.0f) {
            const Vector3f axis = flat || i % 2 == 0 ? Vector3f{0, 0, 1} : Vector3f{0, 1, 0};
            dir = Rotate(Quaternion::from_axis_angle(axis, bendDeg * kRad), dir);
        }
        out.push_back(out.back() + dir * bone);
    }
    return out;
}

f32 ChainLength(std::span<const Vector3f> points) {
    f32 sum = 0.0f;
    for (std::size_t i = 0; i + 1 < points.size(); ++i)
        sum += Distance(points[i], points[i + 1]);
    return sum;
}

/// @p inner joints of a chain of @p joints, evenly by count, never its ends.
std::vector<u32> EvenHolds(u32 joints, u32 inner) {
    std::vector<u32> out;
    for (u32 k = 1; k <= inner; ++k) {
        u32 joint = static_cast<u32>(std::lround(static_cast<f32>(k * (joints - 1)) / static_cast<f32>(inner + 1)));
        joint = std::max(joint, out.empty() ? 1u : out.back() + 1);
        joint = std::min(joint, joints - 2 - (inner - k));
        out.push_back(joint);
    }
    return out;
}

/// A setup with every control on the point it holds, and the goal on the tip.
NChainSetup SetupOn(std::span<const Vector3f> points, u32 inner, IkGoal& goal) {
    NChainSetup setup;
    setup.held = EvenHolds(static_cast<u32>(points.size()), inner);
    for (const u32 held : setup.held)
        setup.controls.push_back(points[held]);
    setup.lean = Vector3f{0, 0, 1};
    setup.leanElse = Vector3f{0, 1, 0};
    goal.position = points.back();
    goal.holdOrientation = false;
    return setup;
}

/// The angle between two directions, degrees.
f32 AngleBetween(const Vector3f& a, const Vector3f& b) {
    return std::atan2(cross(a, b).length(), a.dot(b)) / kRad;
}

} // namespace

TEST_CASE("wem SolveNChain gives the press back with every control on its point", "[wem][rigging][ik][nchain]") {
    f32 worst = 0.0f;
    f32 worstTurn = 0.0f;
    for (const u32 joints : {4u, 6u, 10u, 14u})
        for (const f32 bend : {0.0f, 12.0f, 35.0f})
            for (const bool flat : {true, false})
                for (u32 inner = 1; inner <= 7 && inner + 2 <= joints; ++inner) {
                    const std::vector<Vector3f> press = SnakePoints(joints, 5.0f, bend, flat);
                    IkGoal goal;
                    const NChainSetup setup = SetupOn(press, inner, goal);
                    const ChainSolve solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
                    REQUIRE(solve.ok);
                    CHECK(solve.reached);
                    REQUIRE(solve.points.size() == press.size());
                    REQUIRE(solve.deltas.size() == press.size() - 1);
                    for (std::size_t i = 0; i < press.size(); ++i)
                        worst = std::max(worst, Distance(solve.points[i], press[i]) / ChainLength(press));
                    for (const Quaternion& delta : solve.deltas)
                        worstTurn = std::max(worstTurn, Apart(delta, Quaternion{0, 0, 0, 1}));
                }
    INFO("worst " << worst << " of the length, worst turn " << worstTurn << " degrees");
    CHECK(worst < 1e-6f);
    CHECK(worstTurn < 1e-3f);
}

TEST_CASE("wem SolveNChain stands each held joint on its control and keeps every bone's length",
          "[wem][rigging][ik][nchain]") {
    // Every span two bones or more, so each can take its control's distance.
    for (const u32 joints : {7u, 10u, 14u})
        for (const bool flat : {true, false})
            for (const u32 inner : {1u, 2u}) {
                INFO(joints << " joints, " << inner << " inner controls, " << (flat ? "flat" : "out of plane"));
                const std::vector<Vector3f> press = SnakePoints(joints, 5.0f, 50.0f, flat);
                const f32 length = ChainLength(press);
                IkGoal goal;
                NChainSetup setup = SetupOn(press, inner, goal);
                // Each control a hundredth of the length toward the top and to one side.
                const auto moved = [&](const Vector3f& at, u32 k) {
                    const Vector3f in = (press.front() - at).normalized();
                    const Vector3f side = cross(in, Vector3f{0.3f, 0.5f, 0.8f}).normalized();
                    return at + in * (0.01f * length) + side * (0.01f * length * (k % 2 == 0 ? 1.0f : -1.0f));
                };
                for (u32 k = 0; k < inner; ++k)
                    setup.controls[k] = moved(setup.controls[k], k);
                goal.position = moved(goal.position, inner);
                const ChainSolve solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
                REQUIRE(solve.ok);
                CHECK(solve.reached);
                for (u32 k = 0; k < inner; ++k)
                    CHECK(Distance(solve.points[setup.held[k]], setup.controls[k]) < 1e-4f * length);
                CHECK(Distance(solve.points.back(), goal.position) < 1e-4f * length);
                for (std::size_t i = 0; i + 1 < press.size(); ++i)
                    CHECK(std::fabs(Distance(solve.points[i], solve.points[i + 1]) - 5.0f) < 1e-5f * length);
                // The turns it hands back land the chain on those points.
                std::vector<Vector3f> turned = press;
                for (std::size_t j = 0; j + 1 < turned.size(); ++j)
                    for (std::size_t i = j + 1; i < turned.size(); ++i)
                        turned[i] = turned[j] + Rotate(solve.deltas[j], turned[i] - turned[j]);
                for (std::size_t i = 0; i < turned.size(); ++i)
                    CHECK(Distance(turned[i], solve.points[i]) < 1e-4f * length);
            }
}

TEST_CASE("wem SolveNChain leaves a span straight toward a control out of reach, the next from where it ends",
          "[wem][rigging][ik][nchain]") {
    const std::vector<Vector3f> press = SnakePoints(6, 5.0f, 20.0f, false);
    IkGoal goal;
    NChainSetup setup = SetupOn(press, 1, goal);
    const u32 held = setup.held[0];
    const Vector3f toward = Vector3f{0.2f, 1.0f, 0.4f}.normalized();
    setup.controls[0] = press.front() + toward * 400.0f;
    const ChainSolve solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    CHECK_FALSE(solve.reached);
    for (u32 i = 1; i <= held; ++i)
        CHECK(Distance(solve.points[i], press.front() + toward * (5.0f * static_cast<f32>(i))) < 1e-4f);
    // The tip's span starts at the held joint, short of its control, and its
    // goal, which stands where the press had the tip, is in its reach.
    CHECK(Distance(solve.points.back(), goal.position) > 1.0f);
    const Vector3f onward = (goal.position - solve.points[held]).normalized();
    CHECK(AngleBetween(solve.points.back() - solve.points[held], onward) < 1e-2f);
}

TEST_CASE("wem a chain's joint standing on its parent turns nothing, whichever way the float noise points it",
          "[wem][rigging][ik][nchain]") {
    // SC2 rigs stand a Box_ on the shoulder: a bone 1e-7 long that points
    // anywhere, which turned its joint anywhere.
    const auto angle = [](const Quaternion& q) { return 2.0f * std::acos(std::min(1.0f, std::fabs(q.w))); };
    const auto same = [&](const ChainSolve& a, const ChainSolve& b) {
        REQUIRE(a.ok);
        REQUIRE(b.ok);
        CHECK(angle(a.deltas[0]) < 1e-4f);
        CHECK(angle(b.deltas[0]) < 1e-4f);
        for (std::size_t i = 1; i < a.deltas.size(); ++i)
            CHECK(angle((a.deltas[i].inverse() * b.deltas[i]).normalized()) < 1e-3f);
    };
    const auto press = [](const Vector3f& noise, std::vector<Vector3f> rest) {
        rest.insert(rest.begin() + 1, rest.front() + noise);
        return rest;
    };
    const Vector3f one{3e-7f, 0, 1e-7f};
    const Vector3f other{0, -2e-7f, -2e-7f};
    IkGoal goal;
    goal.holdOrientation = false;
    {
        const std::vector<Vector3f> chain = {{0, 0, 10}, {0.5f, 0, 7}, {0, 0, 4}, {0.4f, 0, 1}};
        goal.position = Vector3f{2, 1, 3};
        const ChainSolve a = SolveChain(press(one, chain), Quaternion{0, 0, 0, 1}, goal);
        const ChainSolve b = SolveChain(press(other, chain), Quaternion{0, 0, 0, 1}, goal);
        CHECK(a.reached);
        same(a, b);
    }
    {
        const std::vector<Vector3f> chain = {{0, 0, 10}, {0.5f, 0, 8}, {0, 0, 6}, {0.4f, 0, 4}, {0, 0, 2}, {0.3f, 0, 0}};
        NChainSetup setup;
        setup.held = {3};
        setup.controls = {Vector3f{0.6f, 0.4f, 6.3f}};
        goal.position = Vector3f{1, 0.8f, 1};
        const ChainSolve a = SolveNChain(press(one, chain), setup, Quaternion{0, 0, 0, 1}, goal);
        const ChainSolve b = SolveNChain(press(other, chain), setup, Quaternion{0, 0, 0, 1}, goal);
        CHECK(a.reached);
        same(a, b);
    }
}

TEST_CASE("wem SolveNChain points a span of one bone at its control", "[wem][rigging][ik][nchain]") {
    const std::vector<Vector3f> press = SnakePoints(5, 5.0f, 20.0f, true);
    IkGoal goal;
    NChainSetup setup = SetupOn(press, 2, goal);
    REQUIRE(setup.held == std::vector<u32>{1, 3});
    const Vector3f toward = Vector3f{0.96f, 0.28f, 0};
    setup.controls[0] = press[0] + toward * 8.0f;
    const ChainSolve solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    // One bone has no length to give: it points, and says it fell short.
    CHECK_FALSE(solve.reached);
    CHECK(Distance(solve.points[1], press[0] + toward * 5.0f) < 1e-4f);
    CHECK(Distance(solve.points[3], setup.controls[1]) < 1e-3f);
}

TEST_CASE("wem SolveNChain keeps a stiff joint's turn", "[wem][rigging][ik][nchain]") {
    const std::vector<Vector3f> press = SnakePoints(7, 5.0f, 35.0f, true);
    IkGoal goal;
    NChainSetup setup = SetupOn(press, 1, goal);
    REQUIRE(setup.held[0] == 3u);
    setup.stiffness = {0.0f, 1.0f};
    // The held joint a tenth of its span's line nearer the top.
    setup.controls[0] = press[3] + (press[0] - press[3]) * 0.1f;
    goal.position = goal.position + (press[0] - press[3]) * 0.1f;
    const ChainSolve solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    CHECK(Distance(solve.points[3], setup.controls[0]) < 1e-3f);
    CHECK(std::fabs(TurnAt(solve.points, 1) - 35.0f) < 1e-2f);
    CHECK(TurnAt(solve.points, 2) > 40.0f);
}

TEST_CASE("wem SolveNChain bends a straight chain into an S through its controls", "[wem][rigging][ik][nchain]") {
    const std::vector<Vector3f> press = SnakePoints(10, 5.0f, 0.0f, true);
    IkGoal goal;
    NChainSetup setup = SetupOn(press, 2, goal);
    REQUIRE(setup.held == std::vector<u32>{3, 6});
    // One control up, the next down, the goal back on the line.
    setup.controls[0] = Vector3f{14.0f, 4.0f, 0};
    setup.controls[1] = Vector3f{26.5f, -3.0f, 0};
    goal.position = Vector3f{40.0f, 0, 0};
    const ChainSolve solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    CHECK(solve.reached);
    CHECK(Distance(solve.points[3], setup.controls[0]) < 1e-3f);
    CHECK(Distance(solve.points[6], setup.controls[1]) < 1e-3f);
    CHECK(Distance(solve.points.back(), goal.position) < 1e-3f);
    // The bend changes side along the chain.
    f32 least = 0.0f;
    f32 most = 0.0f;
    for (std::size_t i = 1; i + 1 < solve.points.size(); ++i) {
        const f32 turn = cross(solve.points[i] - solve.points[i - 1], solve.points[i + 1] - solve.points[i]).z;
        least = std::min(least, turn);
        most = std::max(most, turn);
    }
    CHECK(least < -0.5f);
    CHECK(most > 0.5f);
}

TEST_CASE("wem SolveNChain moves a little for a control that moves a little, and buckles one way",
          "[wem][rigging][ik][nchain]") {
    // A bent chain's tip swept toward its held joint in steps of a thousandth
    // of the length: no bone swings more than a degree and a half in a step.
    {
        const std::vector<Vector3f> press = SnakePoints(8, 5.0f, 30.0f, false);
        const f32 length = ChainLength(press);
        IkGoal goal;
        NChainSetup setup = SetupOn(press, 1, goal);
        const Vector3f from = press.back();
        const Vector3f to = press[setup.held[0]] + (press.back() - press[setup.held[0]]) * 0.3f;
        const u32 steps = static_cast<u32>(Distance(from, to) / (0.001f * length));
        std::vector<Vector3f> last;
        f32 worst = 0.0f;
        for (u32 step = 0; step <= steps; ++step) {
            goal.position = from + (to - from) * (static_cast<f32>(step) / static_cast<f32>(steps));
            const ChainSolve solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
            REQUIRE(solve.ok);
            if (!last.empty())
                for (std::size_t i = 0; i + 1 < last.size(); ++i)
                    worst = std::max(worst, AngleBetween(last[i + 1] - last[i], solve.points[i + 1] - solve.points[i]));
            last = solve.points;
        }
        INFO("worst swing in a step " << worst << " degrees over " << steps << " steps");
        CHECK(worst < 1.5f);
        CHECK(Distance(last.back(), to) < 1e-3f * length);
    }
    // A straight chain's tip pushed back along it: the span has no shape, and
    // bends about the lean, the same way however far it is pushed.
    {
        const std::vector<Vector3f> press = SnakePoints(7, 5.0f, 0.0f, true);
        IkGoal goal;
        NChainSetup setup = SetupOn(press, 1, goal);
        for (const f32 pushed : {0.5f, 1.0f, 3.0f, 6.0f, 9.0f}) {
            INFO("pushed back " << pushed);
            goal.position = press.back() - Vector3f{pushed, 0, 0};
            const ChainSolve solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
            REQUIRE(solve.ok);
            CHECK(Distance(solve.points.back(), goal.position) < 1e-3f);
            // About +z: the span turns toward +y as it goes, so it bows to -y.
            CHECK(solve.points[4].y < 0.0f);
            CHECK(std::fabs(solve.points[4].z) < 1e-4f);
            // The span above the held joint stays as it was.
            for (std::size_t i = 0; i <= 3; ++i)
                CHECK(Distance(solve.points[i], press[i]) < 1e-4f);
        }
    }
}

TEST_CASE("wem SolveNChain gives a straight span a hair of slack", "[wem][rigging][ik][nchain]") {
    const std::vector<Vector3f> press = SnakePoints(7, 5.0f, 0.0f, true);
    const f32 length = ChainLength(press);
    IkGoal goal;
    NChainSetup setup = SetupOn(press, 1, goal);
    // A control keyed on its joint stands off it by float noise, and between
    // two keys by a chord's sag: neither buckles the span.
    goal.position = press.back() - Vector3f{1e-5f * length, 0, 0};
    ChainSolve solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    for (std::size_t i = 0; i < press.size(); ++i)
        CHECK(Distance(solve.points[i], press[i]) < 3e-5f * length);
    goal.position = press.back() - Vector3f{1.5e-4f * length, 0, 0};
    solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    for (std::size_t i = 0; i < press.size(); ++i)
        CHECK(Distance(solve.points[i], press[i]) < 1e-3f * length);
    // Pulled in past the slack, the span bends and its End stands on the goal.
    goal.position = press.back() - Vector3f{0.75f, 0, 0};
    solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    CHECK(solve.reached);
    CHECK(solve.points[5].y < -1.0f);
    CHECK(Distance(solve.points.back(), goal.position) < 1e-5f * length);
}

TEST_CASE("wem SolveAim turns nothing for a target on the line of sight, and spreads a turn by its shares",
          "[wem][rigging][ik][aim]") {
    // A spine, a neck and a head up +z, looking along +x.
    const std::vector<Vector3f> press{{0, 0, 0}, {0, 0, 10}, {0, 0, 20}};
    AimSetup setup;
    setup.sight = Vector3f{1, 0, 0};
    {
        const ChainSolve solve = SolveAim(press, setup, Vector3f{50, 0, 20});
        REQUIRE(solve.ok);
        CHECK(solve.reached);
        for (const Quaternion& delta : solve.deltas)
            CHECK(Apart(delta, Quaternion{0, 0, 0, 1}) < 1e-4f);
        CHECK(Apart(solve.endDelta, Quaternion{0, 0, 0, 1}) < 1e-4f);
    }
    const auto sightAfter = [&](const ChainSolve& solve) {
        Vector3f sight = setup.sight;
        for (const Quaternion& delta : solve.deltas)
            sight = Rotate(delta, sight);
        return Rotate(solve.endDelta, sight);
    };
    const Vector3f target = Vector3f{0, 0, 20} + Vector3f{std::cos(30.0f * kRad), std::sin(30.0f * kRad), 0} * 50.0f;
    // Free joints: a third of the turn, then half of what is left, then the rest.
    {
        const ChainSolve solve = SolveAim(press, setup, target);
        REQUIRE(solve.ok);
        CHECK(solve.reached);
        REQUIRE(solve.deltas.size() == 2u);
        CHECK(std::fabs(Apart(solve.deltas[0], Quaternion{0, 0, 0, 1}) - 10.0f) < 1e-2f);
        CHECK(std::fabs(Apart(solve.deltas[1], Quaternion{0, 0, 0, 1}) - 10.0f) < 1e-2f);
        CHECK(std::fabs(Apart(solve.endDelta, Quaternion{0, 0, 0, 1}) - 10.0f) < 1e-2f);
        CHECK(AngleBetween(sightAfter(solve), target - solve.points.back()) < 1e-2f);
    }
    // Half stiff above the head: about 17 %, 21 % and 62 % of the turn.
    {
        setup.stiffness = {0.5f, 0.5f};
        const ChainSolve solve = SolveAim(press, setup, target);
        REQUIRE(solve.ok);
        CHECK(std::fabs(Apart(solve.deltas[0], Quaternion{0, 0, 0, 1}) - 5.0f) < 1e-2f);
        CHECK(std::fabs(Apart(solve.deltas[1], Quaternion{0, 0, 0, 1}) - 6.25f) < 1e-2f);
        CHECK(std::fabs(Apart(solve.endDelta, Quaternion{0, 0, 0, 1}) - 18.75f) < 1e-2f);
        CHECK(AngleBetween(sightAfter(solve), target - solve.points.back()) < 1e-2f);
    }
    // The head alone.
    {
        const std::vector<Vector3f> head{{0, 0, 20}};
        const ChainSolve solve = SolveAim(head, AimSetup{}, target);
        REQUIRE(solve.ok);
        CHECK(solve.deltas.empty());
        CHECK(std::fabs(Apart(solve.endDelta, Quaternion{0, 0, 0, 1}) - 30.0f) < 1e-2f);
    }
}

TEST_CASE("wem SolveAim stops at its limit and never flips for a target passing behind", "[wem][rigging][ik][aim]") {
    const std::vector<Vector3f> press{{0, 0, 0}, {0, 0, 10}, {0, 0, 20}};
    AimSetup setup;
    setup.sight = Vector3f{1, 0, 0};
    const auto sightAfter = [&](const ChainSolve& solve) {
        Vector3f sight = setup.sight;
        for (const Quaternion& delta : solve.deltas)
            sight = Rotate(delta, sight);
        return Rotate(solve.endDelta, sight);
    };
    const auto targetAt = [](f32 degrees) {
        return Vector3f{0, 0, 20} + Vector3f{std::cos(degrees * kRad), std::sin(degrees * kRad), 0} * 50.0f;
    };
    // Past the limit: held there.
    {
        const ChainSolve solve = SolveAim(press, setup, targetAt(120.0f));
        REQUIRE(solve.ok);
        CHECK_FALSE(solve.reached);
        CHECK(std::fabs(AngleBetween(sightAfter(solve), setup.sight) - 80.0f) < 0.1f);
    }
    // Dead behind: as the animation has it.
    {
        const ChainSolve solve = SolveAim(press, setup, targetAt(180.0f));
        REQUIRE(solve.ok);
        CHECK(AngleBetween(sightAfter(solve), setup.sight) < 1e-3f);
    }
    // Once around, two degrees a step: no joint turns ten degrees in one.
    f32 worst = 0.0f;
    std::vector<Quaternion> last;
    for (f32 degrees = 0.0f; degrees <= 360.0f; degrees += 2.0f) {
        const ChainSolve solve = SolveAim(press, setup, targetAt(degrees));
        REQUIRE(solve.ok);
        std::vector<Quaternion> turns = solve.deltas;
        turns.push_back(solve.endDelta);
        if (!last.empty())
            for (std::size_t j = 0; j < turns.size(); ++j)
                worst = std::max(worst, Apart(turns[j], last[j]));
        last = turns;
    }
    INFO("worst turn in a step of two degrees: " << worst);
    CHECK(worst < 10.0f);
}

namespace {

/// A pivot-rig chain off its rest by nothing, its joints top first; a goal
/// and @p controls - 1 inner controls the rig calls Goal, all roots; one
/// clip; and a stage of @p kind over the whole chain.
struct Held {
    Document document;
    std::vector<u32> joints;
    u32 goal = 0;
    std::vector<u32> inner;

    Held(u32 count, u32 controls, f32 bendDeg, StageKind kind = StageKind::ChainIk) {
        document.profiles = {ProfileId::Wc3Reforged};
        document.defaultProfile = ProfileId::Wc3Reforged;
        Model& model = document.models.emplace_back();
        u32 parent = kInvalidNode;
        for (const Vector3f& point : SnakePoints(count, 5.0f, bendDeg, false)) {
            Node made;
            made.name = "joint" + std::to_string(joints.size());
            made.parent = parent;
            made.pivot = point + Vector3f{0, 0, 20};
            made.kind = NodeKind::Bone;
            parent = model.nodes.add(made);
            joints.push_back(parent);
        }
        const auto control = [&](const char* name) {
            Node made;
            made.name = name;
            made.parent = kInvalidNode;
            made.kind = NodeKind::Helper;
            made.rig.role = RigRole::Goal;
            return model.nodes.add(made);
        };
        goal = control("goal");
        for (u32 k = 1; k < controls; ++k)
            inner.push_back(control("held"));
        Clip clip;
        clip.name = "Wag";
        clip.model = 0;
        clip.duration = 1.0f;
        clip.containers.emplace_back();
        document.clips.push_back(clip);
        PoseStage made;
        made.id = 1;
        made.name = "held";
        made.kind = kind;
        made.driven = joints;
        made.targets = {goal};
        made.targets.insert(made.targets.end(), inner.begin(), inner.end());
        if (kind == StageKind::ChainIk || kind == StageKind::RopeIk)
            made.holds = SpreadHolds(model.nodes, joints, static_cast<u32>(inner.size()));
        model.poseStages.push_back(made);
    }

    PoseStage& stage() {
        return document.models[0].poseStages[0];
    }

    template <class T>
    void hold(u32 node, Channel kind, const T& value, u32 clip = 0) {
        Model& model = document.models[0];
        u32 id = 0;
        for (const AnimChannel& channel : model.animChannels.channels)
            if (channel.target.kind == TrackTarget::Kind::Node && channel.target.node == node &&
                channel.target.channel == kind)
                id = channel.id;
        if (id == 0) {
            AnimChannel channel;
            channel.id = id = model.animChannels.nextFreeId();
            channel.target.kind = TrackTarget::Kind::Node;
            channel.target.node = node;
            channel.target.channel = kind;
            channel.valueType = kind == Channel::Rotation ? geom::AttrType::Quat : geom::AttrType::F32x3;
            model.animChannels.add(channel);
        }
        std::erase_if(document.clips[clip].containers[0].subTracks,
                      [&](const SubTrack& track) { return track.channel == id; });
        SubTrack track;
        track.channel = id;
        track.times = {0.0f};
        Append(track.values, value);
        document.clips[clip].containers[0].subTracks.push_back(track);
    }

    std::vector<Matrix44f> frames(bool staged, u32 clip = 0) const {
        const Animator animator(document, 0);
        Mix mix;
        mix.plays.push_back(Play{clip, 0.3f, 1.0f, true});
        Pose pose;
        animator.evaluate(mix, pose);
        if (staged)
            StageRunner(document, 0).constrain(animator, mix, pose);
        return pose.frame;
    }
};

} // namespace

TEST_CASE("wem the IK family's table takes a Chain with controls along it and an Aim",
          "[wem][anim][stages][ik][nchain][aim]") {
    CHECK(IsIkStage(StageKind::ChainIk));
    CHECK(IsIkStage(StageKind::AimIk));
    const IkTraits* chained = IkTraitsOf(StageKind::ChainIk);
    REQUIRE(chained != nullptr);
    CHECK(chained->reaches);
    CHECK(chained->keepsPose);
    CHECK(chained->holdsJoints);
    CHECK(chained->endTurn);
    CHECK_FALSE(chained->pole);
    // The goal alone, or as many as seven more.
    CHECK(chained->minInner == 0u);
    CHECK(chained->maxInner == 7u);
    // The kind a file made before the two were one names has the same row.
    CHECK(IkTraitsOf(StageKind::NChainIk) == chained);
    const IkTraits* aim = IkTraitsOf(StageKind::AimIk);
    REQUIRE(aim != nullptr);
    CHECK_FALSE(aim->reaches);
    CHECK(aim->maxInner == 0u);
    // The kinds there were read no inner control.
    CHECK(IkTraitsOf(StageKind::LimbIk)->maxInner == 0u);
    CHECK(IkTraitsOf(StageKind::LimbIk)->reaches);
    // The goal alone on two bones or fewer, two controls on three, one more
    // for every two past that, eight at most.
    CHECK(ChainControlsFor(2) == 1u);
    CHECK(ChainControlsFor(3) == 1u);
    CHECK(ChainControlsFor(4) == 2u);
    CHECK(ChainControlsFor(5) == 3u);
    CHECK(ChainControlsFor(6) == 3u);
    CHECK(ChainControlsFor(7) == 4u);
    CHECK(ChainControlsFor(9) == 5u);
    CHECK(ChainControlsFor(11) == 6u);
    CHECK(ChainControlsFor(32) == 8u);

    Held held(8, 3, 20.0f);
    const NodeTree& tree = held.document.models[0].nodes;
    CHECK(IkReady(tree, held.stage()));
    CHECK(IkControlNodes(tree, held.stage()) == std::vector<u32>{held.goal, held.inner[0], held.inner[1]});
    const std::vector<u32> holds = IkHeldJoints(tree, held.stage());
    REQUIRE(holds.size() == 2u);
    CHECK(holds[0] >= 1u);
    CHECK(holds[1] > holds[0]);
    CHECK(holds[1] <= 6u);
    // Holds that do not rise fall back to an even spread.
    held.stage().holds = {5, 2};
    CHECK(IkHeldJoints(tree, held.stage()) == holds);
    // Its goal alone is a Chain still; a control too many for the joints
    // between is not ready.
    held.stage().targets = {held.goal};
    CHECK(IkReady(tree, held.stage()));
    CHECK(IkHeldJoints(tree, held.stage()).empty());
    Held crowded(4, 4, 0.0f);
    CHECK_FALSE(IkReady(crowded.document.models[0].nodes, crowded.stage()));
}

TEST_CASE("wem an N-Chain stage at restWeight 0 plays nothing where unkeyed, its controls on their joints",
          "[wem][anim][stages][ik][nchain]") {
    Held held(8, 3, 20.0f);
    held.hold(held.joints[1], Channel::Rotation, AboutZ(25.0f));
    held.hold(held.joints[4], Channel::Rotation, AboutZ(-40.0f));
    held.hold(held.goal, Channel::Translation, Vector3f{3, 30, 9});
    held.hold(held.inner[0], Channel::Translation, Vector3f{-4, 2, 50});
    held.stage().restWeight = 0.0f;
    const std::vector<Matrix44f> own = held.frames(false);
    const std::vector<Matrix44f> posed = held.frames(true);
    for (const u32 joint : held.joints)
        CHECK(Distance(OriginOf(posed[joint]), OriginOf(own[joint])) < 1e-6f);
    const std::vector<u32> holds = IkHeldJoints(held.document.models[0].nodes, held.stage());
    CHECK(Distance(OriginOf(posed[held.goal]), OriginOf(own[held.joints.back()])) < 1e-5f);
    for (std::size_t k = 0; k < held.inner.size(); ++k)
        CHECK(Distance(OriginOf(posed[held.inner[k]]), OriginOf(own[held.joints[holds[k]]])) < 1e-5f);
}

TEST_CASE("wem an N-Chain stage on plays the animation under its controls, and follows them when they move",
          "[wem][anim][stages][ik][nchain]") {
    for (const f32 bend : {0.0f, 20.0f}) {
        INFO("rest bend " << bend);
        Held held(8, 3, bend);
        held.hold(held.joints[1], Channel::Rotation, AboutZ(25.0f));
        held.hold(held.joints[4], Channel::Rotation, AboutZ(-40.0f));
        const std::vector<Matrix44f> own = held.frames(false);
        const std::vector<u32> holds = IkHeldJoints(held.document.models[0].nodes, held.stage());
        f32 length = 0.0f;
        for (std::size_t i = 0; i + 1 < held.joints.size(); ++i)
            length += Distance(OriginOf(own[held.joints[i]]), OriginOf(own[held.joints[i + 1]]));
        // Each control keyed where its joint stands: nothing moves.
        held.hold(held.goal, Channel::Translation, OriginOf(own[held.joints.back()]));
        for (std::size_t k = 0; k < held.inner.size(); ++k)
            held.hold(held.inner[k], Channel::Translation, OriginOf(own[held.joints[holds[k]]]));
        held.stage().restWeight = 1.0f;
        const std::vector<Matrix44f> on = held.frames(true);
        for (const u32 joint : held.joints)
            CHECK(Distance(OriginOf(on[joint]), OriginOf(own[joint])) < 1e-4f * length);
        // The first inner control moved, a little nearer the top and a unit
        // toward the next control, both its spans still in reach: its joint
        // goes with it, the other controls' joints stay, and so does the top.
        const Vector3f was = OriginOf(own[held.joints[holds[0]]]);
        const Vector3f out = (was - OriginOf(own[held.joints[0]])).normalized();
        Vector3f aside = OriginOf(own[held.joints[holds[1]]]) - was;
        aside = (aside - out * aside.dot(out)).normalized();
        const Vector3f to = was - out * 0.2f + aside;
        held.hold(held.inner[0], Channel::Translation, to);
        const std::vector<Matrix44f> moved = held.frames(true);
        CHECK(Distance(OriginOf(moved[held.joints[holds[0]]]), to) < 1e-4f * length);
        CHECK(Distance(OriginOf(moved[held.joints[0]]), OriginOf(own[held.joints[0]])) < 1e-5f);
        CHECK(Distance(OriginOf(moved[held.joints[holds[1]]]), OriginOf(own[held.joints[holds[1]]])) < 1e-4f * length);
        CHECK(Distance(OriginOf(moved[held.joints.back()]), OriginOf(own[held.joints.back()])) < 1e-4f * length);
        for (std::size_t i = 0; i + 1 < held.joints.size(); ++i)
            CHECK(std::fabs(Distance(OriginOf(moved[held.joints[i]]), OriginOf(moved[held.joints[i + 1]])) - 5.0f) <
                  1e-3f);
        // At half weight, between the two.
        held.stage().restWeight = 0.5f;
        const std::vector<Matrix44f> half = held.frames(true);
        const f32 full = Distance(OriginOf(moved[held.joints[holds[0]]]), was);
        const f32 part = Distance(OriginOf(half[held.joints[holds[0]]]), was);
        CHECK(part > 0.2f * full);
        CHECK(part < 0.8f * full);
    }
}

TEST_CASE("wem an N-Chain's End rides its chain, or takes its goal's turn with orient", "[wem][anim][stages][ik][nchain]") {
    Held held(6, 2, 20.0f);
    const std::vector<Matrix44f> own = held.frames(false);
    const std::vector<u32> holds = IkHeldJoints(held.document.models[0].nodes, held.stage());
    const u32 end = held.joints.back();
    const u32 before = held.joints[held.joints.size() - 2];
    held.hold(held.inner[0], Channel::Translation, OriginOf(own[held.joints[holds[0]]]));
    // The goal swung about the held joint: the last span turns.
    const Vector3f pivot = OriginOf(own[held.joints[holds[0]]]);
    const Vector3f swung = pivot + Rotate(AboutZ(50.0f), OriginOf(own[end]) - pivot);
    held.hold(held.goal, Channel::Translation, swung);
    held.stage().restWeight = 1.0f;
    const std::vector<Matrix44f> rides = held.frames(true);
    REQUIRE(Distance(OriginOf(rides[end]), swung) < 0.05f);
    // Riding: the End keeps its turn against the joint before it.
    const Quaternion ownLocal = FromMatrix(own[end] * Matrix44f::inverse(own[before])).rotation;
    const Quaternion ridesLocal = FromMatrix(rides[end] * Matrix44f::inverse(rides[before])).rotation;
    CHECK(Apart(ownLocal, ridesLocal) < 0.05f);
    CHECK(Apart(FromMatrix(own[end]).rotation, FromMatrix(rides[end]).rotation) > 10.0f);
    // With orient, the goal's turn is the End's: unturned, the End stands as it rests.
    held.stage().orient = true;
    const std::vector<Matrix44f> turned = held.frames(true);
    CHECK(Apart(FromMatrix(own[end]).rotation, FromMatrix(turned[end]).rotation) < 0.05f);
}

TEST_CASE("wem an Aim stage at restWeight 0 stands its target on the line of sight, and on turns the head to it",
          "[wem][anim][stages][ik][aim]") {
    // Spine, neck and head up +z; the head looks along its own +x.
    Held aim(3, 1, 0.0f, StageKind::AimIk);
    NodeTree& tree = aim.document.models[0].nodes;
    tree.nodes[aim.joints[0]].pivot = Vector3f{0, 0, 20};
    tree.nodes[aim.joints[1]].pivot = Vector3f{0, 0, 30};
    tree.nodes[aim.joints[2]].pivot = Vector3f{0, 0, 40};
    tree.nodes[aim.goal].pivot = Vector3f{30, 0, 40};
    aim.stage().axis = Vector3f{1, 0, 0};
    aim.stage().jointStiffness = {0.5f, 0.5f};
    const u32 head = aim.joints.back();
    const auto sightOf = [&](const std::vector<Matrix44f>& frames) {
        return Vector3f{frames[head].data[0][0], frames[head].data[0][1], frames[head].data[0][2]}.normalized();
    };
    aim.hold(head, Channel::Rotation, AboutZ(40.0f));
    aim.hold(aim.goal, Channel::Translation, Vector3f{-10, 25, 3});
    aim.stage().restWeight = 0.0f;
    const std::vector<Matrix44f> own = aim.frames(false);
    const std::vector<Matrix44f> off = aim.frames(true);
    for (const u32 joint : aim.joints)
        CHECK(Distance(OriginOf(off[joint]), OriginOf(own[joint])) < 1e-6f);
    CHECK(Apart(FromMatrix(off[head]).rotation, FromMatrix(own[head]).rotation) < 1e-3f);
    const Vector3f onSight = OriginOf(own[head]) + sightOf(own) * 30.0f;
    CHECK(Distance(OriginOf(off[aim.goal]), onSight) < 1e-4f);
    const IkControls controls = IkControlsFor(tree, own, aim.stage());
    REQUIRE(controls.goal.has_value());
    CHECK(Distance(*controls.goal, onSight) < 1e-4f);
    CHECK(controls.inner.empty());
    CHECK_FALSE(controls.pole.has_value());

    // On, its target where the follow stood it: nothing turns.
    aim.hold(aim.goal, Channel::Translation, onSight - Vector3f{30, 0, 40});
    aim.stage().restWeight = 1.0f;
    const std::vector<Matrix44f> still = aim.frames(true);
    for (const u32 joint : aim.joints)
        CHECK(Apart(FromMatrix(still[joint]).rotation, FromMatrix(own[joint]).rotation) < 1e-2f);
    // The target moved, inside the limit: the head's line of sight is on it,
    // and the neck and the spine each turned a part of the way.
    const Vector3f target{30, 10, 48};
    aim.hold(aim.goal, Channel::Translation, target - Vector3f{30, 0, 40});
    const std::vector<Matrix44f> on = aim.frames(true);
    CHECK(AngleBetween(sightOf(on), target - OriginOf(on[head])) < 0.02f);
    CHECK(Apart(FromMatrix(on[aim.joints[0]]).rotation, FromMatrix(own[aim.joints[0]]).rotation) > 1.0f);
    CHECK(Apart(FromMatrix(on[aim.joints[1]]).rotation, FromMatrix(on[aim.joints[0]]).rotation) > 1.0f);
    // Past the limit: the sight stops at it, though the head has moved.
    aim.hold(aim.goal, Channel::Translation, Vector3f{20, -15, 48} - Vector3f{30, 0, 40});
    aim.stage().aimLimit = 30.0f;
    const std::vector<Matrix44f> held = aim.frames(true);
    CHECK(std::fabs(AngleBetween(sightOf(held), sightOf(own)) - 30.0f) < 0.02f);
}

TEST_CASE("wem a stage written as PSTG v5 reads no holds and the default limit, and v6 keeps both",
          "[wem][anim][stages][ik][nchain][aim]") {
    Held held(8, 3, 20.0f);
    held.stage().aimLimit = 45.0f;
    const std::vector<u32> holds = held.stage().holds;
    REQUIRE(holds.size() == 2u);
    const std::vector<u8> bytes = Writer().write(held.document);
    const std::optional<Document> read = Parser().parse(std::span<const u8>(bytes.data(), bytes.size()));
    REQUIRE(read.has_value());
    REQUIRE(read->models[0].poseStages.size() == 1u);
    CHECK(read->models[0].poseStages[0].kind == StageKind::ChainIk);
    CHECK(read->models[0].poseStages[0].holds == holds);
    CHECK(read->models[0].poseStages[0].aimLimit == 45.0f);
    CHECK(read->models[0].poseStages[0].targets == held.stage().targets);

    // A limb stage as v5 wrote it plays as it did.
    Leg leg(false);
    leg.hold(leg.goal, Channel::Translation, Vector3f{0, 1, 6});
    leg.stage().aimLimit = 45.0f;
    const std::vector<u8> now = Writer().write(leg.document);
    const std::vector<u8> old = OlderStageChunk(now, 5, kV6Tail, {});
    std::optional<Document> older = Parser().parse(std::span<const u8>(old.data(), old.size()));
    REQUIRE(older.has_value());
    REQUIRE(older->models[0].poseStages.size() == 1u);
    CHECK(older->models[0].poseStages[0].holds.empty());
    CHECK(older->models[0].poseStages[0].aimLimit == 80.0f);
    CHECK(older->models[0].poseStages[0].restWeight == 1.0f);
    Leg replay(false);
    replay.document = std::move(*older);
    for (const f32 at : {0.0f, 0.3f, 0.7f}) {
        const std::vector<Matrix44f> want = leg.frames(at, true);
        const std::vector<Matrix44f> have = replay.frames(at, true);
        for (const u32 joint : {leg.hip, leg.knee, leg.ankle})
            CHECK(Distance(OriginOf(want[joint]), OriginOf(have[joint])) < 1e-6f);
    }
}

TEST_CASE("wem the export's bake writes an N-Chain's chain, and leaves a clip it is off in alone",
          "[wem][anim][stages][ik][nchain]") {
    Held held(8, 3, 20.0f);
    Model& model = held.document.models[0];
    held.hold(held.joints[1], Channel::Rotation, AboutZ(25.0f));
    const std::vector<Matrix44f> own = held.frames(false);
    const std::vector<u32> holds = IkHeldJoints(model.nodes, held.stage());
    const Vector3f pulled = OriginOf(own[held.joints.back()]) +
                            (OriginOf(own[held.joints[holds[1]]]) - OriginOf(own[held.joints.back()])) * 0.15f;
    held.hold(held.goal, Channel::Translation, pulled);
    for (std::size_t k = 0; k < held.inner.size(); ++k)
        held.hold(held.inner[k], Channel::Translation, OriginOf(own[held.joints[holds[k]]]));
    // IK on in the first clip alone.
    held.stage().restWeight = 0.0f;
    AnimChannel weight;
    weight.id = model.animChannels.nextFreeId();
    weight.target.kind = TrackTarget::Kind::Node;
    weight.target.node = held.joints.front();
    weight.target.channel = Channel::StageWeight;
    weight.target.sub = held.stage().id;
    weight.valueType = geom::AttrType::F32;
    model.animChannels.add(weight);
    Clip second = held.document.clips[0];
    second.name = "Stand";
    held.document.clips.push_back(second);
    SubTrack on;
    on.channel = weight.id;
    on.times = {0.0f};
    Append(on.values, 1.0f);
    held.document.clips[0].containers[0].subTracks.push_back(on);

    const std::vector<Matrix44f> staged = held.frames(true);
    REQUIRE(Distance(OriginOf(staged[held.joints.back()]), pulled) < 0.05f);
    const Document before = held.document;
    Diagnostics report;
    BakeStages(held.document, ProfileId::Wc3Reforged, nullptr, report);
    REQUIRE(held.document.models[0].poseStages.empty());
    const std::vector<Matrix44f> baked = held.frames(false);
    for (const u32 joint : held.joints)
        CHECK(Distance(OriginOf(baked[joint]), OriginOf(staged[joint])) < 0.02f);
    const auto sorted = [](std::vector<SubTrack> tracks) {
        std::sort(tracks.begin(), tracks.end(), [](const SubTrack& a, const SubTrack& b) { return a.channel < b.channel; });
        return tracks;
    };
    const std::vector<SubTrack> was = sorted(before.clips[1].containers[0].subTracks);
    const std::vector<SubTrack> now = sorted(held.document.clips[1].containers[0].subTracks);
    REQUIRE(was.size() == now.size());
    for (std::size_t k = 0; k < was.size(); ++k) {
        CHECK(was[k].channel == now[k].channel);
        CHECK(was[k].times == now[k].times);
        CHECK(was[k].values == now[k].values);
    }
}

// ---- Spline: a chain laid along a curve (EDIT_MODE_IK_SOLVERS_DESIGN.md §14) -------

namespace {

/// How far @p point stands from the polyline @p line.
f32 OffLine(const Vector3f& point, std::span<const Vector3f> line) {
    f32 best = 1e30f;
    for (std::size_t i = 0; i + 1 < line.size(); ++i) {
        const Vector3f ab = line[i + 1] - line[i];
        const f32 span = ab.dot(ab);
        const f32 u = span > 0.0f ? std::clamp((point - line[i]).dot(ab) / span, 0.0f, 1.0f) : 0.0f;
        best = std::min(best, Distance(point, line[i] + ab * u));
    }
    return best;
}

/// The knots a Spline's curve runs through: the top, the controls, the goal.
std::vector<Vector3f> KnotsOf(std::span<const Vector3f> press, std::span<const Vector3f> controls,
                              const Vector3f& goal) {
    std::vector<Vector3f> knots{press.front()};
    knots.insert(knots.end(), controls.begin(), controls.end());
    knots.push_back(goal);
    return knots;
}

/// The worst joint of @p solve off @p press, as a share of the chain's length.
f32 WorstMiss(const ChainSolve& solve, std::span<const Vector3f> press) {
    f32 worst = 0.0f;
    for (std::size_t i = 0; i < press.size() && i < solve.points.size(); ++i)
        worst = std::max(worst, Distance(solve.points[i], press[i]));
    return worst / ChainLength(press);
}

} // namespace

TEST_CASE("wem SplineCurve passes through every knot", "[wem][rigging][ik][spline]") {
    const std::vector<Vector3f> knots{{0, 0, 0}, {4, 6, 0}, {5, 6.5f, 1}, {20, -3, 2}, {21, 9, -4}};
    const std::vector<Vector3f> line = SplineCurve(knots);
    REQUIRE(line.size() == (knots.size() - 1) * kSplineSamples + 1);
    for (std::size_t k = 0; k < knots.size(); ++k)
        CHECK(Distance(line[k * kSplineSamples], knots[k]) < 1e-6f);
    // Unevenly spaced knots: no piece jumps, so it neither loops nor cusps.
    f32 longest = 0.0f;
    for (std::size_t i = 0; i + 1 < line.size(); ++i)
        longest = std::max(longest, Distance(line[i], line[i + 1]));
    CHECK(longest < 1.5f);
    // Collinear knots give their line; one knot, or none apart, no curve.
    const std::vector<Vector3f> straight{{0, 0, 0}, {3, 0, 0}, {4, 0, 0}, {10, 0, 0}};
    for (const Vector3f& point : SplineCurve(straight))
        CHECK(std::fabs(point.y) + std::fabs(point.z) < 1e-6f);
    CHECK(SplineCurve(std::vector<Vector3f>{{1, 2, 3}}).empty());
    CHECK(SplineCurve(std::vector<Vector3f>{{1, 2, 3}, {1, 2, 3}}).empty());
}

TEST_CASE("wem SolveSpline lays every joint on the curve through its controls, each bone its length",
          "[wem][rigging][ik][spline]") {
    for (const u32 joints : {3u, 5u, 6u, 10u, 14u})
        for (const f32 bend : {0.0f, 15.0f}) {
            INFO(joints << " joints, pressed bent " << bend);
            const std::vector<Vector3f> press = SnakePoints(joints, 5.0f, bend, false);
            const f32 length = ChainLength(press);
            // An S across the chain's line, longer than the chain reaches.
            const std::vector<Vector3f> controls{press.front() + Vector3f{length * 0.4f, length * 0.25f, 0},
                                                 press.front() + Vector3f{length * 0.8f, -length * 0.2f, length * 0.1f}};
            IkGoal goal;
            goal.position = press.front() + Vector3f{length * 1.2f, length * 0.1f, 0};
            goal.holdOrientation = false;
            const ChainSolve solve = SolveSpline(press, controls, Quaternion{0, 0, 0, 1}, goal);
            REQUIRE(solve.ok);
            REQUIRE(solve.points.size() == press.size());
            REQUIRE(solve.deltas.size() == press.size() - 1);
            CHECK(Distance(solve.points.front(), press.front()) < 1e-6f);
            const std::vector<Vector3f> line = SplineCurve(KnotsOf(press, controls, goal.position));
            Quaternion carried{0, 0, 0, 1};
            for (std::size_t i = 0; i + 1 < press.size(); ++i) {
                CHECK(std::fabs(Distance(solve.points[i], solve.points[i + 1]) - 5.0f) < 1e-4f);
                CHECK(OffLine(solve.points[i + 1], line) < 1e-4f * length);
                // The turns carry each pressed bone onto its solved one.
                carried = (solve.deltas[i] * carried).normalized();
                const Vector3f turned = Rotate(carried, press[i + 1] - press[i]);
                CHECK(Distance(turned, solve.points[i + 1] - solve.points[i]) < 1e-3f);
            }
            // The curve is longer than the chain: the tip stops short of the goal.
            CHECK_FALSE(solve.reached);
        }
}

TEST_CASE("wem SolveSpline leaves a chain that lies along its curve, and runs straight on past a short one",
          "[wem][rigging][ik][spline]") {
    const std::vector<Vector3f> press = SnakePoints(6, 5.0f, 0.0f, true);
    IkGoal goal;
    goal.holdOrientation = false;
    // The controls on a straight chain, the goal on its tip: nothing turns.
    std::vector<Vector3f> controls{{8, 0, 0}, {17, 0, 0}};
    goal.position = press.back();
    ChainSolve solve = SolveSpline(press, controls, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    CHECK(solve.reached);
    CHECK(WorstMiss(solve, press) < 1e-6f);
    for (const Quaternion& delta : solve.deltas)
        CHECK(Apart(delta, Quaternion{0, 0, 0, 1}) < 1e-3f);
    // A goal nearer than the chain is long: the chain goes on past it, the
    // way the curve ended.
    goal.position = Vector3f{15, 0, 0};
    controls = {{5, 0, 0}, {10, 0, 0}};
    solve = SolveSpline(press, controls, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    CHECK_FALSE(solve.reached);
    CHECK(Distance(solve.points.back(), Vector3f{25, 0, 0}) < 1e-4f);
    // Bent to end going up: the bones past the goal go up.
    goal.position = Vector3f{10, 6, 0};
    controls = {{6, 0, 0}, {10, 2, 0}};
    solve = SolveSpline(press, controls, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    const Vector3f last = (solve.points[5] - solve.points[4]).normalized();
    CHECK(last.y > 0.9f);
    CHECK(solve.points.back().y > 6.0f);
    // A goal farther than the chain reaches: the tip stops on the curve, short.
    goal.position = Vector3f{60, 0, 0};
    controls = {{20, 0, 0}, {40, 0, 0}};
    solve = SolveSpline(press, controls, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    CHECK_FALSE(solve.reached);
    CHECK(Distance(solve.points.back(), Vector3f{25, 0, 0}) < 1e-4f);
    // With `holdOrientation` the End takes the goal's turn.
    goal.holdOrientation = true;
    goal.orientation = AboutZ(30.0f);
    solve = SolveSpline(press, controls, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    CHECK(Apart(solve.endDelta, AboutZ(30.0f)) < 1e-3f);
}

TEST_CASE("wem SolveSpline moves a little for a control that moves a little", "[wem][rigging][ik][spline]") {
    f32 worst = 0.0f;
    for (const u32 joints : {5u, 8u, 14u}) {
        const std::vector<Vector3f> press = SnakePoints(joints, 5.0f, 10.0f, false);
        const f32 length = ChainLength(press);
        const u32 inner = SplineControlsFor(joints) - 1;
        std::vector<Vector3f> controls = FitSplineControls(press, inner);
        REQUIRE(controls.size() == inner);
        IkGoal goal;
        goal.position = press.back();
        goal.holdOrientation = false;
        // The first control swept across the chain in steps of 0.2 % of its length.
        const f32 step = length * 0.002f;
        ChainSolve last = SolveSpline(press, controls, Quaternion{0, 0, 0, 1}, goal);
        REQUIRE(last.ok);
        for (u32 s = 0; s < 400; ++s) {
            controls[0] = controls[0] + Vector3f{0, s < 200 ? step : -step, s % 3 == 0 ? step * 0.5f : 0.0f};
            const ChainSolve next = SolveSpline(press, controls, Quaternion{0, 0, 0, 1}, goal);
            REQUIRE(next.ok);
            for (std::size_t i = 0; i < press.size(); ++i)
                worst = std::max(worst, Distance(next.points[i], last.points[i]) / step);
            last = next;
        }
    }
    INFO("a joint moved " << worst << " times its control's step at most");
    CHECK(worst < 6.0f);
}

TEST_CASE("wem FitSplineControls stands the controls by the chain, where their curve lays it nearest",
          "[wem][rigging][ik][spline]") {
    for (const u32 joints : {5u, 7u, 10u})
        for (const f32 bend : {0.0f, 12.0f, 25.0f})
            for (const bool flat : {true, false}) {
                const std::vector<Vector3f> press = SnakePoints(joints, 5.0f, bend, flat);
                const f32 length = ChainLength(press);
                const u32 inner = SplineControlsFor(joints) - 1;
                const std::vector<Vector3f> fitted = FitSplineControls(press, inner);
                REQUIRE(fitted.size() == inner);
                IkGoal goal;
                goal.position = press.back();
                goal.holdOrientation = false;
                const ChainSolve solve = SolveSpline(press, fitted, Quaternion{0, 0, 0, 1}, goal);
                REQUIRE(solve.ok);
                const f32 miss = WorstMiss(solve, press);
                INFO(joints << " joints bent " << bend << (flat ? " flat" : " in two planes") << ": off by " << miss
                            << " of the length");
                // A straight chain lies along its curve; one bent in a plane
                // within a hundredth of its length, one that zigzags between
                // two planes within three, and each nearer than with the
                // controls left on the chain.
                CHECK(miss < (bend == 0.0f ? 1e-6f : flat ? 0.01f : 0.03f));
                for (const Vector3f& control : fitted)
                    CHECK(OffLine(control, press) < 0.1f * length);
                if (bend > 0.0f) {
                    std::vector<Vector3f> onChain;
                    for (u32 k = 1; k <= inner; ++k) {
                        const f32 at = static_cast<f32>(k * (joints - 1)) / static_cast<f32>(inner + 1);
                        const u32 bone = std::min(static_cast<u32>(at), joints - 2);
                        onChain.push_back(press[bone] + (press[bone + 1] - press[bone]) * (at - static_cast<f32>(bone)));
                    }
                    CHECK(miss < WorstMiss(SolveSpline(press, onChain, Quaternion{0, 0, 0, 1}, goal), press));
                }
            }
    CHECK(FitSplineControls(std::vector<Vector3f>{{0, 0, 0}, {1, 0, 0}, {2, 0, 0}}, 0).empty());
}

TEST_CASE("wem the IK family's table takes a Spline, whose controls hold no joint",
          "[wem][anim][stages][ik][spline]") {
    CHECK(IsIkStage(StageKind::SplineIk));
    const IkTraits* spline = IkTraitsOf(StageKind::SplineIk);
    REQUIRE(spline != nullptr);
    CHECK(spline->reaches);
    CHECK_FALSE(spline->keepsPose);
    CHECK_FALSE(spline->holdsJoints);
    CHECK_FALSE(spline->pole);
    CHECK(spline->minInner == 1u);
    CHECK(IkTraitsOf(StageKind::ChainIk)->holdsJoints);
    // Two controls on three bones or fewer, one more for every three past that.
    CHECK(SplineControlsFor(3) == 2u);
    CHECK(SplineControlsFor(4) == 2u);
    CHECK(SplineControlsFor(5) == 3u);
    CHECK(SplineControlsFor(7) == 4u);
    CHECK(SplineControlsFor(10) == 5u);
    CHECK(SplineControlsFor(32) == 8u);
    CHECK(IkControlCountFor(StageKind::SplineIk, 5) == 3u);
    CHECK(IkControlCountFor(StageKind::SplineIk, 3) == 2u);
    CHECK(IkControlCountFor(StageKind::ChainIk, 7) == 4u);
    CHECK(IkControlCountFor(StageKind::ChainIk, 4) == 2u);
    CHECK(IkControlCountFor(StageKind::ChainIk, 3) == 1u);
    CHECK(IkControlCountFor(StageKind::ChainIk, 2) == 1u);
    CHECK(IkControlCountFor(StageKind::LimbIk, 3) == 1u);

    Held held(8, 3, 20.0f, StageKind::SplineIk);
    const NodeTree& tree = held.document.models[0].nodes;
    CHECK(IkReady(tree, held.stage()));
    CHECK(IkControlNodes(tree, held.stage()) == std::vector<u32>{held.goal, held.inner[0], held.inner[1]});
    CHECK(IkInnerOf(tree, held.stage()).size() == 2u);
    CHECK(IkHeldJoints(tree, held.stage()).empty());
    held.stage().targets = {held.goal};
    CHECK_FALSE(IkReady(tree, held.stage()));
}

TEST_CASE("wem a Spline stage off stands its controls by the chain, and on lays the chain along their curve",
          "[wem][anim][stages][ik][spline]") {
    Held held(8, 3, 10.0f, StageKind::SplineIk);
    const NodeTree& tree = held.document.models[0].nodes;
    held.hold(held.joints[1], Channel::Rotation, AboutZ(15.0f));
    held.hold(held.joints[4], Channel::Rotation, AboutZ(-25.0f));
    held.hold(held.goal, Channel::Translation, Vector3f{3, 30, 9});
    held.hold(held.inner[0], Channel::Translation, Vector3f{-4, 2, 50});
    held.stage().restWeight = 0.0f;
    const std::vector<Matrix44f> own = held.frames(false);
    f32 length = 0.0f;
    std::vector<Vector3f> chain;
    for (const u32 joint : held.joints)
        chain.push_back(OriginOf(own[joint]));
    length = ChainLength(chain);

    // Off: the chain plays its keys, the goal is on the End and each control
    // where the fit stands it.
    const std::vector<Matrix44f> off = held.frames(true);
    for (const u32 joint : held.joints)
        CHECK(Distance(OriginOf(off[joint]), OriginOf(own[joint])) < 1e-6f);
    const IkControls stood = IkControlsFor(tree, own, held.stage());
    REQUIRE(stood.inner.size() == 2u);
    REQUIRE(stood.goal.has_value());
    CHECK(Distance(OriginOf(off[held.goal]), chain.back()) < 1e-4f);
    for (std::size_t k = 0; k < held.inner.size(); ++k) {
        CHECK(Distance(OriginOf(off[held.inner[k]]), stood.inner[k]) < 1e-4f);
        CHECK(OffLine(stood.inner[k], chain) < 0.1f * length);
    }

    // On, the controls keyed where they stood: the chain plays within two
    // hundredths of its length of its keys.
    held.hold(held.goal, Channel::Translation, *stood.goal);
    for (std::size_t k = 0; k < held.inner.size(); ++k)
        held.hold(held.inner[k], Channel::Translation, stood.inner[k]);
    held.stage().restWeight = 1.0f;
    const std::vector<Matrix44f> on = held.frames(true);
    for (const u32 joint : held.joints)
        CHECK(Distance(OriginOf(on[joint]), OriginOf(own[joint])) < 0.02f * length);

    // A control moved: every joint is on the new curve, each bone its length,
    // and the top has not moved.
    const Vector3f to = stood.inner[0] + Vector3f{0, 0, 0.2f * length};
    held.hold(held.inner[0], Channel::Translation, to);
    const std::vector<Matrix44f> moved = held.frames(true);
    const std::vector<Vector3f> line = SplineCurve(std::vector<Vector3f>{chain.front(), to, stood.inner[1], *stood.goal});
    CHECK(Distance(OriginOf(moved[held.joints[0]]), chain.front()) < 1e-5f);
    f32 lifted = 0.0f;
    for (std::size_t i = 1; i < held.joints.size(); ++i) {
        const Vector3f at = OriginOf(moved[held.joints[i]]);
        CHECK(OffLine(at, line) < 2e-3f * length);
        CHECK(std::fabs(Distance(at, OriginOf(moved[held.joints[i - 1]])) - Distance(chain[i], chain[i - 1])) < 1e-3f);
        lifted = std::max(lifted, at.z - chain[i].z);
    }
    CHECK(lifted > 0.05f * length);
}

TEST_CASE("wem a Chain with its goal alone plays the animation under it, and bends whole to follow it",
          "[wem][anim][stages][ik][nchain]") {
    // EDIT_MODE_IK_SOLVERS_DESIGN.md §15.3: no control along it, the chain is
    // one span from its top to its goal.
    Held held(6, 1, 20.0f);
    const NodeTree& tree = held.document.models[0].nodes;
    REQUIRE(IkReady(tree, held.stage()));
    CHECK(IkInnerOf(tree, held.stage()).empty());
    CHECK(IkHeldJoints(tree, held.stage()).empty());
    held.hold(held.joints[2], Channel::Rotation, AboutZ(15.0f));
    const std::vector<Matrix44f> own = held.frames(false);
    const u32 end = held.joints.back();
    const u32 before = held.joints[held.joints.size() - 2];
    // On, its goal on the End: the animation, joint for joint.
    held.hold(held.goal, Channel::Translation, OriginOf(own[end]));
    held.stage().restWeight = 1.0f;
    const std::vector<Matrix44f> still = held.frames(true);
    for (const u32 joint : held.joints) {
        CHECK(Distance(OriginOf(still[joint]), OriginOf(own[joint])) < 1e-3f);
        CHECK(Apart(FromMatrix(still[joint]).rotation, FromMatrix(own[joint]).rotation) < 0.05f);
    }
    // The goal a fifth nearer the top: the End is on it, every bone its
    // length, and the End rides the bone before it.
    const Vector3f top = OriginOf(own[held.joints.front()]);
    const Vector3f nearer = top + (OriginOf(own[end]) - top) * 0.8f;
    held.hold(held.goal, Channel::Translation, nearer);
    const std::vector<Matrix44f> bent = held.frames(true);
    CHECK(Distance(OriginOf(bent[end]), nearer) < 0.02f);
    for (std::size_t i = 1; i < held.joints.size(); ++i)
        CHECK(std::fabs(Distance(OriginOf(bent[held.joints[i]]), OriginOf(bent[held.joints[i - 1]])) -
                        Distance(OriginOf(own[held.joints[i]]), OriginOf(own[held.joints[i - 1]]))) < 1e-3f);
    const Quaternion ownLocal = FromMatrix(own[end] * Matrix44f::inverse(own[before])).rotation;
    const Quaternion bentLocal = FromMatrix(bent[end] * Matrix44f::inverse(bent[before])).rotation;
    CHECK(Apart(ownLocal, bentLocal) < 0.05f);
}

TEST_CASE("wem a stage written as PSTG v6 reads an N-Chain as a Chain and no curve turn, and v7 keeps it",
          "[wem][anim][stages][ik][nchain][spline]") {
    Held held(8, 3, 20.0f);
    held.stage().kind = StageKind::NChainIk;
    const std::vector<u32> holds = held.stage().holds;
    const std::vector<u8> now = Writer().write(held.document);
    const std::vector<u8> old = OlderStageChunk(now, 6, kV7Tail, {});
    const std::optional<Document> older = Parser().parse(std::span<const u8>(old.data(), old.size()));
    REQUIRE(older.has_value());
    REQUIRE(older->models[0].poseStages.size() == 1u);
    CHECK(older->models[0].poseStages[0].kind == StageKind::ChainIk);
    CHECK(older->models[0].poseStages[0].holds == holds);
    CHECK_FALSE(older->models[0].poseStages[0].alongCurve);

    Held curve(8, 3, 10.0f, StageKind::SplineIk);
    curve.stage().orient = true;
    curve.stage().alongCurve = true;
    const std::vector<u8> bytes = Writer().write(curve.document);
    const std::optional<Document> read = Parser().parse(std::span<const u8>(bytes.data(), bytes.size()));
    REQUIRE(read.has_value());
    CHECK(read->models[0].poseStages[0].kind == StageKind::SplineIk);
    CHECK(read->models[0].poseStages[0].alongCurve);
    const u8 on[] = {1};
    const std::vector<u8> cut = OlderStageChunk(bytes, 6, kV7Tail, on);
    const std::optional<Document> before = Parser().parse(std::span<const u8>(cut.data(), cut.size()));
    REQUIRE(before.has_value());
    CHECK(before->models[0].poseStages[0].orient);
    CHECK_FALSE(before->models[0].poseStages[0].alongCurve);
}

TEST_CASE("wem a Spline's goal that turns with its curve turns the End onto the way the curve heads",
          "[wem][anim][stages][ik][spline]") {
    // §15.2. A pivot rig: at rest every joint is unturned, so the End under
    // the joint above it is that joint's turn.
    // Few bones, and long: each is a chord its curve bends well off.
    Held held(5, 3, 20.0f, StageKind::SplineIk);
    const NodeTree& tree = held.document.models[0].nodes;
    const std::vector<Matrix44f> own = held.frames(false);
    const IkControls stood = IkControlsFor(tree, own, held.stage());
    REQUIRE(stood.inner.size() == 2u);
    REQUIRE(stood.goal.has_value());
    std::vector<Vector3f> chain;
    for (const u32 joint : held.joints)
        chain.push_back(OriginOf(own[joint]));
    const f32 length = ChainLength(chain);
    // The goal pulled well off to a side, so the curve bends hard into it.
    const Vector3f goal = *stood.goal + Vector3f{0.05f * length, 0.4f * length, -0.2f * length};
    held.hold(held.goal, Channel::Translation, goal);
    held.hold(held.goal, Channel::Rotation, AboutZ(70.0f));
    for (std::size_t k = 0; k < held.inner.size(); ++k)
        held.hold(held.inner[k], Channel::Translation, stood.inner[k]);
    held.stage().restWeight = 1.0f;
    const u32 end = held.joints.back();
    const u32 above = held.joints[held.joints.size() - 2];
    const auto turnOf = [](const Matrix44f& frame) { return FromMatrix(frame).rotation.normalized(); };

    // With the goal's own turn, the End has it.
    held.stage().orient = true;
    const std::vector<Matrix44f> keyed = held.frames(true);
    CHECK(Apart(turnOf(keyed[end]), AboutZ(70.0f)) < 0.1f);

    // With the curve's: the last bone, turned as the End stands against the
    // joint above it, heads the way the curve does where the End is.
    held.stage().alongCurve = true;
    const std::vector<Matrix44f> along = held.frames(true);
    for (std::size_t i = 0; i < held.joints.size(); ++i)
        CHECK(Distance(OriginOf(along[held.joints[i]]), OriginOf(keyed[held.joints[i]])) < 1e-4f);
    const std::vector<Vector3f> line =
        SplineCurve(std::vector<Vector3f>{chain.front(), stood.inner[0], stood.inner[1], goal});
    const Vector3f at = OriginOf(along[end]);
    std::size_t nearest = 0;
    for (std::size_t i = 1; i + 1 < line.size(); ++i)
        if (Distance(line[i], at) < Distance(line[nearest], at))
            nearest = i;
    REQUIRE(nearest > 0u);
    const Vector3f heading = (line[nearest + 1] - line[nearest - 1]).normalized();
    const Vector3f bone = (at - OriginOf(along[above])).normalized();
    const Quaternion against = (turnOf(along[end]) * turnOf(along[above]).inverse()).normalized();
    CHECK(AngleBetween(Rotate(against, bone), heading) < 1.0f);
    // Which is a turn worth making here: off the bone it would ride, and not
    // the goal's own.
    WARN("The curve heads " << AngleBetween(bone, heading) << " degrees off the last bone; the End's bone within "
                            << AngleBetween(Rotate(against, bone), heading) << " of it");
    CHECK(AngleBetween(bone, heading) > 4.0f);
    held.stage().orient = false;
    const std::vector<Matrix44f> rides = held.frames(true);
    held.stage().orient = true;
    CHECK(std::fabs(Apart(turnOf(along[end]), turnOf(rides[end])) - AngleBetween(bone, heading)) < 1.0f);
    CHECK(Apart(turnOf(along[end]), AboutZ(70.0f)) > 5.0f);
    // The goal shows the turn it gives, and takes none as its own.
    CHECK(Apart(turnOf(along[held.goal]), turnOf(along[end])) < 0.1f);
    CHECK_FALSE(IkGoalTurnsEnd(held.stage()));
    held.stage().alongCurve = false;
    CHECK(IkGoalTurnsEnd(held.stage()));
}

TEST_CASE("wem the export's bake writes a Spline's chain", "[wem][anim][stages][ik][spline]") {
    Held held(8, 3, 10.0f, StageKind::SplineIk);
    const NodeTree& tree = held.document.models[0].nodes;
    held.hold(held.joints[1], Channel::Rotation, AboutZ(15.0f));
    const std::vector<Matrix44f> own = held.frames(false);
    const IkControls stood = IkControlsFor(tree, own, held.stage());
    REQUIRE(stood.inner.size() == 2u);
    held.hold(held.goal, Channel::Translation, *stood.goal);
    held.hold(held.inner[0], Channel::Translation, stood.inner[0] + Vector3f{0, 0, 6});
    held.hold(held.inner[1], Channel::Translation, stood.inner[1]);
    held.stage().restWeight = 1.0f;
    const std::vector<Matrix44f> staged = held.frames(true);
    Diagnostics report;
    BakeStages(held.document, ProfileId::Wc3Reforged, nullptr, report);
    REQUIRE(held.document.models[0].poseStages.empty());
    const std::vector<Matrix44f> baked = held.frames(false);
    for (const u32 joint : held.joints)
        CHECK(Distance(OriginOf(baked[joint]), OriginOf(staged[joint])) < 0.02f);
}

// ---- A chain that hangs as a rope (EDIT_MODE_IK_SOLVERS_DESIGN.md §16) -------------

namespace {

ChainSolve HangRope(std::span<const Vector3f> press, u32 held, const Vector3f& control, const Vector3f& goal,
                    const Vector3f& up = Vector3f{0, 0, 1}) {
    RopeSetup setup;
    setup.held = held;
    setup.control = control;
    setup.up = up;
    IkGoal at;
    at.position = goal;
    at.holdOrientation = false;
    return SolveRope(press, setup, Quaternion{0, 0, 0, 1}, at);
}

/// A straight chain along x from the origin, its bones @p lengths long.
std::vector<Vector3f> StraightPress(std::span<const f32> lengths) {
    std::vector<Vector3f> out{Vector3f{0, 0, 0}};
    for (const f32 length : lengths)
        out.push_back(out.back() + Vector3f{length, 0, 0});
    return out;
}

/// Bones of three lengths, so the weight each joint carries differs: 30 long,
/// 15 above its seventh joint and 15 below.
constexpr f32 kRopeBones[] = {2.0f, 3.0f, 2.5f, 2.0f, 3.0f, 2.5f, 2.0f, 3.0f, 2.5f, 2.0f, 3.0f, 2.5f};
constexpr u32 kRopeHeld = 6;

/// Every bone of @p solve as long as @p press has it, and the turns carry each
/// pressed bone onto its solved one.
void CheckBones(const ChainSolve& solve, std::span<const Vector3f> press) {
    REQUIRE(solve.points.size() == press.size());
    REQUIRE(solve.deltas.size() == press.size() - 1);
    CHECK(Distance(solve.points.front(), press.front()) < 1e-6f);
    Quaternion carried{0, 0, 0, 1};
    for (std::size_t i = 0; i + 1 < press.size(); ++i) {
        const f32 bone = Distance(press[i], press[i + 1]);
        CHECK(std::fabs(Distance(solve.points[i], solve.points[i + 1]) - bone) < 1e-4f * bone);
        carried = (solve.deltas[i] * carried).normalized();
        CHECK(Distance(Rotate(carried, press[i + 1] - press[i]), solve.points[i + 1] - solve.points[i]) < 1e-3f);
    }
}

/// How far the points of @p points from @p from to @p to stand off the
/// segment between those two.
f32 OffStraight(std::span<const Vector3f> points, std::size_t from, std::size_t to) {
    const Vector3f line[] = {points[from], points[to]};
    f32 worst = 0.0f;
    for (std::size_t i = from; i <= to; ++i)
        worst = std::max(worst, OffLine(points[i], line));
    return worst;
}

/// Each link's slope against the level of a run @p run hung away from unit
/// @p up, the level the way its far end stands across.
std::vector<f32> Slopes(std::span<const Vector3f> run, const Vector3f& up) {
    const Vector3f chord = run.back() - run.front();
    const Vector3f level = (chord - up * chord.dot(up)).normalized();
    std::vector<f32> out;
    for (std::size_t i = 0; i + 1 < run.size(); ++i) {
        const Vector3f link = run[i + 1] - run[i];
        out.push_back(link.dot(up) / link.dot(level));
    }
    return out;
}

} // namespace

TEST_CASE("wem SolveRope lies straight from each end to its held joint where the rope is taut",
          "[wem][rigging][ik][rope]") {
    // Eight bones of 5, each half 20 long. The ends 30 apart and the middle
    // drawn to where both halves just reach it: a drawn string.
    const std::vector<Vector3f> press = SnakePoints(9, 5.0f, 0.0f, true);
    const Vector3f goal{30, 0, 0};
    const Vector3f drawn{15, std::sqrt(20.0f * 20.0f - 15.0f * 15.0f), 0};
    const ChainSolve solve = HangRope(press, 4, drawn, goal);
    REQUIRE(solve.ok);
    CHECK(solve.reached);
    CheckBones(solve, press);
    CHECK(Distance(solve.points[4], drawn) < 1e-3f);
    CHECK(Distance(solve.points[8], goal) < 1e-3f);
    CHECK(OffStraight(solve.points, 0, 4) < 1e-3f);
    CHECK(OffStraight(solve.points, 4, 8) < 1e-3f);
    for (std::size_t i = 1; i < 4; ++i)
        CHECK(Distance(solve.points[i], drawn * (static_cast<f32>(i) / 4.0f)) < 1e-3f);

    // Its controls where the press stands them: nothing moves.
    const ChainSolve still = HangRope(press, 4, press[4], press[8]);
    REQUIRE(still.ok);
    CHECK(still.reached);
    for (std::size_t i = 0; i < press.size(); ++i)
        CHECK(Distance(still.points[i], press[i]) < 1e-4f);
    for (const Quaternion& delta : still.deltas)
        CHECK(Apart(delta, Quaternion{0, 0, 0, 1}) < 1e-2f);
}

TEST_CASE("wem SolveRope pulled past what it reaches stops its held joint there, and never stretches",
          "[wem][rigging][ik][rope]") {
    const std::vector<Vector3f> press = SnakePoints(9, 5.0f, 0.0f, true);
    const Vector3f goal{30, 0, 0};
    const f32 rise = std::sqrt(20.0f * 20.0f - 15.0f * 15.0f);
    // The held joint stops on the circle where both halves are taut, toward
    // its control; both lie straight.
    for (const Vector3f& pulled : {Vector3f{15, 60, 0}, Vector3f{15, 30, 30}, Vector3f{40, 50, 0}}) {
        INFO("pulled to " << pulled.x << ", " << pulled.y << ", " << pulled.z);
        const ChainSolve solve = HangRope(press, 4, pulled, goal);
        REQUIRE(solve.ok);
        CHECK_FALSE(solve.reached);
        CheckBones(solve, press);
        CHECK(Distance(solve.points[8], goal) < 1e-3f);
        const Vector3f across = Vector3f{0, pulled.y, pulled.z}.normalized() * rise;
        CHECK(Distance(solve.points[4], Vector3f{15, across.y, across.z}) < 1e-3f);
        CHECK(OffStraight(solve.points, 0, 4) < 1e-3f);
        CHECK(OffStraight(solve.points, 4, 8) < 1e-3f);
    }
    // A goal past the whole rope: straight toward it, the tip short.
    const ChainSolve far = HangRope(press, 4, Vector3f{20, 5, 0}, Vector3f{80, 0, 0});
    REQUIRE(far.ok);
    CHECK_FALSE(far.reached);
    CheckBones(far, press);
    CHECK(Distance(far.points[8], Vector3f{40, 0, 0}) < 1e-3f);
    CHECK(Distance(far.points[4], Vector3f{20, 0, 0}) < 1e-3f);
}

TEST_CASE("wem SolveRope hangs a slack rope as a chain of its bones hangs, away from its up",
          "[wem][rigging][ik][rope]") {
    const std::vector<Vector3f> press = StraightPress(kRopeBones);
    for (const Vector3f& up : {Vector3f{0, 0, 1}, Vector3f{0, 1, 0}, Vector3f{0.6f, 0, 0.8f}}) {
        INFO("up " << up.x << ", " << up.y << ", " << up.z);
        // The ends 20 apart, the middle let down, well inside both halves' reach.
        const Vector3f goal{20, 0, 4};
        const Vector3f control = Vector3f{10, 0, 1} - up * 3.0f;
        const ChainSolve solve = HangRope(press, kRopeHeld, control, goal, up);
        REQUIRE(solve.ok);
        CHECK(solve.reached);
        CheckBones(solve, press);
        CHECK(Distance(solve.points[kRopeHeld], control) < 1e-3f);
        CHECK(Distance(solve.points.back(), goal) < 1e-3f);
        for (const auto& [from, to] :
             {std::pair<std::size_t, std::size_t>{0, kRopeHeld}, std::pair<std::size_t, std::size_t>{kRopeHeld, 12}}) {
            const std::span<const Vector3f> run(solve.points.data() + from, to - from + 1);
            const Vector3f chord = run.back() - run.front();
            const Vector3f normal = whiteout::cross(chord, up).normalized();
            const Vector3f lower = whiteout::cross(normal, chord).normalized() * -1.0f;
            for (std::size_t i = 1; i + 1 < run.size(); ++i) {
                // In the upright plane through its ends, and under the line
                // between them.
                CHECK(std::fabs((run[i] - run.front()).dot(normal)) < 1e-3f);
                CHECK((run[i] - run.front()).dot(lower) > 0.05f);
            }
            // The pull along each link has the same level part all along, so
            // its slope rises at each joint by the weight hung there: half of
            // each link it joins.
            const std::vector<f32> slopes = Slopes(run, up);
            f32 first = 0.0f;
            for (std::size_t i = 0; i + 1 < slopes.size(); ++i) {
                const f32 weight = 0.5f * (kRopeBones[from + i] + kRopeBones[from + i + 1]);
                const f32 rate = (slopes[i + 1] - slopes[i]) / weight;
                if (i == 0)
                    first = rate;
                CHECK(rate > 0.0f);
                CHECK(std::fabs(rate - first) < 1e-3f * first);
            }
        }
    }
}

TEST_CASE("wem SolveRope hangs a rope whose ends stand one above the other", "[wem][rigging][ik][rope]") {
    const std::vector<Vector3f> press = SnakePoints(9, 5.0f, 0.0f, true);
    // The control below what the upper half reaches, and the goal above it:
    // the upper half hangs straight down, and the lower folds down from the
    // held joint and back up to the goal.
    const ChainSolve solve = HangRope(press, 4, Vector3f{0, 0, -25}, Vector3f{0, 0, -10});
    REQUIRE(solve.ok);
    CHECK_FALSE(solve.reached);
    CheckBones(solve, press);
    CHECK(Distance(solve.points[4], Vector3f{0, 0, -20}) < 1e-3f);
    CHECK(Distance(solve.points[8], Vector3f{0, 0, -10}) < 1e-3f);
    f32 lowest = 0.0f;
    for (const Vector3f& point : solve.points) {
        CHECK(std::isfinite(point.x + point.y + point.z));
        CHECK(std::hypot(point.x, point.y) < 0.05f);
        lowest = std::min(lowest, point.z);
    }
    CHECK(std::fabs(lowest + 25.0f) < 0.05f);
}

TEST_CASE("wem SolveRope gives back a pose it hung, with its controls on that pose's joints",
          "[wem][rigging][ik][rope]") {
    // What turning a Rope on reads (§16): the goal on the End and the control
    // on its joint. Where an animation is a rope's, that is the animation.
    const std::vector<Vector3f> press = StraightPress(kRopeBones);
    struct Case {
        const char* what;
        Vector3f control;
        Vector3f goal;
        Vector3f up;
    };
    const Case cases[] = {
        {"slack both sides", {10, 0, -6}, {20, 0, 0}, {0, 0, 1}},
        {"taut both sides", {15, 0, 0}, {30, 0, 0}, {0, 0, 1}},
        {"slack above, taut below", {8, 4, -3}, {25, 6, -10}, {0, 0, 1}},
        {"hanging sideways", {10, -5, 2}, {18, 3, 1}, {0, 1, 0}},
        {"pulled past its reach", {40, 40, 40}, {20, 0, 0}, {0, 0, 1}},
    };
    for (const Case& c : cases) {
        INFO(c.what);
        const ChainSolve hung = HangRope(press, kRopeHeld, c.control, c.goal, c.up);
        REQUIRE(hung.ok);
        const ChainSolve again = HangRope(hung.points, kRopeHeld, hung.points[kRopeHeld], hung.points.back(), c.up);
        REQUIRE(again.ok);
        CHECK(again.reached);
        CheckBones(again, hung.points);
        for (std::size_t i = 0; i < press.size(); ++i)
            CHECK(Distance(again.points[i], hung.points[i]) < 1e-3f);
    }
}

TEST_CASE("wem SolveRope moves a little for a control that moves a little", "[wem][rigging][ik][rope]") {
    // The middle swept from hanging slack, up through the line between the
    // ends, past where both halves are taut, and round over the top. A rope
    // sags by the square root of its slack, so near taut a joint moves more
    // than its control: never more than that root allows.
    const std::vector<Vector3f> press = StraightPress(kRopeBones);
    const Vector3f goal{20, 0, 0};
    const f32 step = 0.03f;
    Vector3f control{10, 0, -8};
    ChainSolve last = HangRope(press, kRopeHeld, control, goal);
    REQUIRE(last.ok);
    f32 slackWorst = 0.0f;
    f32 worst = 0.0f;
    for (u32 s = 0; s < 1400; ++s) {
        control = control + (s < 800 ? Vector3f{0, step * 0.2f, step} : Vector3f{0, step, 0});
        const ChainSolve next = HangRope(press, kRopeHeld, control, goal);
        REQUIRE(next.ok);
        f32 moved = 0.0f;
        for (std::size_t i = 0; i < press.size(); ++i)
            moved = std::max(moved, Distance(next.points[i], last.points[i]));
        worst = std::max(worst, moved);
        // Both halves a tenth slack or more.
        if (Distance(control, press.front()) < 13.5f && Distance(control, goal) < 13.5f)
            slackWorst = std::max(slackWorst, moved / step);
        last = next;
    }
    INFO("slack, a joint moved " << slackWorst << " times its control's step; anywhere, " << worst);
    CHECK(slackWorst < 6.0f);
    CHECK(worst < 3.0f * std::sqrt(15.0f * step));
}

TEST_CASE("wem the IK family's table takes a Rope, whose one control holds the joint at its middle",
          "[wem][anim][stages][ik][rope]") {
    CHECK(IsIkStage(StageKind::RopeIk));
    CHECK(std::strcmp(ToString(StageKind::RopeIk), "ropeIk") == 0);
    const IkTraits* rope = IkTraitsOf(StageKind::RopeIk);
    REQUIRE(rope != nullptr);
    CHECK(rope->reaches);
    CHECK(rope->holdsJoints);
    CHECK(rope->endTurn);
    CHECK_FALSE(rope->keepsPose);
    CHECK_FALSE(rope->pole);
    CHECK(rope->minJoints == 3u);
    CHECK(rope->minInner == 1u);
    CHECK(rope->maxInner == 1u);
    for (const u32 joints : {3u, 9u, 32u})
        CHECK(IkControlCountFor(StageKind::RopeIk, joints) == 2u);

    Held held(9, 2, 0.0f, StageKind::RopeIk);
    const NodeTree& tree = held.document.models[0].nodes;
    CHECK(IkReady(tree, held.stage()));
    CHECK(IkHeldJoints(tree, held.stage()) == std::vector<u32>{4});
    CHECK(IkControlNodes(tree, held.stage()) == std::vector<u32>{held.goal, held.inner[0]});
    // Its goal alone, or a control too many, is no Rope.
    held.stage().targets = {held.goal};
    CHECK_FALSE(IkReady(tree, held.stage()));
    held.stage().targets = {held.goal, held.inner[0], held.goal};
    CHECK_FALSE(IkReady(tree, held.stage()));
}

TEST_CASE("wem a Rope stage off stands its controls on its End and held joint, and on hangs its chain from them",
          "[wem][anim][stages][ik][rope]") {
    Held held(9, 2, 0.0f, StageKind::RopeIk);
    const std::vector<u32>& j = held.joints;
    held.hold(j[0], Channel::Rotation, AboutZ(20.0f));
    held.stage().restWeight = 0.0f;
    const std::vector<Matrix44f> own = held.frames(false);
    const std::vector<Matrix44f> off = held.frames(true);
    for (const u32 joint : j)
        CHECK(Distance(OriginOf(off[joint]), OriginOf(own[joint])) < 1e-5f);
    CHECK(Distance(OriginOf(off[held.goal]), OriginOf(own[j[8]])) < 1e-4f);
    CHECK(Distance(OriginOf(off[held.inner[0]]), OriginOf(own[j[4]])) < 1e-4f);

    // On, its ends drawn in and its middle let down: each half sags below
    // the line between its ends.
    held.stage().restWeight = 1.0f;
    const Vector3f top = OriginOf(own[j[0]]);
    held.hold(held.goal, Channel::Translation, top + Vector3f{30, 0, 0});
    held.hold(held.inner[0], Channel::Translation, top + Vector3f{15, 0, -6});
    const std::vector<Matrix44f> on = held.frames(true);
    CHECK(Distance(OriginOf(on[j[0]]), top) < 1e-5f);
    CHECK(Distance(OriginOf(on[j[8]]), top + Vector3f{30, 0, 0}) < 1e-3f);
    CHECK(Distance(OriginOf(on[j[4]]), top + Vector3f{15, 0, -6}) < 1e-3f);
    for (std::size_t i = 0; i + 1 < j.size(); ++i)
        CHECK(std::fabs(Distance(OriginOf(on[j[i]]), OriginOf(on[j[i + 1]])) - 5.0f) < 1e-3f);
    CHECK(OriginOf(on[j[2]]).z < top.z - 3.5f);
    CHECK(OriginOf(on[j[6]]).z < top.z - 3.5f);

    // Its control pulled up past both halves' reach: the held joint stops
    // where they are taut, under it.
    held.hold(held.inner[0], Channel::Translation, top + Vector3f{15, 0, 40});
    const std::vector<Matrix44f> drawn = held.frames(true);
    const f32 rise = std::sqrt(20.0f * 20.0f - 15.0f * 15.0f);
    CHECK(Distance(OriginOf(drawn[j[4]]), top + Vector3f{15, 0, rise}) < 1e-3f);
}

TEST_CASE("wem a Rope stage is read back a Rope, and the export's bake writes its chain",
          "[wem][anim][stages][ik][rope]") {
    Held held(9, 2, 0.0f, StageKind::RopeIk);
    held.stage().up = Vector3f{0, 1, 0};
    const std::vector<u8> bytes = Writer().write(held.document);
    const std::optional<Document> read = Parser().parse(std::span<const u8>(bytes.data(), bytes.size()));
    REQUIRE(read.has_value());
    REQUIRE(read->models[0].poseStages.size() == 1u);
    CHECK(read->models[0].poseStages[0].kind == StageKind::RopeIk);
    CHECK(read->models[0].poseStages[0].holds == held.stage().holds);
    CHECK(Distance(read->models[0].poseStages[0].up, Vector3f{0, 1, 0}) < 1e-6f);

    const Vector3f top = OriginOf(held.frames(false)[held.joints[0]]);
    held.hold(held.goal, Channel::Translation, top + Vector3f{28, 0, 0});
    held.hold(held.inner[0], Channel::Translation, top + Vector3f{14, -5, 2});
    held.stage().restWeight = 1.0f;
    const std::vector<Matrix44f> staged = held.frames(true);
    Diagnostics report;
    BakeStages(held.document, ProfileId::Wc3Reforged, nullptr, report);
    REQUIRE(held.document.models[0].poseStages.empty());
    const std::vector<Matrix44f> baked = held.frames(false);
    for (const u32 joint : held.joints)
        CHECK(Distance(OriginOf(baked[joint]), OriginOf(staged[joint])) < 0.02f);
}

// ---- A rope that stretches or springs (EDIT_MODE_IK_SOLVERS_DESIGN.md §17) -----------

namespace {

ChainSolve StretchRope(std::span<const Vector3f> press, u32 held, const Vector3f& control, const Vector3f& goal,
                       f32 stretch) {
    RopeSetup setup;
    setup.held = held;
    setup.control = control;
    setup.stretch = stretch;
    IkGoal at;
    at.position = goal;
    at.holdOrientation = false;
    return SolveRope(press, setup, Quaternion{0, 0, 0, 1}, at);
}

/// Each bone of @p points against the same bone of @p press: the shortest
/// and the longest share.
std::pair<f32, f32> BoneShares(std::span<const Vector3f> points, std::span<const Vector3f> press) {
    f32 least = 1e9f;
    f32 most = 0.0f;
    for (std::size_t i = 0; i + 1 < press.size(); ++i) {
        const f32 share = Distance(points[i], points[i + 1]) / Distance(press[i], press[i + 1]);
        least = std::min(least, share);
        most = std::max(most, share);
    }
    return {least, most};
}

/// A rope of @p press stepped for @p seconds at 60 a second, its controls
/// standing still, from the body it is handed.
void StepFor(ChainBody& body, std::span<const Vector3f> press, const RopeSetup& setup, const ChainSpring& spring,
             const Vector3f& goal, f32 seconds) {
    for (u32 step = 0; step < static_cast<u32>(std::lround(seconds * 60.0f)); ++step)
        StepRope(body, press, setup, spring, goal, 1.0f / 60.0f);
}

} // namespace

TEST_CASE("wem SolveRope with room to stretch lengthens each half by one share to reach past its length",
          "[wem][rigging][ik][rope][stretch]") {
    // Eight bones of 5 along y, each half 20 long.
    std::vector<Vector3f> press;
    for (u32 i = 0; i < 9; ++i)
        press.push_back(Vector3f{0, 5.0f * static_cast<f32>(i), 0});
    // Both halves drawn to 26 apart: every bone 6.5, the rope straight.
    const ChainSolve solve = StretchRope(press, 4, Vector3f{26, 0, 0}, Vector3f{52, 0, 0}, 1.5f);
    REQUIRE(solve.ok);
    CHECK(solve.reached);
    CHECK(solve.stretched);
    const auto [least, most] = BoneShares(solve.points, press);
    CHECK(std::fabs(least - 1.3f) < 1e-4f);
    CHECK(std::fabs(most - 1.3f) < 1e-4f);
    CHECK(Distance(solve.points[4], Vector3f{26, 0, 0}) < 1e-4f);
    CHECK(Distance(solve.points[8], Vector3f{52, 0, 0}) < 1e-4f);
    CHECK(OffStraight(solve.points, 0, 8) < 1e-4f);
    // The turns lay each bone along its new place.
    Quaternion carried{0, 0, 0, 1};
    for (std::size_t i = 0; i + 1 < press.size(); ++i) {
        carried = (solve.deltas[i] * carried).normalized();
        const Vector3f had = Rotate(carried, press[i + 1] - press[i]).normalized();
        CHECK(Distance(had, (solve.points[i + 1] - solve.points[i]).normalized()) < 1e-4f);
    }

    // One half taut and the other slack: the taut one alone grows.
    const ChainSolve half = StretchRope(press, 4, Vector3f{24, 0, 0}, Vector3f{34, 0, 0}, 1.5f);
    REQUIRE(half.ok);
    CHECK(half.reached);
    for (std::size_t i = 0; i < 4; ++i)
        CHECK(std::fabs(Distance(half.points[i], half.points[i + 1]) - 6.0f) < 1e-4f);
    for (std::size_t i = 4; i < 8; ++i)
        CHECK(std::fabs(Distance(half.points[i], half.points[i + 1]) - 5.0f) < 1e-3f);

    // Past its most: half again as long and no longer, the tip short.
    const ChainSolve far = StretchRope(press, 4, Vector3f{50, 0, 0}, Vector3f{100, 0, 0}, 1.5f);
    REQUIRE(far.ok);
    CHECK_FALSE(far.reached);
    CHECK(BoneShares(far.points, press).second < 1.5f + 1e-4f);
    CHECK(Distance(far.points[8], Vector3f{60, 0, 0}) < 1e-3f);

    // Within its reach it hangs as a rope that never stretches.
    const ChainSolve slack = StretchRope(press, 4, Vector3f{10, -6, 0}, Vector3f{24, 0, 0}, 1.5f);
    const ChainSolve rigid = StretchRope(press, 4, Vector3f{10, -6, 0}, Vector3f{24, 0, 0}, 1.0f);
    REQUIRE(slack.ok);
    REQUIRE(rigid.ok);
    CHECK_FALSE(slack.stretched);
    for (std::size_t i = 0; i < press.size(); ++i)
        CHECK(Distance(slack.points[i], rigid.points[i]) < 1e-6f);
}

TEST_CASE("wem StepRope keeps a rope with no weight where it was laid, and settles a stiff one under its weight "
          "into the hang SolveRope gives",
          "[wem][rigging][ik][rope][spring]") {
    const std::vector<Vector3f> press = StraightPress(kRopeBones);
    RopeSetup setup;
    setup.held = kRopeHeld;
    setup.control = Vector3f{10, 0, -6};
    setup.stretch = 1.5f;
    const Vector3f goal{22, 0, 2};
    const ChainSolve hung = HangRope(press, kRopeHeld, setup.control, goal);
    REQUIRE(hung.ok);

    // A fresh body starts as the solve lays it, and with nothing pulling it
    // down nor anything moving, stays.
    ChainSpring floating;
    floating.gravity = 0.0f;
    ChainBody body;
    StepRope(body, press, setup, floating, goal, 1.0f / 60.0f);
    REQUIRE(body.position.size() == press.size());
    for (std::size_t i = 0; i < press.size(); ++i)
        CHECK(Distance(body.position[i], hung.points[i]) < 1e-5f);
    StepFor(body, press, setup, floating, goal, 1.0f);
    for (std::size_t i = 0; i < press.size(); ++i)
        CHECK(Distance(body.position[i], hung.points[i]) < 1e-4f);

    // A stiff rope under a game's weight sinks by its stretch alone, and
    // comes to rest in the hang its bones make.
    ChainSpring stiff;
    stiff.stiffness = 1.0f;
    stiff.damping = 0.5f;
    stiff.gravity = 540.0f;
    StepFor(body, press, setup, stiff, goal, 4.0f);
    f32 apart = 0.0f;
    for (std::size_t i = 0; i < press.size(); ++i)
        apart = std::max(apart, Distance(body.position[i], hung.points[i]));
    const auto [least, most] = BoneShares(body.position, press);
    WARN("A stiff rope settles within " << apart << " of the hang; its bones " << least << " to " << most);
    CHECK(apart < 0.01f * 30.0f);
    CHECK(least > 1.0f - 1e-4f);
    CHECK(most < 1.01f);
    CHECK(Distance(body.position[kRopeHeld], setup.control) < 1e-4f);
    CHECK(Distance(body.position.back(), goal) < 1e-4f);
}

TEST_CASE("wem StepRope stretches a soft rope under its weight, never past its most, and its damping settles a "
          "swing",
          "[wem][rigging][ik][rope][spring]") {
    const std::vector<Vector3f> press = SnakePoints(9, 5.0f, 0.0f, true);
    RopeSetup setup;
    setup.held = 4;
    setup.control = Vector3f{15, 0, -4};
    setup.stretch = 1.25f;
    const Vector3f goal{30, 0, 0};

    // Soft and heavy: it sags below the hang, its bones grow, and the most
    // holds them.
    ChainSpring soft;
    soft.stiffness = 0.0f;
    soft.damping = 0.6f;
    soft.gravity = 2000.0f;
    ChainBody body;
    StepFor(body, press, setup, soft, goal, 3.0f);
    const ChainSolve hung = HangRope(press, 4, setup.control, goal);
    const auto [least, most] = BoneShares(body.position, press);
    WARN("A soft rope's bones run " << least << " to " << most << "; its lowest at " << body.position[2].z
                                    << " against the hang's " << hung.points[2].z);
    CHECK(least > 1.0f - 1e-4f);
    CHECK(most > 1.05f);
    CHECK(most < 1.25f + 1e-3f);
    CHECK(body.position[2].z < hung.points[2].z - 0.5f);

    // Its middle pulled aside at once and held there: the joints between
    // swing past where they come to rest, and back, the fewer times the more
    // it is damped.
    const auto swings = [&](f32 damping) {
        ChainSpring spring;
        spring.stiffness = 0.5f;
        spring.damping = damping;
        spring.gravity = 540.0f;
        ChainBody swung;
        StepFor(swung, press, setup, spring, goal, 2.0f);
        RopeSetup aside = setup;
        aside.control = setup.control + Vector3f{0, 8, 0};
        std::vector<f32> across;
        for (u32 step = 0; step < 240; ++step) {
            StepRope(swung, press, aside, spring, goal, 1.0f / 60.0f);
            across.push_back(swung.position[2].y);
        }
        u32 crossings = 0;
        f32 rest = 0.0f;
        for (std::size_t k = across.size() / 2; k < across.size(); ++k)
            rest += across[k] / static_cast<f32>(across.size() - across.size() / 2);
        for (std::size_t k = 1; k < across.size(); ++k)
            if ((across[k - 1] - rest) * (across[k] - rest) < 0.0f && std::fabs(across[k - 1] - rest) > 0.05f)
                ++crossings;
        return crossings;
    };
    const u32 loose = swings(0.05f);
    const u32 damped = swings(0.95f);
    WARN("Pulled aside, a lightly damped rope swings past its rest " << loose << " times, a heavily damped one "
                                                                   << damped);
    CHECK(loose >= 3u);
    CHECK(damped <= 1u);
}

TEST_CASE("wem a Rope takes as many joints as it is given, and hangs and springs two hundred",
          "[wem][rigging][ik][rope][spring]") {
    CHECK(IkTraitsOf(StageKind::RopeIk)->maxJoints == 0xFFFFFFFFu);
    Held held(120, 2, 0.0f, StageKind::RopeIk);
    CHECK(IkReady(held.document.models[0].nodes, held.stage()));
    CHECK(IkControlCountFor(StageKind::RopeIk, 120) == 2u);

    std::vector<Vector3f> press;
    for (u32 i = 0; i < 200; ++i)
        press.push_back(Vector3f{0.5f * static_cast<f32>(i), 0, 0});
    const f32 length = 0.5f * 199.0f;
    const Vector3f goal{0.7f * length, 0, 0};
    const Vector3f control{0.3f * length, 0, -0.2f * length};
    const ChainSolve solve = HangRope(press, 99, control, goal);
    REQUIRE(solve.ok);
    CHECK(solve.reached);
    CheckBones(solve, press);

    RopeSetup setup;
    setup.held = 99;
    setup.control = control;
    setup.stretch = 1.5f;
    ChainSpring spring;
    spring.gravity = 540.0f;
    ChainBody body;
    StepFor(body, press, setup, spring, goal, 2.0f);
    REQUIRE(body.position.size() == press.size());
    for (const Vector3f& point : body.position)
        CHECK(std::isfinite(point.x + point.y + point.z));
    const auto [least, most] = BoneShares(body.position, press);
    CHECK(least > 1.0f - 1e-3f);
    CHECK(most < 1.5f + 1e-3f);
    CHECK(Distance(body.position.back(), goal) < 1e-3f);
}

TEST_CASE("wem a Rope stage that stretches reaches a goal past its length, and the export's bake keeps it",
          "[wem][anim][stages][ik][rope][stretch]") {
    Held held(9, 2, 0.0f, StageKind::RopeIk);
    const std::vector<u32>& j = held.joints;
    const Vector3f top = OriginOf(held.frames(false)[j[0]]);
    held.hold(held.goal, Channel::Translation, top + Vector3f{52, 0, 0});
    held.hold(held.inner[0], Channel::Translation, top + Vector3f{26, 0, 0});
    held.stage().restWeight = 1.0f;

    // Rigid, its tip stops at its length.
    const std::vector<Matrix44f> rigid = held.frames(true);
    CHECK(Distance(OriginOf(rigid[j[8]]), top + Vector3f{40, 0, 0}) < 1e-3f);

    held.stage().give.mode = IkGive::Stretch;
    held.stage().give.stretchMost = 1.5f;
    const std::vector<Matrix44f> drawn = held.frames(true);
    CHECK(Distance(OriginOf(drawn[j[0]]), top) < 1e-5f);
    CHECK(Distance(OriginOf(drawn[j[4]]), top + Vector3f{26, 0, 0}) < 1e-3f);
    CHECK(Distance(OriginOf(drawn[j[8]]), top + Vector3f{52, 0, 0}) < 1e-3f);
    for (std::size_t i = 0; i + 1 < j.size(); ++i)
        CHECK(std::fabs(Distance(OriginOf(drawn[j[i]]), OriginOf(drawn[j[i + 1]])) - 6.5f) < 1e-3f);

    // Half on: halfway between where its bones keep their length and where
    // they grew.
    held.stage().restWeight = 0.5f;
    const std::vector<Matrix44f> half = held.frames(true);
    const f32 tip = Distance(OriginOf(half[j[8]]), top);
    CHECK(tip > 40.0f + 1.0f);
    CHECK(tip < 52.0f - 1.0f);

    held.stage().restWeight = 1.0f;
    Diagnostics report;
    BakeStages(held.document, ProfileId::Wc3Reforged, nullptr, report);
    REQUIRE(held.document.models[0].poseStages.empty());
    const std::vector<Matrix44f> baked = held.frames(false);
    for (const u32 joint : j)
        CHECK(Distance(OriginOf(baked[joint]), OriginOf(drawn[joint])) < 0.02f);
}

TEST_CASE("wem a Rope stage that springs is stepped by the runner, its ends on its controls and its middle swinging "
          "after them",
          "[wem][anim][stages][ik][rope][spring]") {
    Held held(9, 2, 0.0f, StageKind::RopeIk);
    const std::vector<u32>& j = held.joints;
    const Vector3f top = OriginOf(held.frames(false)[j[0]]);
    held.hold(held.goal, Channel::Translation, top + Vector3f{30, 0, 0});
    held.hold(held.inner[0], Channel::Translation, top + Vector3f{15, 0, -6});
    PoseStage& stage = held.stage();
    stage.restWeight = 1.0f;
    stage.give.mode = IkGive::Spring;
    stage.give.stiffness = 0.5f;
    stage.give.damping = 0.3f;
    CHECK(IsSteppedStage(stage));
    CHECK(StretchesBones(stage));

    const Animator animator(held.document, 0);
    StageRunner runner(held.document, 0);
    const auto at = [&](f32 seconds) {
        Mix mix;
        mix.plays.push_back(Play{0, seconds, 1.0f, true});
        Pose pose;
        animator.evaluate(mix, pose);
        runner.run(animator, mix, pose, seconds, 0.0f, nullptr);
        return pose.frame;
    };
    // From the hang the solve gives, the rope sinks under its weight and its
    // joints come to rest: each step moves them less.
    std::vector<f32> moved;
    std::vector<Matrix44f> last = at(0.0f);
    for (u32 k = 1; k <= 120; ++k) {
        const std::vector<Matrix44f> now = at(static_cast<f32>(k) / 60.0f);
        f32 widest = 0.0f;
        for (const u32 joint : j)
            widest = std::max(widest, Distance(OriginOf(now[joint]), OriginOf(last[joint])));
        moved.push_back(widest);
        last = now;
    }
    CHECK(moved[5] > 1e-3f);
    CHECK(moved.back() < 0.1f * moved[5]);
    CHECK(Distance(OriginOf(last[j[0]]), top) < 1e-4f);
    CHECK(Distance(OriginOf(last[j[4]]), top + Vector3f{15, 0, -6}) < 1e-3f);
    CHECK(Distance(OriginOf(last[j[8]]), top + Vector3f{30, 0, 0}) < 1e-3f);
    for (std::size_t i = 0; i + 1 < j.size(); ++i) {
        const f32 bone = Distance(OriginOf(last[j[i]]), OriginOf(last[j[i + 1]]));
        CHECK(bone > 5.0f - 1e-3f);
        CHECK(bone < 5.0f * 1.5f + 1e-3f);
    }
    // Under its weight it hangs lower than the hang the solve gives.
    const std::vector<Matrix44f> solved = held.frames(true);
    CHECK(OriginOf(last[j[2]]).z < OriginOf(solved[j[2]]).z - 1e-2f);
}

TEST_CASE("wem a Rope's give and physics are read back, and a stage written as PSTG v7 reads a rigid Rope",
          "[wem][anim][stages][ik][rope]") {
    Held held(9, 2, 0.0f, StageKind::RopeIk);
    held.stage().give.mode = IkGive::Spring;
    held.stage().give.stretchMost = 1.25f;
    held.stage().give.stiffness = 0.75f;
    held.stage().give.damping = 0.125f;
    held.stage().give.gravity = 2.0f;
    CHECK(std::strcmp(ToString(IkGive::Spring), "spring") == 0);
    const std::vector<u8> bytes = Writer().write(held.document);
    const std::optional<Document> read = Parser().parse(std::span<const u8>(bytes.data(), bytes.size()));
    REQUIRE(read.has_value());
    const IkPhysics& rope = read->models[0].poseStages[0].give;
    CHECK(rope.mode == IkGive::Spring);
    CHECK(rope.stretchMost == 1.25f);
    CHECK(rope.stiffness == 0.75f);
    CHECK(rope.damping == 0.125f);
    CHECK(rope.gravity == 2.0f);

    const u8 spring[] = {static_cast<u8>(IkGive::Spring)};
    const std::vector<u8> old = OlderStageChunk(bytes, 7, kV8Tail, spring);
    const std::optional<Document> older = Parser().parse(std::span<const u8>(old.data(), old.size()));
    REQUIRE(older.has_value());
    CHECK(older->models[0].poseStages[0].kind == StageKind::RopeIk);
    CHECK(older->models[0].poseStages[0].give.mode == IkGive::Rigid);
    CHECK(older->models[0].poseStages[0].give.stretchMost == 1.5f);
}

// ---- Every IK kind's give (EDIT_MODE_IK_SOLVERS_DESIGN.md §19) ------------------------

namespace {

/// Whether two turns are one, to @p within.
bool SameTurn(const Quaternion& a, const Quaternion& b, f32 within) {
    const f32 same = std::fabs(a.x - b.x) + std::fabs(a.y - b.y) + std::fabs(a.z - b.z) + std::fabs(a.w - b.w);
    const f32 flipped = std::fabs(a.x + b.x) + std::fabs(a.y + b.y) + std::fabs(a.z + b.z) + std::fabs(a.w + b.w);
    return std::min(same, flipped) < within;
}

/// @p node's translation keyed at @p from at 0 and @p to at @p at seconds.
void Swing(Held& held, u32 node, const Vector3f& from, const Vector3f& to, f32 at) {
    held.hold(node, Channel::Translation, from);
    const Model& model = held.document.models[0];
    for (const AnimChannel& channel : model.animChannels.channels)
        if (channel.target.kind == TrackTarget::Kind::Node && channel.target.node == node &&
            channel.target.channel == Channel::Translation)
            for (SubTrack& track : held.document.clips[0].containers[0].subTracks)
                if (track.channel == channel.id) {
                    track.times.push_back(at);
                    Append(track.values, to);
                }
}

/// @p held's stage run by one runner from the start to @p seconds, 60 a
/// second: each frame's pose.
std::vector<std::vector<Matrix44f>> Played(const Held& held, f32 seconds) {
    const Animator animator(held.document, 0);
    StageRunner runner(held.document, 0);
    std::vector<std::vector<Matrix44f>> out;
    for (u32 k = 0; k <= static_cast<u32>(std::lround(seconds * 60.0f)); ++k) {
        const f32 at = static_cast<f32>(k) / 60.0f;
        Mix mix;
        mix.plays.push_back(Play{0, at, 1.0f, false});
        Pose pose;
        animator.evaluate(mix, pose);
        runner.run(animator, mix, pose, at, 0.0f, nullptr);
        out.push_back(pose.frame);
    }
    return out;
}

} // namespace

TEST_CASE("wem SolveLimb with room to stretch grows both bones by one share onto a goal past its reach, its turns "
          "a rigid limb's",
          "[wem][rigging][ik][give][stretch]") {
    LimbPress press;
    press.upper = Vector3f{0, 0, 0};
    press.lower = Vector3f{6, 0, 8};
    press.end = Vector3f{12, 0, 0};
    LimbSetup setup;
    setup.hinge = Vector3f{0, 1, 0};
    IkGoal goal;
    goal.position = Vector3f{30, 0, 0};
    goal.holdOrientation = false;
    const LimbSolve rigid = SolveLimb(press, setup, goal);
    setup.stretch = 2.0f;
    const LimbSolve grown = SolveLimb(press, setup, goal);
    REQUIRE(rigid.ok);
    REQUIRE(grown.ok);
    CHECK_FALSE(rigid.reached);
    CHECK(rigid.grow == 1.0f);
    CHECK(grown.reached);
    CHECK(Distance(grown.end, goal.position) < 1e-4f);
    const f32 upper = Distance(grown.lower, press.upper) / 10.0f;
    const f32 lower = Distance(grown.end, grown.lower) / 10.0f;
    CHECK(std::fabs(upper - lower) < 1e-5f);
    CHECK(std::fabs(upper - grown.grow) < 1e-5f);
    CHECK(grown.grow > 1.45f);
    CHECK(std::memcmp(&grown.upperDelta, &rigid.upperDelta, sizeof(Quaternion)) == 0);
    CHECK(std::memcmp(&grown.lowerDelta, &rigid.lowerDelta, sizeof(Quaternion)) == 0);

    // At its most: the rigid shape a fifth longer, short of the goal.
    setup.stretch = 1.2f;
    const LimbSolve capped = SolveLimb(press, setup, goal);
    CHECK_FALSE(capped.reached);
    CHECK(std::fabs(capped.grow - 1.2f) < 1e-6f);
    CHECK(Distance(capped.end, rigid.end * 1.2f) < 1e-4f);

    // Within its reach it bends as a rigid limb does.
    goal.position = Vector3f{14, 0, 0};
    setup.stretch = 2.0f;
    const LimbSolve near = SolveLimb(press, setup, goal);
    setup.stretch = 1.0f;
    const LimbSolve rigidNear = SolveLimb(press, setup, goal);
    CHECK(near.grow == 1.0f);
    CHECK(Distance(near.end, rigidNear.end) < 1e-6f);
    CHECK(Distance(near.lower, rigidNear.lower) < 1e-6f);
}

TEST_CASE("wem SolveBend with room to stretch grows every bone by one share onto a goal past its reach",
          "[wem][rigging][ik][give][stretch]") {
    const f32 lengths[] = {5, 5, 4, 3};
    const f32 turns[] = {15, 30, -20};
    const std::vector<Vector3f> press = PlanarChain(lengths, turns);
    const f32 total = LengthOf(press);
    const Vector3f toward = Vector3f{0, 0.3f, -1}.normalized();
    IkGoal goal;
    goal.position = toward * (1.3f * total);
    goal.holdOrientation = false;
    BendSetup setup = Profile(turns, Vector3f{0, 1, 0});
    const ChainSolve rigid = SolveBend(press, setup, Quaternion{0, 0, 0, 1}, goal);
    setup.stretch = 1.5f;
    const ChainSolve grown = SolveBend(press, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(rigid.ok);
    REQUIRE(grown.ok);
    CHECK_FALSE(rigid.reached);
    CHECK_FALSE(rigid.stretched);
    CHECK(grown.reached);
    CHECK(grown.stretched);
    CHECK(Distance(grown.points.back(), goal.position) < 1e-4f);
    const auto [least, most] = BoneShares(grown.points, press);
    CHECK(most - least < 1e-4f);
    CHECK(least > 1.25f);
    for (std::size_t i = 0; i < rigid.deltas.size(); ++i)
        CHECK(SameTurn(grown.deltas[i], rigid.deltas[i], 1e-5f));

    goal.position = toward * (0.8f * total);
    const ChainSolve within = SolveBend(press, setup, Quaternion{0, 0, 0, 1}, goal);
    setup.stretch = 1.0f;
    const ChainSolve rigidWithin = SolveBend(press, setup, Quaternion{0, 0, 0, 1}, goal);
    CHECK_FALSE(within.stretched);
    for (std::size_t i = 0; i < press.size(); ++i)
        CHECK(Distance(within.points[i], rigidWithin.points[i]) < 1e-6f);
}

TEST_CASE("wem SolveNChain with room to stretch grows a span whose control stands past its reach, all its bones by "
          "one share",
          "[wem][rigging][ik][give][stretch]") {
    // Eight bones of 5 along x, the fifth joint held: two spans of 20.
    const std::vector<Vector3f> press = SnakePoints(9, 5.0f, 0.0f, false);
    IkGoal goal;
    NChainSetup setup = SetupOn(press, 1, goal);
    REQUIRE(setup.held == std::vector<u32>{4});
    setup.controls[0] = Vector3f{26, 0, 0};
    goal.position = Vector3f{38, 6, 0};
    setup.stretch = 1.5f;
    const ChainSolve solve = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(solve.ok);
    CHECK(solve.stretched);
    CHECK(solve.reached);
    CHECK(Distance(solve.points[4], Vector3f{26, 0, 0}) < 1e-4f);
    CHECK(Distance(solve.points[8], goal.position) < 1e-4f);
    for (std::size_t i = 0; i < 4; ++i)
        CHECK(std::fabs(Distance(solve.points[i], solve.points[i + 1]) - 6.5f) < 1e-4f);
    for (std::size_t i = 4; i < 8; ++i)
        CHECK(std::fabs(Distance(solve.points[i], solve.points[i + 1]) - 5.0f) < 1e-4f);
    CHECK(OffStraight(solve.points, 0, 4) < 1e-4f);

    // Past its most a span stops short, straight toward its control, and the
    // next starts where it ends.
    setup.controls[0] = Vector3f{40, 0, 0};
    goal.position = Vector3f{60, 0, 0};
    const ChainSolve far = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(far.ok);
    CHECK_FALSE(far.reached);
    CHECK(Distance(far.points[4], Vector3f{30, 0, 0}) < 1e-3f);
    CHECK(Distance(far.points[8], Vector3f{60, 0, 0}) < 1e-3f);

    setup.stretch = 1.0f;
    const ChainSolve rigid = SolveNChain(press, setup, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(rigid.ok);
    CHECK_FALSE(rigid.stretched);
    for (std::size_t i = 0; i + 1 < press.size(); ++i)
        CHECK(std::fabs(Distance(rigid.points[i], rigid.points[i + 1]) - 5.0f) < 1e-4f);
}

TEST_CASE("wem SolveSpline with room to stretch grows every bone by one share to reach the end of a longer curve",
          "[wem][rigging][ik][give][stretch]") {
    const std::vector<Vector3f> press = SnakePoints(7, 5.0f, 0.0f, false);
    const std::vector<Vector3f> controls = {Vector3f{12, 6, 0}, Vector3f{24, -6, 0}};
    IkGoal goal;
    goal.position = Vector3f{36, 0, 0};
    goal.holdOrientation = false;
    const ChainSolve rigid = SolveSpline(press, controls, Quaternion{0, 0, 0, 1}, goal);
    const ChainSolve grown = SolveSpline(press, controls, Quaternion{0, 0, 0, 1}, goal, 1.5f);
    REQUIRE(rigid.ok);
    REQUIRE(grown.ok);
    CHECK_FALSE(rigid.reached);
    CHECK(grown.reached);
    CHECK(grown.stretched);
    CHECK(Distance(grown.points.back(), goal.position) < 1e-3f);
    const auto [least, most] = BoneShares(grown.points, press);
    CHECK(most - least < 1e-4f);
    CHECK(least > 1.2f);
    const std::vector<Vector3f> curve = SplineCurve(KnotsOf(press, controls, goal.position));
    for (const Vector3f& point : grown.points)
        CHECK(OffLine(point, curve) < 1e-3f);

    // A shorter curve: the tip runs on past it, as a rigid chain's does.
    const std::vector<Vector3f> close = {Vector3f{7, 2, 0}, Vector3f{14, -2, 0}};
    goal.position = Vector3f{20, 0, 0};
    const ChainSolve past = SolveSpline(press, close, Quaternion{0, 0, 0, 1}, goal, 1.5f);
    const ChainSolve rigidPast = SolveSpline(press, close, Quaternion{0, 0, 0, 1}, goal);
    REQUIRE(past.ok);
    CHECK_FALSE(past.stretched);
    for (std::size_t i = 0; i < press.size(); ++i)
        CHECK(Distance(past.points[i], rigidPast.points[i]) < 1e-6f);
}

TEST_CASE("wem SolveAim with room to stretch grows the bones above the End as its target moves farther off than it "
          "rests",
          "[wem][rigging][ik][give][stretch]") {
    // A neck of two bones up z, the head looking along +x, its target 10 out.
    const std::vector<Vector3f> press = {Vector3f{0, 0, 0}, Vector3f{0, 0, 4}, Vector3f{0, 0, 8}};
    AimSetup setup;
    setup.sight = Vector3f{1, 0, 0};
    setup.reach = 10.0f;
    setup.stretch = 1.5f;
    const ChainSolve rest = SolveAim(press, setup, Vector3f{10, 0, 8});
    REQUIRE(rest.ok);
    CHECK_FALSE(rest.stretched);
    for (std::size_t i = 0; i < press.size(); ++i)
        CHECK(Distance(rest.points[i], press[i]) < 1e-6f);

    // 1.2 times as far: 1.2 times as long, and the sight on the target.
    const ChainSolve some = SolveAim(press, setup, Vector3f{12, 0, 8});
    REQUIRE(some.ok);
    CHECK(some.stretched);
    CHECK(std::fabs(Distance(some.points[0], some.points[1]) - 4.8f) < 1e-4f);
    CHECK(std::fabs(Distance(some.points[1], some.points[2]) - 4.8f) < 1e-4f);
    Quaternion carried{0, 0, 0, 1};
    for (const Quaternion& delta : some.deltas)
        carried = (delta * carried).normalized();
    carried = (some.endDelta * carried).normalized();
    CHECK(AngleBetween(Rotate(carried, setup.sight), Vector3f{12, 0, 8} - some.points.back()) < 0.01f);

    // Twice as far: half again as long, no longer.
    const ChainSolve far = SolveAim(press, setup, Vector3f{20, 0, 8});
    CHECK(std::fabs(Distance(far.points[1], far.points[2]) - 6.0f) < 1e-4f);

    setup.stretch = 1.0f;
    CHECK_FALSE(SolveAim(press, setup, Vector3f{20, 0, 8}).stretched);
    setup.stretch = 1.5f;
    const Vector3f head[] = {press.back()};
    CHECK_FALSE(SolveAim(head, setup, Vector3f{20, 0, 8}).stretched);
}

TEST_CASE("wem StepShape holds a chain with no weight on its shape, swings it after its shape, and settles it there",
          "[wem][rigging][ik][give][spring]") {
    // Three bones of 5 along x, its top and tip pinned.
    const std::vector<Vector3f> straight = {Vector3f{0, 0, 0}, Vector3f{5, 0, 0}, Vector3f{10, 0, 0},
                                            Vector3f{15, 0, 0}};
    ShapeHold hold;
    hold.lengths = {5, 5, 5};
    hold.longest = {7.5f, 7.5f, 7.5f};
    hold.pins = {3};
    ChainSpring spring;
    spring.stiffness = 0.5f;
    spring.damping = 0.2f;
    ChainBody body;
    StepShape(body, straight, hold, spring, 1.0f / 60.0f);
    for (u32 k = 0; k < 60; ++k)
        StepShape(body, straight, hold, spring, 1.0f / 60.0f);
    for (std::size_t i = 0; i < straight.size(); ++i)
        CHECK(Distance(body.position[i], straight[i]) < 1e-5f);

    // Its middle raised 2: it lags, passes, and settles there.
    const std::vector<Vector3f> raised = {Vector3f{0, 0, 0}, Vector3f{5, 0, 2}, Vector3f{10, 0, 2},
                                          Vector3f{15, 0, 0}};
    const auto crossings = [&](f32 stiffness) {
        ChainBody swung;
        ChainSpring soft = spring;
        soft.stiffness = stiffness;
        StepShape(swung, straight, hold, soft, 1.0f / 60.0f);
        u32 crossed = 0;
        f32 first = 0.0f;
        f32 was = -2.0f;
        for (u32 k = 0; k < 60; ++k) {
            StepShape(swung, raised, hold, soft, 1.0f / 60.0f);
            const f32 off = swung.position[1].z - 2.0f;
            if (k == 0)
                first = off;
            if ((off > 0.0f) != (was > 0.0f))
                ++crossed;
            was = off;
            CHECK(Distance(swung.position[0], raised[0]) < 1e-6f);
            CHECK(Distance(swung.position[3], raised[3]) < 1e-6f);
        }
        CHECK(first < -0.1f);
        return crossed;
    };
    const u32 slow = crossings(0.25f);
    const u32 fast = crossings(0.5f);
    CHECK(slow >= 2u);
    CHECK(fast >= 2u * slow);
    spring.damping = 0.6f;
    for (u32 k = 0; k < 180; ++k)
        StepShape(body, raised, hold, spring, 1.0f / 60.0f);
    for (std::size_t i = 0; i < raised.size(); ++i)
        CHECK(Distance(body.position[i], raised[i]) < 1e-4f);

    // Under its weight its free points hang below their places by the pull
    // over the spring.
    spring.stiffness = 0.0f;
    spring.damping = 0.9f;
    spring.gravity = 100.0f;
    for (u32 k = 0; k < 300; ++k)
        StepShape(body, straight, hold, spring, 1.0f / 60.0f);
    const f32 sag = 100.0f / std::pow(2.0f * 3.14159265f, 2.0f);
    CHECK(std::fabs(body.position[1].z + sag) < 1e-3f);
    CHECK(std::fabs(body.position[2].z + sag) < 1e-3f);
    CHECK(Distance(body.position[0], straight[0]) < 1e-6f);

    // No bone past its longest, however far its shape pulls.
    std::vector<Vector3f> pulled = straight;
    pulled[1] = Vector3f{5, 0, 20};
    spring.gravity = 0.0f;
    for (u32 k = 0; k < 120; ++k)
        StepShape(body, pulled, hold, spring, 1.0f / 60.0f);
    for (std::size_t i = 0; i + 1 < pulled.size(); ++i) {
        const f32 bone = Distance(body.position[i], body.position[i + 1]);
        CHECK(bone > 5.0f - 1e-3f);
        CHECK(bone < 7.5f + 1e-3f);
    }
}

TEST_CASE("wem a Limb stage that stretches reaches a goal past its length, a Hock's leg whole, and the export's "
          "bake keeps it",
          "[wem][anim][stages][ik][give][stretch]") {
    for (const bool threeJoint : {false, true}) {
        Leg leg(threeJoint);
        INFO((threeJoint ? "three-joint leg" : "two bones"));
        leg.stage().restWeight = 1.0f;
        // 30 below the hip; the leg is 20.4 long.
        const Vector3f below{0, 0, -10};
        leg.hold(leg.goal, Channel::Translation, below);
        const std::vector<Matrix44f> rest = leg.frames(0.3f, false);
        const std::vector<Matrix44f> rigid = leg.frames(0.3f, true);
        CHECK(Distance(OriginOf(rigid[leg.ankle]), below) > 9.0f);

        leg.stage().give.mode = IkGive::Stretch;
        leg.stage().give.stretchMost = 2.0f;
        const std::vector<Matrix44f> drawn = leg.frames(0.3f, true);
        CHECK(Distance(OriginOf(drawn[leg.ankle]), below) < 1e-3f);
        CHECK(Distance(OriginOf(drawn[leg.hip]), OriginOf(rest[leg.hip])) < 1e-5f);
        std::vector<u32> chain{leg.hip, leg.knee};
        if (threeJoint)
            chain.push_back(leg.hock);
        chain.push_back(leg.ankle);
        const f32 share = Distance(OriginOf(drawn[leg.hip]), OriginOf(drawn[leg.knee])) /
                          Distance(OriginOf(rest[leg.hip]), OriginOf(rest[leg.knee]));
        CHECK(share > 1.4f);
        for (std::size_t k = 1; k + 1 < chain.size(); ++k)
            CHECK(std::fabs(Distance(OriginOf(drawn[chain[k]]), OriginOf(drawn[chain[k + 1]])) /
                                Distance(OriginOf(rest[chain[k]]), OriginOf(rest[chain[k + 1]])) -
                            share) < 1e-3f);
        const std::vector<u32> written = IkWrittenNodes(leg.document.models[0].nodes, leg.stage());
        CHECK(written.size() == chain.size());

        Diagnostics report;
        BakeStages(leg.document, ProfileId::Wc3Reforged, nullptr, report);
        REQUIRE(leg.document.models[0].poseStages.empty());
        const std::vector<Matrix44f> baked = leg.frames(0.3f, false);
        for (const u32 joint : chain)
            CHECK(Distance(OriginOf(baked[joint]), OriginOf(drawn[joint])) < 0.02f);
    }
}

TEST_CASE("wem a Limb stage that stretches at half weight turns each joint by half its solve's turn, as a rigid one "
          "does, and grows each bone by half its share, on a pivot rig",
          "[wem][anim][stages][ik][give][stretch]") {
    // Half of @p q's turn: the rotation halfway from none to it.
    const auto half = [](const Quaternion& q) {
        const Quaternion r = q.w < 0.0f ? Quaternion{-q.x, -q.y, -q.z, -q.w} : q;
        return Quaternion{r.x, r.y, r.z, r.w + 1.0f}.normalized();
    };
    for (const bool threeJoint : {false, true}) {
        Leg leg(threeJoint);
        INFO((threeJoint ? "three-joint leg" : "two bones"));
        // 29.2 from the hip, off to its side; the leg is 20.4 long.
        leg.hold(leg.goal, Channel::Translation, Vector3f{15, 0, -5});
        leg.stage().give.mode = IkGive::Stretch;
        leg.stage().give.stretchMost = 2.0f;
        const NodeTree& tree = leg.document.models[0].nodes;
        const std::vector<Matrix44f> was = leg.frames(0.3f, false);
        const IkTurns turns = SolveIk(tree, was, leg.stage(), IkAskAt(tree, was, leg.stage()));
        REQUIRE(turns.ok);
        REQUIRE(turns.places.size() == 3);

        leg.stage().restWeight = 0.5f;
        const std::vector<Matrix44f> drawn = leg.frames(0.3f, true);
        const std::vector<u32>& driven = leg.stage().driven;
        Quaternion carried{0, 0, 0, 1};
        for (std::size_t j = 0; j < driven.size(); ++j) {
            carried = (half(turns.deltas[j]) * carried).normalized();
            const Quaternion wanted = (carried * FromMatrix(was[driven[j]]).rotation.normalized()).normalized();
            CHECK(Apart(FromMatrix(drawn[driven[j]]).rotation, wanted) < 0.05f);
        }
        for (std::size_t j = 1; j < driven.size(); ++j) {
            const f32 had = Distance(OriginOf(was[driven[j]]), OriginOf(was[driven[j - 1]]));
            const f32 share = Distance(turns.places[j], turns.places[j - 1]) / had;
            CHECK(share > 1.2f);
            const f32 now = Distance(OriginOf(drawn[driven[j]]), OriginOf(drawn[driven[j - 1]])) / had;
            CHECK(std::fabs(now - (1.0f + (share - 1.0f) * 0.5f)) < 1e-3f);
        }
    }
}

TEST_CASE("wem a Chain stage that springs is stepped by the runner, its ends on their places and its joints "
          "sinking under their weight onto a rest",
          "[wem][anim][stages][ik][give][spring]") {
    Held held(7, 1, 0.0f, StageKind::ChainIk);
    const std::vector<u32>& j = held.joints;
    const Vector3f top = OriginOf(held.frames(false)[j[0]]);
    held.hold(held.goal, Channel::Translation, top + Vector3f{22, 10, 0});
    PoseStage& stage = held.stage();
    stage.restWeight = 1.0f;
    stage.give.mode = IkGive::Spring;
    stage.give.stiffness = 0.25f;
    stage.give.damping = 0.5f;
    CHECK(IsSteppedStage(stage));
    const std::vector<Matrix44f> shape = held.frames(true);
    const std::vector<std::vector<Matrix44f>> played = Played(held, 3.0f);
    std::vector<f32> moved;
    for (std::size_t k = 1; k < played.size(); ++k) {
        f32 widest = 0.0f;
        for (const u32 joint : j)
            widest = std::max(widest, Distance(OriginOf(played[k][joint]), OriginOf(played[k - 1][joint])));
        moved.push_back(widest);
    }
    CHECK(moved[5] > 1e-2f);
    CHECK(moved.back() < 1e-3f * moved[5] + 1e-6f);
    const std::vector<Matrix44f>& last = played.back();
    CHECK(Distance(OriginOf(last[j[0]]), top) < 1e-4f);
    CHECK(Distance(OriginOf(last[j[6]]), top + Vector3f{22, 10, 0}) < 1e-3f);
    f32 sank = 0.0f;
    for (std::size_t i = 1; i + 1 < j.size(); ++i)
        sank += OriginOf(shape[j[i]]).z - OriginOf(last[j[i]]).z;
    CHECK(sank > 0.5f);
    for (std::size_t i = 0; i + 1 < j.size(); ++i) {
        const f32 bone = Distance(OriginOf(last[j[i]]), OriginOf(last[j[i + 1]]));
        CHECK(bone > 5.0f - 1e-3f);
        CHECK(bone < 5.0f * 1.5f + 1e-3f);
    }
}

TEST_CASE("wem an Aim stage that springs turns its head after its target, past it and back",
          "[wem][anim][stages][ik][give][spring]") {
    Held held(3, 1, 0.0f, StageKind::AimIk);
    const std::vector<u32>& j = held.joints;
    const Vector3f head = OriginOf(held.frames(false)[j[2]]);
    Swing(held, held.goal, head + Vector3f{10, 0, 0}, head + Vector3f{10, 6, 0}, 0.1f);
    PoseStage& stage = held.stage();
    stage.restWeight = 1.0f;
    stage.give.mode = IkGive::Spring;
    stage.give.stiffness = 0.25f;
    stage.give.damping = 0.6f;
    stage.give.gravity = 0.0f;
    const std::vector<std::vector<Matrix44f>> played = Played(held, 2.0f);
    const auto sightAt = [&](const std::vector<Matrix44f>& frames) { return IkSight(stage, frames[j[2]]); };
    const auto wantedAt = [&](const std::vector<Matrix44f>& frames) {
        return (head + Vector3f{10, 6, 0} - OriginOf(frames[j[2]])).normalized();
    };
    // Behind the target as it moves, then past it.
    CHECK(AngleBetween(sightAt(played[6]), wantedAt(played[6])) > 2.0f);
    f32 past = 0.0f;
    for (std::size_t k = 6; k < played.size(); ++k)
        past = std::max(past, sightAt(played[k]).y - wantedAt(played[k]).y);
    CHECK(past > 1e-3f);
    // Settled on it.
    CHECK(AngleBetween(sightAt(played.back()), wantedAt(played.back())) < 0.05f);
}

TEST_CASE("wem a Chain stage that springs keeps its top's turn at rest on its shape, and at half weight is laid "
          "halfway from the animation's pose to its body",
          "[wem][anim][stages][ik][give][spring]") {
    Held held(7, 1, 0.0f, StageKind::ChainIk);
    const std::vector<u32>& j = held.joints;
    const std::vector<Matrix44f> animated = held.frames(false);
    // 36.2 off; the chain is 30 long.
    const Vector3f goal = OriginOf(animated[j[0]]) + Vector3f{33, 15, 0};
    held.hold(held.goal, Channel::Translation, goal);
    PoseStage& stage = held.stage();
    stage.give.mode = IkGive::Spring;
    stage.give.gravity = 0.0f;
    stage.restWeight = 1.0f;
    const std::vector<Matrix44f> full = Played(held, 0.5f).back();
    stage.restWeight = 0.5f;
    const std::vector<Matrix44f> half = Played(held, 0.5f).back();
    CHECK(Distance(OriginOf(full[j[6]]), goal) < 1e-3f);
    const auto bone = [&](const std::vector<Matrix44f>& frames, std::size_t i) {
        return Distance(OriginOf(frames[j[i]]), OriginOf(frames[j[i + 1]]));
    };
    for (std::size_t i = 0; i + 1 < j.size(); ++i) {
        CHECK(bone(full, i) > 5.5f);
        CHECK(std::fabs(bone(half, i) - 0.5f * (bone(animated, i) + bone(full, i))) < 1e-3f);
    }
    const Quaternion a = FromMatrix(animated[j[0]]).rotation.normalized();
    Quaternion b = FromMatrix(full[j[0]]).rotation.normalized();
    if (a.dot(b) < 0.0f)
        b = Quaternion{-b.x, -b.y, -b.z, -b.w};
    CHECK(Apart(a, b) > 10.0f);
    const Quaternion midway = Quaternion{a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}.normalized();
    CHECK(Apart(FromMatrix(half[j[0]]).rotation, midway) < 0.05f);
}

TEST_CASE("wem a chain that springs under another that springs hangs from where that one swings, listed first or "
          "not",
          "[wem][anim][stages][ik][give][spring]") {
    for (const bool tailFirst : {true, false}) {
        INFO((tailFirst ? "the tail listed first" : "the neck listed first"));
        Held held(9, 2, 0.0f, StageKind::ChainIk);
        const std::vector<u32>& j = held.joints;
        const std::vector<Matrix44f> rest = held.frames(false);
        const Vector3f tip = OriginOf(rest[j[8]]);
        Model& model = held.document.models[0];
        // The tail: a Chain over the last five joints, its tip held where it
        // rests, sagging between.
        PoseStage tail = model.poseStages[0];
        tail.driven = {j[4], j[5], j[6], j[7], j[8]};
        tail.targets = {held.goal};
        tail.holds.clear();
        tail.restWeight = 1.0f;
        tail.give.mode = IkGive::Spring;
        tail.give.stiffness = 0.3f;
        tail.give.damping = 0.6f;
        // The neck: an Aim over the first four looking straight along them, its
        // target as far out as it rests, sinking under its weight.
        PoseStage neck = tail;
        neck.id = 2;
        neck.name = "neck";
        neck.kind = StageKind::AimIk;
        neck.driven = {j[0], j[1], j[2], j[3]};
        neck.targets = {held.inner.front()};
        neck.give.stiffness = 0.2f;
        model.poseStages = tailFirst ? std::vector<PoseStage>{tail, neck} : std::vector<PoseStage>{neck, tail};
        held.hold(held.goal, Channel::Translation, tip);
        const Vector3f end = OriginOf(rest[j[3]]);
        held.hold(held.inner.front(), Channel::Translation,
                  end + Vector3f{1, 0, 0} * Distance(OriginOf(rest[held.inner.front()]), end));

        const std::vector<std::vector<Matrix44f>> played = Played(held, 1.5f);
        CHECK(OriginOf(played.back()[j[3]]).z < OriginOf(rest[j[3]]).z - 1.0f);
        f32 worst = 0.0f;
        for (std::size_t k = 1; k < played.size(); ++k) {
            worst = std::max(worst, Distance(OriginOf(played[k][j[8]]), tip));
            for (std::size_t i = 4; i < 8; ++i) {
                const f32 bone = Distance(OriginOf(played[k][j[i]]), OriginOf(played[k][j[i + 1]]));
                CHECK(bone > 5.0f - 1e-3f);
                CHECK(bone < 7.5f + 1e-3f);
            }
        }
        CHECK(worst < 1e-2f);
    }
}

namespace {

/// A leg of three bones whose knee and hock turn against each other, its foot
/// on a goal under its hip and its pole ahead; the clip turns the joints, one
/// key at each end.
struct Zigzag {
    Held held{4, 1, 0.0f, StageKind::LimbIk};

    explicit Zigzag(bool steadyFacing) {
        Model& model = held.document.models[0];
        const Vector3f rest[] = {{0, 0, 20}, {4, 0, 14}, {-3, 0, 6}, {0, 0, 0}};
        for (std::size_t i = 0; i < std::size(rest); ++i)
            model.nodes.nodes[held.joints[i]].pivot = rest[i];
        Node made;
        made.name = "pole";
        made.parent = kInvalidNode;
        made.kind = NodeKind::Helper;
        made.pivot = Vector3f{30, 0, 12};
        made.rig.role = RigRole::Pole;
        const u32 pole = model.nodes.add(made);
        model.nodes.nodes[held.goal].pivot = Vector3f{0, 0, 2};
        held.stage().targets.push_back(pole);
        held.stage().steadyFacing = steadyFacing;
    }

    void turn(std::size_t joint, f32 from, f32 to) {
        const auto aboutY = [](f32 degrees) {
            const f32 half = degrees * 3.14159265f / 360.0f;
            return Quaternion{0, std::sin(half), 0, std::cos(half)};
        };
        held.hold(held.joints[joint], Channel::Rotation, aboutY(from));
        SubTrack& track = held.document.clips[0].containers[0].subTracks.back();
        track.times.clear();
        track.values.clear();
        for (int i = 0; i <= 20; ++i) {
            track.times.push_back(static_cast<f32>(i) / 20.0f);
            Append(track.values, aboutY(from + (to - from) * static_cast<f32>(i) / 20.0f));
        }
    }

    /// The most a joint of the solved leg moves in a hundredth of the clip.
    f32 most() const {
        const Animator animator(held.document, 0);
        std::vector<Vector3f> last;
        f32 out = 0.0f;
        for (int i = 0; i <= 100; ++i) {
            Mix mix;
            mix.plays.push_back(Play{0, static_cast<f32>(i) / 100.0f, 1.0f, true});
            Pose pose;
            animator.evaluate(mix, pose);
            StageRunner(held.document, 0).constrain(animator, mix, pose);
            std::vector<Vector3f> now;
            for (const u32 joint : held.joints)
                now.push_back(OriginOf(pose.frame[joint]));
            CHECK(Distance(now.back(), Vector3f{0, 0, 2}) < 0.02f);
            for (std::size_t j = 0; j < last.size(); ++j)
                out = std::max(out, Distance(now[j], last[j]));
            last = std::move(now);
        }
        return out;
    }
};

} // namespace

TEST_CASE("wem a zigzag leg that faces as it rests does not turn over as its hock passes its knee",
          "[wem][anim][stages][ik][bend]") {
    // EDIT_MODE_LIMB_IK_DESIGN.md §14. The knee opens while the hock closes, so
    // the joint farther off the line is the knee at one end, the hock at the other.
    const auto swap = [](bool steadyFacing) {
        Zigzag leg(steadyFacing);
        leg.turn(1, 0.0f, -35.0f);
        leg.turn(2, 0.0f, -20.0f);
        return leg.most();
    };
    CHECK(swap(false) > 3.0f);
    CHECK(swap(true) < 0.5f);

    // The hock folded through half a circle.
    const auto fold = [](bool steadyFacing) {
        Zigzag leg(steadyFacing);
        leg.turn(2, 0.0f, -150.0f);
        return leg.most();
    };
    CHECK(fold(false) > 3.0f);
    CHECK(fold(true) < 1.0f);
}

TEST_CASE("wem a leg whose hock is folded nearly shut does not roll as the fold changes sides",
          "[wem][anim][stages][ik][bend]") {
    // The hock leans 3 degrees out of the leg's plane while its fold passes half
    // a circle: there its corner is square to the knee's and has no side to add
    // to the plane, which took it whole on one side, then whole on the other.
    Zigzag leg(true);
    const Vector3f lower = leg.held.document.models[0].nodes.nodes[leg.held.joints[2]].pivot -
                           leg.held.document.models[0].nodes.nodes[leg.held.joints[1]].pivot;
    const Vector3f foot = leg.held.document.models[0].nodes.nodes[leg.held.joints[3]].pivot -
                          leg.held.document.models[0].nodes.nodes[leg.held.joints[2]].pivot;
    const Vector3f back = lower.normalized() * -1.0f;
    const Vector3f ahead = cross(Vector3f{0, 1, 0}, back);
    leg.turn(2, 0.0f, 0.0f);
    SubTrack& track = leg.held.document.clips[0].containers[0].subTracks.back();
    track.values.clear();
    for (std::size_t i = 0; i < track.times.size(); ++i) {
        const f32 fold = (static_cast<f32>(i) / static_cast<f32>(track.times.size() - 1) - 0.5f) * 20.0f / 57.29578f;
        const Vector3f to = (back + ahead * std::tan(fold) + Vector3f{0, std::tan(3.0f / 57.29578f), 0}).normalized();
        const Vector3f from = foot.normalized();
        const Vector3f axis = cross(from, to);
        Append(track.values, Quaternion{axis.x, axis.y, axis.z, 1.0f + from.dot(to)}.normalized());
    }
    const Animator animator(leg.held.document, 0);
    f32 worst = 0.0f;
    std::vector<Quaternion> last;
    for (int i = 0; i <= 500; ++i) {
        Mix mix;
        mix.plays.push_back(Play{0, static_cast<f32>(i) / 500.0f, 1.0f, false});
        Pose pose;
        animator.evaluate(mix, pose);
        StageRunner(leg.held.document, 0).constrain(animator, mix, pose);
        std::vector<Quaternion> now;
        for (const u32 joint : leg.held.joints)
            now.push_back(pose.local[joint].rotation);
        for (std::size_t j = 0; j < last.size(); ++j)
            worst = std::max(worst, Apart(now[j], last[j]));
        last = std::move(now);
    }
    INFO("at most " << worst << " degrees in 2 ms");
    CHECK(worst < 0.5f);
}

TEST_CASE("wem a limb stage written as PSTG v8 does not face as it rests, and v9 keeps it",
          "[wem][anim][stages][ik][bend]") {
    Zigzag leg(true);
    const std::vector<u8> bytes = Writer().write(leg.held.document);
    const std::optional<Document> read = Parser().parse(std::span<const u8>(bytes.data(), bytes.size()));
    REQUIRE(read.has_value());
    CHECK(read->models[0].poseStages[0].steadyFacing);

    const u8 on[] = {1};
    const std::vector<u8> old = OlderStageChunk(bytes, 8, kV9Tail, on);
    const std::optional<Document> older = Parser().parse(std::span<const u8>(old.data(), old.size()));
    REQUIRE(older.has_value());
    REQUIRE(older->models[0].poseStages.size() == 1u);
    CHECK_FALSE(older->models[0].poseStages[0].steadyFacing);
    CHECK(older->models[0].poseStages[0].driven == leg.held.stage().driven);
}
