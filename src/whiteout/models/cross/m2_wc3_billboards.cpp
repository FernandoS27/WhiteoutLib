// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/cross/m2_wc3_billboards.h"

#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "whiteout/models/wem/anim/channel.h"
#include "whiteout/models/wem/anim/clip.h"
#include "whiteout/models/wem/nodes/remove.h"

namespace whiteout {
namespace models {
namespace cross {

namespace {

using namespace wem;

constexpr NodeFlags kLocks = NodeFlags::BillboardLockX | NodeFlags::BillboardLockY;
constexpr NodeFlags kPlacement = NodeFlags::Billboarded | kLocks | NodeFlags::BillboardLockZ |
                                 NodeFlags::DontInheritTranslation |
                                 NodeFlags::DontInheritRotation | NodeFlags::DontInheritScale;

/// A full billboard keeps no axis, whatever locks are set beside it.
bool IsLocked(const Node& node) {
    return !node.removed && hasFlag(node.flags, kLocks) &&
           !hasFlag(node.flags, NodeFlags::Billboarded) &&
           node.native.find("m2FlagBits") != nullptr;
}

/// Whether node @p n of @p model faces the camera on every axis and turns by
/// keys of its own.
bool FacesAndSpins(const Model& model, u32 n) {
    const Node& node = model.nodes.nodes[n];
    if (node.removed || !hasFlag(node.flags, NodeFlags::Billboarded) || node.parent == kInvalidNode ||
        node.native.find("m2FlagBits") == nullptr) {
        return false;
    }
    for (const AnimChannel& channel : model.animChannels.channels) {
        if (channel.target.kind == TrackTarget::Kind::Node && channel.target.node == n &&
            channel.target.channel == Channel::Rotation) {
            return true;
        }
    }
    return false;
}

/// A turn from its three axes, a row each.
Quaternion TurnOf(const Vector3f& x, const Vector3f& y, const Vector3f& z) {
    Matrix44f m = Matrix44f::identity();
    m.data[0] = {x.x, x.y, x.z, 0};
    m.data[1] = {y.x, y.y, y.z, 0};
    m.data[2] = {z.x, z.y, z.z, 0};
    return FromMatrix(m).rotation;
}

/// The bone's axes in the frame the lock gives the helper above it. The Y lock
/// is (toCamera, Y, toCamera x Y) in both games, and @p sideways that Y is the
/// bone's X. StarCraft II's X lock is (X, awayFromCamera, toCamera x X).
Quaternion QuarterTurn(bool lockX, bool sideways) {
    if (!lockX) {
        return TurnOf({0, 0, 1}, {0, 1, 0}, {-1, 0, 0});
    }
    return sideways ? TurnOf({0, 1, 0}, {0, 0, -1}, {-1, 0, 0})
                    : TurnOf({1, 0, 0}, {0, 0, -1}, {0, 1, 0});
}

/// One key in every animation of @p model. A global sequence plays over them
/// all and holds none.
void HoldRotation(Document& document, u32 model, u32 channel, const Quaternion& turn) {
    for (Clip& clip : document.clips) {
        if (clip.model != model || hasFlag(clip.flags, ClipFlags::WorldClocked)) {
            continue;
        }
        if (clip.containers.empty()) {
            clip.containers.emplace_back();
        }
        SubTrack hold;
        hold.channel = channel;
        hold.times = {0.0f};
        hold.values.resize(sizeof(Quaternion));
        std::memcpy(hold.values.data(), &turn, sizeof(Quaternion));
        clip.containers.front().subTracks.push_back(std::move(hold));
    }
}

/// Holds node @p n of @p model at @p turn in every animation.
void KeyTurn(Document& document, u32 modelIndex, u32 n, const Quaternion& turn) {
    Model& model = document.models[modelIndex];
    AnimChannel channel;
    channel.id = model.animChannels.nextFreeId();
    channel.target.kind = TrackTarget::Kind::Node;
    channel.target.node = n;
    channel.target.channel = Channel::Rotation;
    channel.valueType = geom::AttrType::Quat;
    HoldRotation(document, modelIndex, model.animChannels.add(channel), turn);
}

void RestOnParent(NodeTree& tree, Node& node) {
    node.local = Transform::identity();
    for (std::size_t i = 0; i < node.poses.size() && i < tree.poseSchema.size(); ++i) {
        if (tree.poseSchema[i].space == PoseSpace::ParentRelative) {
            node.poses[i] = Transform::identity();
        }
    }
}

/// @p sideways puts an X lock on a second helper, as a Y lock.
void Split(Document& document, u32 modelIndex, u32 n, bool sideways) {
    Model& model = document.models[modelIndex];
    NodeTree& tree = model.nodes;
    const u32 above = tree.size();

    Node helper;
    helper.name = tree.nodes[n].name + "_billboard";
    helper.kind = NodeKind::Helper;
    helper.resetPayloadForKind();
    {
        Node& bone = tree.nodes[n];
        helper.parent = bone.parent;
        helper.flags = bone.flags & kPlacement;
        helper.pivot = bone.pivot;
        helper.local = bone.local;
        helper.uniformScaleOnly = bone.uniformScaleOnly;
        helper.poses = bone.poses;
        helper.poseMatrices = bone.poseMatrices;
        helper.profiles = bone.profiles;
        helper.group = bone.group;

        bone.parent = above;
        bone.flags = bone.flags & ~kPlacement;
        RestOnParent(tree, bone);
    }
    const bool spins = hasFlag(helper.flags, NodeFlags::Billboarded);
    const bool lockX = hasFlag(helper.flags, NodeFlags::BillboardLockX);
    sideways = sideways && lockX && !spins;
    if (sideways) {
        Node facing = helper;
        facing.parent = above;
        facing.flags = NodeFlags::BillboardLockY;
        RestOnParent(tree, facing);
        helper.name = tree.nodes[n].name + "_place";
        helper.flags = helper.flags & ~kLocks;
        tree.add(std::move(helper));
        tree.nodes[n].parent = tree.size();
        tree.add(std::move(facing));
    } else {
        tree.add(std::move(helper));
    }

    for (AnimChannel& channel : model.animChannels.channels) {
        if (channel.target.kind == TrackTarget::Kind::Node && channel.target.node == n &&
            (channel.target.channel == Channel::Translation ||
             (channel.target.channel == Channel::Rotation && !spins))) {
            channel.target.node = above;
        }
    }
    if (spins) {
        return;
    }
    if (sideways) {
        KeyTurn(document, modelIndex, above + 1, TurnOf({0, 1, 0}, {1, 0, 0}, {0, 0, -1}));
    }
    KeyTurn(document, modelIndex, n, QuarterTurn(lockX, sideways));
}

} // namespace

bool CarriesM2AxisLocks(const Document& document) {
    for (const Model& model : document.models) {
        for (const Node& node : model.nodes.nodes) {
            if (IsLocked(node)) {
                return true;
            }
        }
    }
    return false;
}

M2BillboardReport CrossM2Billboards(Document& document, bool forStarCraft2) {
    M2BillboardReport report;
    for (u32 m = 0; m < static_cast<u32>(document.models.size()); ++m) {
        Model& model = document.models[m];
        NodeTree& tree = model.nodes;
        const u32 before = tree.size();
        for (u32 n = 0; n < before; ++n) {
            if (IsLocked(tree.nodes[n])) {
                Split(document, m, n, !forStarCraft2);
                ++report.bones;
            } else if (forStarCraft2 && FacesAndSpins(model, n)) {
                Split(document, m, n, false);
                ++report.spinning;
            }
        }
        if (tree.size() == before) {
            continue;
        }

        const std::vector<u32> remap = tree.sortParentsFirst();
        if (remap.empty()) { // a loop the import would have reported
            continue;
        }
        NodeReferencers referencers;
        referencers.meshes = model.meshes;
        referencers.channels = &model.animChannels;
        referencers.stages = &model.poseStages;
        referencers.physics = &model.physics;
        referencers.poses = &model.poses;
        RemapNodeReferencers(tree, remap, referencers, report.diagnostics);
        for (Clip& clip : document.clips) {
            if (clip.model == m) {
                RemapClipNodes(clip, remap);
            }
        }
    }
    if (report.bones != 0) {
        report.diagnostics.info(DiagCode::LossyKindConversion,
                                std::to_string(report.bones) +
                                    " bone(s) locked to an axis face the camera from a helper of "
                                    "their own: Warcraft III turns another of a bone's sides to it",
                                ElementRef(ElementKind::Document, 0));
    }
    if (report.spinning != 0) {
        report.diagnostics.info(DiagCode::LossyKindConversion,
                                std::to_string(report.spinning) +
                                    " bone(s) that face the camera and turn by their own keys face it from "
                                    "a helper: StarCraft II would drop the turn",
                                ElementRef(ElementKind::Document, 0));
    }
    return report;
}

} // namespace cross
} // namespace models
} // namespace whiteout
