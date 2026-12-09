// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/nodes/tree.h>

#include <algorithm>

namespace whiteout {
namespace models {
namespace wem {

u32 NodeTree::add(Node node) {
    const u32 index = static_cast<u32>(nodes.size());
    nodes.push_back(std::move(node));
    invalidateHierarchy();
    return index;
}

void NodeTree::clear() {
    nodes.clear();
    poseSchema.clear();
    authoritativePose = 0;
    rig = RigConvention::PivotRelative;
    groups.clear();
    invalidateHierarchy();
}

bool NodeTree::parentsPrecedeChildren() const {
    for (u32 i = 0; i < nodes.size(); ++i) {
        const u32 parent = nodes[i].parent;
        if (parent != kInvalidNode && parent >= i) {
            return false;
        }
    }
    return true;
}

std::vector<u32> NodeTree::sortParentsFirst() {
    const u32 count = size();
    std::vector<u32> order;
    order.reserve(count);
    std::vector<u8> placed(count, 0);

    // Repeated sweeps in index order: a node is emitted once its parent has been.
    // Index order inside each sweep keeps the result deterministic, and the sweep
    // count is bounded by the depth, which is tiny for a skeleton.
    bool progress = true;
    while (order.size() < count && progress) {
        progress = false;
        for (u32 i = 0; i < count; ++i) {
            if (placed[i] != 0) {
                continue;
            }
            const u32 parent = nodes[i].parent;
            if (parent != kInvalidNode && (parent >= count || placed[parent] == 0)) {
                continue;
            }
            order.push_back(i);
            placed[i] = 1;
            progress = true;
        }
    }
    if (order.size() != count) {
        return {}; // A cycle. Leave the tree alone rather than half-sort it.
    }

    std::vector<u32> remap(count, kInvalidNode);
    for (u32 fresh = 0; fresh < count; ++fresh) {
        remap[order[fresh]] = fresh;
    }

    std::vector<Node> reordered;
    reordered.reserve(count);
    for (u32 fresh = 0; fresh < count; ++fresh) {
        Node moved = std::move(nodes[order[fresh]]);
        if (moved.parent != kInvalidNode && moved.parent < count) {
            moved.parent = remap[moved.parent];
        }
        reordered.push_back(std::move(moved));
    }
    nodes = std::move(reordered);
    invalidateHierarchy();
    return remap;
}

// ============================================================================
// The hierarchy view
// ============================================================================

void NodeTree::invalidateHierarchy() const {
    hierarchyValid_ = false;
    byKind_.clear();
}

void NodeTree::ensureHierarchy() const {
    if (!hierarchyValid_) {
        buildHierarchy();
    }
}

void NodeTree::buildHierarchy() const {
    const u32 count = size();
    childOffset_.assign(count + 1, 0);
    childCount_.assign(count, 0);
    childrenFlat_.clear();
    roots_.clear();
    preorder_.clear();
    preorderIndex_.assign(count, kInvalidNode);
    subtreeSize_.assign(count, 0);

    for (u32 i = 0; i < count; ++i) {
        const u32 parent = nodes[i].parent;
        if (parent == kInvalidNode || parent >= count) {
            roots_.push_back(i);
        } else {
            ++childCount_[parent];
        }
    }

    u32 running = 0;
    for (u32 i = 0; i < count; ++i) {
        childOffset_[i] = running;
        running += childCount_[i];
    }
    childOffset_[count] = running;

    childrenFlat_.assign(running, kInvalidNode);
    std::vector<u32> cursor(childOffset_.begin(), childOffset_.begin() + count);
    // Walking `nodes` in index order puts each parent's children in index order.
    for (u32 i = 0; i < count; ++i) {
        const u32 parent = nodes[i].parent;
        if (parent != kInvalidNode && parent < count) {
            childrenFlat_[cursor[parent]++] = i;
        }
    }

    // Depth-first pre-order, roots in index order. Iterative, because a deep
    // chain — D3 skeletons run to dozens of levels — should not recurse.
    preorder_.reserve(count);
    std::vector<std::pair<u32, u32>> stack; // (node, next child slot)
    for (u32 root : roots_) {
        stack.clear();
        preorderIndex_[root] = static_cast<u32>(preorder_.size());
        preorder_.push_back(root);
        stack.emplace_back(root, childOffset_[root]);
        while (!stack.empty()) {
            auto& top = stack.back();
            const u32 end = childOffset_[top.first] + childCount_[top.first];
            if (top.second >= end) {
                subtreeSize_[top.first] =
                    static_cast<u32>(preorder_.size()) - preorderIndex_[top.first];
                stack.pop_back();
                continue;
            }
            const u32 child = childrenFlat_[top.second++];
            preorderIndex_[child] = static_cast<u32>(preorder_.size());
            preorder_.push_back(child);
            stack.emplace_back(child, childOffset_[child]);
        }
    }

    // A node in a parent cycle never enters the pre-order; give it a subtree of
    // itself alone so `subtree()` stays total rather than returning garbage.
    for (u32 i = 0; i < count; ++i) {
        if (preorderIndex_[i] == kInvalidNode) {
            subtreeSize_[i] = 0;
        }
    }

    hierarchyValid_ = true;
}

NodeRange NodeTree::roots() const {
    ensureHierarchy();
    return NodeRange(roots_.data(), roots_.size());
}

NodeRange NodeTree::children(u32 node) const {
    ensureHierarchy();
    if (node >= size()) {
        return NodeRange();
    }
    return NodeRange(childrenFlat_.data() + childOffset_[node], childCount_[node]);
}

NodeRange NodeTree::subtree(u32 node) const {
    ensureHierarchy();
    if (node >= size() || preorderIndex_[node] == kInvalidNode) {
        return NodeRange();
    }
    return NodeRange(preorder_.data() + preorderIndex_[node], subtreeSize_[node]);
}

NodeRange NodeTree::ofKind(NodeKind kind) const {
    const auto slot = static_cast<std::size_t>(kind);
    if (byKind_.size() != static_cast<std::size_t>(NodeKind::Count)) {
        byKind_.assign(static_cast<std::size_t>(NodeKind::Count), {});
        for (u32 i = 0; i < size(); ++i) {
            const auto index = static_cast<std::size_t>(nodes[i].kind);
            if (index < byKind_.size()) {
                byKind_[index].push_back(i);
            }
        }
    }
    if (slot >= byKind_.size()) {
        return NodeRange();
    }
    return NodeRange(byKind_[slot].data(), byKind_[slot].size());
}

u32 NodeTree::depth(u32 node) const {
    u32 levels = 0;
    u32 walk = node;
    while (walk < size() && nodes[walk].parent != kInvalidNode) {
        const u32 parent = nodes[walk].parent;
        if (parent >= size() || parent == walk) {
            break;
        }
        walk = parent;
        ++levels;
        if (levels > size()) {
            break; // A cycle; report what we have rather than spin.
        }
    }
    return levels;
}

// ============================================================================
// Poses
// ============================================================================

Transform NodeTree::worldBind(u32 node) const {
    if (node >= size()) {
        return Transform::identity();
    }

    // Walk up first, then compose down: parents precede children in storage but a
    // caller may ask about any node, and composing on the way down is what makes
    // the inherit flags apply in the right order.
    std::vector<u32> chain;
    u32 walk = node;
    while (walk != kInvalidNode && walk < size()) {
        chain.push_back(walk);
        if (hasFlag(nodes[walk].flags, NodeFlags::ModelSpace)) {
            break; // Its local *is* its world; the walk stops here.
        }
        const u32 parent = nodes[walk].parent;
        if (parent == walk || chain.size() > size()) {
            break;
        }
        walk = parent;
    }

    Transform world = Transform::identity();
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        const Node& current = nodes[*it];
        Transform effective = world;
        if (hasFlag(current.flags, NodeFlags::DontInheritTranslation)) {
            effective.translation = Vector3f{0, 0, 0};
        }
        if (hasFlag(current.flags, NodeFlags::DontInheritRotation)) {
            effective.rotation = Quaternion{0, 0, 0, 1};
        }
        if (hasFlag(current.flags, NodeFlags::DontInheritScale)) {
            effective.scale = Vector3f{1, 1, 1};
        }
        world = Compose(effective, current.local);
    }
    return world;
}

Transform NodeTree::poseOf(u32 node, u32 pose) const {
    if (node >= size()) {
        return Transform::identity();
    }
    const Node& current = nodes[node];
    if (pose < current.poses.size()) {
        return current.poses[pose];
    }
    // No stored value: derive one from the schema's space, which is what a format
    // with an implicit identity bind (MDX, M2) wants.
    const PoseSpace space = pose < poseSchema.size() ? poseSchema[pose].space : PoseSpace::Model;
    const bool wantInverse = pose < poseSchema.size() && poseSchema[pose].inverse;
    const Transform base = space == PoseSpace::Model ? worldBind(node) : current.local;
    return wantInverse ? Inverse(base) : base;
}

Matrix44f NodeTree::poseMatrixOf(u32 node, u32 pose) const {
    // The stored matrix is the answer only where the schema says it is the
    // storage: everywhere else `poseMatrices` is padding, and reading it would
    // return identity for a bone whose real pose is in `poses`.
    if (node < size() && pose < poseSchema.size() &&
        poseSchema[pose].storage == PoseStorage::Matrix) {
        const Node& current = nodes[node];
        if (pose < current.poseMatrices.size()) {
            return current.poseMatrices[pose];
        }
    }
    const Transform trs = poseOf(node, pose);
    return ToMatrix(trs);
}

RigConvention NodeTree::inferredRig() const {
    for (const PoseSchema& entry : poseSchema) {
        if (entry.inverse || entry.storage == PoseStorage::Matrix) {
            return RigConvention::ExplicitBind;
        }
    }
    return RigConvention::PivotRelative;
}

Matrix44f NodeTree::inverseBindMatrix(u32 node) const {
    if (node >= size()) {
        return Matrix44f::identity();
    }
    if (rig == RigConvention::ExplicitBind) {
        const Matrix44f pose = poseMatrixOf(node, authoritativePose);
        // A schema entry that stores the bind rather than its inverse -- D3's
        // `bindB` is one -- still has to answer the inverse here, which is the
        // question the name asks.
        const bool stored =
            authoritativePose < poseSchema.size() && poseSchema[authoritativePose].inverse;
        return stored ? pose : Matrix44f::inverse(pose);
    }
    // A pivot rig binds at the identity; `local` holds the pivot chain rather
    // than a rest transform, so the inverse of the composed chain is what puts a
    // vertex back where the mesh already has it.
    return Matrix44f::inverse(ToMatrix(worldBind(node)));
}

u32 NodeTree::bindFrameEntry() const {
    for (u32 i = 0; i < poseSchema.size(); ++i) {
        if (poseSchema[i].name == kBindFrameRow) {
            return i;
        }
    }
    return kInvalidIndex;
}

Matrix44f NodeTree::bindFrame(u32 node) const {
    if (node >= size()) {
        return Matrix44f::identity();
    }
    if (rig != RigConvention::PivotRelative) {
        return ToMatrix(worldBind(node));
    }
    const Node& current = nodes[node];
    const u32 entry = bindFrameEntry();
    Matrix44f frame = entry < current.poses.size() ? poseMatrixOf(node, entry)
                                                   : Matrix44f::identity();
    frame.data[3][0] = current.pivot.x;
    frame.data[3][1] = current.pivot.y;
    frame.data[3][2] = current.pivot.z;
    return frame;
}

void SeedBindFrames(NodeTree& tree) {
    if (tree.rig != RigConvention::PivotRelative) {
        return;
    }
    if (tree.bindFrameEntry() == kInvalidIndex) {
        tree.poseSchema.push_back(
            PoseSchema{kBindFrameRow, PoseSpace::Model, false, PoseStorage::Trs});
    }
    // Fills only what is missing, from `worldBind` for a model-space row: the
    // frame a node with no value was read as.
    tree.conformPoses();
}

void FoldPivotRotations(NodeTree& tree) {
    if (tree.rig != RigConvention::PivotRelative) {
        return;
    }
    const Quaternion identity{0, 0, 0, 1};
    // A node's own turn moves only what hangs under it, so the nodes to solve
    // again are those with a turned ancestor; parents precede children.
    std::vector<u8> under(tree.size(), 0);
    bool any = false;
    for (u32 i = 0; i < tree.size(); ++i) {
        const u32 parent = tree.nodes[i].parent;
        if (parent < i) {
            under[i] = under[parent] != 0 || tree.nodes[parent].local.rotation != identity;
        }
        any = any || tree.nodes[i].local.rotation != identity;
    }
    if (!any) {
        return;
    }
    for (Node& node : tree.nodes) {
        node.local.rotation = identity;
    }
    for (u32 i = 0; i < tree.size(); ++i) {
        Node& node = tree.nodes[i];
        if (under[i] == 0 || hasFlag(node.flags, NodeFlags::ModelSpace)) {
            continue;
        }
        Transform parent = tree.worldBind(node.parent);
        if (hasFlag(node.flags, NodeFlags::DontInheritTranslation)) {
            parent.translation = Vector3f{0, 0, 0};
        }
        if (hasFlag(node.flags, NodeFlags::DontInheritScale)) {
            parent.scale = Vector3f{1, 1, 1};
        }
        // Every rotation above is the identity now, so the inverse is exact
        // under a per-axis scale too.
        parent.rotation = identity;
        node.local.translation = TransformPoint(Inverse(parent), node.pivot);
    }
}

void NodeTree::conformPoses() {
    const std::size_t wanted = poseSchema.size();
    for (u32 i = 0; i < size(); ++i) {
        Node& current = nodes[i];
        // Every kind, not bones alone: MDX's `BPOS` is indexed by `objectId`,
        // so an attachment, a collision shape, an event, a light and an emitter
        // each carry a frame of it, and 96 of them across the corpus say
        // something the identity turn at the pivot does not
        // (EDIT_MODE_TPOSE_PLAN.md P3).
        //
        // `poseMatrices` is empty or exactly as long as `poses`, so a tree that
        // carries any matrix pose keeps the two in step here rather than making
        // every reader check two lengths.
        if (!current.poseMatrices.empty() && current.poseMatrices.size() != wanted) {
            current.poseMatrices.resize(wanted, Matrix44f::identity());
        }
        const std::size_t had = current.poses.size();
        if (had == wanted) {
            continue;
        }
        // Derive into a copy: growing `poses` first would make `poseOf` read the
        // freshly default-constructed entry instead of deriving one.
        std::vector<Transform> filled = current.poses;
        filled.resize(wanted);
        for (std::size_t p = had; p < wanted; ++p) {
            const bool wantInverse = poseSchema[p].inverse;
            const Transform base =
                poseSchema[p].space == PoseSpace::Model ? worldBind(i) : current.local;
            filled[p] = wantInverse ? Inverse(base) : base;
        }
        current.poses = std::move(filled);
    }
}

} // namespace wem
} // namespace models
} // namespace whiteout
