// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// EDIT_MODE_SC2_RIG_REBUILD_PLAN.md R1: a joint the hierarchy does not hold is
/// found from the clips alone. A foot hung from the root that meets its shin's
/// tip is found at the tip, with the clip that lets go of it left out; two
/// plates turning about a shared point are found but are no limb; a whole leg
/// has nothing loose.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/wem/document.h>
#include <whiteout/models/wem/geometry/attributes.h>
#include <whiteout/models/wem/geometry/mesh.h>
#include <whiteout/models/wem/rigging/ik_joints.h>

using namespace whiteout;
using namespace whiteout::models;
using namespace whiteout::models::wem;

namespace {

template <class T>
void Append(std::vector<u8>& bytes, const T& value) {
    const u8* at = reinterpret_cast<const u8*>(&value);
    bytes.insert(bytes.end(), at, at + sizeof(T));
}

Quaternion AboutY(f32 degrees) {
    const f32 half = degrees * 3.14159265f / 360.0f;
    return Quaternion{0, std::sin(half), 0, std::cos(half)};
}

/// @p point turned by @p degrees about Y through @p pivot.
Vector3f TurnAbout(const Vector3f& point, const Vector3f& pivot, f32 degrees) {
    return pivot + AboutY(degrees).rotate_vector(point - pivot);
}

/// A pivot rig: a hip with two thighs, a left shin, and a part hung from the
/// root at the shin's tip. Three clips bend the leg; the part follows the tip
/// in the first two and stays put in the third. With @p plate the shin hangs
/// off the hip itself, one joint below a branch, as a plate on a body does.
struct Leg {
    Document document;
    u32 root = 0, hip = 0, thigh = 0, shin = 0, other = 0, part = 0;
    const Vector3f thighPivot{0, 2, 10}, shinPivot{0, 2, 5}, tip{0, 2, 0};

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

    u32 node(const char* name, u32 parent, Vector3f pivot) {
        Node made;
        made.name = name;
        made.parent = parent;
        made.pivot = pivot;
        made.kind = NodeKind::Bone;
        return document.models[0].nodes.add(made);
    }

    /// The part's own skin, so it is the End the joint carries, and a height.
    void skin(u32 bone) {
        Mesh& mesh = document.models[0].meshes.emplace_back();
        geom::FaceSet set;
        set.vertexCount = 3;
        set.addFace(std::vector<u32>{0, 1, 2});
        mesh.setFaceSet(set);
        const std::span<Vector3f> at =
            mesh.attributes.getOrCreate<Vector3f>(geom::names::kPosition, geom::Domain::Vertex, geom::AttrType::F32x3);
        at[0] = Vector3f{0, 0, 0};
        at[1] = Vector3f{1, 0, 0};
        at[2] = Vector3f{0, 0, 20};
        mesh.skin.reset(3);
        for (u32 v = 0; v < 3; ++v) {
            const geom::Influence in{bone, 1.0f};
            mesh.skin.assignVertex(v, std::span<const geom::Influence>(&in, 1));
        }
    }

    explicit Leg(bool plate = false) {
        document.profiles = {ProfileId::Wc3Reforged};
        document.defaultProfile = ProfileId::Wc3Reforged;
        document.models.emplace_back();
        root = node("root", kInvalidNode, Vector3f{0, 0, 0});
        hip = node("hip", root, Vector3f{0, 0, 10});
        thigh = node("thigh", hip, thighPivot);
        shin = node("shin", plate ? hip : thigh, shinPivot);
        other = node("other thigh", hip, Vector3f{0, -2, 10});
        part = node("foot", root, tip);
        skin(part);
        const u32 thighTurn = channel(thigh, Channel::Rotation);
        const u32 shinTurn = channel(shin, Channel::Rotation);
        const u32 partMove = channel(part, Channel::Translation);
        for (int k = 0; k < 3; ++k) {
            Clip clip;
            clip.name = k == 0 ? "Stand" : k == 1 ? "Walk" : "Spell";
            clip.model = 0;
            clip.duration = 1.0f;
            clip.looping = true;
            SubTrackContainer& body = clip.containers.emplace_back();
            SubTrack a, b, c;
            a.channel = thighTurn;
            b.channel = shinTurn;
            c.channel = partMove;
            for (int i = 0; i <= 4; ++i) {
                const f32 t = 0.25f * static_cast<f32>(i);
                const f32 swing = 30.0f * std::sin(6.2831853f * t + static_cast<f32>(k));
                const f32 bend = 40.0f * std::sin(3.14159265f * t);
                for (SubTrack* track : {&a, &b, &c})
                    track->times.push_back(t);
                Append(a.values, AboutY(swing));
                Append(b.values, AboutY(bend));
                // Where the shin's tip is, as a step from the part's pivot,
                // or nowhere in the clip that lets go.
                const Vector3f bent = TurnAbout(tip, shinPivot, bend);
                const Vector3f at = plate ? bent : TurnAbout(bent, thighPivot, swing);
                Append(c.values, k == 2 ? Vector3f{0, 0, 0} : at - tip);
            }
            body.subTracks = {a, b, c};
            document.clips.push_back(std::move(clip));
        }
    }
};

const IkJoint* JointOfNode(const std::vector<IkJoint>& joints, u32 node) {
    for (const IkJoint& joint : joints)
        if (joint.node == node)
            return &joint;
    return nullptr;
}

} // namespace

TEST_CASE("wem a part hung from the root at a shin's tip is found at the tip", "[wem][rigging][ik-joints]") {
    const Leg leg;
    const std::vector<IkJoint> joints = FindIkJoints(leg.document, 0);
    const IkJoint* found = JointOfNode(joints, leg.part);
    REQUIRE(found != nullptr);
    CHECK(found->host == leg.shin);
    CHECK(found->part == leg.part);
    // The tip in the shin's frame, and the part's own pivot.
    CHECK((found->atHost - (leg.tip - leg.shinPivot)).length() < 1e-3f);
    CHECK(found->atNode.length() < 1e-3f);
    // The clip that lets go is not held.
    CHECK(found->clips == std::vector<u32>{0, 1});
    CHECK(found->turnedClips == 2);
    CHECK(found->held > 0.6f);
    CHECK(found->held < 0.7f);
    CHECK(found->chainJoints == 2);
    CHECK(found->chain);
}

TEST_CASE("wem a part turning about a point of a bone one joint below a branch is no limb",
          "[wem][rigging][ik-joints]") {
    const Leg plate(true);
    const std::vector<IkJoint> joints = FindIkJoints(plate.document, 0);
    const IkJoint* found = JointOfNode(joints, plate.part);
    REQUIRE(found != nullptr);
    CHECK(found->host == plate.shin);
    CHECK(found->chainJoints == 1);
    CHECK_FALSE(found->chain);
}

TEST_CASE("wem a whole leg has nothing loose", "[wem][rigging][ik-joints]") {
    Leg leg;
    Model& model = leg.document.models[0];
    model.nodes.nodes[leg.part].parent = leg.shin;
    model.nodes.invalidateHierarchy();
    for (Clip& clip : leg.document.clips) {
        std::vector<SubTrack>& tracks = clip.containers[0].subTracks;
        tracks.erase(std::remove_if(tracks.begin(), tracks.end(),
                                    [&](const SubTrack& track) {
                                        return model.animChannels.find(track.channel)->target.node == leg.part;
                                    }),
                     tracks.end());
    }
    CHECK(FindIkJoints(leg.document, 0).empty());
}
