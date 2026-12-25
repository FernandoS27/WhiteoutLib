// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <span>
#include <vector>

#include <whiteout/models/wem/geometry/mesh.h>

#include "../rebuild.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace modellingdetail {

/// The transaction every topological tool ends in: the faces the mesh will have,
/// each corner naming the corner it copies, and one `commit` that rebuilds the
/// mesh from them (§3.1). It holds the mesh's corners as they stood when it was
/// made, so a halfedge of that mesh is a corner source through `ordinal`.
///
/// One rule decides a commit: the rebuild must succeed and leave the faces as
/// built. A rebuild that needed a repair (a pinched vertex split, a face
/// dropped) is not the edit the tool planned, so it fails. A tool that wants
/// the repair says so with `acceptRepair`.
class FaceRebuild {
public:
    /// Identity starts from the mesh's own faces, each its own source; Empty
    /// from none, for a tool that names every face it keeps.
    enum class Start { Identity, Empty };

    /// A corner of a face to add: its vertex, and the corner it copies (an
    /// `ordinal`, or `kInvalidId` when it copies none).
    struct Corner {
        u32 vertex = kInvalidId;
        u32 source = kInvalidId;
    };

    explicit FaceRebuild(const Mesh& mesh, Start start = Start::Identity);

    /// The corner of the mesh as it was that @p h sits on, or `kInvalidId`.
    u32 ordinal(HalfedgeId h) const;
    /// Where @p face's corners begin among the mesh's own, for `setCorner`.
    u32 firstCorner(u32 face) const {
        return bases_[face];
    }

    /// A new vertex that starts as a copy of @p source (`kInvalidId`: none).
    u32 addVertex(u32 source);
    /// A vertex for each one @p keep marks, ascending; the new id of each
    /// vertex, `kInvalidId` where it is not kept.
    std::vector<u32> addVertices(std::span<const u8> keep);
    u32 vertexCount() const {
        return static_cast<u32>(mapping_.vertexSource.size());
    }
    u32 vertexSource(u32 vertex) const {
        return mapping_.vertexSource[vertex];
    }
    void setVertexSource(u32 vertex, u32 source) {
        mapping_.vertexSource[vertex] = source;
    }

    /// A face of @p corners, taking its section and smoothing group from
    /// @p sourceFace. Returns its slot.
    u32 addFace(std::span<const Corner> corners, u32 sourceFace);
    /// One wall of a strip or a ring: @p loop's four corners, with a corner that
    /// repeats folded away -- a pinned end (§3.8's hinge) is its own copy, so a
    /// wall pinned at one end is a triangle, and one pinned at both is the
    /// hinge edge itself and is nothing. Each corner copies the corner its
    /// halfedge of @p sources sits on. Returns the new face's slot, or
    /// `kInvalidId` when there was no wall to add.
    u32 addWall(const u32 (&loop)[4], const HalfedgeId (&sources)[4], u32 sourceFace);
    u32 faceCount() const {
        return static_cast<u32>(mapping_.faces.faceValence.size());
    }
    /// One face's corners.
    using Loop = std::vector<Corner>;
    /// Every face added so far as its own corner list, for a tool that grows
    /// corners into faces it has already added (Inset's arcs).
    std::vector<Loop> unpack() const;
    /// Replaces the faces with @p loops. Each face past the ones `unpack` gave
    /// takes the next of @p sources as its source face.
    void repack(const std::vector<Loop>& loops, std::span<const u32> sources);
    /// A mesh face moved onto another vertex at one of its corners.
    void setCorner(u32 corner, u32 vertex) {
        mapping_.faces.cornerVertex.set(corner, vertex);
    }
    /// A mesh face wound the other way, each corner with its own vertex and source.
    void reverseFace(u32 face);
    /// A mesh face's corners replaced by as many others: vertex and source each.
    void setFace(u32 face, std::span<const Corner> corners);

    /// The faces added have no area until the amount lifts them (Extrude,
    /// Inset), so the repair's zero-area rule must not drop them.
    void allowZeroArea() {
        mapping_.mayHaveZeroArea = true;
    }
    /// The tool relies on the repair: a rebuild that changed the faces still
    /// succeeds. Delete's splits of a pinched vertex are wanted (X10), and so
    /// are the ones Slice Split's opened borders make.
    void acceptRepair() {
        acceptRepair_ = true;
    }

    /// Rebuilds @p into, the mesh this was made from or a copy of it. False when
    /// the rebuild failed or, by the rule above, changed the faces; the tool
    /// then refuses, and its scope puts the mesh back.
    bool commit(Mesh& into);
    /// What the rebuild reported, once `commit` ran.
    const detail::RebuildResult& result() const {
        return result_;
    }

private:
    std::vector<u32> snapshot_;
    std::vector<u32> ordinalOf_; ///< Halfedge index -> corner, `kInvalidId` where none.
    std::vector<u32> bases_;     ///< Where each of the mesh's faces' corners begin.
    detail::RebuildMapping mapping_;
    detail::RebuildResult result_;
    bool acceptRepair_ = false;
};

/// Whether a rebuild went as built: it succeeded and needed no repair. The rule
/// `FaceRebuild::commit` applies, for a commit that does not go through it.
inline bool rebuiltAsBuilt(const detail::RebuildResult& result) {
    return result.ok && !result.repair.changed;
}

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
