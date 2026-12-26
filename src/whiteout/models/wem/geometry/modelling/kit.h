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

#include "../modelling_common.h"
#include "../weld.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

struct SliceParams;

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
/// How far an inset corner may reach per unit of amount: past this the two
/// edges have folded back on each other and the miter is meaningless.
constexpr f32 kInsetReach = 50.0f;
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

/// A plane through `origin`, square to the unit `normal`.
struct Plane {
    Vector3f origin{0.0f, 0.0f, 0.0f};
    Vector3f normal{0.0f, 0.0f, 1.0f};

    /// The plane through the origin square to axis @p axis: 0 x, 1 y, 2 z.
    static Plane fromAxis(u32 axis) {
        return Plane{
            Vector3f{0.0f, 0.0f, 0.0f},
            Vector3f{axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f, axis == 2 ? 1.0f : 0.0f}};
    }
    /// How far @p p is off it, on the side the normal faces.
    f32 distance(const Vector3f& p) const {
        return (p - origin).dot(normal);
    }
    /// @p p moved straight onto it.
    Vector3f snap(const Vector3f& p) const {
        return p - normal * distance(p);
    }
    Vector3f reflectPoint(const Vector3f& p) const {
        return p - normal * (2.0f * distance(p));
    }
    /// A direction reflected: the point's reflection with the offset left out.
    Vector3f reflectDirection(const Vector3f& d) const {
        return d - normal * (2.0f * d.dot(normal));
    }
    /// Where it crosses an edge whose ends lie @p first and @p second off it, as
    /// a share of the way from the first; the middle for an edge along it.
    static f32 crossing(f32 first, f32 second) {
        const f32 span = first - second;
        return span == 0.0f ? 0.5f : first / span;
    }
};

/// A plan's motions as a tool lists them: each from where its vertex is now
/// (the origin for one past the positions) unless the tool names another
/// base, and handed to the plan sorted by vertex.
class Motions {
public:
    explicit Motions(const Mesh& mesh) : places_(positionsOf(mesh)) {}

    /// Where @p vertex is now.
    Vector3f placeOf(u32 vertex) const {
        return vertex < places_.size() ? places_[vertex] : Vector3f{0.0f, 0.0f, 0.0f};
    }
    /// @p vertex, from where it is now, @p direction per unit of amount.
    void add(u32 vertex, const Vector3f& direction = Vector3f{0.0f, 0.0f, 0.0f}) {
        addFrom(vertex, placeOf(vertex), direction);
    }
    void addFrom(u32 vertex, const Vector3f& base, const Vector3f& direction) {
        list_.push_back(VertexMotion{vertex, base, direction});
    }
    bool empty() const {
        return list_.empty();
    }
    /// Into @p plan's motions, which are then sorted by vertex.
    void into(ModelPlan& plan) {
        plan.motions.insert(plan.motions.end(), list_.begin(), list_.end());
        list_.clear();
        std::sort(plan.motions.begin(), plan.motions.end(),
                  [](const VertexMotion& a, const VertexMotion& b) { return a.vertex < b.vertex; });
    }

private:
    std::span<const Vector3f> places_;
    std::vector<VertexMotion> list_;
};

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
/// Whether `resampleAtHalf` reads a motion with no direction too.
enum class StillMotions { Skip, Resample };
void resampleAtHalf(const Mesh& mesh, ModelPlan& plan,
                    const std::unordered_map<u32, Vector3f>& raisedBy = {},
                    StillMotions still = StillMotions::Skip);
void applyResamples(Mesh& mesh, std::span<const Resample> resamples);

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
/// Old vertex ids onto `compactInto`'s copy: the same ids when it had no
/// lazy deletes.
struct Compacted {
    std::vector<u32> vertices; ///< empty: nothing moved
    u32 operator()(u32 v) const {
        return vertices.empty() ? v : v < vertices.size() ? vertices[v] : kInvalidId;
    }
};
Compacted compactInto(Mesh& work, std::vector<u32>& into, std::vector<Vector3f>& places);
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
void touchFaces(const Mesh& mesh, ModelPlan& plan);
void freshGroups(Mesh& mesh, const std::vector<u32>& made);

// extrude.cpp
/// Per vertex, whether it lies on @p hinge's line: it cannot move, since its
/// copy would stay on top of it or turn on the spot, a wall of no area
/// (FUZ-11, MTX-12).
std::vector<u8> onHingeLine(const Mesh& mesh, const HingeAxis& hinge);

// border_extrude.cpp
/// The surface at an edge, as the face beside it has it: both unit.
struct EdgeSurface {
    Vector3f outward{0.0f, 0.0f, 0.0f}; ///< Away from the face, in its plane, square to the edge.
    Vector3f normal{0.0f, 0.0f, 1.0f};
};
/// That at the edge of @p inside, by the face it runs along; `outward` is the
/// normal for an edge of no length.
EdgeSurface surfaceAt(const Mesh& mesh, HalfedgeId inside);
inline Vector3f outwardOf(const Mesh& mesh, HalfedgeId inside) {
    return surfaceAt(mesh, inside).outward;
}

// delete_flip.cpp
bool deleteFaces(Mesh& mesh, const std::vector<u8>& gone, std::vector<u32>& reshade);

// cut_slice.cpp
ModelRefusal sliceFaces(Mesh& mesh, const ElementSet& faces, const SliceParams& params,
                        ModelPlan& plan);

// connect.cpp
bool joined(const Topology& topology, u32 a, u32 b);
HalfedgeId cornerAt(const Topology& topology, FaceId face, u32 vertex);
ModelRefusal whyNotCut(const Mesh& mesh, FaceId face, u32 a, u32 b);
FaceId faceWith(const Topology& topology, u32 a, u32 b, std::span<const u8> wanted = {});
FaceId splitFace(Mesh& mesh, FaceId face, u32 a, u32 b);
void countCut(const Mesh& mesh, u32 a, u32 b, ModelPlan& plan);

// symmetry.cpp
void reflectFrames(Mesh& mesh, std::span<const u32> faces, std::span<const u32> vertices,
                   const Plane& plane);
void reverseFrames(Mesh& mesh, std::span<const u32> faces, std::span<const u32> vertices);

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
