// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file posed_mesh.h
 * @brief Every mesh of a document as a static triangle export draws it: posed,
 *        placed where its attachment hangs it, the hidden sections left out
 *        (PRINT_EXPORT_DESIGN §5, §6).
 *
 * STL and 3MF write it directly; the viewer's print export makes its solid
 * from it and decides per section, through `keepSection`, what prints.
 */

#include <functional>
#include <optional>
#include <vector>

#include "whiteout/models/wem/diagnostics.h"
#include "whiteout/models/wem/document.h"
#include "whiteout/models/wem/interchange.h"
#include "whiteout/models/wem/materials/surface_flatten.h"

namespace whiteout {
namespace models {
namespace wem {

/// Why the default rule leaves a section out (`SkipSection`'s verdict).
enum class PosedSkip : u8 {
    None,
    NotInProfile,
    Hidden,         ///< An M3 cloth cage, an M2 disabled submesh.
    Invisible,      ///< The material draws nothing.
    GameComposited, ///< Coloured only by team colour.
    RestHidden,     ///< Alpha-keyed to nothing in the default look, or at the pose given.
};

/// One section as the walk meets it, for `PosedMeshOptions::keepSection`.
struct PosedSection {
    u32 model = 0;
    u32 mesh = 0;
    u32 section = 0;
    u32 materialSlot = kInvalidIndex;
    PosedSkip skip = PosedSkip::None;
};

struct PosedMeshOptions {
    std::optional<PoseAt> pose;
    bool bakeChildModels = true;
    /// Pose the Halfedge `normal` layer too (`PosedMesh::normals`).
    bool normals = false;
    /// Decides each section: given the default verdict, true keeps it. Unset,
    /// a section prints when the verdict is `None`. Sections the walk never
    /// reaches (not in the profile) are not asked.
    std::function<bool(const PosedSection&)> keepSection;
    /// The pose a child model plays where an attachment places it, by its
    /// model index. Unset, or none for a model, it is placed at its bind pose.
    std::function<std::optional<PoseAt>(u32 model)> childPose;
};

struct PosedMesh {
    u32 model = 0;
    u32 mesh = 0;
    const Mesh* source = nullptr;
    /// Vertex domain, model space.
    std::vector<Vector3f> positions;
    /// Three vertex ids a triangle, wound as the model draws it (a
    /// front-culled section's triangles already turned).
    std::vector<u32> triangles;
    /// The halfedge each triangle corner came from: the index of every
    /// Halfedge-domain layer.
    std::vector<u32> corners;
    /// Per corner (three a triangle), the posed unit normal; empty unless
    /// asked for, or when the mesh has none.
    std::vector<Vector3f> normals;
    /// The face slot each triangle came from, and its section.
    std::vector<u32> faceSlot;
    std::vector<u32> section;
    /// Per material slot of the model, its flattened surface where bound.
    const std::vector<std::optional<FlatSurface>>* surfaces = nullptr;
};

/// Visits every mesh of @p document a static export draws, posed at
/// `options.pose`, each attached child model at its attach point when
/// `options.bakeChildModels`. Skipped sections are tallied into
/// @p diagnostics as every exporter words them.
void ForEachPosedMesh(const Document& document, ProfileId profile, const PosedMeshOptions& options,
                      Diagnostics& diagnostics, const std::function<void(const PosedMesh&)>& visit);

/// The same with the default section rule.
void ForEachPosedMesh(const Document& document, ProfileId profile, const std::optional<PoseAt>& pose,
                      bool bakeChildModels, Diagnostics& diagnostics,
                      const std::function<void(const PosedMesh&)>& visit);

} // namespace wem
} // namespace models
} // namespace whiteout
