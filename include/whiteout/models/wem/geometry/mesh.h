// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file mesh.h
 * @brief `Mesh` and `MeshSection` (WEM v3, design §5.5, §5.9).
 *
 * **A section is not a face range.** Revision 1 made a submesh a contiguous face
 * range and required faces to stay sorted by submesh — an invariant that does not
 * survive an editing kernel, because the first `deleteFace` or `splitEdge` breaks
 * it and re-sorting after every edit is not an option. So the binding inverts:
 * the `section` Face attribute is authoritative, a face knows its section, and
 * sections impose no ordering. A face created by a split inherits its parent's
 * value, which is the behaviour you want and costs nothing.
 *
 * **Connectivity is built, not stored** (§5.9). The mesh's own form is the
 * indexed face set; `ensureConnectivity()` builds the half-edge arrays from it
 * and `invalidateConnectivity()` drops them. The bulk conversion path
 * (`.m3` -> WEM -> `.m3` with no editing) touches neither, so it never pays the
 * ~52 B/triangle.
 */

#include <optional>
#include <string>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/compatibility.h>

#include "../bounds.h"
#include "../native/m3_native.h"
#include "../native_bag.h"
#include "../profile.h"
#include "attributes.h"
#include "repair.h"
#include "skin.h"
#include "symmetry_form.h"
#include "topology.h"
#include "triangulation.h"

namespace whiteout {
namespace models {
namespace wem {

/**
 * @brief The per-profile native record of a draw section.
 *
 * P3 turns this into the profile-scoped variant of §7.3 — the D3 geoset
 * descriptor, the M3 batch's own fields, and so on. It is an empty struct until
 * then so that `MeshSection`'s shape is final from P1 and nothing has to move
 * when the variant arrives.
 */
/// A section's format leftovers -- MDX `selectionFlags`, M2 `skinSectionId`
/// and `materialLayer`. The shared bag (`native_bag.h`); see `NodeNative`.
using SectionNative = NativeBag;

/// @bind flags
enum class SectionFlags : u32 {
    None = 0,
    Hidden = 0x1,          ///< M3's per-batch visibility bit; the section is not submitted.
    ClothSimulated = 0x2,  ///< The section's vertices are driven by cloth.
    ClothInfluenced = 0x4, ///< The section is deformed by cloth it does not own.
    Billboard = 0x8,       ///< The section is oriented per view rather than by its node.
    /// MDX's GEOA `DropShadow`: the bones linked to this mesh
    /// (`BonePayload::gateMesh`) are placed as a drop shadow.
    ProjectedShadow = 0x10,
};

constexpr SectionFlags operator|(SectionFlags a, SectionFlags b) {
    return static_cast<SectionFlags>(static_cast<u32>(a) | static_cast<u32>(b));
}
constexpr SectionFlags operator&(SectionFlags a, SectionFlags b) {
    return static_cast<SectionFlags>(static_cast<u32>(a) & static_cast<u32>(b));
}
inline SectionFlags& operator|=(SectionFlags& a, SectionFlags b) {
    a = a | b;
    return a;
}
constexpr bool hasFlag(SectionFlags value, SectionFlags bit) {
    return (static_cast<u32>(value) & static_cast<u32>(bit)) != 0;
}

/// The node whose animated visibility gates a section's draw, in the shared
/// section bag: M3's per-batch `visibilityBone`, which is a bone index and not
/// the count its field name claims. `SectionFlags::Hidden` says "never drawn";
/// this says "drawn while that node's visibility flag is set", which is a
/// different and animated thing.
///
/// It holds a **node index**, so it is one of §10.6's referencers even though it
/// is not a field: `RemoveNodes` and `RetargetSkeleton` both remap it, and a
/// reader that resolves it against the wrong node list gates the wrong geoset.
/// It lives in the bag rather than in a field of its own only because promoting
/// it would take a container version with it.
inline constexpr const char* kSectionVisibilityNode = "visibilityBone";

/// The source's own "no gate, always drawn", stored rather than omitted.
inline constexpr i64 kSectionAlwaysDrawn = 0xFFFF;

/// A section's bag key: the node an `.m3` region names as its root bone (REGN
/// `rootBone`). A node index, and so a referencer like the gate above; a
/// section without one takes its palette's first bone, as every shipped
/// region does.
inline constexpr const char* kSectionRootBone = "rootBone";

/// Metadata only; one per draw section. The faces that belong to it are the ones
/// whose `section` attribute names it.
struct MeshSection {
    std::string name;
    /// -> `Model::materialSlots[]`, or `kInvalidIndex` for NO MATERIAL: a
    /// section made by an editor before one has been chosen for it. The
    /// sentinel is the emitter links' (§10.9), so one rule covers both, and
    /// every profile draws such a section as plain white (`toMdx` writes it a
    /// blank SD material; a profile that cannot say "none" must write one).
    u32 materialSlot = 0;
    ProfileMask profiles = kAllProfiles; ///< Which profiles draw this section (§6).
    std::optional<u32> rigidNode;        ///< Set: every vertex binds here at weight 1 (§5.6).
    u16 selectionGroup = 0;              ///< MDX geoset group / M2 skinSectionId.
    SectionFlags flags = SectionFlags::None;
    Extent bounds; ///< Derived, recomputed.
    SectionNative native;

    template <class V>
    void reflect(V& v) {
        v.field("name", name);
        v.field("materialSlot", materialSlot);
        v.field("profiles", profiles);
        v.optional("rigidNode", rigidNode);
        v.field("selectionGroup", selectionGroup);
        v.field("flags", flags);
        v.field("bounds", bounds);
        v.field("native", native);
    }
};

// ============================================================================
// Mesh
// ============================================================================

/// `Mesh::lodLevel` of a mesh drawn at every level of detail: the file's -1.
inline constexpr u32 kAllLods = 0xFFFFFFFFu;

class Mesh;

namespace geom {
struct CanonicalRemap;
// Declared here for `Mesh`'s friendship; ops.h documents them.
CanonicalRemap Canonicalize(Mesh& mesh);
bool NumberingDirty(const Mesh& mesh);
} // namespace geom

/// @bind methods
class Mesh {
public:
    std::string name;
    /// 0, or `kAllLods`: a document holds no other level
    /// (`DropLevelsOfDetail`, EDIT_MODE_MODELLING_DESIGN.md §8.1).
    u32 lodLevel = 0;
    geom::AttributeSet attributes; ///< Includes the `section` Face layer.
    geom::SkinBinding skin;
    std::vector<MeshSection> sections;
    geom::RepairLog repairLog; ///< What import had to do to make this a manifold (§5.3).
    Extent bounds;
    /// Per face slot, the triangles a polygon is drawn and written as
    /// (EDIT_MODE_MODELLING_DESIGN.md §2.3). Empty on an all-triangle mesh.
    geom::FaceTriangulation triangulation;
    /// The `MSEC` records an `.m3` division held, as read: the bounds the game
    /// culls it by and their AnimRef. `nodeIndex` names a node -- a §10.6
    /// referencer, the bone's own index on import. `MESH` v3.
    std::vector<native::M3MeshSection> sc2Bounds;
    /// The symmetry the editor keeps this mesh in while it is edited
    /// (EDIT_MODE_SYMMETRY_DESIGN.md §5); none with the mode off. Authoring
    /// state, written to no game's file. The copies are found by the mesh's
    /// numbering (`geom::FindCopies`), so one that another program edited may
    /// not have them, and one it moved has its form read again
    /// (`geom::RefitForm`). `MESH` v4.
    /// @bind skip — the editor's own state, of types no binding has.
    std::optional<geom::SymmetrySetting> symmetry;

    // --- geometry ------------------------------------------------------------

    /**
     * @brief The indexed face set — the mesh's own form.
     *
     * Regenerated from the connectivity first when an edit has made it stale, so
     * this is always current even mid-edit.
     */
    const geom::FaceSet& faceSet() const;

    /// Replaces the geometry. Drops any connectivity and the stored
    /// triangulation, and resizes the Vertex and Face attribute domains to match;
    /// Halfedge and Edge domains are sized by `ensureConnectivity`, since only the
    /// build knows how many there are.
    void setFaceSet(geom::FaceSet faces);

    bool hasConnectivity() const {
        return connectivity_;
    }

    /**
     * @brief Builds the half-edge arrays if they are not already there.
     *
     * Deterministic and idempotent. Fails only on a non-manifold face set, which
     * `MeshBuilder` cannot produce — a mesh that came through the builder always
     * builds.
     */
    geom::BuildResult ensureConnectivity();

    /// Drops the half-edge arrays, syncing the face set first if an edit made it
    /// stale. When an edit renumbered the connectivity, it is canonicalized
    /// first (`geom::Canonicalize`): lazily deleted elements are compacted and
    /// the Halfedge and Edge layers carried to the numbering a rebuild gives, so
    /// ids held across this call are renumbered. The geometry is unchanged.
    void invalidateConnectivity();

    /// Mutable connectivity. Marks the face set stale, so the next `faceSet()`
    /// regenerates. Only valid after `ensureConnectivity()`.
    geom::Topology& topology();
    const geom::Topology& topology() const {
        return topology_;
    }

    // --- counts, whichever form is current -----------------------------------

    u32 vertexCount() const;
    u32 faceCount() const;

    // --- sections -------------------------------------------------------------

    /// Each face's section, from the `section` Face layer. Empty when the mesh
    /// has none; its faces are in section 0 then.
    std::span<const u32> faceSections() const;
    /// The same to write, the layer made if absent.
    /// @bind skip — a writer is C++'s; a host sets the layer through the mesh.
    geom::LayerWriter<u32> editFaceSections();

    /// Faces belonging to @p section, in face order. A bucket pass at the point
    /// of use, which is what replaces the old sorted-range invariant.
    std::vector<u32> facesOfSection(u32 section) const;

    // --- derived data ---------------------------------------------------------

    /// Recomputes `bounds` and every section's `bounds` from `position`.
    void recomputeBounds();

    /**
     * @brief The mesh's serialized form.
     *
     * Connectivity is **not** in it. The half-edge arrays are a derived cache
     * that `ensureConnectivity` rebuilds deterministically from the face set, so
     * storing them would be storing a second copy of the same information and
     * inviting the two to disagree. The face set is the on-disk form (§5.9).
     *
     * This is the one place a reflected struct has to know which direction it is
     * being visited in: writing has to flush a face set an edit left stale, and
     * reading has to drop a connectivity cache that describes the previous
     * contents.
     */
    template <class V>
    void reflect(V& v) {
        v.field("name", name);
        v.field("lodLevel", lodLevel);

        if constexpr (!V::kReading) {
            syncFaceSet();
        }
        v.field("faceSet", faces_);
        if constexpr (V::kReading) {
            topology_ = geom::Topology{};
            connectivity_ = false;
            facesStale_ = false;
            numberingDirty_ = false;
        }

        v.field("attributes", attributes);
        v.field("skin", skin);
        v.field("sections", sections);
        v.field("repairLog", repairLog);
        v.field("bounds", bounds);
        v.since(2).field("triangulation", triangulation);
        v.since(3).inlineList("sc2Bounds", sc2Bounds);
        v.since(4).optional("symmetry", symmetry);
    }

private:
    friend geom::CanonicalRemap geom::Canonicalize(Mesh& mesh);
    friend bool geom::NumberingDirty(const Mesh& mesh);

    void syncFaceSet() const;

    mutable geom::FaceSet faces_;
    geom::Topology topology_;
    bool connectivity_ = false;
    mutable bool facesStale_ = false;
    /// An edit may have numbered halfedges and edges other than a fresh build
    /// of the face set would (EDIT_MODE_MODELLING_DESIGN.md §2.1). Set wherever
    /// `facesStale_` is, cleared only by a fresh build.
    bool numberingDirty_ = false;
};

} // namespace wem
} // namespace models
} // namespace whiteout
