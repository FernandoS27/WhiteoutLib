// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file shells.h
 * @brief *Shells*: the posed surface made a closed, outward solid, keeping
 *        every modelled edge (PRINT_EXPORT_DESIGN §9).
 *
 * The steps run in the design's order, each callable alone for its test:
 * clean, weld, fans, parts, orient, open parts (socket or sheet), sheets,
 * unite. Every step carries the corner values; the faces a step makes say
 * how they were made (`Made`), which is the colour rule they take.
 */

#include <functional>
#include <span>
#include <vector>

#include "surface.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {
namespace print {

/// What an open part is closed as. `Auto` decides by the loop measure.
enum class OpenRule : u8 { Auto, Fill, Thicken };

struct UniteWatch {
    /// The shells settled so far, of all the union was given.
    std::function<void(u32 done, u32 total)> progress;
    /// True stops at the next union. Asked from any of its threads.
    std::function<bool()> cancelled;
};

struct ShellsOptions {
    /// The minimum wall, in the surface's units.
    f32 wall = 1.0f;
    bool unite = true;
    /// A border loop under this `length² ÷ part area` is a socket.
    f32 socketMeasure = 8.0f;
    /// Per part (index = `Surface::part`), its rule; parts past the end `Auto`.
    std::vector<OpenRule> rules;
    const UniteWatch* watch = nullptr;
};

struct CleanResult {
    u32 zeroArea = 0;      ///< Faces with no area dropped.
    u32 duplicates = 0;    ///< Faces on the same points the same way round, dropped.
    u32 twoSidedPairs = 0; ///< Faces on the same points the other way round: one kept.
    /// Parts that lost every face to the clean: hidden by a bone scaled to nothing.
    std::vector<u32> emptied;
    /// Parts that had a two-sided pair.
    std::vector<u32> twoSided;
};

/// Step 1: drops faces with no area and folds coincident pairs to one face.
CleanResult DropDeadFaces(Surface& surface, f32 tolerance);

/// Step 2: points within @p tolerance of each other become one. Faces left
/// with two corners on one point go. Returns the points merged.
u32 WeldPoints(Surface& surface, f32 tolerance);

struct FanResult {
    u32 edges = 0;   ///< Edges three or more faces shared.
    u32 pinched = 0; ///< Points split because their faces did not form one fan.
};

/// Step 3: every edge keeps at most two faces, those that continue each
/// other (opposite winding, the flattest turn); the rest let go of it, and a
/// point whose faces do not form one fan becomes one point a fan.
FanResult SplitFans(Surface& surface);

/// The edge-connected parts of a surface after `SplitFans`.
struct Islands {
    std::vector<u32> islandOf; ///< Per triangle.
    u32 count = 0;
    std::vector<u8> closed; ///< Per island: every edge has two faces.
};

Islands FindIslands(const Surface& surface);

struct OrientResult {
    u32 flippedFaces = 0;  ///< Faces turned to agree with their neighbours.
    u32 reversed = 0;      ///< Islands turned round as a whole.
    u32 nonOrientable = 0; ///< Islands no winding fits (a Möbius strip).
};

/// Step 5: winding made consistent within each island, then each closed island
/// outward by its volume and each open one by its posed normals.
OrientResult OrientOutward(Surface& surface, const Islands& islands);

struct OpenResult {
    u32 sockets = 0;       ///< Loops capped.
    u32 fannedCaps = 0;    ///< Of those, closed with a fan to the centre: the outline folds.
    u32 sheets = 0;        ///< Islands thickened.
    u32 thinnedPoints = 0; ///< Points thickened less than the wall: it would have turned a face.
    /// The parts an open island held, ascending.
    std::vector<u32> openParts;
};

/// Steps 6 and 7: each open island's border loops measured; a body's sockets
/// capped, a sheet thickened by the wall, inward, its back and rim marked.
OpenResult CloseOpenParts(Surface& surface, const Islands& islands, const ShellsOptions& options);

/// Step 8: every triangle whose area a mesh reads as none mended rather than
/// dropped, since a closed shell that loses one is open and no union takes it.
/// Its long side is flipped over to its neighbour, or two points closer than a
/// hundred welds are made one. Returns the triangles mended.
u32 MendSlivers(Surface& surface);

struct UniteResult {
    bool ran = false;
    bool ok = false;      ///< Every shell that meets another is in the union.
    bool cancelled = false; ///< The surface is then as it was.
    u32 inputs = 0;
    u32 merged = 0;       ///< Shells the union took.
    /// Shells whose union with the rest would open an edge, left apart as modelled.
    u32 keptApart = 0;
    u32 failedFaces = 0;  ///< The kernel's own count.
    u32 openEdges = 0;    ///< Left open by the first union of every shell that may meet.
    /// Why the kernel refused, when it did (`ToString(BooleanRefusal)`), else null.
    const char* refusal = nullptr;
};

/// Step 9: the closed islands whose boxes meet are the inputs of one union.
/// Where that comes back open, the shells its open edges are on (each crosses
/// itself, which the kernel does not cut) are left out and the rest united;
/// then each of them joins that body unless the two alone open an edge.
UniteResult Unite(Surface& surface, const UniteWatch* watch = nullptr);

struct ShellsResult {
    CleanResult clean;
    u32 welded = 0;
    FanResult fans;
    u32 islands = 0;
    OrientResult orient;
    OpenResult open;
    u32 mended = 0; ///< `MendSlivers`.
    UniteResult unite;
};

/// Steps 1 to 9 in order. The surface's units are those of @p options.wall.
ShellsResult MakeShells(Surface& surface, const ShellsOptions& options);

} // namespace print
} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
