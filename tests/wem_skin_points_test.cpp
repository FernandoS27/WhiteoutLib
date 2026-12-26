// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// Points, islands and the mirror maps (EDIT_MODE_SKIN_DESIGN.md §3.2-3.4,
/// §7.5; gate S3).
///
/// What one click means is the whole of this file: a UV seam is one point, two
/// meshes that touch are not, and a part seam is two islands where a UV seam is
/// one.

#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/wem/geometry/builder.h>
#include <whiteout/models/wem/geometry/prepare.h>
#include <whiteout/models/wem/nodes/tree.h>
#include <whiteout/models/wem/skinning/mirror.h>
#include <whiteout/models/wem/skinning/points.h>

using namespace whiteout;
using namespace whiteout::models::wem;

namespace {

/// A triangle at @p offset, its three vertices appended in order.
void addTriangle(geom::MeshBuilder& builder, const Vector3f& a, const Vector3f& b,
                 const Vector3f& c, u32 section = 0, f32 uv = 0.0f) {
    const geom::VertexId ia = builder.addVertex(a);
    const geom::VertexId ib = builder.addVertex(b);
    const geom::VertexId ic = builder.addVertex(c);
    const geom::FaceId face = builder.addTriangle(ia, ib, ic, section);
    for (u32 corner = 0; corner < 3; ++corner) {
        builder.setCornerAttr(face, corner, geom::names::uv(0), Vector2f{uv, 0});
        builder.setCornerAttr(face, corner, geom::names::kNormal, Vector3f{0, 0, 1});
    }
}

geom::MeshBuilder startMesh(const char* name) {
    geom::MeshBuilder builder;
    MeshSection section;
    section.name = name;
    builder.addSection(std::move(section));
    return builder;
}

} // namespace

TEST_CASE("S3 a UV seam is one point", "[wem][skin][points]") {
    // Two triangles meeting along an edge, each with its own UV, so the shared
    // edge is two pairs of co-located vertices and the half-edge topology does
    // not join them at all.
    geom::MeshBuilder builder = startMesh("seam");
    const Vector3f a{0, 0, 0};
    const Vector3f b{1, 0, 0};
    addTriangle(builder, a, b, Vector3f{0, 1, 0}, 0, 0.0f);
    addTriangle(builder, b, a, Vector3f{1, -1, 0}, 0, 1.0f);
    const Mesh mesh = builder.build().mesh;
    REQUIRE(mesh.vertexCount() == 6u);

    const skinning::PointTable points = skinning::BuildPointTable(mesh);
    CHECK(points.pointCount == 4u);
    CHECK(points.pointOfVertex(0) == points.pointOfVertex(4)); // a and a
    CHECK(points.pointOfVertex(1) == points.pointOfVertex(3)); // b and b
    CHECK(points.membersOf(points.pointOfVertex(0)).size() == 2u);
    // And they are one island: a UV seam does not cut the surface.
    CHECK(points.islandCount == 1u);
}

TEST_CASE("S3 two meshes that touch are two points", "[wem][skin][points]") {
    // Points never span meshes (§1.3): a neck seam between a head and a body is
    // two parts that move differently, not one point.
    geom::MeshBuilder head = startMesh("head");
    addTriangle(head, Vector3f{0, 0, 0}, Vector3f{1, 0, 0}, Vector3f{0, 1, 0});
    geom::MeshBuilder body = startMesh("body");
    addTriangle(body, Vector3f{0, 0, 0}, Vector3f{1, 0, 0}, Vector3f{0, -1, 0});

    const Mesh headMesh = head.build().mesh;
    const Mesh bodyMesh = body.build().mesh;
    const skinning::PointTable headPoints = skinning::BuildPointTable(headMesh);
    const skinning::PointTable bodyPoints = skinning::BuildPointTable(bodyMesh);
    CHECK(headPoints.pointCount == 3u);
    CHECK(bodyPoints.pointCount == 3u);
}

TEST_CASE("S3 a part seam is two islands", "[wem][skin][points]") {
    // Two triangles that share nothing: two islands, however close they are.
    geom::MeshBuilder builder = startMesh("parts");
    addTriangle(builder, Vector3f{0, 0, 0}, Vector3f{1, 0, 0}, Vector3f{0, 1, 0});
    addTriangle(builder, Vector3f{5, 0, 0}, Vector3f{6, 0, 0}, Vector3f{5, 1, 0});
    const Mesh mesh = builder.build().mesh;
    const skinning::PointTable points = skinning::BuildPointTable(mesh);
    CHECK(points.pointCount == 6u);
    CHECK(points.islandCount == 2u);
    CHECK(points.islandOf[points.pointOfVertex(0)] != points.islandOf[points.pointOfVertex(3)]);
}

TEST_CASE("S3 the ring crosses a seam", "[wem][skin][points]") {
    geom::MeshBuilder builder = startMesh("seam");
    const Vector3f a{0, 0, 0};
    const Vector3f b{1, 0, 0};
    addTriangle(builder, a, b, Vector3f{0, 1, 0}, 0, 0.0f);
    addTriangle(builder, b, a, Vector3f{1, -1, 0}, 0, 1.0f);
    const Mesh mesh = builder.build().mesh;
    const skinning::PointTable points = skinning::BuildPointTable(mesh);

    // The far corner of the second triangle is one ring from the first's
    // corner, through the welded seam.
    const u32 far = points.pointOfVertex(5);
    const u32 near = points.pointOfVertex(2);
    const std::vector<u32> grown = skinning::GrowPoints(points, std::vector<u32>{near}, 2);
    CHECK(std::find(grown.begin(), grown.end(), far) != grown.end());
    const std::vector<u32> one = skinning::GrowPoints(points, std::vector<u32>{near}, 1);
    CHECK(std::find(one.begin(), one.end(), far) == one.end());
}

TEST_CASE("S3 every naming form mirrors", "[wem][skin][mirror]") {
    struct Row {
        const char* name;
        const char* mirrored;
    };
    const Row rows[] = {
        {"Bone_Arm_L", "Bone_Arm_R"},   {"Bone_Arm_R", "Bone_Arm_L"},
        {"Bip01 L Thigh", "Bip01 R Thigh"}, {"LeftHand", "RightHand"},
        {"RightHand", "LeftHand"},      {"hand.l", "hand.r"},
        {"Lf_Foot", "Rt_Foot"},         {"foot_lf", "foot_rt"},
    };
    for (const Row& row : rows) {
        CAPTURE(row.name);
        CHECK(skinning::MirroredName(row.name) == row.mirrored);
    }
    // A name with no side at all has no mirror by name.
    CHECK(skinning::MirroredName("Bone_Chest").empty());
    CHECK(skinning::MirroredName("Root").empty());
}

TEST_CASE("S3 the bone map falls through name, position and self", "[wem][skin][mirror]") {
    NodeTree tree;
    const auto add = [&](const char* name, const Vector3f& pivot) {
        Node node;
        node.name = name;
        node.kind = NodeKind::Bone;
        node.parent = kInvalidNode;
        node.pivot = pivot;
        node.local = Transform::identity();
        node.local.translation = pivot;
        node.resetPayloadForKind();
        tree.nodes.push_back(std::move(node));
    };
    add("Bone_Chest", Vector3f{0, 0, 10});      // 0: on the plane -> itself
    add("Bone_Arm_L", Vector3f{0, 3, 8});       // 1: by name
    add("Bone_Arm_R", Vector3f{0, -3, 8});      // 2
    add("wing01", Vector3f{0, 5, 4});           // 3: by position
    add("wing02", Vector3f{0, -5, 4});          // 4
    add("tail", Vector3f{-4, 0, 2});            // 5: on the plane

    const std::vector<skinning::BoneMirror> map = skinning::BuildBoneMirror(tree);
    REQUIRE(map.size() == tree.size());
    CHECK(map[0].node == 0u);
    CHECK(map[0].source == skinning::MirrorSource::Self);
    CHECK(map[1].node == 2u);
    CHECK(map[1].source == skinning::MirrorSource::Name);
    CHECK(map[2].node == 1u);
    CHECK(map[3].node == 4u);
    CHECK(map[3].source == skinning::MirrorSource::Position);
    CHECK(map[4].node == 3u);
    CHECK(map[5].node == 5u);
    CHECK(map[5].source == skinning::MirrorSource::Self);

    // The saved override beats both, whatever the names say (§13.4).
    tree.nodes[1].skin.mirror = 3;
    const std::vector<skinning::BoneMirror> overridden = skinning::BuildBoneMirror(tree);
    CHECK(overridden[1].node == 3u);
    CHECK(overridden[1].source == skinning::MirrorSource::Override);
}

TEST_CASE("S3 the point map mirrors whatever the vertex order is", "[wem][skin][mirror]") {
    // Two triangles, one on each side of y = 0, with their corners appended in
    // different orders: a map by index would get this wrong.
    geom::MeshBuilder builder = startMesh("halves");
    addTriangle(builder, Vector3f{0, 1, 0}, Vector3f{1, 2, 0}, Vector3f{2, 1, 0});
    addTriangle(builder, Vector3f{2, -1, 0}, Vector3f{0, -1, 0}, Vector3f{1, -2, 0});
    const Mesh mesh = builder.build().mesh;
    const skinning::PointTable points = skinning::BuildPointTable(mesh);
    const std::vector<u32> map = skinning::BuildPointMirror(mesh, points);
    REQUIRE(map.size() == points.pointCount);

    const u32 left = points.pointOfVertex(0);  // (0, 1)
    const u32 right = points.pointOfVertex(4); // (0, -1)
    CHECK(map[left] == right);
    CHECK(map[right] == left);
    // Mirroring twice returns the original, for every matched point.
    u32 unmatched = 0;
    for (u32 p = 0; p < points.pointCount; ++p) {
        if (map[p] == kInvalidIndex) {
            ++unmatched;
            continue;
        }
        CHECK(map[map[p]] == p);
    }
    CHECK(unmatched == 0u);
}

TEST_CASE("S3 a point with no mirror is counted, not guessed", "[wem][skin][mirror]") {
    geom::MeshBuilder builder = startMesh("lopsided");
    addTriangle(builder, Vector3f{0, 1, 0}, Vector3f{1, 2, 0}, Vector3f{2, 1, 0});
    addTriangle(builder, Vector3f{9, -7, 3}, Vector3f{8, -9, 3}, Vector3f{7, -8, 3});
    const Mesh mesh = builder.build().mesh;
    const skinning::PointTable points = skinning::BuildPointTable(mesh);
    const std::vector<u32> map = skinning::BuildPointMirror(mesh, points);
    u32 unmatched = 0;
    for (const u32 other : map) {
        unmatched += other == kInvalidIndex ? 1 : 0;
    }
    CHECK(unmatched == points.pointCount);
}

TEST_CASE("S3 halves jittered past the tolerance still map by topology",
          "[wem][skin][mirror]") {
    // A grid over x in [0, 4] and y in [-2, 2], symmetric about y = 0 and
    // CONNECTED across it -- which is what lets a walk cross from one half to
    // the other.
    geom::MeshBuilder builder = startMesh("grid");
    for (i32 ix = 0; ix < 4; ++ix) {
        for (i32 iy = -2; iy < 2; ++iy) {
            const f32 x = static_cast<f32>(ix);
            const f32 y = static_cast<f32>(iy);
            const Vector3f a{x, y, 0};
            const Vector3f b{x + 1.0f, y, 0};
            const Vector3f c{x + 1.0f, y + 1.0f, 0};
            const Vector3f d{x, y + 1.0f, 0};
            // The quad's DIAGONAL is mirrored too. A grid whose quads all split
            // the same way has a one-ring that is not symmetric about the
            // plane -- the corner across the diagonal has no mirror in the ring
            // at all -- and no walk over it could be right. A mirrored mesh has
            // mirrored topology by construction; this is how one is built.
            if (iy < 0) {
                addTriangle(builder, a, b, d);
                addTriangle(builder, b, c, d);
            } else {
                addTriangle(builder, a, b, c);
                addTriangle(builder, a, c, d);
            }
        }
    }
    Mesh mesh = builder.build().mesh;

    SECTION("a symmetric mesh maps the same either way") {
        const skinning::PointTable points = skinning::BuildPointTable(mesh);
        const std::vector<u32> plain = skinning::BuildPointMirror(mesh, points);
        const std::vector<u32> walked = skinning::BuildPointMirrorTopology(mesh, points);
        CHECK(walked == plain);
        for (const u32 other : plain) {
            CHECK(other != kInvalidIndex);
        }
    }

    SECTION("one half moved off its mirror is still walked to") {
        // Every vertex above the plane is displaced by about a twentieth of an
        // edge -- nine times the map's own thousandth-of-the-diagonal, so
        // nothing above the plane has a positional mirror any more.
        const auto positions =
            mesh.attributes.edit<Vector3f>(geom::names::kPosition, geom::Domain::Vertex);
        for (Vector3f& at : positions) {
            if (at.y <= 0.5f) {
                continue;
            }
            const f32 wobble = std::sin(7.0f * at.x + 13.0f * at.y);
            at.x += 0.05f * wobble;
            at.y += 0.05f * std::cos(5.0f * at.x);
            at.z += 0.05f * wobble;
        }
        const skinning::PointTable points = skinning::BuildPointTable(mesh);
        const std::vector<u32> plain = skinning::BuildPointMirror(mesh, points);
        const std::span<const Vector3f> at =
            mesh.attributes.get<Vector3f>(geom::names::kPosition, geom::Domain::Vertex);

        u32 matched = 0;
        for (u32 p = 0; p < points.pointCount; ++p) {
            matched += plain[p] != kInvalidIndex ? 1u : 0u;
        }
        // Only the row ON the plane still matches, and only to itself.
        CHECK(matched == 5u);

        const std::vector<u32> walked = skinning::BuildPointMirrorTopology(mesh, points);
        u32 unmatched = 0;
        for (u32 p = 0; p < points.pointCount; ++p) {
            if (walked[p] == kInvalidIndex) {
                ++unmatched;
                continue;
            }
            CHECK(walked[walked[p]] == p);
            const Vector3f& here = at[points.membersOf(p)[0]];
            const Vector3f& there = at[points.membersOf(walked[p])[0]];
            // The pair it found is the one across the plane at the same x.
            CHECK(std::abs(here.x - there.x) < 0.2f);
            CHECK(std::abs(here.y + there.y) < 0.2f);
        }
        CHECK(unmatched == 0u);
    }
}

TEST_CASE("S3 a pair close to the plane mirrors each other", "[wem][skin][mirror]") {
    // The "on the plane" test ran before the position search, so two unnamed
    // bones nearer the plane than the tolerance (1 % of the model) each became
    // their own mirror. A bone ON the plane still keeps itself, even beside a
    // coincident one.
    NodeTree tree;
    const auto add = [&](const char* name, const Vector3f& pivot) {
        Node node;
        node.name = name;
        node.kind = NodeKind::Bone;
        node.parent = kInvalidNode;
        node.pivot = pivot;
        node.local = Transform::identity();
        node.local.translation = pivot;
        node.resetPayloadForKind();
        tree.nodes.push_back(std::move(node));
    };
    add("top", Vector3f{0, 0, 200});     // 0: sets the size, so the tolerance is 2
    add("pipe01", Vector3f{10, 1.5f, 50}); // 1: a hair to one side
    add("pipe02", Vector3f{10, -1.5f, 50}); // 2: and to the other
    add("hub", Vector3f{-10, 0, 50});    // 3: on the plane
    add("hub2", Vector3f{-10, 0, 50});   // 4: coincident with it

    const std::vector<skinning::BoneMirror> map = skinning::BuildBoneMirror(tree);
    REQUIRE(map.size() == tree.size());
    CHECK(map[1].node == 2u);
    CHECK(map[1].source == skinning::MirrorSource::Position);
    CHECK(map[2].node == 1u);
    CHECK(map[3].node == 3u);
    CHECK(map[3].source == skinning::MirrorSource::Self);
    CHECK(map[4].node == 4u);
}

// --- The table through a move (PERFORMANCE_FIX_DESIGN.md §5.2) -------------------

namespace {

/// A sheet of @p size x @p size quads, each with vertices of its own, so every inner
/// point is four of them; some lie a little off, inside the tolerance and past it.
Mesh LooseSheet(u32 size, std::mt19937& random) {
    geom::MeshBuilder builder = startMesh("sheet");
    const f32 tolerance = std::sqrt(2.0f) * static_cast<f32>(size) * 1e-5f;
    std::uniform_real_distribution<f32> off(-0.9f, 0.9f);
    std::uniform_real_distribution<f32> height(-0.3f, 0.3f);
    std::vector<f32> heights((size + 1) * (size + 1));
    for (f32& h : heights) {
        h = height(random);
    }
    for (u32 y = 0; y < size; ++y) {
        for (u32 x = 0; x < size; ++x) {
            std::vector<geom::VertexId> loop;
            for (const auto& [dx, dy] : {std::pair{0u, 0u}, {1u, 0u}, {1u, 1u}, {0u, 1u}}) {
                Vector3f at{static_cast<f32>(x + dx), static_cast<f32>(y + dy), heights[(y + dy) * (size + 1) + x + dx]};
                if (random() % 3 == 0) {
                    at.x += off(random) * tolerance;
                    at.z += off(random) * tolerance;
                }
                loop.push_back(builder.addVertex(at));
            }
            const geom::FaceId face = builder.addFace(loop, 0);
            for (u32 corner = 0; corner < 4; ++corner) {
                builder.setCornerAttr(face, corner, geom::names::kNormal, Vector3f{0, 0, 1});
            }
        }
    }
    return builder.build().mesh;
}

/// The point of every vertex, by asking every pair.
std::vector<u32> PointsByEveryPair(const Mesh& mesh, f32 tolerance) {
    const auto at = mesh.attributes.get<const Vector3f>(geom::names::kPosition, geom::Domain::Vertex);
    std::vector<u32> root(at.size());
    std::iota(root.begin(), root.end(), 0u);
    const auto find = [&](u32 v) {
        while (root[v] != v) {
            v = root[v];
        }
        return v;
    };
    for (u32 a = 0; a < at.size(); ++a) {
        for (u32 b = 0; b < a; ++b) {
            const f32 x = at[a].x - at[b].x;
            const f32 y = at[a].y - at[b].y;
            const f32 z = at[a].z - at[b].z;
            if (x * x + y * y + z * z <= tolerance * tolerance) {
                const u32 ra = find(a);
                const u32 rb = find(b);
                root[std::max(ra, rb)] = std::min(ra, rb);
            }
        }
    }
    std::vector<u32> pointOf(at.size(), kInvalidIndex);
    u32 count = 0;
    for (u32 v = 0; v < at.size(); ++v) {
        const u32 r = find(v);
        if (r == v) {
            pointOf[v] = count++;
        } else {
            pointOf[v] = pointOf[r];
        }
    }
    return pointOf;
}

} // namespace

TEST_CASE("The grid joins what asking every pair joins", "[wem][skin][points]") {
    std::mt19937 random(1);
    for (u32 round = 0; round < 12; ++round) {
        Mesh mesh = LooseSheet(4 + round, random);
        // Far from the origin too, where a position holds fewer digits.
        if (round % 3 == 2) {
            for (Vector3f& p : mesh.attributes.edit<Vector3f>(geom::names::kPosition, geom::Domain::Vertex)) {
                p.x += 4000.0f;
                p.y -= 9000.0f;
            }
        }
        const skinning::PointTable table = skinning::BuildPointTable(mesh);
        CHECK(table.pointOf == PointsByEveryPair(mesh, table.weldTolerance));
        CHECK(table.pointCount < table.vertexCount);
    }
}

TEST_CASE("A table that stands through a move is the one a build would make", "[wem][skin][points]") {
    std::mt19937 random(7);
    u32 stood = 0;
    u32 built = 0;
    for (u32 round = 0; round < 8; ++round) {
        Mesh mesh = LooseSheet(6 + round, random);
        if (round % 2 == 1) {
            REQUIRE(mesh.ensureConnectivity().ok());
        }
        skinning::PointJoins joins;
        skinning::PointTable table = skinning::BuildPointTable(mesh, &joins);
        const std::vector<Mesh> states{mesh};
        for (u32 step = 0; step < 60; ++step) {
            {
                const auto at = mesh.attributes.edit<Vector3f>(geom::names::kPosition, geom::Domain::Vertex);
                const u32 kind = random() % 6;
                const u32 point = random() % table.pointCount;
                const f32 far = std::uniform_real_distribution<f32>(-0.4f, 0.4f)(random);
                if (kind < 3) {
                    // A point and its ring, whole: what a drag does.
                    std::vector<u32> points{point};
                    if (kind == 1) {
                        points.insert(points.end(), table.ringOf(point).begin(), table.ringOf(point).end());
                    }
                    for (const u32 p : points) {
                        for (const u32 v : table.membersOf(p)) {
                            at[v].x += far * 0.2f;
                            at[v].z += far;
                        }
                    }
                } else if (kind == 3) {
                    // One vertex out of its point, or a hair within it.
                    at[random() % at.size()].z += (step % 2 == 0 ? far : far * table.weldTolerance);
                } else if (kind == 4) {
                    // Onto another point.
                    at[random() % at.size()] = at[random() % at.size()];
                } else {
                    // The mesh a little larger, and with it the tolerance.
                    at[random() % at.size()].x += static_cast<f32>(step);
                }
            }
            if (joins.follow(table, mesh)) {
                ++stood;
            } else {
                table = skinning::BuildPointTable(mesh, &joins);
                ++built;
            }
            REQUIRE(table == skinning::BuildPointTable(mesh));
        }
        // An undo of all of it: every vertex moved, or few.
        if (!joins.follow(table, states.front())) {
            table = skinning::BuildPointTable(states.front(), &joins);
        }
        CHECK(table == skinning::BuildPointTable(states.front()));
    }
    // Both answers are given, and a drag's is that it stands.
    CHECK(stood > 150);
    CHECK(built > 50);
}

TEST_CASE("A move that stands follows no other change", "[wem][skin][points]") {
    std::mt19937 random(3);
    const Mesh mesh = LooseSheet(8, random);
    const auto follows = [&](auto&& change) {
        skinning::PointJoins joins;
        skinning::PointTable table = skinning::BuildPointTable(mesh, &joins);
        Mesh after = mesh;
        change(after);
        const bool stands = joins.follow(table, after);
        if (stands) {
            CHECK(table == skinning::BuildPointTable(after));
        }
        return stands;
    };
    CHECK(follows([](Mesh&) {}));
    CHECK(follows([](Mesh& m) { m.name = "another"; }));
    CHECK_FALSE(follows([](Mesh& m) {
        const auto groups = m.attributes.getOrCreate<u32>(geom::names::kMergeGroup, geom::Domain::Vertex, geom::AttrType::U32);
        std::iota(groups.begin(), groups.end(), 0u);
        groups[1] = 0;
    }));
    CHECK_FALSE(follows([](Mesh& m) { geom::MarkApart(m, std::vector<u32>{5}); }));
    CHECK_FALSE(follows([](Mesh& m) {
        geom::FaceSet faces = m.faceSet();
        const auto corners = faces.cornerVertex.write();
        std::swap(corners[0], corners[1]);
        corners[2] = corners[3];
        m.setFaceSet(faces);
    }));
}
