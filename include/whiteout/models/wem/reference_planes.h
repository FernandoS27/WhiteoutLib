// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file reference_planes.h
 * @brief `ReferenceSetup` — the pictures a model is made over: a concept
 *        sheet's front, side and top views, each laid on one side of it.
 *
 * Authoring state like `Model::poses`: saved in the `.wem` (`WDOC` v3) and
 * written to no game's file. The document names the pictures; it holds none.
 */

#include <string>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace whiteout {
namespace models {
namespace wem {

/// The side of the model a plane is seen from.
enum class ReferenceView : u8 { Front, Back, Left, Right, Top, Bottom, Count };

/// The point of the measured region that lands on the plane's spot: its
/// corners, the middles of its edges and its centre, top row first.
enum class ReferenceAnchor : u8 {
    TopLeft,
    Top,
    TopRight,
    Left,
    Centre,
    Right,
    BottomLeft,
    Bottom,
    BottomRight,
    Count
};

/// How a plane meets the model: under it wherever it stands, as a surface
/// that hides what is behind it, or over it to trace through.
enum class ReferenceDraw : u8 { Behind, Scene, Over, Count };

inline const char* ToString(ReferenceView view) {
    constexpr const char* kNames[] = {"Front", "Back", "Left", "Right", "Top", "Bottom"};
    return view < ReferenceView::Count ? kNames[static_cast<u8>(view)] : "Unknown";
}

inline const char* ToString(ReferenceAnchor anchor) {
    constexpr const char* kNames[] = {"TopLeft", "Top",        "TopRight", "Left",       "Centre",
                                      "Right",   "BottomLeft", "Bottom",   "BottomRight"};
    return anchor < ReferenceAnchor::Count ? kNames[static_cast<u8>(anchor)] : "Unknown";
}

inline const char* ToString(ReferenceDraw draw) {
    constexpr const char* kNames[] = {"Behind", "Scene", "Over"};
    return draw < ReferenceDraw::Count ? kNames[static_cast<u8>(draw)] : "Unknown";
}

struct ReferencePlane {
    /// The picture's file, UTF-8: a full path, or one from the `.wem`'s own
    /// folder with `/` between its parts. `Parser` and `Writer` carry it as it
    /// stands; a host that knows where the file is resolves it.
    std::string image;
    /// Named from the `.wem`'s folder when the document is saved, where the two
    /// share a drive, so they can be moved together.
    bool relative = false;
    ReferenceView view = ReferenceView::Front;
    bool shown = true;
    /// The region measured and shown, in the picture's pixels from its
    /// top-left: the whole picture while its size is 0.
    f32 cropX = 0.0f;
    f32 cropY = 0.0f;
    f32 cropW = 0.0f;
    f32 cropH = 0.0f;
    /// The region's size in model units, as it is seen: after the turns.
    f32 width = 100.0f;
    f32 height = 100.0f;
    /// Width and height held to the region's shape.
    bool keepAspect = true;
    /// Quarter turns clockwise, then mirrored left to right.
    u8 turns = 0;
    bool mirror = false;
    ReferenceAnchor anchor = ReferenceAnchor::Bottom;
    /// Where the anchor lands: this far along the view's right and up from
    /// the origin...
    f32 right = 0.0f;
    f32 up = 0.0f;
    /// ...and this far behind it, seen from the view.
    f32 distance = 0.0f;
    f32 opacity = 0.8f;
    ReferenceDraw draw = ReferenceDraw::Behind;
    bool grid = false;
    /// A line every `gridStep` units, on the origin's lines; a stronger one
    /// every `gridMajor` of them (0: none).
    f32 gridStep = 10.0f;
    u32 gridMajor = 5;
    Vector4f gridColor{0.15f, 0.45f, 0.95f, 0.7f};
    /// The object's own extent in the picture, in its pixels (none while its
    /// size is 0): with `fitBox`, it lands on the object's size, and the
    /// plane's size and spot follow.
    f32 boxX = 0.0f;
    f32 boxY = 0.0f;
    f32 boxW = 0.0f;
    f32 boxH = 0.0f;
    bool fitBox = false;

    template <class V>
    void reflect(V& v) {
        v.field("image", image);
        v.field("relative", relative);
        v.field("view", view);
        v.field("shown", shown);
        v.field("cropX", cropX);
        v.field("cropY", cropY);
        v.field("cropW", cropW);
        v.field("cropH", cropH);
        v.field("width", width);
        v.field("height", height);
        v.field("keepAspect", keepAspect);
        v.field("turns", turns);
        v.field("mirror", mirror);
        v.field("anchor", anchor);
        v.field("right", right);
        v.field("up", up);
        v.field("distance", distance);
        v.field("opacity", opacity);
        v.field("draw", draw);
        v.field("grid", grid);
        v.field("gridStep", gridStep);
        v.field("gridMajor", gridMajor);
        v.field("gridColor", gridColor);
        v.field("boxX", boxX);
        v.field("boxY", boxY);
        v.field("boxW", boxW);
        v.field("boxH", boxH);
        v.field("fitBox", fitBox);
    }
};

/// The object the sheet draws, as every plane sized by its box takes it: its
/// length, width and height along the document's X, Y and Z, centred over the
/// origin and standing on the ground. Shared, so the views match.
struct ReferenceObject {
    Vector3f size{100.0f, 100.0f, 100.0f};
    /// The two sizes not typed last follow the boxes' shapes.
    bool proportional = true;
    /// The one typed last: 0 X, 1 Y, 2 Z.
    u8 keep = 0;

    template <class V>
    void reflect(V& v) {
        v.field("size", size);
        v.field("proportional", proportional);
        v.field("keep", keep);
    }
};

struct ReferenceSetup {
    /// The document states its planes, none among them. Off in a file from
    /// before it could: a host may then offer planes it kept elsewhere.
    bool stated = false;
    std::vector<ReferencePlane> planes;
    ReferenceObject object;

    template <class V>
    void reflect(V& v) {
        v.field("stated", stated);
        v.field("planes", planes);
        v.field("object", object);
    }
};

} // namespace wem
} // namespace models
} // namespace whiteout
