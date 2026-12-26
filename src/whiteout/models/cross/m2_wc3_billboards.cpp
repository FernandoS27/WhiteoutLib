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
constexpr NodeFlags kPlacement = kLocks | NodeFlags::BillboardLockZ |
                                 NodeFlags::DontInheritTranslation |
                                 NodeFlags::DontInheritRotation | NodeFlags::DontInheritScale;

/// A full billboard keeps no axis, whatever locks are set beside it.
bool IsLocked(const Node& node) {
    return !node.removed && hasFlag(node.flags, kLocks) &&
           !hasFlag(node.flags, NodeFlags::Billboarded) &&
           node.native.find("m2FlagBits") != nullptr;
}

/// The bone's axes in the frame Warcraft III's lock gives the helper, a row
/// each. X lock: (X, toCamera, toCamera x X), a left-handed frame. Y lock:
/// (toCamera, Y, toCamera x Y).
Quaternion QuarterTurn(bool lockX) {
    Matrix44f m = Matrix44f::identity();
    if (lockX) {
        m.data[1] = {0, 0, -1, 0};
        m.data[2] = {0, 1, 0, 0};
    } else {
        m.data[0] = {0, 0, 1, 0};
        m.data[2] = {-1, 0, 0, 0};
    }
    return FromMatrix(m).rotation;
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

void Split(Document& document, u32 modelIndex, u32 n) {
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
        bone.local = Transform::identity();
        for (std::size_t i = 0; i < bone.poses.size() && i < tree.poseSchema.size(); ++i) {
            if (tree.poseSchema[i].space == PoseSpace::ParentRelative) {
                bone.poses[i] = Transform::identity();
            }
        }
    }
    const bool lockX = hasFlag(helper.flags, NodeFlags::BillboardLockX);
    tree.add(std::move(helper));

    for (AnimChannel& channel : model.animChannels.channels) {
        if (channel.target.kind == TrackTarget::Kind::Node && channel.target.node == n &&
            (channel.target.channel == Channel::Translation ||
             channel.target.channel == Channel::Rotation)) {
            channel.target.node = above;
        }
    }
    AnimChannel turn;
    turn.id = model.animChannels.nextFreeId();
    turn.target.kind = TrackTarget::Kind::Node;
    turn.target.node = n;
    turn.target.channel = Channel::Rotation;
    turn.valueType = geom::AttrType::Quat;
    HoldRotation(document, modelIndex, model.animChannels.add(turn), QuarterTurn(lockX));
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

M2BillboardReport CrossM2Billboards(Document& document) {
    M2BillboardReport report;
    for (u32 m = 0; m < static_cast<u32>(document.models.size()); ++m) {
        Model& model = document.models[m];
        NodeTree& tree = model.nodes;
        const u32 before = tree.size();
        for (u32 n = 0; n < before; ++n) {
            if (IsLocked(tree.nodes[n])) {
                Split(document, m, n);
            }
        }
        if (tree.size() == before) {
            continue;
        }
        report.bones += tree.size() - before;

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
    return report;
}

} // namespace cross
} // namespace models
} // namespace whiteout
