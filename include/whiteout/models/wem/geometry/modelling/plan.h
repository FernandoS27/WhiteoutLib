// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file plan.h
 * @brief The contract every tool keeps (EDIT_MODE_MODELLING_DESIGN.md §3.1): what a
 *        tool made, how its amount moves it, and its finish.
 */

#include <cfloat>
#include <memory>
#include <optional>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "../element_set.h"
#include "../ids.h"
#include "../interpolate.h"
#include "../kernel.h"
#include "../mesh.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

/// Why a tool refused, one per sentence the viewer shows (§5.6); `None` when it
/// did not. A refused plan leaves the mesh untouched.
enum class ModelRefusal : u8 {
    None,
    EmptySelection,
    DifferentMeshes,
    WouldPinch,
    CrackNeedsWeld,
    NotAdjacent,
    BorderEdgeRemove,
    BorderEdgeChamfer,
    WouldRepeatVertex,
    WouldDuplicateFace,
    WouldFold,
    CollapseIllegal,
    TargetCollapseIllegal,
    AllFaces,
    ZeroAmount,
    ConcaveTurn,
    DiagonalOutside,
    AdjacentCorners,
    NotOneFace,
    DiagonalExists,
    CapTooShort,
    CrossesSection,
    DissolveVertexIllegal,
    NothingToSlice,
    NoSourceSide,
    WindingDisagrees,
    LoopCountsDiffer,
    SameLoop,
    /// Hinge's edge (§3.8) is not on the selection's boundary -- both sides
    /// selected, or neither -- or its vertex is not an end of a selected edge.
    HingeNotOnBoundary,
    NotBuiltYet,
    /// Make Planar: the points fit no plane -- Best fit over a line, or every
    /// part of *Each part* handed with no normal.
    NoPlane,
    /// Smooth: every chosen point is on a border, which Pin borders holds.
    PinnedBorders,
    /// The mesh's half-edges cannot be built: its face set is not manifold.
    NoConnectivity,
    /// Bridge's edges (§3.16): one or both sides have no border edge.
    InteriorEdges,
    /// Bridge's edges are not two runs, nor one that parts at a corner.
    NeedsTwoRuns,
    /// Bridge's two runs run the same way, their surfaces facing opposite ways:
    /// the band between them would cross itself.
    RunsCross,
};

const char* ToString(ModelRefusal refusal);

/// A vertex a tool placed, as a function of its amount: base + amount * direction.
struct VertexMotion {
    u32 vertex = kInvalidId;
    Vector3f base{0.0f, 0.0f, 0.0f};
    Vector3f direction{0.0f, 0.0f, 0.0f};
};

/// One class of corners (§2.4) whose values depend on the amount: re-sampled
/// from @p source at the class's vertex's new position, and written alike to
/// every corner of the class.
struct Resample {
    u32 targetVertex = kInvalidId;         ///< Skin re-blended, when valid.
    std::vector<HalfedgeId> targetCorners; ///< One class: all get the same bytes.
    SourcePolygon source;                  ///< §2.4, captured at Plan.
};

/// The line a hinge turns about (§3.8): a plan that carries one has an ANGLE
/// for its amount, in degrees, and every motion turns about this line by it.
struct HingeAxis {
    Vector3f origin{0.0f, 0.0f, 0.0f};
    Vector3f axis{0.0f, 0.0f, 1.0f}; ///< Unit. Positive turns by the right hand about it.
};

/// Extrude's walls and how their UVs are laid (`WallUv`); opaque, laid again
/// by `ApplyAmount` at every amount.
struct WallLayout;

/// What a tool made: its topology, fixed; how its amount moves it; what it
/// selects; and why it refused, when it did (then `mesh` is untouched).
struct ModelPlan {
    ModelRefusal refusal = ModelRefusal::None;
    std::vector<VertexMotion> motions;
    /// Per motion, where its vertex stood, for a tool whose motions do not begin
    /// there: a circle's begin at its middle. Empty when every base is the place.
    std::vector<Vector3f> stood;
    std::vector<Resample> resamples;
    f32 amountMin = -FLT_MAX; ///< `AmountRange`'s; 0 lies inside.
    f32 amountMax = FLT_MAX;
    /// Set by Hinge alone: the amount is then an angle in degrees and the
    /// motions turn rather than slide, their `direction` unused. Unbounded.
    std::optional<HingeAxis> hinge;
    ElementSet selection;          ///< The tool's output.
    std::vector<u32> touchedEdges; ///< Edges made or re-shaped: §3.12's derivations.
    std::vector<u32> changedFaces; ///< Faces whose rows `FinishTool` materialises.
    /// The edges a dissolve took AWAY -- To Quads' joins and To Polygons'
    /// dissolves -- numbered as the mesh Plan was handed was numbered.
    ///
    /// `FinishTool` does not remap it, because there is nothing left to remap
    /// to; it is meaningful only against the mesh as it came in, which is
    /// exactly what a preview planning on a copy holds. That is what it is for:
    /// a count says how many edges go, and this says which.
    std::vector<u32> dissolvedEdges;
    /// The custom normals of the faces the motions touch, as they stood before
    /// any amount moved them. `ApplyAmount` holds them at its first call and
    /// turns each from here, so a drag through many amounts ends where one
    /// apply of the last does (EDIT_MODE_NORMALS_DESIGN.md §5.3).
    mutable std::vector<std::pair<u32, Vector3f>> customNormals;
    mutable bool customNormalsHeld = false;
    /// `sharp` on `touchedEdges` as it stood before `PreviewCreases` first wrote
    /// it, in their order: what an edge that is no crease now goes back to.
    mutable std::vector<u8> heldSharp;
    mutable bool sharpHeld = false;
    mutable bool sharpMade = false; ///< The mesh had no `sharp` layer before it.
    /// No edge in `touchedEdges` lies between two faces the mesh had before: the
    /// crease rule then has no earlier angle to keep. A strip that slid sets it,
    /// its walls having area where the motions began.
    bool touchedAreNew = false;
    bool renumbers = true; ///< False for the row-only tools: no element moved id.
    bool fellBack = false; ///< Extrude's Group fell back to Local Normal (§3.8).
    u32 kept = 0;          ///< What the tool left as it was, for the result line.
    u32 changed = 0;       ///< What it did, for the result line.
    /// Why the first of the parts counted in `kept` was left, when a tool did
    /// the rest (X1): Collapse and Remove refuse a part, not the whole.
    ModelRefusal keptBecause = ModelRefusal::None;
    /// Vertices whose faces the tool reshaped without a motion or a touched
    /// edge -- a removal's survivors, a hole's rim: `FinishTool` re-shades the
    /// faces round them (X10). In the ids Plan left.
    std::vector<u32> reshade;
    /// Vertices the tool left with no face: `FinishTool` takes them away.
    std::vector<u32> loose;
    /// Chamfer's (Q3): the mesh as Plan found it. Finished with every motion
    /// still at its base, the tool changed nothing: `FinishTool` puts this back
    /// and refuses `ZeroAmount`, as Blender's Bevel at 0 does.
    std::shared_ptr<const Mesh> unchangedAtZero;
    /// Extrude's walls, when their UVs are laid rather than copied.
    std::shared_ptr<const WallLayout> walls;

    bool refused() const {
        return refusal != ModelRefusal::None;
    }
};

/**
 * @brief §2.4's one value per class, for @p vertex moving to @p to: the corners
 *        at @p vertex grouped by their bytes (bit-equal corners are one class),
 *        in fan order, and one `Resample` per class.
 *
 * Each class samples the first of its faces, in fan order, whose polygon (as
 * captured now) holds @p to, else its first face; so only corners that already
 * differed at the vertex (a seam through it) sample their own face. The class
 * holding the fan's own source face carries the vertex's skin.
 */
std::vector<Resample> ResamplesAt(const Mesh& mesh, VertexId vertex, const Vector3f& to);

/// D14: the nearest amounts either side of 0 at which any drawn triangle of any
/// face the plan moves reaches zero signed area on its Plan-time normal. Every
/// point is linear in the amount, so each area is a quadratic with exact roots.
/// A plan with a `hinge` is left unbounded: its points are not linear in the
/// amount, and a flap may fold right over.
void AmountRange(const Mesh& mesh, ModelPlan& plan);

/// Positions at @p amount (clamped into the plan's range), resamples re-blended,
/// the faces around them re-shaded (§2.7.10). Positions and attributes only:
/// the topology is Plan's. With a `hinge`, the amount is degrees and every
/// motion turns about it; at exactly 0 each base is written back untouched.
void ApplyAmount(Mesh& mesh, const ModelPlan& plan, f32 amount);

/// §3.12's crease rule while a tool is still open: `sharp` on `touchedEdges` as
/// `FinishTool` would leave it from here, and the corners at each edge that
/// changed shaded again. So the preview's shading is the result's.
void PreviewCreases(Mesh& mesh, const ModelPlan& plan, f32 creaseAngle = kDefaultShadingAngle);

/// The end of every tool, in order: §3.12's crease rule (`sharp` on every edge
/// in `touchedEdges` whose dihedral exceeds @p creaseAngle) and `seam`
/// derivation on `touchedEdges`; the re-shade around them; `Canonicalize`
/// (§2.1), renumbering `selection` through its remap; `MaterialiseRows` over
/// `changedFaces` (§2.3); `recomputeBounds`. Nothing on a refused plan. A plan
/// with `unchangedAtZero` whose motions all sit at their bases puts that mesh
/// back and is refused `ZeroAmount` here.
void FinishTool(Mesh& mesh, ModelPlan& plan, f32 creaseAngle = kDefaultShadingAngle);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
