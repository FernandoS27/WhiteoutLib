// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "index_check.h"

#include <whiteout/models/wem/geometry/checks.h>
#include <whiteout/models/wem/nodes/references.h>
#include <whiteout/models/wem/nodes/remove.h>

#include <algorithm>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

namespace whiteout {
namespace models {
namespace wem {

namespace {

std::string number(std::size_t value) {
    return std::to_string(value);
}

/// A node's kind says which payload it carries, and every converter takes it at
/// its word.
void settlePayloads(NodeTree& tree, Diagnostics& out) {
    for (u32 n = 0; n < tree.size(); ++n) {
        Node& node = tree.nodes[n];
        if (node.kind < NodeKind::Count && node.payloadMatchesKind()) {
            continue;
        }
        if (node.kind >= NodeKind::Count) {
            node.kind = NodeKind::Helper;
        }
        node.resetPayloadForKind();
        out.warn(DiagCode::IndexOutOfRange,
                 "node '" + node.name + "' held another kind's data; it has the defaults of its own",
                 ElementRef(ElementKind::Node, n));
    }
}

/// Gives every reference to a node @p model does not have the answer a removed
/// node's reference gets. Only the tables that hold one are walked: the answer
/// for a pose stage also drops one that names no node on purpose.
void settleNodes(Document& document, u32 index, Diagnostics& out) {
    Model& model = document.models[index];
    const u32 count = model.nodes.size();
    const auto strays = [&](auto&& walk) {
        bool found = false;
        walk([&](NodeReference, const u32& node, u32, u32) {
            found = found || (node >= count && node != kInvalidNode);
        });
        return found;
    };

    NodeReferencers settled;
    if (strays([&](auto&& f) {
            for (u32 m = 0; m < model.meshes.size(); ++m) {
                ForEachMeshNodeReference(std::as_const(model.meshes[m]), m, f);
            }
        })) {
        settled.meshes = model.meshes;
    }
    if (strays([&](auto&& f) { ForEachChannelNodeReference(std::as_const(model.animChannels), f); })) {
        settled.channels = &model.animChannels;
    }
    if (strays([&](auto&& f) { ForEachStageNodeReference(std::as_const(model.poseStages), f); })) {
        settled.stages = &model.poseStages;
    }
    if (strays([&](auto&& f) { ForEachPhysicsNodeReference(std::as_const(model.physics), f); })) {
        settled.physics = &model.physics;
        settled.channels = &model.animChannels;
    }
    const bool links =
        strays([&](auto&& f) { ForEachLinkNodeReference(std::as_const(model.nodes), f); });
    for (const SavedPose& pose : model.poses) {
        if (pose.locals.size() != pose.nodes.size() ||
            std::any_of(pose.nodes.begin(), pose.nodes.end(), [&](u32 node) { return node >= count; })) {
            settled.poses = &model.poses;
        }
    }

    std::vector<u32> same(count);
    std::iota(same.begin(), same.end(), 0u);
    Diagnostics said;
    if (links || !settled.meshes.empty() || settled.channels != nullptr || settled.stages != nullptr ||
        settled.physics != nullptr || settled.poses != nullptr) {
        RemapNodeReferencers(model.nodes, same, settled, said);
    }
    BreakRideLoops(model.nodes, said);
    for (Clip& clip : document.clips) {
        if (clip.model == index && RemapClipNodes(clip, same) != 0) {
            said.warn(DiagCode::DanglingNodeReference,
                      "events of clip '" + clip.name + "' fire at a node the model does not have");
        }
    }
    // The file opens without them, so none of it is an error here.
    for (const Diagnostic& line : said.all()) {
        out.warn(line.code, line.message, line.where, line.profile);
    }
}

} // namespace

void CheckIndices(Document& document, Diagnostics& out) {
    for (u32 m = 0; m < document.models.size(); ++m) {
        const Model& model = document.models[m];
        for (u32 i = 0; i < model.meshes.size(); ++i) {
            geom::CheckBounds(model.meshes[i], i, out);
        }
        const u32 count = model.nodes.size();
        const auto lost = std::count_if(
            model.nodes.nodes.begin(), model.nodes.nodes.end(),
            [&](const Node& node) { return node.parent >= count && node.parent != kInvalidNode; });
        if (lost != 0) {
            out.error(DiagCode::DanglingNodeReference,
                      number(static_cast<std::size_t>(lost)) + " nodes of model '" + model.name +
                          "' have a parent past the " + number(count) + " there are");
        }
    }
    // A document may hold clips alone.
    if (!document.models.empty()) {
        for (u32 c = 0; c < document.clips.size(); ++c) {
            const Clip& clip = document.clips[c];
            if (clip.model >= document.models.size()) {
                out.error(DiagCode::ClipTargetMissing,
                          "clip '" + clip.name + "' drives model " + number(clip.model) + " of " +
                              number(document.models.size()),
                          ElementRef(ElementKind::Clip, c));
            }
        }
    }
    if (out.hasErrors()) {
        return;
    }
    for (u32 m = 0; m < document.models.size(); ++m) {
        settlePayloads(document.models[m].nodes, out);
        settleNodes(document, m, out);
    }
}

} // namespace wem
} // namespace models
} // namespace whiteout
