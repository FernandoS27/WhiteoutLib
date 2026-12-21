// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// What the modelling sources share: the helpers one tool's file defines and
/// another's calls, each defined with its comment in the file named above it,
/// and the types and constants they pass between them.

#include <algorithm>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include <whiteout/models/wem/geometry/interpolate.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../weld.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace modellingdetail {

// A name stands for one value: a site that needs another keeps its own.
constexpr f32 kRadiansPerDegree = 3.14159265358979f / 180.0f;
constexpr f64 kPi = 3.14159265358979323846;
/// How near parallel two unit directions may come: within a degree.
constexpr f32 kSineOfOneDegree = 0.0174524f;
constexpr f32 kCosineOfOneDegree = 0.9998477f;
/// The most segments Extrude and Chamfer take, and Inset's corner segments.
constexpr u32 kMaxSegments = 64u;
constexpr u32 kMaxCornerSegments = 16u;
/// The UV and colour sets a tool carries across: `names::uv(0)` to `names::uv(7)`.
constexpr u32 kMaxUvSets = 8;
/// A length, area or weight this small is zero: nothing to normalise or divide by.
constexpr f32 kNegligible = 1e-12f;
constexpr f64 kNegligible64 = 1e-12;
/// A size under this share of the shape's own (its span squared, or two
/// lengths' product) is flat.
constexpr f32 kFlatRatio = 1e-6f;
constexpr f64 kFlatRatio64 = 1e-6;
/// Two parameters or costs this close are a tie.
constexpr f64 kTie = 1e-6;
/// Two UVs this close are one.
constexpr f32 kSameUv = 1e-6f;
/// A direction the caller gives that is shorter than this was not given.
constexpr f32 kGivenDirection = 1e-6f;

/// An ordered pair as one map key: @p a in the high half, @p b in the low.
constexpr u64 pairKey(u32 a, u32 b) {
    return (static_cast<u64>(a) << 32) | b;
}

/// An unordered pair as one map key: the lower first.
constexpr u64 unorderedKey(u32 a, u32 b) {
    return pairKey(std::min(a, b), std::max(a, b));
}

/// @p v's point in @p points, or @p v itself past the table's end.
inline u32 pointOf(const PointTable& points, u32 v) {
    return v < points.pointOf.size() ? points.pointOf[v] : v;
}

// plan.cpp
Vector3d newell(std::span<const Vector3f> loop);
Vector3d newellUnit(std::span<const Vector3f> loop);
std::vector<u32> facesAround(const Mesh& mesh, std::span<const u32> vertices);
std::vector<u32> facesBeside(const Mesh& mesh, std::span<const u32> edges);
std::vector<u32> loopOf(const Topology& topology, FaceId face);
std::vector<Vector3f> placesOf(std::span<const Vector3f> positions, std::span<const u32> loop);
std::vector<u32> drawnOf(const Mesh& mesh, FaceId face);
bool sameCorner(const Mesh& mesh, HalfedgeId a, HalfedgeId b);
std::vector<Resample> resamplesAt(const Mesh& mesh, VertexId vertex, const Vector3f& to,
                                  std::unordered_map<u32, SourcePolygon>& captured);

// join_dissolve.cpp
void storeRows(Mesh& mesh, const std::unordered_map<u32, std::vector<u32>>& rows,
               const std::vector<u32>& cleared);

/// X4: how far towards a collapse an amount may go. The root itself is a face
/// of no area or an edge of no length, so the range stops a hundredth short.
constexpr f32 kShortOfCollapse = 0.99f;

// join_dissolve.cpp
Vector3d triangleNormal(const Vector3f& a, const Vector3f& b, const Vector3f& c);

// weld_tools.cpp
std::vector<u32> membersOfPoint(const Mesh& mesh, const PointTable& points, u32 vertex);
ModelRefusal whyNotCollapsed(const welddetail::Candidate& candidate,
                             const std::vector<u32>& survivors);

/// The edges a rename folds together: a face it shrinks to two corners goes,
/// and its sides become one edge between them. The rebuild combines a closed
/// edge's two sides, but a side on the border has no corner to carry it, so
/// each fold's Edge layers are gathered here (Bool ORs, F32 takes the maximum)
/// and written on the edge the rebuild made (COL-8).
struct Fold {
    u32 a = kInvalidId;
    u32 b = kInvalidId;
    std::vector<std::vector<u8>> values; ///< Per layer of `Folds::layers`.
};

struct Folds {
    std::vector<std::string> layers; ///< The Edge layers, by name.
    std::vector<Fold> folds;
};

// weld_tools.cpp
Folds foldsOf(const Mesh& mesh, const std::vector<u32>& survivorOf,
              const welddetail::Candidate& candidate);
void writeFolds(Mesh& mesh, const Folds& folds, const std::vector<u32>& newId);
std::vector<u32> joinLanded(const Mesh& mesh, const FaceSet& set,
                            const welddetail::FaceTable& table, std::vector<u32>& into,
                            const std::vector<Vector3f>& places);
void zipAround(const Mesh& mesh, const PointTable& points, const std::vector<u32>& members,
               std::vector<u32>& into);
void settleChains(std::vector<u32>& into);
void compactInto(Mesh& work, std::vector<u32>& into, std::vector<Vector3f>& places,
                 std::vector<u32>& named);
std::vector<u32> pointClosed(const Mesh& mesh, const PointTable& points,
                             const std::vector<u32>& vertices);

// selection.cpp
std::vector<u32> liveFaces(const Topology& topology, std::vector<u32> faces);
std::vector<u32> liveEdges(const Topology& topology, std::vector<u32> edges);
std::vector<u32> liveVertices(const Topology& topology, std::vector<u32> vertices);
bool everyFace(const Topology& topology, const std::vector<u32>& chosen);
std::vector<u8> maskOf(const std::vector<u32>& ids, std::size_t count);
const PointTable& tableFor(const PointTable& points, u32 vertexCount);
std::vector<u32> verticesOf(const Mesh& mesh, const PointTable& points,
                            const ElementSet& selection);

// collapse_remove.cpp
bool foldsOver(std::span<const Vector3f> places);

// regions.cpp
Vector3f faceArea(const Mesh& mesh, FaceId face);
std::optional<Vector3f> miterOf(const Vector3f& first, const Vector3f& second, f32 fold);
Vector3f turned(const Vector3f& v, const Vector3f& axis, f32 c, f32 s);
Vector3f turned(const Vector3f& v, const Vector3f& axis, f32 radians);
Vector3f unitOr(const Vector3f& v, const Vector3f& fallback);
std::unordered_map<u32, u32> cornerOrdinals(const std::vector<u32>& snapshot);
std::vector<u32> cornerBases(const FaceSet& faces);
void touchFaces(const Mesh& mesh, ModelPlan& plan);
void freshGroups(Mesh& mesh, const std::vector<u32>& made);

// connect.cpp
bool joined(const Topology& topology, u32 a, u32 b);
HalfedgeId cornerAt(const Topology& topology, FaceId face, u32 vertex);
ModelRefusal whyNotCut(const Mesh& mesh, FaceId face, u32 a, u32 b);

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
