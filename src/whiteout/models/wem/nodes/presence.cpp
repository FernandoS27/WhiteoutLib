// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/nodes/presence.h>

#include <algorithm>

#include <whiteout/models/wem/nodes/remove.h>

namespace whiteout {
namespace models {
namespace wem {

std::vector<NodePresence> NodePresenceIn(const NodeTree& tree, ProfileId profile) {
    const u32 count = tree.size();
    std::vector<NodePresence> out(count, NodePresence::Absent);
    for (u32 n = 0; n < count; ++n) {
        const Node& node = tree.nodes[n];
        if (node.removed || !HasProfile(node.profiles, profile) || IsAuthoringNode(node)) {
            continue;
        }
        // Over a Placement an earlier child's walk left, when the tree lists
        // this node after that child.
        out[n] = NodePresence::Present;
        // Up the chain to the first ancestor already standing; the walk is
        // bounded by the tree's size, so a cycle cannot hold it.
        u32 parent = node.parent;
        for (u32 steps = 0; parent < count && steps < count; ++steps) {
            if (out[parent] != NodePresence::Absent || tree.nodes[parent].removed) {
                break;
            }
            out[parent] = NodePresence::Placement;
            parent = tree.nodes[parent].parent;
        }
    }
    return out;
}

u32 DropAuthoringNodes(Document& document) {
    u32 dropped = 0;
    for (u32 m = 0; m < document.models.size(); ++m) {
        Model& model = document.models[m];
        NodeTree& tree = model.nodes;
        NodeReferencers referencers;
        referencers.meshes = model.meshes;
        referencers.channels = &model.animChannels;
        referencers.stages = &model.poseStages;
        referencers.physics = &model.physics;
        referencers.poses = &model.poses;
        std::vector<u32> channels;
        u32 removed = 0;
        for (u32 n = tree.size(); n-- > 0;) {
            if (tree.nodes[n].removed || !IsAuthoringNode(tree.nodes[n])) {
                continue;
            }
            for (const AnimChannel& channel : model.animChannels.channels) {
                if (channel.target.kind == TrackTarget::Kind::Node && channel.target.node == n) {
                    channels.push_back(channel.id);
                }
            }
            removed += RemoveNode(tree, n, RemovePolicy::ReparentChildren, SkinPolicy::ReassignToParent, true,
                                  referencers)
                               .removed
                           ? 1u
                           : 0u;
        }
        if (removed == 0) {
            continue;
        }
        // Its channels go with it, keys and all, rather than be left joining on
        // nothing.
        const auto gone = [&](u32 id) { return std::find(channels.begin(), channels.end(), id) != channels.end(); };
        std::erase_if(model.animChannels.channels, [&](const AnimChannel& channel) { return gone(channel.id); });
        for (Clip& clip : document.clips) {
            if (clip.model != m) {
                continue;
            }
            for (SubTrackContainer& container : clip.containers) {
                std::erase_if(container.subTracks, [&](const SubTrack& track) { return gone(track.channel); });
            }
        }
        Diagnostics report;
        const NodeRemaps remaps = CompactNodes(tree, referencers, report);
        for (Clip& clip : document.clips) {
            if (clip.model == m) {
                RemapClipNodes(clip, remaps.nodes);
            }
        }
        dropped += removed;
    }
    return dropped;
}

void CopyProfileMasks(Document& document, ProfileId from, ProfileId to) {
    if (from == to) {
        return;
    }
    const ProfileMask fromBit = ProfileBit(from);
    const ProfileMask toBit = ProfileBit(to);
    const auto copy = [&](ProfileMask& mask) {
        mask = (mask & fromBit) != 0 ? (mask | toBit) : (mask & ~toBit);
    };
    for (Model& model : document.models) {
        for (Node& node : model.nodes.nodes) {
            copy(node.profiles);
        }
        for (Mesh& mesh : model.meshes) {
            for (MeshSection& section : mesh.sections) {
                copy(section.profiles);
            }
        }
    }
}

} // namespace wem
} // namespace models
} // namespace whiteout
