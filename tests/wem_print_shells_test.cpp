// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// The print solid's Shells steps (PRINT_EXPORT_DESIGN §9): each step alone on
// a shape worked out by hand, then the whole run: closed out, outward, the
// volumes the shapes enclose.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/wem/geometry/boolean.h>
#include <whiteout/models/wem/geometry/print/check.h>
#include <whiteout/models/wem/geometry/print/place.h>
#include <whiteout/models/wem/geometry/print/shells.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <utility>

using namespace whiteout;
using namespace whiteout::models::wem::geom::print;
using whiteout::models::wem::geom::BooleanInput;
using whiteout::models::wem::geom::BooleanMeshes;
using whiteout::models::wem::geom::BooleanOp;
using whiteout::models::wem::geom::BooleanOptions;
using whiteout::models::wem::geom::BooleanResult;
using whiteout::models::wem::Mesh;
using whiteout::models::wem::geom::OperandFaces;
using Catch::Approx;

namespace {

Vector3f Cross(const Vector3f& a, const Vector3f& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

f64 Volume(const Surface& s) {
    f64 v = 0.0;
    for (const auto& t : s.triangles) {
        const Vector3f& a = s.points[t[0]];
        const Vector3f& b = s.points[t[1]];
        const Vector3f& c = s.points[t[2]];
        const Vector3f n = Cross(b, c);
        v += static_cast<f64>(a.x * n.x + a.y * n.y + a.z * n.z);
    }
    return v / 6.0;
}

/// Edges not shared by exactly two faces running them opposite ways.
u32 BadEdges(const Surface& s) {
    std::map<std::pair<u32, u32>, int> directed;
    for (const auto& t : s.triangles) {
        for (u32 k = 0; k < 3; ++k) {
            ++directed[{t[k], t[(k + 1) % 3]}];
        }
    }
    u32 bad = 0;
    for (const auto& [edge, count] : directed) {
        auto back = directed.find({edge.second, edge.first});
        if (count != 1 || back == directed.end() || back->second != 1) {
            ++bad;
        }
    }
    return bad;
}

void AddTriangle(Surface& s, std::array<u32, 3> v, u32 part = 0) {
    s.add(v, part, Made::Source);
}

/// An outward cube of side 2·half at @p c, eight points.
void AddCube(Surface& s, f32 half, Vector3f c = {0, 0, 0}, u32 part = 0) {
    const u32 base = static_cast<u32>(s.points.size());
    for (u32 i = 0; i < 8; ++i) {
        s.points.push_back({c.x + ((i & 1) ? half : -half), c.y + ((i & 2) ? half : -half),
                            c.z + ((i & 4) ? half : -half)});
    }
    const u32 faces[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
    for (const auto& f : faces) {
        AddTriangle(s, {base + f[0], base + f[1], base + f[2]}, part);
        AddTriangle(s, {base + f[0], base + f[2], base + f[3]}, part);
    }
}

} // namespace

TEST_CASE("cube helper is closed and outward", "[print][shells]") {
    Surface s;
    AddCube(s, 1.0f);
    CHECK(BadEdges(s) == 0);
    CHECK(Volume(s) == Approx(8.0));
}

TEST_CASE("weld joins split points; clean drops duplicates and folds two-sided pairs", "[print][shells]") {
    Surface cube;
    AddCube(cube, 1.0f);
    // Every triangle on its own points, as a mesh split at every seam.
    Surface s;
    for (const auto& t : cube.triangles) {
        const u32 base = static_cast<u32>(s.points.size());
        for (u32 v : t) {
            s.points.push_back(cube.points[v]);
        }
        AddTriangle(s, {base, base + 1, base + 2});
    }
    // A duplicate, the same face the other way round, a face with no area.
    s.points.push_back(cube.points[0]);
    s.points.push_back(cube.points[2]);
    s.points.push_back(cube.points[3]);
    const u32 d = static_cast<u32>(s.points.size()) - 3;
    AddTriangle(s, {d, d + 1, d + 2}, 1);
    AddTriangle(s, {d, d + 2, d + 1}, 2);
    s.points.push_back({0.5f, 0.5f, 0.5f});
    AddTriangle(s, {d, d, d + 3}, 3);

    // 40 points, 9 places; the face on two of them goes, and its lone point.
    CHECK(WeldPoints(s, WeldTolerance(s)) == 40 - 9);
    CHECK(s.points.size() == 8);
    const CleanResult clean = DropDeadFaces(s, WeldTolerance(s));
    CHECK(clean.zeroArea == 0); // the weld already took the face with two corners on one point
    CHECK(clean.duplicates == 1);
    CHECK(clean.twoSidedPairs == 1);
    CHECK(clean.twoSided == std::vector<u32>{2});
    CHECK(clean.emptied == std::vector<u32>{1, 2});
    CHECK(s.triangleCount() == 12);
    CHECK(s.points.size() == 8);
    CHECK(BadEdges(s) == 0);
}

TEST_CASE("split fans: a fin lets go of the box, two cubes on one edge part", "[print][shells]") {
    SECTION("fin") {
        Surface s;
        AddCube(s, 1.0f);
        // A one-sided fin standing on the box's top edge 4-5.
        s.points.push_back({0.0f, -1.0f, 3.0f});
        AddTriangle(s, {4, 5, 8}, 1);
        const FanResult fans = SplitFans(s);
        CHECK(fans.edges == 1);
        CHECK(fans.pinched == 2);
        const Islands islands = FindIslands(s);
        REQUIRE(islands.count == 2);
        CHECK(islands.closed[islands.islandOf[0]] == 1);
        CHECK(islands.closed[islands.islandOf[12]] == 0);
    }
    SECTION("two cubes on one edge") {
        Surface s;
        AddCube(s, 1.0f);
        AddCube(s, 1.0f, {2.0f, 2.0f, 0.0f});
        // Weld the shared edge: cube A's x=+1,y=+1 edge is cube B's x=1,y=1 edge.
        WeldPoints(s, WeldTolerance(s));
        CHECK(s.points.size() == 14);
        const FanResult fans = SplitFans(s);
        CHECK(fans.edges == 1);
        CHECK(fans.pinched == 2);
        const Islands islands = FindIslands(s);
        CHECK(islands.count == 2);
        CHECK(islands.closed == std::vector<u8>{1, 1});
        CHECK(BadEdges(s) == 0);
    }
}

TEST_CASE("orient: stray faces turned, an inside-out island reversed", "[print][shells]") {
    Surface s;
    AddCube(s, 1.0f);
    for (u32 t = 0; t < s.triangleCount(); ++t) {
        std::swap(s.triangles[t][1], s.triangles[t][2]); // inside out
    }
    std::swap(s.triangles[3][1], s.triangles[3][2]); // and two faces that disagree
    std::swap(s.triangles[7][1], s.triangles[7][2]);
    const Islands islands = FindIslands(s);
    const OrientResult orient = OrientOutward(s, islands);
    CHECK(orient.flippedFaces == 2);
    CHECK(orient.reversed == 1);
    CHECK(orient.nonOrientable == 0);
    CHECK(BadEdges(s) == 0);
    CHECK(Volume(s) == Approx(8.0));
}

TEST_CASE("open parts: a tube is capped, a card is thickened", "[print][shells]") {
    SECTION("tube with sockets") {
        Surface s;
        const u32 n = 24;
        for (u32 i = 0; i < n; ++i) {
            const f32 a = 6.2831853f * static_cast<f32>(i) / n;
            s.points.push_back({std::cos(a), std::sin(a), 0.0f});
            s.points.push_back({std::cos(a), std::sin(a), 2.0f});
        }
        for (u32 i = 0; i < n; ++i) {
            const u32 j = (i + 1) % n;
            AddTriangle(s, {2 * i, 2 * j, 2 * j + 1});
            AddTriangle(s, {2 * i, 2 * j + 1, 2 * i + 1});
        }
        const Islands islands = FindIslands(s);
        REQUIRE(islands.closed == std::vector<u8>{0});
        OrientOutward(s, islands);
        ShellsOptions options;
        const OpenResult open = CloseOpenParts(s, islands, options);
        CHECK(open.sockets == 2);
        CHECK(open.fannedCaps == 0);
        CHECK(open.sheets == 0);
        CHECK(BadEdges(s) == 0);
        // A 24-gon prism: n/2 sin(2π/n) r² h.
        CHECK(Volume(s) == Approx(12.0 * std::sin(6.2831853 / 24.0) * 2.0).epsilon(1e-4));
        u32 caps = 0;
        for (Made m : s.made) {
            caps += m == Made::Cap ? 1u : 0u;
        }
        CHECK(caps == 2 * (n - 2));
    }
    SECTION("card thickened by the wall, back and rim marked") {
        Surface s;
        const u32 g = 5; // 4×4 cells, side 10
        for (u32 y = 0; y < g; ++y) {
            for (u32 x = 0; x < g; ++x) {
                s.points.push_back({2.5f * x, 2.5f * y, 0.0f});
            }
        }
        for (u32 y = 0; y + 1 < g; ++y) {
            for (u32 x = 0; x + 1 < g; ++x) {
                const u32 a = y * g + x;
                AddTriangle(s, {a, a + 1, a + g + 1});
                AddTriangle(s, {a, a + g + 1, a + g});
            }
        }
        // Posed normals up, so the card faces +z and thickens toward -z.
        s.normal.assign(s.triangleCount() * 3, Vector3f{0.0f, 0.0f, 1.0f});
        const Islands islands = FindIslands(s);
        const OrientResult orient = OrientOutward(s, islands);
        CHECK(orient.reversed == 0);
        ShellsOptions options;
        options.wall = 0.5f;
        const OpenResult open = CloseOpenParts(s, islands, options);
        CHECK(open.sheets == 1);
        CHECK(open.thinnedPoints == 0);
        CHECK(BadEdges(s) == 0);
        CHECK(Volume(s) == Approx(10.0 * 10.0 * 0.5).epsilon(1e-5));
        u32 back = 0;
        u32 rim = 0;
        f32 lowest = 0.0f;
        for (u32 t = 0; t < s.triangleCount(); ++t) {
            back += s.made[t] == Made::Back ? 1u : 0u;
            rim += s.made[t] == Made::Rim ? 1u : 0u;
            for (u32 v : s.triangles[t]) {
                lowest = std::min(lowest, s.points[v].z);
            }
        }
        CHECK(back == 32);
        CHECK(rim == 2 * 16);
        CHECK(lowest == Approx(-0.5f));
    }
}

TEST_CASE("unite: two overlapping cubes become one closed shell", "[print][shells]") {
    Surface s;
    AddCube(s, 1.0f, {0, 0, 0}, 0);
    AddCube(s, 1.0f, {1.0f, 0.5f, 0.25f}, 1);
    const UniteResult unite = Unite(s);
    CHECK(unite.ran);
    CHECK(unite.inputs == 2);
    CHECK(unite.ok);
    CHECK(unite.openEdges == 0);
    CHECK(BadEdges(s) == 0);
    // 8 + 8 − the overlap 1 × 1.5 × 1.75.
    CHECK(Volume(s) == Approx(16.0 - 1.0 * 1.5 * 1.75).epsilon(1e-4));
    bool both = false;
    bool sawZero = false;
    bool sawOne = false;
    for (u32 p : s.part) {
        sawZero = sawZero || p == 0;
        sawOne = sawOne || p == 1;
    }
    both = sawZero && sawOne;
    CHECK(both); // the faces keep the part they came from
}

namespace {

/// A square tube along a path that comes back through itself at the origin.
void AddLoopingTube(Surface& s, u32 part) {
    const Vector3f path[] = {{-2, 0, 0}, {3, 0, 0}, {3, 3, 0}, {0, 3, 0.2f}, {0, -3, 0.2f}};
    const Vector3f across[] = {{0, 1, 0}, {-1, 1, 0}, {-1, -1, 0}, {1, -1, 0}, {1, 0, 0}};
    const u32 base = static_cast<u32>(s.points.size());
    for (u32 i = 0; i < 5; ++i) {
        const Vector3f u = across[i] * 0.5f;
        const Vector3f up{0.0f, 0.0f, 0.5f};
        for (const Vector3f& p : {path[i] - u - up, path[i] + u - up, path[i] + u + up, path[i] - u + up}) {
            s.points.push_back(p);
        }
    }
    const auto quad = [&](u32 a, u32 b, u32 c, u32 d) {
        AddTriangle(s, {base + a, base + b, base + c}, part);
        AddTriangle(s, {base + a, base + c, base + d}, part);
    };
    for (u32 i = 0; i < 4; ++i) {
        for (u32 k = 0; k < 4; ++k) {
            const u32 n = (k + 1) % 4;
            quad(i * 4 + k, i * 4 + n, i * 4 + 4 + n, i * 4 + 4 + k);
        }
    }
    quad(3, 2, 1, 0);
    quad(16, 17, 18, 19);
}

} // namespace

TEST_CASE("unite: a shell that crosses itself is left out, the rest joined", "[print][shells]") {
    Surface s;
    AddLoopingTube(s, 0);
    OrientOutward(s, FindIslands(s));
    REQUIRE(BadEdges(s) == 0);
    AddCube(s, 0.8f, {0.9f, 0.07f, 0.04f}, 1); // One side runs through where the tube crosses itself.
    AddCube(s, 0.4f, {0.95f, 0.1f, 1.0f}, 2);
    const Surface before = s;

    SECTION("by name") {
        std::vector<u32> told;
        u32 total = 0;
        UniteWatch watch;
        watch.progress = [&](u32 done, u32 all) {
            told.push_back(done);
            total = all;
        };
        const UniteResult unite = Unite(s, &watch);
        CHECK(unite.inputs == 3);
        CHECK(unite.merged == 2);
        CHECK(unite.keptApart == 1);
        CHECK_FALSE(unite.ok);
        CHECK(unite.openEdges > 0);
        CHECK(BadEdges(s) == 0);
        CHECK(FindIslands(s).count == 2);
        CHECK(std::is_sorted(told.begin(), told.end()));
        CHECK(total == 3);
        REQUIRE_FALSE(told.empty());
        CHECK(told.back() == 3);
    }
    SECTION("cancelled, the surface stays") {
        UniteWatch watch;
        watch.cancelled = [] { return true; };
        const UniteResult unite = Unite(s, &watch);
        CHECK(unite.cancelled);
        CHECK(s.triangles == before.triangles);
        CHECK(s.points.size() == before.points.size());
    }
    SECTION("the kernel says whose edges are open") {
        const auto partOf = [&](u32 part) {
            Surface one = before;
            std::vector<u8> keep(one.triangleCount());
            for (u32 t = 0; t < one.triangleCount(); ++t) {
                keep[t] = one.part[t] == part ? 1 : 0;
            }
            one.keepTriangles(keep);
            one.dropUnusedPoints();
            return ToMesh(one);
        };
        const Mesh tube = partOf(0);
        const Mesh cube = partOf(1);
        const Mesh other = partOf(2);
        BooleanOptions options;
        options.op = BooleanOp::Union;
        options.closedOnly = true;
        const BooleanInput crossed[2] = {{&cube, false}, {&tube, true}};
        const BooleanResult open = BooleanMeshes(crossed, options);
        CHECK(open.ok());
        CHECK(open.openInputs == std::vector<u32>{1});
        CHECK(open.openEdges > 0);
        options.countOnly = true;
        const BooleanInput plain[2] = {{&cube, false}, {&other, true}};
        const BooleanResult closed = BooleanMeshes(plain, options);
        CHECK(closed.ok());
        CHECK(closed.met);
        CHECK(closed.openInputs.empty());
        CHECK(closed.meshes.front().faceSet().faceCount() == 0);
    }
}

TEST_CASE("mend slivers: a shell keeps its closed skin as a mesh", "[print][shells]") {
    SECTION("a point on a side: the side is flipped") {
        Surface s;
        AddCube(s, 1.0f);
        // The first triangle's long side gets a point, and a flat triangle to match its neighbour.
        const std::array<u32, 3> v = s.triangles[0];
        u32 k = 0;
        for (u32 i = 1; i < 3; ++i) {
            const auto length = [&](u32 e) {
                const Vector3f d = s.points[v[(e + 1) % 3]] - s.points[v[e]];
                return d.x * d.x + d.y * d.y + d.z * d.z;
            };
            k = length(i) > length(k) ? i : k;
        }
        const u32 a = v[k];
        const u32 b = v[(k + 1) % 3];
        const u32 c = v[(k + 2) % 3];
        const u32 m = static_cast<u32>(s.points.size());
        s.points.push_back(s.points[a] * 0.5f + s.points[b] * 0.5f);
        s.triangles[0] = {a, m, c};
        AddTriangle(s, {m, b, c}, 0);
        AddTriangle(s, {a, b, m}, 0);
        REQUIRE(BadEdges(s) == 0);
        REQUIRE(BadEdges(FromMesh(ToMesh(s))) != 0); // What the mending is for.
        CHECK(MendSlivers(s) == 1);
        CHECK(BadEdges(s) == 0);
        CHECK(BadEdges(FromMesh(ToMesh(s))) == 0);
        CHECK(s.triangleCount() == 14);
        CHECK(Volume(s) == Approx(8.0).epsilon(1e-5));
    }
    SECTION("two points all but one: made one") {
        Surface s;
        s.points = {{0, 0, 0}, {1, 0, 0}, {0.99999f, 0, 0}, {2, 1e-3f, 0}, {0.5f, 0, 1}};
        AddTriangle(s, {0, 1, 2});
        AddTriangle(s, {1, 0, 3});
        for (const auto& [x, y] : {std::pair<u32, u32>{2, 0}, {0, 3}, {3, 1}, {1, 2}}) {
            AddTriangle(s, {y, x, 4});
        }
        REQUIRE(BadEdges(s) == 0);
        CHECK(MendSlivers(s) == 1);
        CHECK(BadEdges(s) == 0);
        CHECK(BadEdges(FromMesh(ToMesh(s))) == 0);
        CHECK(s.triangleCount() == 4);
    }
    SECTION("a shell without one is left alone") {
        Surface s;
        AddCube(s, 1.0f);
        const auto before = s.triangles;
        CHECK(MendSlivers(s) == 0);
        CHECK(s.triangles == before);
    }
}

TEST_CASE("make shells: a box with a fin and a loose card", "[print][shells]") {
    Surface s;
    AddCube(s, 1.0f);
    s.points.push_back({0.0f, -1.0f, 3.0f});
    AddTriangle(s, {4, 5, 8}, 1);
    ShellsOptions options;
    options.wall = 0.1f;
    const ShellsResult result = MakeShells(s, options);
    CHECK(result.fans.edges == 1);
    CHECK(result.islands == 2);
    CHECK(result.open.sheets == 1);
    CHECK(BadEdges(s) == 0);
    CHECK(Volume(s) > 8.0);
}

TEST_CASE("place: base under the feet, on the ground, snapped closed", "[print][place]") {
    Surface s;
    AddCube(s, 5.0f, {20.0f, 30.0f, 40.0f});
    BaseOptions base;
    base.shape = BaseShape::Round;
    REQUIRE(AddBase(s, base));
    CHECK(BadEdges(s) == 0);
    u32 baseFaces = 0;
    for (Made m : s.made) {
        baseFaces += m == Made::Base ? 1u : 0u;
    }
    CHECK(baseFaces == 96 * 4);
    const Vector3f moved = PutOnGround(s);
    CHECK(moved.z == Approx(-(35.0f + 0.2f - 3.0f)));
    f32 lowest = 1e9f;
    for (const Vector3f& p : s.points) {
        lowest = std::min(lowest, p.z);
    }
    CHECK(lowest == 0.0f);

    // A sliver the grid flattens is collapsed, and the surface stays closed.
    Surface t;
    AddCube(t, 1.0f);
    t.points.push_back({0.0f, -1.0f + 2e-5f, 1.0f}); // a hair off the top front edge 4-5
    REQUIRE(t.triangles[2] == (std::array<u32, 3>{4, 5, 7}));
    t.triangles[2] = {4, 8, 7};
    AddTriangle(t, {8, 5, 7});
    AddTriangle(t, {4, 5, 8}); // the sliver, against the front face's 5-4
    REQUIRE(BadEdges(t) == 0);
    const SnapResult snap = SnapToGrid(t, 1e-4f);
    CHECK(snap.collapsed >= 1);
    CHECK(BadEdges(t) == 0);
    CHECK(Volume(t) == Approx(8.0));

    // Two cubes touching along an edge, as split fans leave them: their
    // points land together and stay two closed shells.
    Surface pair;
    AddCube(pair, 1.0f, {0, 0, 0});
    AddCube(pair, 1.0f, {2.0f, 2.0f, 0.0f});
    REQUIRE(BadEdges(pair) == 0);
    SnapToGrid(pair, 1e-4f);
    CHECK(pair.points.size() == 16);
    CHECK(BadEdges(pair) == 0);
}

TEST_CASE("check: errors, level, crossings, nesting and thin walls", "[print][check]") {
    SECTION("one cube is one skin") {
        Surface s;
        AddCube(s, 5.0f);
        const PrintReport r = CheckSolid(s, {});
        CHECK_FALSE(r.errors());
        CHECK(r.level == PrintLevel::OneSkin);
        CHECK(r.shells == 1);
        CHECK(r.volume == Approx(1000.0));
        CHECK(r.thinShare == 0.0f);
        CHECK(r.loosePieces == 0);
    }
    SECTION("an open edge and an inside-out shell are errors") {
        Surface s;
        AddCube(s, 5.0f);
        s.triangles.pop_back();
        s.part.pop_back();
        s.made.pop_back();
        const PrintReport open = CheckSolid(s, {});
        CHECK(open.openEdges == 3);
        CHECK(open.level == PrintLevel::Broken);
        Surface t;
        AddCube(t, 5.0f);
        for (auto& tri : t.triangles) {
            std::swap(tri[1], tri[2]);
        }
        CHECK(CheckSolid(t, {}).inwardShells == 1);

        // The same cube turned inward inside a larger one is a void, not an error.
        Surface hollow;
        AddCube(hollow, 10.0f);
        AddCube(hollow, 5.0f);
        for (u32 i = 12; i < hollow.triangleCount(); ++i) {
            std::swap(hollow.triangles[i][1], hollow.triangles[i][2]);
        }
        const PrintReport cavity = CheckSolid(hollow, {});
        CHECK(cavity.inwardShells == 0);
        CHECK(cavity.cavities == 1);
        CHECK(cavity.volume == Approx(8000.0 - 1000.0));
        CHECK(cavity.loosePieces == 0);
    }
    SECTION("crossing shells, a nested one, a loose one, a thin plate") {
        Surface s;
        AddCube(s, 5.0f);
        AddCube(s, 5.0f, {3.0f, 2.0f, 1.0f}); // crosses the first
        AddCube(s, 1.0f, {-2.0f, -2.0f, -2.0f}); // inside the first, crossing nothing
        AddCube(s, 1.0f, {40.0f, 0.0f, 0.0f}); // loose
        const PrintReport r = CheckSolid(s, {});
        CHECK_FALSE(r.errors());
        CHECK(r.level == PrintLevel::Closed);
        CHECK(r.crossingBetween > 0);
        CHECK(r.crossingWithin == 0);
        CHECK(r.shells == 4);
        CHECK(r.loosePieces == 1);

        Surface plate;
        AddCube(plate, 5.0f);
        for (Vector3f& p : plate.points) {
            p.z *= 0.05f; // half a millimetre thick
        }
        CheckOptions wall;
        wall.wall = 1.0f;
        const PrintReport thin = CheckSolid(plate, wall);
        CHECK(thin.thinShare > 0.9f);
        CHECK(thin.thinnest == Approx(0.5f).epsilon(1e-3));
    }
}

// Hidden: the union on a whole figure's shells, from a binary STL the print
// export wrote with Unite off (WHITEOUT_PRINT_UNITE_STL), timed.
TEST_CASE("unite: a whole figure's shells, timed", "[.print-unite-file]") {
    const char* path = std::getenv("WHITEOUT_PRINT_UNITE_STL");
    if (path == nullptr) {
        SKIP("WHITEOUT_PRINT_UNITE_STL names no file");
    }
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in);
    char header[80];
    u32 count = 0;
    in.read(header, sizeof(header));
    in.read(reinterpret_cast<char*>(&count), sizeof(count));
    Surface s;
    for (u32 t = 0; t < count && in; ++t) {
        f32 record[12];
        u16 attribute = 0;
        in.read(reinterpret_cast<char*>(record), sizeof(record));
        in.read(reinterpret_cast<char*>(&attribute), sizeof(attribute));
        const u32 base = static_cast<u32>(s.points.size());
        for (u32 k = 0; k < 3; ++k) {
            s.points.push_back({record[3 + k * 3], record[4 + k * 3], record[5 + k * 3]});
        }
        AddTriangle(s, {base, base + 1, base + 2});
    }
    REQUIRE(s.triangleCount() == count);
    WeldPoints(s, WeldTolerance(s));
    SplitFans(s);
    const Islands islands = FindIslands(s);
    u32 closed = 0;
    for (u8 c : islands.closed) {
        closed += c;
    }
    std::printf("%u triangles, %u islands (%u closed)\n", count, islands.count, closed);
    std::fflush(stdout);
    if (std::getenv("WHITEOUT_PRINT_UNITE_CLOSE") != nullptr) {
        // What orient and close make of the islands left open.
        const auto edgeCounts = [](const Surface& surface) {
            std::map<std::pair<u32, u32>, u32> uses;
            for (const auto& t : surface.triangles) {
                for (u32 k = 0; k < 3; ++k) {
                    const u32 a = t[k];
                    const u32 b = t[(k + 1) % 3];
                    ++uses[{std::min(a, b), std::max(a, b)}];
                }
            }
            std::pair<u32, u32> out{0, 0};
            for (const auto& [edge, n] : uses) {
                out.first += n == 1 ? 1u : 0u;
                out.second += n > 2 ? 1u : 0u;
            }
            return out;
        };
        const auto before = edgeCounts(s);
        const OrientResult orient = OrientOutward(s, islands);
        const OpenResult open = CloseOpenParts(s, islands, ShellsOptions{});
        const auto after = edgeCounts(s);
        const Islands again = FindIslands(s);
        u32 still = 0;
        for (u8 c : again.closed) {
            still += c == 0 ? 1u : 0u;
        }
        std::printf("open edges %u -> %u, over-shared %u -> %u; orient: %u flipped, %u reversed, %u non-orientable; "
                    "close: %u sockets (%u fanned), %u sheets; %u islands still open\n",
                    before.first, after.first, before.second, after.second, orient.flippedFaces, orient.reversed,
                    orient.nonOrientable, open.sockets, open.fannedCaps, open.sheets, still);
        return;
    }
    if (std::getenv("WHITEOUT_PRINT_UNITE_PAIRS") != nullptr) {
        // Each shell against the largest alone: its size, its box, what the union leaves open.
        std::vector<Surface> shells(islands.count);
        std::vector<std::vector<u32>> pointOf(islands.count, std::vector<u32>(s.points.size(), kNoPart));
        for (u32 t = 0; t < s.triangleCount(); ++t) {
            const u32 i = islands.islandOf[t];
            std::array<u32, 3> v{};
            for (u32 k = 0; k < 3; ++k) {
                u32& at = pointOf[i][s.triangles[t][k]];
                if (at == kNoPart) {
                    at = static_cast<u32>(shells[i].points.size());
                    shells[i].points.push_back(s.points[s.triangles[t][k]]);
                }
                v[k] = at;
            }
            AddTriangle(shells[i], v);
        }
        std::vector<u32> order(islands.count);
        for (u32 i = 0; i < islands.count; ++i) {
            order[i] = i;
        }
        std::sort(order.begin(), order.end(),
                  [&](u32 a, u32 b) { return shells[a].triangleCount() > shells[b].triangleCount(); });
        const Mesh body = ToMesh(shells[order.front()]);
        for (u32 i : order) {
            Vector3f lo = shells[i].points.front();
            Vector3f hi = lo;
            for (const Vector3f& p : shells[i].points) {
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
            std::printf("shell %u: %u triangles, volume %.1f, box (%.1f %.1f %.1f)-(%.1f %.1f %.1f)", i,
                        shells[i].triangleCount(), Volume(shells[i]), lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
            if (i != order.front()) {
                const Mesh other = ToMesh(shells[i]);
                const BooleanInput pair[2] = {{&body, false}, {&other, true}};
                BooleanOptions options;
                options.op = BooleanOp::Union;
                options.faces = OperandFaces::JoinTarget;
                const BooleanResult united = BooleanMeshes(pair, options);
                const Surface out = united.meshes.empty() ? Surface{} : FromMesh(united.meshes.front());
                std::printf(": met %d, coplanar %u, failed %u, %u bad edges", united.met ? 1 : 0, united.coplanar,
                            united.failedFaces, BadEdges(out));
            }
            std::printf("\n");
        }
        return;
    }
    if (std::getenv("WHITEOUT_PRINT_UNITE_ONCE") != nullptr) {
        // The one union of every closed shell alone, as Unite tries it first.
        std::vector<Surface> shells(islands.count);
        std::vector<std::vector<u32>> pointOf(islands.count, std::vector<u32>(s.points.size(), kNoPart));
        for (u32 t = 0; t < s.triangleCount(); ++t) {
            const u32 i = islands.islandOf[t];
            if (islands.closed[i] == 0) {
                continue;
            }
            std::array<u32, 3> v{};
            for (u32 k = 0; k < 3; ++k) {
                u32& at = pointOf[i][s.triangles[t][k]];
                if (at == kNoPart) {
                    at = static_cast<u32>(shells[i].points.size());
                    shells[i].points.push_back(s.points[s.triangles[t][k]]);
                }
                v[k] = at;
            }
            AddTriangle(shells[i], v);
        }
        std::vector<Mesh> meshes;
        for (const Surface& shell : shells) {
            if (!shell.triangles.empty()) {
                meshes.push_back(ToMesh(shell));
            }
        }
        std::vector<BooleanInput> inputs;
        for (std::size_t i = 0; i < meshes.size(); ++i) {
            inputs.push_back({&meshes[i], i != 0});
        }
        BooleanOptions options;
        options.op = BooleanOp::Union;
        options.faces = OperandFaces::JoinTarget;
        const auto once = std::chrono::steady_clock::now();
        const BooleanResult united = BooleanMeshes(inputs, options);
        const Surface all = united.meshes.empty() ? Surface{} : FromMesh(united.meshes.front());
        std::printf("one union of %zu: ok %d, failed faces %u, %u triangles, %u bad edges, %.1f s\n", meshes.size(),
                    united.ok() ? 1 : 0, united.failedFaces, all.triangleCount(), BadEdges(all),
                    std::chrono::duration<f64>(std::chrono::steady_clock::now() - once).count());
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    const UniteResult unite = Unite(s);
    const f64 seconds = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
    std::printf("%u triangles, %u islands (%u closed): union took %u of %u, %u kept apart, %u open, %.1f s\n", count,
                islands.count, closed, unite.merged, unite.inputs, unite.keptApart, unite.openEdges, seconds);
    CHECK(BadEdges(s) == 0);
}
