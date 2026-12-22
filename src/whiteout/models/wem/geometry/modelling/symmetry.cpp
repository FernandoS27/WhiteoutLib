// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/geometry/modelling/symmetry.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <numeric>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/cut_slice.h>
#include <whiteout/models/wem/geometry/modelling/plan.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/geometry/select.h>
#include <whiteout/models/wem/geometry/shading.h>
#include <whiteout/models/wem/geometry/triangulation.h>

#include "../modelling_common.h"
#include "../rebuild.h"
#include "face_rebuild.h"
#include "kit.h"
#include "regions.h"
#include "tool_scope.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace {

using modellingdetail::deleteFaces;
using modellingdetail::everyFace;
using modellingdetail::FaceRebuild;
using modellingdetail::freshGroups;
using modellingdetail::kNegligible;
using modellingdetail::loopOf;
using modellingdetail::maskOf;
using modellingdetail::Plane;
using modellingdetail::positionsOf;
using modellingdetail::reflectFrames;
using modellingdetail::sliceFaces;
using modellingdetail::sortedUnique;
using modellingdetail::ToolScope;

/// @p bone's mirror through @p boneMirror; one with none keeps itself and is
/// counted in @p kept.
u32 mirrorBone(std::span<const u32> boneMirror, u32 bone, u32& kept) {
    if (bone < boneMirror.size() && boneMirror[bone] != kInvalidId) {
        return boneMirror[bone];
    }
    ++kept;
    return bone;
}

/// Every influence of @p vertex through `mirrorBone`.
void mirrorBones(SkinBinding& skin, u32 vertex, std::span<const u32> boneMirror, u32& kept) {
    const std::span<const Influence> was = skin.forVertex(vertex);
    if (was.empty()) {
        return;
    }
    std::vector<Influence> now(was.begin(), was.end());
    for (Influence& one : now) {
        one.bone = mirrorBone(boneMirror, one.bone, kept);
    }
    skin.assignVertex(vertex, now);
}

/// The shading frames on @p faces' corners and on @p vertices: each normal
/// through @p normal, each binormal and tangent through @p along, and each
/// tangent's `w` times @p hand, which is -1 for a mirrored island.
template <class Normal, class Along>
void turnFrames(Mesh& mesh, std::span<const u32> faces, std::span<const u32> vertices,
                Normal normal, Along along, f32 hand = -1.0f) {
    const Topology& topology = std::as_const(mesh).topology();
    std::vector<u32> corners;
    for (const u32 f : faces) {
        if (f < topology.faceCount() && !topology.isDeleted(FaceId(f))) {
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                corners.push_back(static_cast<u32>(h.index()));
            }
        }
    }
    for (const auto& [domain, at] : {std::pair{Domain::Halfedge, std::span<const u32>(corners)},
                                     std::pair{Domain::Vertex, vertices}}) {
        const std::span<Vector3f> normals = mesh.attributes.get<Vector3f>(names::kNormal, domain);
        const std::span<Vector3f> binormals =
            mesh.attributes.get<Vector3f>(names::kBinormal, domain);
        const std::span<Vector4f> tangents = mesh.attributes.get<Vector4f>(names::kTangent, domain);
        for (const u32 i : at) {
            if (i < normals.size()) {
                normals[i] = normal(normals[i]);
            }
            if (i < binormals.size()) {
                binormals[i] = along(binormals[i]);
            }
            if (i < tangents.size()) {
                const Vector3f t = along(Vector3f{tangents[i].x, tangents[i].y, tangents[i].z});
                tangents[i] = {t.x, t.y, t.z, hand * tangents[i].w};
            }
        }
    }
}

/// The planes with unit normals; none when one has no direction.
std::vector<Plane> unitPlanes(std::span<const SymmetryPlane> planes) {
    std::vector<Plane> out;
    for (const SymmetryPlane& one : planes) {
        if (!(one.normal.length() > kNegligible)) {
            return {};
        }
        out.push_back(Plane{one.origin, one.normal.normalized()});
    }
    return out;
}

/// The most planes: three square to each other.
constexpr std::size_t kMaxPlanes = 3;
/// The most wedges: a form may come from a file, whose count can be any number.
constexpr u32 kMaxWedges = 4096;
constexpr f64 kTurn = 6.283185307179586;

/// A `SymmetryForm` worked out: what bounds the source, and where each copy puts
/// a place or a direction of it. Every reader of a form goes through this one.
class Copies {
public:
    explicit Copies(const SymmetryForm& form) {
        if (!form.turns) {
            sides_ = unitPlanes(form.planes);
            if (sides_.size() > kMaxPlanes) {
                sides_.clear();
            }
            for (std::size_t i = 0; i < sides_.size(); ++i) {
                across_.push_back(1u << i);
            }
            count_ = sides_.empty() ? 0u : (1u << sides_.size()) - 1u;
            return;
        }
        const SymmetryTurns& turns = *form.turns;
        const f32 length = turns.axis.length();
        if (turns.count < 2 || turns.count > kMaxWedges || !(length > kNegligible)) {
            return;
        }
        origin_ = turns.origin;
        axis_ = turns.axis * (1.0f / length);
        const Vector3f start = turns.start - axis_ * turns.start.dot(axis_);
        if (!(start.length() > kNegligible)) {
            return;
        }
        start_ = start.normalized();
        aside_ = cross(axis_, start_);
        wedges_ = turns.count;
        mirrored_ = turns.mirrored;
        const auto [c, s] = turnBy(1, mirrored_ ? 2 * wedges_ : wedges_);
        sides_ = {Plane{origin_, aside_}, Plane{origin_, start_ * s - aside_ * c}};
        if (mirrored_) {
            // The second side's image is the wedge's own other half; the first
            // side's is that half of the wedge before it.
            across_ = {2 * wedges_ - 1, 1u};
        }
        count_ = (mirrored_ ? 2 * wedges_ : wedges_) - 1;
    }

    /// Copies, the source not counted: none for a form that makes none.
    u32 count() const {
        return count_;
    }
    /// Wedges round the line; 0 for planes.
    u32 wedges() const {
        return wedges_;
    }
    /// Radial, with each wedge its own mirror image.
    bool mirrored() const {
        return mirrored_;
    }
    /// What bounds the source, each facing into it.
    const std::vector<Plane>& sides() const {
        return sides_;
    }
    /// Per side, the copy that is its mirror image: none where the sides are cuts.
    const std::vector<u32>& across() const {
        return across_;
    }
    /// Whether copy @p copy is a mirror image, and so wound the other way.
    bool reversed(u32 copy) const {
        return wedges_ == 0 ? std::popcount(copy) % 2 != 0 : mirrored_ && (copy & 1u) != 0;
    }
    /// The copy that undoes @p copy.
    u32 inverse(u32 copy) const {
        if (wedges_ == 0 || reversed(copy)) {
            return copy; // a mirror image of a mirror image
        }
        const u32 step = mirrored_ ? 2u : 1u;
        return ((wedges_ - copy / step) % wedges_) * step;
    }
    Vector3f place(u32 copy, Vector3f p) const {
        for (std::size_t i = 0; i < sides_.size(); ++i) {
            if (mirrorsIn(copy, i)) {
                p = sides_[i].reflectPoint(p);
            }
        }
        const u32 turn = turnOf(copy);
        return turn == 0 ? p : origin_ + turned(turn, p - origin_);
    }
    Vector3f direction(u32 copy, Vector3f d) const {
        for (std::size_t i = 0; i < sides_.size(); ++i) {
            if (mirrorsIn(copy, i)) {
                d = sides_[i].reflectDirection(d);
            }
        }
        const u32 turn = turnOf(copy);
        return turn == 0 ? d : turned(turn, d);
    }
    /// The copy whose part @p p is in: 0 for the source's own, its sides included.
    u32 partOf(const Vector3f& p, f32 tolerance) const {
        u32 part = 0;
        if (wedges_ == 0) {
            for (std::size_t i = 0; i < sides_.size(); ++i) {
                part |= sides_[i].distance(p) < -tolerance ? 1u << i : 0u;
            }
            return part;
        }
        if (inside(p, tolerance)) {
            return 0;
        }
        for (part = 1; part < count_ && !inside(place(inverse(part), p), tolerance); ++part) {
        }
        return part;
    }
    /// @p p held to the source: stopped at a side it is past by more than
    /// @p slack, and put on every side whose bit @p seams has.
    Vector3f held(Vector3f p, u32 seams, f32 slack) const {
        for (std::size_t i = 0; i < sides_.size(); ++i) {
            const f32 d = sides_[i].distance(p);
            if (d < -slack || (d > slack && ((seams >> i) & 1u) != 0)) {
                p = sides_[i].snap(p);
            }
        }
        // A wedge's sides are not square to each other: on one can be off the
        // other again, and what belongs on both, or is past both, is on the line.
        if (wedges_ != 0) {
            const bool both = (seams & 3u) == 3u;
            for (std::size_t i = 0; i < sides_.size(); ++i) {
                const f32 d = sides_[i].distance(p);
                if (d < -slack || (d > slack && both)) {
                    return origin_ + axis_ * (p - origin_).dot(axis_);
                }
            }
        }
        return p;
    }
    /// How far along the first side from the line @p p is.
    f32 along(const Vector3f& p) const {
        return (p - origin_).dot(start_);
    }

private:
    static std::pair<f32, f32> turnBy(u32 part, u32 of) {
        const f64 angle = kTurn * static_cast<f64>(part) / static_cast<f64>(of);
        // A quarter turn is one exactly, so a square's corners stay whole numbers.
        const auto whole = [](f64 x) {
            const f64 near = std::round(x);
            return static_cast<f32>(std::abs(x - near) < 1e-12 ? near : x);
        };
        return {whole(std::cos(angle)), whole(std::sin(angle))};
    }
    u32 turnOf(u32 copy) const {
        return wedges_ == 0 ? 0u : mirrored_ ? copy >> 1 : copy;
    }
    /// Whether @p copy is reflected in side @p side, before any turn.
    bool mirrorsIn(u32 copy, std::size_t side) const {
        return wedges_ == 0 ? ((copy >> side) & 1u) != 0 : side == 1 && reversed(copy);
    }
    Vector3f turned(u32 turn, const Vector3f& d) const {
        const auto [c, s] = turnBy(turn, wedges_);
        const f32 x = d.dot(start_);
        const f32 y = d.dot(aside_);
        return axis_ * d.dot(axis_) + start_ * (x * c - y * s) + aside_ * (x * s + y * c);
    }
    bool inside(const Vector3f& p, f32 tolerance) const {
        return std::all_of(sides_.begin(), sides_.end(),
                           [&](const Plane& side) { return side.distance(p) >= -tolerance; });
    }

    std::vector<Plane> sides_;
    std::vector<u32> across_;
    u32 count_ = 0;
    u32 wedges_ = 0;
    bool mirrored_ = false;
    Vector3f origin_{0.0f, 0.0f, 0.0f};
    Vector3f axis_{0.0f, 0.0f, 1.0f};
    Vector3f start_{1.0f, 0.0f, 0.0f};
    Vector3f aside_{0.0f, 1.0f, 0.0f}; ///< A quarter turn on from the start.
};

} // namespace

namespace modellingdetail {

/// The frames of @p faces' corners and of @p vertices reflected through
/// @p plane.
void reflectFrames(Mesh& mesh, std::span<const u32> faces, std::span<const u32> vertices,
                   const Plane& plane) {
    const auto reflect = [&](const Vector3f& d) { return plane.reflectDirection(d); };
    turnFrames(mesh, faces, vertices, reflect, reflect);
}

/// The frames of @p faces' corners and of @p vertices on faces reversed in
/// place: the normals turn round, and with `w` negated the bitangent
/// `w * cross(n, t)` is kept.
void reverseFrames(Mesh& mesh, std::span<const u32> faces, std::span<const u32> vertices) {
    turnFrames(
        mesh, faces, vertices, [](const Vector3f& n) { return Vector3f{-n.x, -n.y, -n.z}; },
        [](const Vector3f& d) { return d; });
}

} // namespace modellingdetail

namespace {

/// The faces Symmetrize drops: those on the far side, and a face lying in the
/// plane, since the halves meet across it and it would be inside (SYM-1).
std::vector<u32> farSide(const Mesh& mesh, const Plane& plane) {
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    const f32 flat = CoincidenceTolerance(mesh);
    std::vector<u32> gone;
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        if (topology.isDeleted(FaceId(f))) {
            continue;
        }
        f32 sum = 0.0f;
        f32 farthest = 0.0f;
        u32 corners = 0;
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            const f32 d = plane.distance(places[topology.from(h).value()]);
            sum += d;
            farthest = std::max(farthest, std::abs(d));
            ++corners;
        }
        if (corners != 0 && (sum / static_cast<f32>(corners) < 0.0f || farthest <= flat)) {
            gone.push_back(f);
        }
    }
    return gone;
}

/// The diagonal of the box round @p mesh's live vertices.
f32 diagonalOf(const Mesh& mesh) {
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> places = positionsOf(mesh);
    Extent box;
    ResetExtent(box);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (!topology.isDeleted(VertexId(v))) {
            GrowExtent(box, places[v]);
        }
    }
    return (box.maximum - box.minimum).length();
}

/// The seam welded (§3.15 step 3): a border vertex within @p weld of the
/// mesh's size from the plane, and not on it already, is put on it, so the
/// halves share it (3ds Max's Weld Seam). An edge or a polygon it would close
/// up, a polygon it would lay flat in the plane as its own copy, or an inner edge
/// it would lay there: the farthest corner of one stays where it is, with every
/// vertex at its place.
void weldSeam(Mesh& mesh, const Plane& plane, f32 tolerance, f32 weld, ModelPlan& plan) {
    const Topology& topology = std::as_const(mesh).topology();
    const std::span<Vector3f> places =
        mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
    const f32 reach = weld * diagonalOf(mesh);
    enum : u8 { kOff, kOn, kPulled };
    std::vector<u8> state(topology.vertexCount(), kOff);
    std::vector<u32> pulled;
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (topology.isDeleted(VertexId(v))) {
            continue;
        }
        const f32 d = std::abs(plane.distance(places[v]));
        if (d <= tolerance) {
            state[v] = kOn;
        } else if (d <= reach && topology.isBoundary(VertexId(v))) {
            state[v] = kPulled;
            pulled.push_back(v);
        }
    }
    const auto before = [&](u32 a, u32 b) {
        return std::tie(places[a].x, places[a].y, places[a].z) <
               std::tie(places[b].x, places[b].y, places[b].z);
    };
    std::sort(pulled.begin(), pulled.end(), before);
    std::vector<u32> corners;
    const auto flat = [&] {
        return std::none_of(corners.begin(), corners.end(),
                            [&](u32 v) { return state[v] == kOff; });
    };
    const auto put = [&](u32 v) {
        return state[v] == kPulled ? plane.snap(places[v]) : places[v];
    };
    const auto squashed = [&] {
        Vector3f was{0.0f, 0.0f, 0.0f};
        Vector3f now{0.0f, 0.0f, 0.0f};
        for (std::size_t i = 1; i + 1 < corners.size(); ++i) {
            const u32 a = corners[0];
            const u32 b = corners[i];
            const u32 c = corners[i + 1];
            was = was + cross(places[b] - places[a], places[c] - places[a]);
            now = now + cross(put(b) - put(a), put(c) - put(a));
        }
        return now.length() <= 1e-3f * was.length();
    };
    const auto leaveOne = [&] {
        u32 farthest = kInvalidId;
        for (const u32 v : corners) {
            if (state[v] == kPulled &&
                (farthest == kInvalidId || std::abs(plane.distance(places[v])) >
                                               std::abs(plane.distance(places[farthest])))) {
                farthest = v;
            }
        }
        const auto [first, last] = std::equal_range(pulled.begin(), pulled.end(), farthest, before);
        std::for_each(first, last, [&](u32 v) { state[v] = kOff; });
    };
    // Again while one was left: a polygon is judged by where all its corners go.
    for (bool left = !pulled.empty(); left;) {
        left = false;
        for (u32 f = 0; f < topology.faceCount(); ++f) {
            if (topology.isDeleted(FaceId(f))) {
                continue;
            }
            corners.clear();
            bool any = false;
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                corners.push_back(topology.from(h).value());
                any = any || state[corners.back()] == kPulled;
            }
            if (any && (flat() || squashed())) {
                leaveOne();
                left = true;
            }
        }
        for (u32 e = 0; e < topology.edgeCount(); ++e) {
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            if (topology.isDeleted(EdgeId(e))) {
                continue;
            }
            const u32 a = topology.from(h).value();
            const u32 b = topology.to(h).value();
            if (state[a] != kPulled && state[b] != kPulled) {
                continue;
            }
            corners.assign({a, b});
            if ((flat() && !topology.isBoundary(EdgeId(e))) ||
                (put(a) - put(b)).length() <= 1e-3f * (places[a] - places[b]).length()) {
                leaveOne();
                left = true;
            }
        }
    }
    std::sort(pulled.begin(), pulled.end());
    for (const u32 v : pulled) {
        if (state[v] == kPulled) {
            places[v] = plane.snap(places[v]);
            plan.reshade.push_back(v);
        }
    }
}

/// The seams' edges, each by its two ends: a later copy renumbers the edges, and
/// never the vertices.
using SeamEdges = std::vector<std::pair<u32, u32>>;

/// The UVs of @p faces' corners, a copy's, by @p uvs: flipped where the copy is a
/// @p mirrored one, or @p tiles along.
void setCopyUvs(Mesh& mesh, std::span<const u32> faces, CopyUvs uvs, bool mirrored, u32 tiles) {
    if (uvs == CopyUvs::Same || (uvs != CopyUvs::Offset && !mirrored)) {
        return;
    }
    const Topology& topology = std::as_const(mesh).topology();
    for (u32 set = 0;; ++set) {
        const std::span<Vector2f> uv =
            mesh.attributes.get<Vector2f>(names::uv(set), Domain::Halfedge);
        if (uv.empty()) {
            return;
        }
        for (const u32 f : faces) {
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                Vector2f& at = uv[h.index()];
                switch (uvs) {
                case CopyUvs::FlipU:
                    at.x = 1.0f - at.x;
                    break;
                case CopyUvs::FlipV:
                    at.y = 1.0f - at.y;
                    break;
                case CopyUvs::Offset:
                    at.x += static_cast<f32>(tiles);
                    break;
                case CopyUvs::Same:
                    break;
                }
            }
        }
    }
}

/// The edges of @p mesh whose two ends are @p seam, onto @p seams.
template <class Seam>
void addSeams(const Mesh& mesh, Seam seam, SeamEdges& seams) {
    const Topology& topology = mesh.topology();
    for (u32 e = 0; e < topology.edgeCount(); ++e) {
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        if (!topology.isDeleted(EdgeId(e)) &&
            seam(topology.from(h).value(), topology.to(h).value())) {
            seams.push_back({topology.from(h).value(), topology.to(h).value()});
        }
    }
}

/// The reflected copy: every vertex off the plane gets one, and every face a
/// reversed twin. A vertex on the plane is shared, which is the seam, where a
/// border edge of it runs in the plane; one that touches the plane alone
/// keeps a copy of its own, as two fans cannot meet at one vertex (SYM-11).
/// The copy's skin goes through @p boneMirror. @p seams, the seams of the planes
/// before it, get their copies and its own. The copy's faces; none when it would
/// fold.
std::optional<std::vector<u32>> reflectCopy(Mesh& mesh, const Plane& plane, f32 tolerance,
                                            std::span<const u32> boneMirror, SeamEdges& seams,
                                            ModelPlan& plan) {
    const Topology& topology = std::as_const(mesh).topology();
    const std::span<const Vector3f> at = positionsOf(mesh);
    std::vector<u8> onPlane(topology.vertexCount(), 0);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        onPlane[v] =
            !topology.isDeleted(VertexId(v)) && std::abs(plane.distance(at[v])) <= tolerance ? 1
                                                                                             : 0;
    }
    const auto shared = [&](u32 v) {
        if (onPlane[v] == 0) {
            return false;
        }
        for (const HalfedgeId h : topology.voh(VertexId(v))) {
            if (topology.isBoundary(Topology::edge(h)) && onPlane[topology.to(h).value()] != 0) {
                return true;
            }
        }
        return false;
    };
    FaceRebuild build(mesh);
    std::vector<u32> mirrorOf(topology.vertexCount(), kInvalidId);
    std::vector<u32> made;
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (topology.isDeleted(VertexId(v))) {
            continue;
        }
        if (shared(v)) {
            mirrorOf[v] = v; // on the plane: the halves share it
            continue;
        }
        mirrorOf[v] = build.addVertex(v);
        made.push_back(mirrorOf[v]);
    }
    const u32 faces = topology.faceCount();
    std::vector<u32> copied;
    std::vector<FaceRebuild::Corner> corners;
    for (u32 f = 0; f < faces; ++f) {
        if (topology.isDeleted(FaceId(f))) {
            continue;
        }
        corners.clear();
        for (const HalfedgeId h : topology.fh(FaceId(f))) {
            corners.push_back({mirrorOf[topology.from(h).value()], build.ordinal(h)});
        }
        // Reversed: a reflection turns the winding round, and the corners come
        // with their own vertices.
        std::reverse(corners.begin(), corners.end());
        copied.push_back(build.addFace(corners, f));
        ++plan.changed;
    }
    if (!build.commit(mesh)) {
        return std::nullopt;
    }
    plan.changedFaces.insert(plan.changedFaces.end(), copied.begin(), copied.end());
    // The copy's own places, and the attributes a reflection turns round.
    {
        const std::span<Vector3f> places =
            mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
        for (const u32 v : made) {
            if (v < places.size()) {
                places[v] = plane.reflectPoint(places[v]);
            }
        }
    }
    freshGroups(mesh, made); // across the plane, so the halves are not one point
    // The seam's vertices serve both halves, so their own frames stay.
    reflectFrames(mesh, copied, made, plane);
    // The copy's skin through the bone map: a bone with no mirror keeps itself,
    // and those are what `kept` counts.
    if (!boneMirror.empty() && !mesh.skin.empty()) {
        for (const u32 v : made) {
            mirrorBones(mesh.skin, v, boneMirror, plan.kept);
        }
    }
    for (std::size_t i = 0, count = seams.size(); i < count; ++i) {
        const std::pair<u32, u32> twin{mirrorOf[seams[i].first], mirrorOf[seams[i].second]};
        if (twin != seams[i]) {
            seams.push_back(twin);
        }
    }
    const auto own = [&](u32 v) { return v < mirrorOf.size() && mirrorOf[v] == v; };
    addSeams(
        mesh, [&](u32 a, u32 b) { return own(a) && own(b); }, seams);
    return copied;
}

/// How the wedge's two sides meet: per vertex on the first side its partner on
/// the second, itself on the line, and `kInvalidId` for every other.
///
/// Two points meet within @p reach once turned, and are one where a border edge
/// of each side runs between two such pairs: a point that touches its side alone
/// keeps copies of its own, as in `reflectCopy`. An edge along the line would be
/// every copy's, so it joins none.
std::vector<u32> matchSides(const Mesh& mesh, const Copies& copies, f32 tolerance, f32 reach) {
    const Topology& topology = mesh.topology();
    const std::span<const Vector3f> at = positionsOf(mesh);
    const u32 next = copies.mirrored() ? 2u : 1u; // the wedge one turn on
    std::vector<u32> first;
    std::vector<u32> second;
    std::vector<u32> partner(topology.vertexCount(), kInvalidId);
    for (u32 v = 0; v < topology.vertexCount(); ++v) {
        if (topology.isDeleted(VertexId(v)) || !topology.isBoundary(VertexId(v))) {
            continue;
        }
        const auto onFirst = [&](const Vector3f& p) {
            return std::abs(copies.sides()[0].distance(p)) <= tolerance &&
                   copies.along(p) >= -tolerance;
        };
        const bool one = onFirst(at[v]);
        const bool other = onFirst(copies.place(copies.inverse(next), at[v]));
        if (one && other) {
            partner[v] = v;
        } else if (one) {
            first.push_back(v);
        } else if (other) {
            second.push_back(v);
        }
    }
    // Nearest first, each point of the second side taken once.
    struct Pair {
        f32 apart;
        u32 a;
        u32 b;
    };
    std::sort(second.begin(), second.end(), [&](u32 a, u32 b) { return at[a].z < at[b].z; });
    std::vector<Pair> pairs;
    for (const u32 a : first) {
        const Vector3f there = copies.place(next, at[a]);
        auto b = std::lower_bound(second.begin(), second.end(), there.z - reach,
                                  [&](u32 v, f32 z) { return at[v].z < z; });
        for (; b != second.end() && at[*b].z <= there.z + reach; ++b) {
            if (const f32 apart = (at[*b] - there).length(); apart <= reach) {
                pairs.push_back({apart, a, *b});
            }
        }
    }
    std::sort(pairs.begin(), pairs.end(), [](const Pair& x, const Pair& y) {
        return std::tie(x.apart, x.a, x.b) < std::tie(y.apart, y.a, y.b);
    });
    std::vector<u8> taken(topology.vertexCount(), 0);
    for (const Pair& pair : pairs) {
        if (partner[pair.a] == kInvalidId && taken[pair.b] == 0) {
            partner[pair.a] = pair.b;
            taken[pair.b] = 1;
        }
    }
    std::vector<u32> out(topology.vertexCount(), kInvalidId);
    for (u32 e = 0; e < topology.edgeCount(); ++e) {
        if (topology.isDeleted(EdgeId(e)) || !topology.isBoundary(EdgeId(e))) {
            continue;
        }
        const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
        const u32 a = topology.from(h).value();
        const u32 b = topology.to(h).value();
        if (partner[a] == kInvalidId || partner[b] == kInvalidId ||
            (partner[a] == a && partner[b] == b)) {
            continue;
        }
        const HalfedgeId across =
            topology.findHalfedge(VertexId(partner[a]), VertexId(partner[b]));
        if (across.valid() && topology.isBoundary(Topology::edge(across))) {
            out[a] = partner[a];
            out[b] = partner[b];
        }
    }
    return out;
}

/// The wedge turned round the line, once per wedge after the first. A point on
/// its first side is the one before's on its second (@p partner), and one on the
/// line is all of theirs. False when it would fold.
bool turnCopies(Mesh& mesh, const Copies& copies, std::span<const u32> partner, SeamEdges& seams,
                ModelPlan& plan, std::vector<std::vector<u32>>& turnedFaces) {
    const Topology& topology = std::as_const(mesh).topology();
    const u32 vertices = topology.vertexCount();
    const u32 faces = topology.faceCount();
    const u32 step = copies.mirrored() ? 2u : 1u;
    std::vector<u32> firstOf(vertices, kInvalidId); // a second side's point, back
    for (u32 v = 0; v < vertices; ++v) {
        if (partner[v] != kInvalidId && partner[v] != v) {
            firstOf[partner[v]] = v;
        }
    }
    FaceRebuild build(mesh);
    std::vector<std::vector<u32>> image(copies.wedges());
    image[0].resize(vertices);
    std::iota(image[0].begin(), image[0].end(), 0u);
    std::vector<FaceRebuild::Corner> corners;
    turnedFaces.clear();
    for (u32 k = 1; k < copies.wedges(); ++k) {
        image[k].assign(vertices, kInvalidId);
        for (u32 v = 0; v < vertices; ++v) {
            if (topology.isDeleted(VertexId(v))) {
                continue;
            }
            if (partner[v] == v) {
                image[k][v] = v;
            } else if (partner[v] != kInvalidId) {
                image[k][v] = image[k - 1][partner[v]];
            } else if (k + 1 == copies.wedges() && firstOf[v] != kInvalidId) {
                image[k][v] = firstOf[v]; // all the way round
            } else {
                image[k][v] = build.addVertex(v);
            }
        }
        std::vector<u32>& made = turnedFaces.emplace_back();
        for (u32 f = 0; f < faces; ++f) {
            if (topology.isDeleted(FaceId(f))) {
                continue;
            }
            corners.clear();
            for (const HalfedgeId h : topology.fh(FaceId(f))) {
                corners.push_back({image[k][topology.from(h).value()], build.ordinal(h)});
            }
            made.push_back(build.addFace(corners, f));
        }
    }
    if (!build.commit(mesh)) {
        return false;
    }
    const std::span<Vector3f> places =
        mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
    std::vector<u8> placed(places.size(), 0);
    std::fill_n(placed.begin(), std::min<std::size_t>(vertices, placed.size()), u8{1});
    const std::size_t before = seams.size();
    for (u32 k = 1; k < copies.wedges(); ++k) {
        std::vector<u32> made;
        for (u32 v = 0; v < vertices; ++v) {
            const u32 w = image[k][v];
            if (w < placed.size() && placed[w] == 0) {
                placed[w] = 1;
                places[w] = copies.place(k * step, places[v]);
                made.push_back(w);
            }
        }
        freshGroups(mesh, made);
        const auto turn = [&](const Vector3f& d) { return copies.direction(k * step, d); };
        turnFrames(mesh, turnedFaces[k - 1], made, turn, turn, 1.0f);
        for (std::size_t i = 0; i < before; ++i) {
            seams.push_back({image[k][seams[i].first], image[k][seams[i].second]});
        }
        plan.changed += static_cast<u32>(turnedFaces[k - 1].size());
        plan.changedFaces.insert(plan.changedFaces.end(), turnedFaces[k - 1].begin(),
                                 turnedFaces[k - 1].end());
    }
    // Every wedge's first side, which is the one before's second. The line is
    // every side's.
    constexpr u32 kLine = kInvalidId - 1;
    std::vector<u32> sideOf(places.size(), kInvalidId);
    for (u32 k = 0; k < copies.wedges(); ++k) {
        for (u32 v = 0; v < vertices; ++v) {
            if (partner[v] != kInvalidId) {
                sideOf[image[k][v]] = partner[v] == v ? kLine : k;
            }
        }
    }
    const auto along = [&](u32 a, u32 b) {
        return sideOf[a] != kInvalidId && sideOf[b] != kInvalidId &&
               (sideOf[a] == sideOf[b] ? sideOf[a] != kLine
                                       : sideOf[a] == kLine || sideOf[b] == kLine);
    };
    addSeams(mesh, along, seams);
    return true;
}

/// The mesh cut back to @p plane's near side, with its rim welded onto the plane
/// (§3.15 steps 1 to 3).
ModelRefusal keepNear(ToolScope& tool, Mesh& mesh, const Plane& plane, f32 weld) {
    // The steps finish with no crease rule: it runs once, on the seam, at the
    // caller's angle (SYM-8).
    constexpr f32 kNoCrease = 3.14159265358979f;
    // The far side goes first, and a vertex on the plane is snapped onto it so
    // the two halves meet exactly (§3.14's own rule).
    {
        SliceParams cut;
        cut.origin = plane.origin;
        cut.normal = plane.normal;
        cut.mode = SliceMode::Cut;
        ModelPlan sliced;
        const Mesh whole = mesh;
        const ModelRefusal why = sliceFaces(mesh, ElementSet{}, cut, sliced);
        if (why == ModelRefusal::NothingToSlice) {
            mesh = whole; // the snaps of a slice that cut nothing go
        } else if (why != ModelRefusal::None) {
            return why;
        } else {
            FinishTool(mesh, sliced, kNoCrease);
        }
    }
    // And the far side goes, whether the plane had to cut anything or ran along
    // edges that were already there: Slice refuses the second case, and the
    // half still has to go.
    {
        mesh.ensureConnectivity();
        const std::vector<u32> gone = farSide(mesh, plane);
        if (!gone.empty()) {
            const Topology& topology = std::as_const(mesh).topology();
            if (everyFace(topology, gone)) {
                return ModelRefusal::NoSourceSide; // a mesh needs a polygon
            }
            ModelPlan dropped;
            if (!deleteFaces(mesh, maskOf(gone, topology.faceCount()), dropped.reshade)) {
                return ModelRefusal::WouldFold;
            }
            FinishTool(mesh, dropped, kNoCrease);
        }
    }
    weldSeam(mesh, plane, CoincidenceTolerance(mesh), weld, tool.plan());
    const Topology& topology = std::as_const(mesh).topology();
    for (u32 f = 0; f < topology.faceCount(); ++f) {
        if (!topology.isDeleted(FaceId(f))) {
            return ModelRefusal::None;
        }
    }
    return ModelRefusal::NoSourceSide;
}

} // namespace

u32 SymmetryForm::copies() const {
    return Copies(*this).count();
}

std::vector<SymmetryPlane> SymmetrySides(const SymmetryForm& form) {
    std::vector<SymmetryPlane> out;
    for (const Plane& side : Copies(form).sides()) {
        out.push_back({side.origin, side.normal});
    }
    return out;
}

ModelPlan PlanSymmetrize(Mesh& handed, const SymmetryForm& form, f32 weld,
                         std::span<const std::vector<u32>> boneMirrors, bool keepSeams) {
    ToolScope tool(handed);
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    const Copies copies(form);
    if (copies.count() == 0) {
        return tool.refuse(ModelRefusal::ZeroAmount);
    }
    Mesh& mesh = tool.arm();
    for (const Plane& plane : copies.sides()) {
        // The next cut renumbers the vertices the last weld moved; they are on
        // its seam, whose ends are shaded below.
        plan.reshade.clear();
        if (const ModelRefusal why = keepNear(tool, mesh, plane, weld); why != ModelRefusal::None) {
            return tool.refuse(why);
        }
    }
    const f32 tolerance = CoincidenceTolerance(mesh);
    // A rigid section whose bone has a mirror is spelled out per vertex, so the
    // copy's skin goes through the bone map (SYM-5).
    for (const std::vector<u32>& boneMirror : boneMirrors) {
        for (u32 s = 0; s < mesh.sections.size(); ++s) {
            const std::optional<u32>& node = mesh.sections[s].rigidNode;
            if (node && *node < boneMirror.size() && boneMirror[*node] != kInvalidId &&
                boneMirror[*node] != *node) {
                BakeRigidNode(mesh, s);
            }
        }
    }
    SeamEdges seams;
    // A mirrored wedge is mirrored in its middle, the source's second side.
    const std::size_t from = copies.wedges() == 0 ? 0 : 1;
    const std::size_t to = copies.wedges() == 0 || copies.mirrored() ? copies.sides().size() : from;
    for (std::size_t i = from; i < to; ++i) {
        const std::span<const u32> boneMirror =
            i < boneMirrors.size() ? std::span<const u32>(boneMirrors[i]) : std::span<const u32>{};
        const std::optional<std::vector<u32>> copied =
            reflectCopy(mesh, copies.sides()[i], tolerance, boneMirror, seams, plan);
        if (!copied) {
            return tool.refuse(ModelRefusal::WouldFold);
        }
        setCopyUvs(mesh, *copied, form.uvs, true, 1u << (i - from));
    }
    if (copies.wedges() != 0) {
        const f32 reach =
            std::max(4.0f * tolerance, copies.mirrored() ? 0.0f : weld * diagonalOf(mesh));
        std::vector<u32> partner = matchSides(mesh, copies, 4.0f * tolerance, reach);
        const std::span<Vector3f> places =
            mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
        for (u32 v = 0; v < partner.size(); ++v) {
            if (partner[v] != kInvalidId && partner[v] != v) {
                places[partner[v]] = copies.place(copies.mirrored() ? 2u : 1u, places[v]);
                plan.reshade.push_back(partner[v]);
            }
        }
        std::vector<std::vector<u32>> turned;
        const Mesh wedge = mesh;
        if (!turnCopies(mesh, copies, partner, seams, plan, turned)) {
            // Two fans meet at a point on the line, or on a side: each copy then
            // keeps its own, and the wedges stand beside each other.
            mesh = wedge;
            std::fill(partner.begin(), partner.end(), kInvalidId);
            if (!turnCopies(mesh, copies, partner, seams, plan, turned)) {
                return tool.refuse(ModelRefusal::WouldFold);
            }
        }
        for (u32 k = 0; k < turned.size(); ++k) {
            setCopyUvs(mesh, turned[k], form.uvs, false, (k + 1) * (copies.mirrored() ? 2u : 1u));
        }
    }
    // The crease rule and the re-shade run on the seam alone, at the caller's
    // angle: the copy's other edges keep their sources' flags (SYM-8, X8).
    const Topology& built = std::as_const(mesh).topology();
    for (const auto& [a, b] : seams) {
        if (keepSeams) {
            plan.reshade.push_back(a);
            plan.reshade.push_back(b);
        } else if (const HalfedgeId h = built.findHalfedge(VertexId(a), VertexId(b)); h.valid()) {
            plan.touchedEdges.push_back(static_cast<u32>(Topology::edge(h).index()));
        }
    }
    plan.touchedEdges = sortedUnique(std::move(plan.touchedEdges));
    plan.changedFaces = sortedUnique(std::move(plan.changedFaces));
    // Where a copy's UVs are not its source's, the seam is one in the UVs too.
    if (form.uvs != CopyUvs::Same) {
        std::vector<u32> edges;
        for (const auto& [a, b] : seams) {
            if (const HalfedgeId h = built.findHalfedge(VertexId(a), VertexId(b)); h.valid()) {
                edges.push_back(static_cast<u32>(Topology::edge(h).index()));
            }
        }
        uv::MarkDelimitSeams(mesh, sortedUnique(std::move(edges)));
    }
    plan.selection.normalise();
    mesh.recomputeBounds();
    return tool.done();
}

ModelPlan PlanSymmetrize(Mesh& mesh, const SymmetrizeParams& params,
                         std::span<const u32> boneMirror) {
    // An axis plane through the origin unless the caller named its own.
    const bool placed = params.normal.length() > kNegligible;
    const Vector3f cardinal = Plane::fromAxis(std::min(2u, params.axis)).normal;
    // The normal points AT the source side, so the sign carries `fromPositive`.
    const SymmetryPlane plane{placed ? params.origin : Vector3f{0.0f, 0.0f, 0.0f},
                              (placed ? params.normal : cardinal) *
                                  (params.fromPositive ? 1.0f : -1.0f)};
    std::vector<std::vector<u32>> mirrors;
    if (!boneMirror.empty()) {
        mirrors.emplace_back(boneMirror.begin(), boneMirror.end());
    }
    return PlanSymmetrize(mesh, SymmetryForm{.planes = {plane}}, params.weld, mirrors);
}

// ============================================================================
// Live symmetry (EDIT_MODE_SYMMETRY_DESIGN.md)
// ============================================================================

namespace {

/// Each vertex's twins in the blocks after the first: the block `[0, faces)` was
/// copied @p twins.size() times over, behind it.
struct Stage {
    std::vector<std::vector<u32>> twins;
    u32 vertices = 0; ///< The block's own.
};

/// The copies of the block `[0, @p faces)` read back over the first @p total
/// vertices. @p mirrored, the one copy is wound the other way, and shares a
/// vertex only with itself; turned, a copy shares one with its neighbours too.
std::optional<Stage> stageOf(const Mesh& mesh, u32 faces, u32 copies, bool mirrored, u32 total) {
    const Topology& topology = mesh.topology();
    Stage stage;
    stage.twins.assign(copies, std::vector<u32>(total, kInvalidId));
    std::vector<u8> used(total, 0);
    for (u32 f = 0; f < faces; ++f) {
        const std::vector<u32> mine = loopOf(topology, FaceId(f));
        for (const u32 v : mine) {
            if (v >= total) {
                return std::nullopt;
            }
            used[v] = 1;
        }
        for (u32 c = 0; c < copies; ++c) {
            const std::vector<u32> its = loopOf(topology, FaceId(f + (c + 1) * faces));
            if (mine.size() != its.size()) {
                return std::nullopt;
            }
            for (std::size_t k = 0; k < mine.size(); ++k) {
                u32& twin = stage.twins[c][mine[k]];
                const u32 w = its[mirrored ? its.size() - 1 - k : k];
                if (w >= total || (twin != kInvalidId && twin != w)) {
                    return std::nullopt;
                }
                twin = w;
            }
        }
    }
    u32 first = total;
    for (const std::vector<u32>& twins : stage.twins) {
        for (const u32 w : twins) {
            if (w != kInvalidId && used[w] == 0) {
                first = std::min(first, w);
            }
        }
    }
    if (first == total || std::any_of(used.begin() + first, used.end(), [](u8 u) { return u; })) {
        return std::nullopt; // the block reads its own copies
    }
    // The copies trail in their sources' order, so a vertex no face uses has its
    // twin too, and one out of turn is not Symmetrize's.
    u32 next = first;
    for (std::vector<u32>& twins : stage.twins) {
        for (u32 v = 0; v < first; ++v) {
            if (twins[v] == v || (!mirrored && twins[v] < next)) {
                continue;
            }
            if (twins[v] != kInvalidId && twins[v] != next) {
                return std::nullopt;
            }
            twins[v] = next++;
        }
        twins.resize(first);
    }
    if (next != total) {
        return std::nullopt;
    }
    stage.vertices = first;
    return stage;
}

} // namespace

Vector3f MirroredPlace(const SymmetryForm& form, u32 copy, const Vector3f& at) {
    return Copies(form).place(copy, at);
}

SourcePlace ToSource(const SymmetryForm& form, const Vector3f& at, f32 tolerance) {
    const Copies copies(form);
    SourcePlace out;
    out.copy = copies.partOf(at, tolerance);
    out.at = copies.place(copies.inverse(out.copy), at);
    for (std::size_t i = 0; i < copies.sides().size(); ++i) {
        out.seams |= std::abs(copies.sides()[i].distance(out.at)) <= tolerance ? 1u << i : 0u;
    }
    return out;
}

Vector3f HeldPlace(const SymmetryForm& form, const Vector3f& at, u32 seams) {
    return Copies(form).held(at, seams, 0.0f);
}

std::optional<SymmetryLayout> FindSymmetry(const Mesh& mesh, const SymmetryForm& form) {
    std::optional<SymmetryLayout> layout = FindCopies(mesh, form);
    if (layout && !StandsMirrored(mesh, *layout)) {
        layout.reset();
    }
    return layout;
}

bool StandsMirrored(const Mesh& mesh, const SymmetryLayout& layout) {
    const Copies copies(layout.form);
    const std::span<const Vector3f> places = positionsOf(mesh);
    // Looser than one coincidence: the places were written by a reflection, in
    // floats, and a plane off the axes rounds.
    const f32 tolerance = 4.0f * CoincidenceTolerance(mesh);
    for (u32 c = 1; c <= layout.copies(); ++c) {
        const std::vector<u32>& vertexOf = layout.vertexOf[c - 1];
        for (u32 v = 0; v < vertexOf.size(); ++v) {
            if (vertexOf[v] >= places.size() ||
                !((copies.place(c, places[v]) - places[vertexOf[v]]).length() <= tolerance)) {
                return false;
            }
        }
    }
    return true;
}

bool RefitForm(const Mesh& mesh, SymmetryLayout& layout) {
    const std::span<const Vector3f> places = positionsOf(mesh);
    SymmetryForm form = layout.form;
    std::vector<SymmetryPlane> sides(layout.across.size());
    for (std::size_t i = 0; i < sides.size(); ++i) {
        // The pair farthest apart says the most about its plane.
        const std::vector<u32>& twins = layout.vertexOf[layout.across[i] - 1];
        f32 farthest = 0.0f;
        for (u32 v = 0; v < twins.size(); ++v) {
            if (twins[v] >= places.size()) {
                return false;
            }
            const Vector3f apart = places[v] - places[twins[v]];
            if (const f32 length = apart.length(); length > farthest) {
                farthest = length;
                sides[i] = {(places[v] + places[twins[v]]) * 0.5f, apart * (1.0f / length)};
            }
        }
        if (!(farthest > 0.0f)) {
            return false;
        }
    }
    if (form.turns) {
        // The line the wedge's two sides meet in, and the first side's way out
        // from it, both by how `Copies` faces them.
        const Vector3f line = cross(sides[1].normal, sides[0].normal);
        if (!(line.length() > kNegligible)) {
            return false;
        }
        form.turns->axis = line.normalized();
        form.turns->start = cross(sides[0].normal, form.turns->axis);
        const f32 out = (sides[1].origin - sides[0].origin).dot(sides[1].normal) /
                        form.turns->start.dot(sides[1].normal);
        const Vector3f on = sides[0].origin + form.turns->start * out;
        // As near where it was as the line goes.
        const f32 up = (layout.form.turns->origin - on).dot(form.turns->axis);
        form.turns->origin = on + form.turns->axis * up;
    } else {
        form.planes = std::move(sides);
    }
    std::swap(form, layout.form);
    if (StandsMirrored(mesh, layout)) {
        return true;
    }
    std::swap(form, layout.form);
    return false;
}

std::optional<SymmetryLayout> FindCopies(const Mesh& mesh, const SymmetryForm& form) {
    const Copies copies(form);
    if (copies.across().empty() || !mesh.hasConnectivity() || mesh.topology().hasDeleted()) {
        return std::nullopt;
    }
    const Topology& topology = mesh.topology();
    const u32 parts = copies.count() + 1;
    const u32 faces = topology.faceCount() / parts;
    if (faces == 0 || topology.faceCount() % parts != 0) {
        return std::nullopt;
    }
    // How many copies each step made of all before it: one a plane, or a wedge's
    // other half and then the wedges after the first.
    std::vector<u32> steps(copies.sides().size(), 1u);
    if (copies.wedges() != 0) {
        steps = {1u, copies.wedges() - 1};
    }
    // The last step's copies trail, so they are read from the end.
    std::vector<Stage> stages(steps.size());
    u32 total = topology.vertexCount();
    for (std::size_t i = steps.size(); i-- > 0;) {
        const bool mirrored = copies.wedges() == 0 || i == 0;
        std::optional<Stage> stage = stageOf(mesh, faces << i, steps[i], mirrored, total);
        if (!stage) {
            return std::nullopt;
        }
        total = stage->vertices;
        stages[i] = std::move(*stage);
    }
    SymmetryLayout layout;
    layout.form = form;
    layout.across = copies.across();
    layout.vertices = total;
    layout.faces = faces;
    for (u32 copy = 1; copy < parts; ++copy) {
        std::vector<u32> vertexOf(total);
        std::vector<u32> faceOf(faces);
        std::iota(vertexOf.begin(), vertexOf.end(), 0u);
        std::iota(faceOf.begin(), faceOf.end(), copy * faces);
        u32 left = copy;
        for (std::size_t i = 0; i < stages.size(); ++i) {
            // Which of the step's copies, 0 for none: the last step takes the rest.
            const u32 which = i + 1 == stages.size() ? left : left & 1u;
            left >>= 1;
            if (which != 0) {
                for (u32& v : vertexOf) {
                    v = stages[i].twins[which - 1][v];
                }
            }
        }
        layout.vertexOf.push_back(std::move(vertexOf));
        layout.faceOf.push_back(std::move(faceOf));
    }
    return layout;
}

bool PlaceCopies(Mesh& mesh, const SymmetryLayout& layout) {
    const Copies copies(layout.form);
    const std::span<Vector3f> places =
        mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex);
    // On a plane off the axes a point put on it still rounds a little off it.
    const f32 on = 0.1f * CoincidenceTolerance(mesh);
    bool held = false;
    for (u32 v = 0; v < layout.vertices && v < places.size(); ++v) {
        u32 seams = 0;
        for (u32 i = 0; i < layout.across.size(); ++i) {
            seams |= layout.onSeam(v, i) ? 1u << i : 0u;
        }
        const Vector3f at = copies.held(places[v], seams, on);
        if (!(at == places[v])) {
            places[v] = at;
            held = true;
        }
        for (u32 c = 1; c <= layout.copies(); ++c) {
            const u32 w = layout.vertexOf[c - 1][v];
            if (w != v && w < places.size()) {
                places[w] = copies.place(c, at);
            }
        }
    }
    return held;
}

void ShadeCopies(Mesh& mesh, const SymmetryLayout& layout) {
    const Copies copies(layout.form);
    const Topology& topology = std::as_const(mesh).topology();
    // Which corner or vertex each copy's frame is the mirror of.
    const auto turn = [&](Domain domain, u32 copy, std::span<const std::pair<u32, u32>> pairs) {
        const std::span<Vector3f> normals = mesh.attributes.get<Vector3f>(names::kNormal, domain);
        const std::span<Vector3f> binormals =
            mesh.attributes.get<Vector3f>(names::kBinormal, domain);
        const std::span<Vector4f> tangents = mesh.attributes.get<Vector4f>(names::kTangent, domain);
        const f32 hand = copies.reversed(copy) ? -1.0f : 1.0f;
        for (const auto& [from, to] : pairs) {
            const u32 last = std::max(from, to);
            if (last < normals.size()) {
                normals[to] = copies.direction(copy, normals[from]);
            }
            if (last < binormals.size()) {
                binormals[to] = copies.direction(copy, binormals[from]);
            }
            if (last < tangents.size()) {
                const Vector4f& was = tangents[from];
                const Vector3f t = copies.direction(copy, {was.x, was.y, was.z});
                tangents[to] = {t.x, t.y, t.z, hand * was.w};
            }
        }
    };
    std::vector<std::pair<u32, u32>> corners;
    std::vector<std::pair<u32, u32>> vertices;
    std::vector<u32> mine;
    std::vector<u32> its;
    const auto cornersOf = [&](u32 face, std::vector<u32>& out) {
        out.clear();
        for (const HalfedgeId h : topology.fh(FaceId(face))) {
            out.push_back(static_cast<u32>(h.index()));
        }
    };
    for (u32 c = 1; c <= layout.copies(); ++c) {
        const bool reversed = copies.reversed(c);
        corners.clear();
        vertices.clear();
        for (u32 f = 0; f < layout.faces; ++f) {
            cornersOf(f, mine);
            cornersOf(layout.faceOf[c - 1][f], its);
            for (std::size_t k = 0; k < mine.size() && k < its.size(); ++k) {
                corners.push_back({mine[k], its[reversed ? its.size() - 1 - k : k]});
            }
        }
        for (u32 v = 0; v < layout.vertices; ++v) {
            // A point two copies share, off the source, is written by both alike.
            if (layout.vertexOf[c - 1][v] != v) {
                vertices.push_back({v, layout.vertexOf[c - 1][v]});
            }
        }
        turn(Domain::Halfedge, c, corners);
        turn(Domain::Vertex, c, vertices);
    }
}

ElementSet WithCopies(const Mesh& mesh, const SymmetryLayout& layout, const ElementSet& set) {
    ElementSet out = set;
    const Topology& topology = mesh.topology();
    for (u32 c = 0; c < layout.copies(); ++c) {
        const std::vector<u32>& vertexOf = layout.vertexOf[c];
        for (const u32 v : set.vertices) {
            if (v < vertexOf.size()) {
                out.vertices.push_back(vertexOf[v]);
            }
        }
        for (const u32 e : set.edges) {
            if (e >= topology.edgeCount()) {
                continue;
            }
            const HalfedgeId h = Topology::halfedge(EdgeId(e), 0);
            const u32 a = static_cast<u32>(topology.from(h).index());
            const u32 b = static_cast<u32>(topology.to(h).index());
            if (a >= vertexOf.size() || b >= vertexOf.size()) {
                continue;
            }
            const HalfedgeId twin =
                topology.findHalfedge(VertexId(vertexOf[a]), VertexId(vertexOf[b]));
            if (twin.valid()) {
                out.edges.push_back(static_cast<u32>(Topology::edge(twin).index()));
            }
        }
        for (const u32 f : set.faces) {
            if (f < layout.faces) {
                out.faces.push_back(layout.faceOf[c][f]);
            }
        }
    }
    out.normalise();
    return out;
}

ElementSet SourceOnly(const Mesh& mesh, const SymmetryLayout& layout, const ElementSet& set) {
    ElementSet out = set;
    const Topology& topology = mesh.topology();
    std::erase_if(out.vertices, [&](u32 v) { return v >= layout.vertices; });
    std::erase_if(out.faces, [&](u32 f) { return f >= layout.faces; });
    std::erase_if(out.edges, [&](u32 e) {
        if (e >= topology.edgeCount()) {
            return true;
        }
        for (u32 side = 0; side < 2; ++side) {
            const FaceId f = topology.face(Topology::halfedge(EdgeId(e), side));
            if (f.valid() && f.value() < layout.faces) {
                return false;
            }
        }
        return true;
    });
    return out;
}

void MirrorMotions(ModelPlan& plan, const SymmetryForm& form, f32 tolerance) {
    const Copies copies(form);
    if (copies.count() == 0 || plan.motions.empty()) {
        return;
    }
    // Where each motion's vertex stands, which says whose part it is.
    const bool apart = plan.stood.size() == plan.motions.size();
    const auto stood = [&](u32 m) { return apart ? plan.stood[m] : plan.motions[m].base; };
    // The source's motions by where they start, along x: a copy's is found by
    // the mirror of its own start.
    std::vector<u32> sources;
    std::vector<u32> copyOf(plan.motions.size(), 0);
    for (u32 m = 0; m < plan.motions.size(); ++m) {
        copyOf[m] = copies.partOf(stood(m), tolerance);
        if (copyOf[m] == 0) {
            sources.push_back(m);
        }
    }
    const auto startOf = [&](u32 m) { return stood(m).x; };
    std::sort(sources.begin(), sources.end(),
              [&](u32 a, u32 b) { return startOf(a) < startOf(b); });
    for (u32 m = 0; m < plan.motions.size(); ++m) {
        if (copyOf[m] == 0) {
            continue;
        }
        VertexMotion& motion = plan.motions[m];
        const Vector3f start = copies.place(copies.inverse(copyOf[m]), stood(m));
        const f32 length = motion.direction.length();
        const f32 near = 1e-3f * std::max(length, kNegligible);
        const Vector3f* turned = nullptr;
        Vector3f found{0.0f, 0.0f, 0.0f};
        f32 nearest = FLT_MAX;
        auto at = std::lower_bound(sources.begin(), sources.end(), start.x - tolerance,
                                   [&](u32 a, f32 x) { return startOf(a) < x; });
        for (; at != sources.end() && startOf(*at) <= start.x + tolerance; ++at) {
            const VertexMotion& source = plan.motions[*at];
            if ((stood(*at) - start).length() > tolerance) {
                continue;
            }
            const Vector3f mirrored = copies.direction(copyOf[m], source.direction);
            if (apart) {
                // Of several points at one place, the one that goes its way.
                if (const f32 off = (mirrored - motion.direction).length(); off < nearest) {
                    nearest = off;
                    found = mirrored;
                    turned = &found;
                    motion.base = copies.place(copyOf[m], source.base);
                }
                continue;
            }
            if (std::abs(source.direction.length() - length) > near) {
                continue;
            }
            if (turned == nullptr || (mirrored - motion.direction).length() <= near) {
                found = mirrored;
                turned = &found;
            }
        }
        if (turned != nullptr) {
            motion.direction = *turned;
        }
    }
    // A point that starts on a seam slides in it, and one on two along both.
    if (copies.across().empty()) {
        return;
    }
    const std::vector<Plane>& sides = copies.sides();
    for (const u32 m : sources) {
        VertexMotion& motion = plan.motions[m];
        const auto on = [&](const Plane& side) {
            return std::abs(side.distance(stood(m))) <= tolerance;
        };
        if (copies.wedges() != 0 && on(sides[0]) && on(sides[1])) {
            const Vector3f line = cross(sides[1].normal, sides[0].normal).normalized();
            motion.direction = line * motion.direction.dot(line);
            if (apart) {
                motion.base = stood(m) + line * (motion.base - stood(m)).dot(line);
            }
            continue;
        }
        for (const Plane& side : sides) {
            if (on(side)) {
                motion.direction =
                    motion.direction - side.normal * motion.direction.dot(side.normal);
                if (apart) {
                    motion.base = side.snap(motion.base);
                }
            }
        }
    }
}

ModelPlan PlanMirror(Mesh& handed, const MirrorParams& params, std::span<const u32> boneMirror) {
    ToolScope tool(handed);
    if (!(params.normal.length() > kNegligible)) {
        return tool.refuse(ModelRefusal::ZeroAmount);
    }
    if (!tool.connect()) {
        return tool.done();
    }
    ModelPlan& plan = tool.plan();
    Mesh& mesh = tool.arm();
    const Plane plane{params.origin, params.normal.normalized()};
    if (params.copy) {
        // No point is near enough to the plane for the two to share it.
        SeamEdges seams;
        const std::optional<std::vector<u32>> copied =
            reflectCopy(mesh, plane, -1.0f, boneMirror, seams, plan);
        if (!copied) {
            return tool.refuse(ModelRefusal::WouldFold);
        }
        plan.changed = static_cast<u32>(copied->size());
        mesh.recomputeBounds();
        return tool.done();
    }
    // Every face reversed, its corners with it, and nothing renumbered: the
    // same vertices and faces, wound the other way.
    FaceRebuild build(mesh);
    for (u32 f = 0; f < build.faceCount(); ++f) {
        build.reverseFace(f);
        plan.changedFaces.push_back(f);
    }
    if (!build.commit(mesh)) {
        return tool.refuse(ModelRefusal::WouldFold);
    }
    for (Vector3f& place : mesh.attributes.get<Vector3f>(names::kPosition, Domain::Vertex)) {
        place = plane.reflectPoint(place);
    }
    std::vector<u32> everyVertex(std::as_const(mesh).topology().vertexCount());
    std::iota(everyVertex.begin(), everyVertex.end(), 0u);
    reflectFrames(mesh, plan.changedFaces, everyVertex, plane);
    if (!boneMirror.empty()) {
        for (u32 v = 0; v < mesh.skin.vertexCount(); ++v) {
            mirrorBones(mesh.skin, v, boneMirror, plan.kept);
        }
        for (auto& section : mesh.sections) {
            if (section.rigidNode) {
                section.rigidNode = mirrorBone(boneMirror, *section.rigidNode, plan.kept);
            }
        }
    }
    plan.changed = static_cast<u32>(plan.changedFaces.size());
    mesh.recomputeBounds();
    return tool.done();
}

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
