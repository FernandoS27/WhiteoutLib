// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file remove.h
 * @brief Node removal and compaction (WEM v3, design §10.6).
 *
 * "Easy at runtime" means two things concretely: no eager reindex of every
 * referencer on each removal, and no dangling indices either. Same two-phase
 * contract as the topology (§5.2), so a caller learns one lifecycle, not two —
 * `RemoveNode` marks and reparents, `CompactNodes` collects and remaps.
 *
 * A node the skin references is the one hard case, and it is a policy, not an
 * accident. **Deleting a bone out from under a skin silently is not on the
 * menu.**
 *
 * ### The referencer table (§10.6) — normative
 *
 * | Referencer | Field |
 * |---|---|
 * | `SkinBinding` | `Influence::bone` |
 * | `MeshSection` | `rigidNode`, and its visibility gate (`kSectionVisibilityNode`) |
 * | `AnimChannel` | `target.node` |
 * | `PoseStage` | `driven`, `targets`, `sources[].node`, `upNode` |
 * | `ClipEvent` | `node` |
 * | `BakeWorldForce` | `centreNode` |
 * | A node | its links — `ForEachNodeLink` (§10.9, §13.4) |
 * | `PhysicsBody`, `ClothCollider` | `node` — `RemapPhysicsNodes` (physics/references.h) |
 * | `ClothRecipe`, `FractureRecipe` | their bones, gates, helper and field |
 * | `SavedPose` | `nodes` -- renumbered here alone: a saved pose keeps no node |
 *
 * The table is code: `nodes/references.h` walks every row, and both the
 * renumbering here and anything that asks what names a node go through it.
 *
 * P6 settled that there is no `Actor` row: an attach point's child model rides
 * the node's own payload (§10.2), so removing the node takes it along and there
 * is nothing left to invalidate.
 *
 * A new structure that stores a node index must add itself to that table, and
 * `Validate` cross-checks every listed field against the tree. The table's single
 * registration point is `NodeReferencers` below: each later phase adds one row,
 * not one mechanism.
 */

#include <string>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/compatibility.h>

#include "../anim/clip.h"
#include "../anim/pose_stage.h"
#include "../anim/saved_pose.h"
#include "../physics/physics.h"
#include "../diagnostics.h"
#include "../geometry/mesh.h"
#include "references.h"
#include "tree.h"

namespace whiteout {
namespace models {
namespace wem {

enum class RemovePolicy : u8 {
    ReparentChildren, ///< Children go to the removed node's parent.
    RemoveSubtree,    ///< Children and their subtrees go with it.
};

enum class SkinPolicy : u8 {
    Refuse,           ///< Fail the call, naming the affected meshes.
    ReassignToParent, ///< Move the influences up one level, merging per vertex.
};

struct RemoveResult {
    bool removed = false;
    std::vector<u32> removedNodes; ///< Every node the call marked, in index order.
    Diagnostics diagnostics;
};

/**
 * @brief The meshes a removal has to consider.
 *
 * Passed explicitly rather than reached through a `Document`, because P1 has no
 * `Document` yet and because a caller that knows only one mesh is affected should
 * not have to hand over the whole document to say so.
 */
struct NodeReferencers {
    std::span<Mesh> meshes;

    /// This model's channel table (§10.8). A channel whose node dies is
    /// **invalidated, not dropped** — an id is never reused, and dropping the
    /// declaration would leave its sub-tracks joining on nothing with no way to
    /// tell that from a merge that has not landed yet.
    AnimChannelTable* channels = nullptr;

    /// The clips driving this model — `ClipEvent::node` is the referencer. The
    /// caller filters by `Clip::model`, because a `NodeTree` does not know its
    /// own index and a clip for another model must not be touched.
    std::span<Clip> clips;

    /// This model's pose stages. A stage that loses a driven or target node is
    /// removed: unlike a channel, nothing joins on it. A constraint's lost
    /// source is dropped from it. Its own channels are left to the channel rule
    /// above.
    std::vector<PoseStage>* stages = nullptr;

    /// This model's physics. A body or collider whose node dies goes with it,
    /// and so does every joint on such a body; their channels are invalidated
    /// like a node's.
    PhysicsSet* physics = nullptr;

    /// This model's saved poses (`Model::poses`). A node that dies leaves every
    /// pose; a pose left with none goes.
    std::vector<SavedPose>* poses = nullptr;
};

/**
 * @brief Marks the node(s) deleted, reparents per @p policy and — by default —
 *        recomposes each surviving child's `local` so its **world** bind pose is
 *        unchanged.
 *
 * Model-space pose values need no fix, which is one more reason D3's A/B poses
 * are stored as shipped.
 *
 * Removal is *marking*: the node stays in `nodes` with a `Removed` marker until
 * `CompactNodes` runs, so every index a caller holds stays valid across the call.
 */
RemoveResult RemoveNode(NodeTree& tree, u32 node, RemovePolicy policy,
                        SkinPolicy skinPolicy = SkinPolicy::Refuse, bool preserveWorld = true,
                        NodeReferencers referencers = {});

/// True when @p node has been removed but not yet compacted away.
bool IsNodeRemoved(const NodeTree& tree, u32 node);

struct NodeRemaps {
    std::vector<u32> nodes; ///< `remap[old]` = new index, or `kInvalidNode`.
    u32 newCount = 0;
};

/**
 * @brief Compacts the tree and applies the remap to every referencer in the
 *        §10.6 table.
 *
 * A referencer pointing at a removed node is reported (`DanglingNodeReference`)
 * and left invalid rather than silently repointed, because "which bone did you
 * mean" is not a question this layer can answer.
 */
NodeRemaps CompactNodes(NodeTree& tree, NodeReferencers referencers, Diagnostics& out);

/**
 * @brief Renumbers every row of the §10.6 table through @p remap (`remap[old]` =
 *        new index, or `kInvalidNode` for a node that is gone).
 *
 * `CompactNodes`' second half, public so that a reorder
 * (`NodeTree::sortParentsFirst`) renumbers exactly the rows a removal does. @p tree
 * is the tree already renumbered: its emitter payloads' own links are rewritten
 * in place. A referencer left naming no node is reported as `CompactNodes`
 * reports it, which a permutation never does.
 */
void RemapNodeReferencers(NodeTree& tree, std::span<const u32> remap, NodeReferencers referencers,
                          Diagnostics& out);

/// Whether @p host is @p rider, or rides it through any number of others: with
/// that host the rider would ride in a loop.
bool RidesOn(const NodeTree& tree, u32 host, u32 rider);

/// Clears one link of every loop in `rig.ridesWith`, one the user did not set
/// where there is one, and says so in @p out. A loop is nothing a pose can
/// carry; two riders whose hosts were merged into each other make one. Returns
/// how many it cleared.
u32 BreakRideLoops(NodeTree& tree, Diagnostics& out);

/// Every row of the table @p referencers holds, and @p tree's own links, as
/// `nodes/references.h` walks them.
template <class F>
void ForEachNodeReference(NodeTree& tree, NodeReferencers referencers, F&& f) {
    ForEachNodeReference(tree, referencers.meshes, referencers.channels, referencers.stages,
                         referencers.physics, referencers.clips, f);
}

/// @p clip's rows through @p remap, for a caller that renumbers a model's
/// clips itself: its events' nodes and its winds' and blasts' centres. Returns
/// how many events were left firing at no node; a blast whose node is gone
/// goes off at the model's middle.
u32 RemapClipNodes(Clip& clip, std::span<const u32> remap);

/// @p clip's winds' and blasts' `centreNode` alone, for a caller that has
/// already renumbered its events.
void RemapClipWorldNodes(Clip& clip, std::span<const u32> remap);

/// The emitter-system payloads' node links (§10.9) against the tree: each one in
/// range, and naming the kind its `EmitterLink` needs — a copy's source a
/// particle emitter that is not itself a copy, a bounce's ribbon a ribbon.
void CheckEmitterLinks(const NodeTree& tree, Diagnostics& out);

/// The skin rows of the table against the tree: an influence or a rigid
/// section naming a node outside it is an error. An influence on a node that
/// is not a bone is a **warning** (EDIT_MODE_SKIN_DESIGN.md §6.4): §5.6 asks for
/// bones, but a helper keeps its object id, the file skins it, and shipped
/// content does it -- so a document holding one is not malformed.
void CheckSkinReferencers(const NodeTree& tree, std::span<const Mesh> meshes, Diagnostics& out);

/// Cross-checks every §10.6 referencer against the tree without changing
/// anything — the `Validate` half of the table.
void CheckNodeReferencers(const NodeTree& tree, std::span<const Mesh> meshes, Diagnostics& out,
                          const AnimChannelTable* channels = nullptr,
                          std::span<const Clip> clips = {});

} // namespace wem
} // namespace models
} // namespace whiteout
