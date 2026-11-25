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

TEST_CASE("wem a limb stage written as PSTG v3 reads with orient off", "[wem][anim][stages][ik]") {
    Leg leg(false);
    leg.stage().orient = true;
    const std::vector<u8> bytes = Writer().write(leg.document);
    const std::optional<Document> read = Parser().parse(std::span<const u8>(bytes.data(), bytes.size()));
    REQUIRE(read.has_value());
    REQUIRE(read->models[0].poseStages.size() == 1u);
    CHECK(read->models[0].poseStages[0].orient);

    // The chunk an older writer made: its last field cut, the fill slid in
    // behind it, and the chunk stamped v3.
    std::vector<u8> old = bytes;
    WEMHeader header{};
    std::memcpy(&header, old.data(), sizeof(header));
    bool cut = false;
    for (u32 i = 0; i < header.indexCount; ++i) {
        IndexEntry entry{};
        const std::size_t at = header.indexOffset + i * sizeof(IndexEntry);
        std::memcpy(&entry, old.data() + at, sizeof(entry));
        if (entry.tag != ChunkTagTraits<PoseStage>::value) {
            continue;
        }
        REQUIRE(entry.count == 1u);
        REQUIRE(entry.version == 4u);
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
        REQUIRE(last > entry.offset);
        REQUIRE(old[last - 1] == 1u);
        std::memmove(old.data() + last - 1, old.data() + last, end - last);
        old[end - 1] = 0xAA;
        entry.version = 3;
        std::memcpy(old.data() + at, &entry, sizeof(entry));
        cut = true;
    }
    REQUIRE(cut);
    const std::optional<Document> older = Parser().parse(std::span<const u8>(old.data(), old.size()));
    REQUIRE(older.has_value());
    REQUIRE(older->models[0].poseStages.size() == 1u);
    CHECK_FALSE(older->models[0].poseStages[0].orient);
    CHECK(older->models[0].poseStages[0].driven == leg.stage().driven);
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
