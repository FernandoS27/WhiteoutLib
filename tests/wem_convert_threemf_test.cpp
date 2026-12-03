// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// PRINT_EXPORT_DESIGN P0 — the ZIP container, the 3MF and STL codecs and
/// their converters.
///
/// What only this crossing promises: a package reads back what was written
/// (W1), two writes are the same bytes, numbers are written on the grid in
/// the en-US form whatever the locale, the frame is 3MF's (+Z up, facing the
/// front) in millimetres, and a hostile file is refused or trimmed with
/// warnings, never trusted.

#include <algorithm>
#include <clocale>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/stl/parser.h>
#include <whiteout/models/stl/writer.h>
#include <whiteout/models/threemf/parser.h>
#include <whiteout/models/threemf/writer.h>
#include <whiteout/models/wem/geometry/builder.h>
#include <whiteout/models/wem/geometry/primitives.h>
#include <whiteout/models/wem/posed_mesh.h>
#include <whiteout/models/wem/stl_converter.h>
#include <whiteout/models/wem/threemf_converter.h>
#include <whiteout/zip.h>

using namespace whiteout;
using namespace whiteout::models;
using namespace whiteout::models::wem;

namespace {

std::span<const u8> Bytes(const std::string& s) {
    return {reinterpret_cast<const u8*>(s.data()), s.size()};
}

/// A closed unit cube in a `Generic` document, one material slot.
Document CubeDocument(f32 size = 1.0f) {
    geom::MeshBuilder builder;
    MeshSection section;
    section.name = "box";
    section.materialSlot = 0;
    builder.addSection(section);
    const Vector3f corners[8] = {{0, 0, 0}, {size, 0, 0}, {size, size, 0}, {0, size, 0},
                                 {0, 0, size}, {size, 0, size}, {size, size, size}, {0, size, size}};
    geom::VertexId v[8];
    for (u32 i = 0; i < 8; ++i) {
        v[i] = builder.addVertex(corners[i]);
    }
    const u32 quads[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4},
                             {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}};
    for (const auto& quad : quads) {
        const geom::VertexId face[4] = {v[quad[0]], v[quad[1]], v[quad[2]], v[quad[3]]};
        const geom::FaceId id = builder.addFace(face, 0);
        for (u32 k = 0; k < 4; ++k) {
            builder.setCornerAttr(id, k, geom::names::uv(0),
                                  Vector2f{k == 1 || k == 2 ? 1.0f : 0.0f, k >= 2 ? 1.0f : 0.0f});
        }
    }
    Mesh mesh = builder.build().mesh;
    mesh.name = "box";
    mesh.recomputeBounds();

    Document document;
    document.declare(ProfileId::Generic);
    document.defaultProfile = ProfileId::Generic;
    document.name = "cube";
    Model model;
    model.name = "cube";
    model.nodes.rig = RigConvention::ExplicitBind;
    ProfileMaterialSet set;
    set.profile = ProfileId::Generic;
    set.looks = LookTable::Single();
    Material material;
    material.name = "red";
    CommonMaterial& common = material.InitCommon();
    common.setKind(MaterialKind::PBRDeferred);
    common.pbr()->baseColorFactor = Vector4f{1.0f, 0.0f, 0.0f, 1.0f};
    set.materials.push_back(std::move(material));
    model.addSlot("red");
    set.resizeBindings(1);
    set.slotBindings[0].byLook[0] = 0;
    model.profileSets.push_back(std::move(set));
    model.meshes.push_back(std::move(mesh));
    model.bounds = model.meshes.front().bounds;
    document.bounds = model.bounds;
    document.models.push_back(std::move(model));
    return document;
}

/// Two unit cubes: the first skinned to one bone that a global loop slides 10
/// along +X a second, the second faded to nothing by its section alpha half way
/// through "Stand".
Document LoopAndFadeDocument() {
    Document document = CubeDocument();
    Model& model = document.models[0];
    Mesh second = model.meshes[0];
    second.name = "faded";
    {
        // The same cube, each corner on bone 0.
        geom::MeshBuilder builder;
        MeshSection section;
        section.name = "box";
        section.materialSlot = 0;
        builder.addSection(section);
        const Vector3f at[8] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0},
                                {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}};
        geom::VertexId v[8];
        for (u32 i = 0; i < 8; ++i) {
            v[i] = builder.addVertex(at[i]);
            builder.addInfluence(v[i], 0, 1.0f);
        }
        const u32 quads[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4},
                                 {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}};
        for (const auto& quad : quads) {
            const geom::VertexId face[4] = {v[quad[0]], v[quad[1]], v[quad[2]], v[quad[3]]};
            builder.addFace(face, 0);
        }
        model.meshes[0] = builder.build().mesh;
        model.meshes[0].name = "slid";
    }
    Node bone;
    bone.name = "root";
    bone.kind = NodeKind::Bone;
    bone.resetPayloadForKind();
    model.nodes.add(bone);
    PoseSchema bind;
    bind.name = "bind";
    bind.space = PoseSpace::Model;
    bind.inverse = true;
    bind.storage = PoseStorage::Matrix;
    model.nodes.poseSchema.push_back(bind);
    model.nodes.authoritativePose = 0;
    model.nodes.conformPoses();
    model.nodes.nodes[0].poseMatrices.assign(1, Matrix44f::identity());
    model.nodes.nodes[0].poses[0] = FromMatrix(Matrix44f::identity());
    model.meshes.push_back(std::move(second));

    AnimChannel slide;
    slide.id = 1;
    slide.target.kind = TrackTarget::Kind::Node;
    slide.target.node = 0;
    slide.target.channel = Channel::Translation;
    slide.valueType = geom::AttrType::F32x3;
    model.animChannels.add(slide);
    AnimChannel fade;
    fade.id = 2;
    fade.target.kind = TrackTarget::Kind::Section;
    fade.target.mesh = 1;
    fade.target.sub = 0;
    fade.target.channel = Channel::Alpha;
    fade.valueType = geom::AttrType::F32;
    model.animChannels.add(fade);

    const auto track = [](u32 channel, Interpolation interp, std::vector<f32> times, std::vector<f32> values) {
        SubTrack out;
        out.channel = channel;
        out.interp = interp;
        out.times = std::move(times);
        out.values.resize(values.size() * sizeof(f32));
        std::memcpy(out.values.data(), values.data(), out.values.size());
        return out;
    };
    Clip stand;
    stand.name = "Stand";
    stand.model = 0;
    stand.duration = 1.0f;
    stand.containers.emplace_back();
    stand.containers[0].subTracks.push_back(track(2, Interpolation::Step, {0.0f, 0.5f}, {1.0f, 0.0f}));
    document.clips.push_back(stand);
    Clip loop;
    loop.name = "Loop";
    loop.model = 0;
    loop.duration = 1.0f;
    loop.flags = ClipFlags::AutoPlay | ClipFlags::WorldClocked;
    loop.containers.emplace_back();
    loop.containers[0].concurrent = true; // as every import writes a global loop
    loop.containers[0].subTracks.push_back(
        track(1, Interpolation::Linear, {0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 10.0f, 0.0f, 0.0f}));
    document.clips.push_back(loop);
    return document;
}

} // namespace

TEST_CASE("zip: an archive reads back what was written, the same bytes twice", "[zip]") {
    std::string big(100000, 'a');
    for (std::size_t i = 0; i < big.size(); i += 7) {
        big[i] = static_cast<char>('a' + i % 23);
    }
    const auto write = [&] {
        zip::Writer writer;
        writer.add("first.txt", std::string_view("hello"));
        writer.add("folder/big.txt", big);
        writer.add("stored.bin", Bytes("raw bytes"), zip::Method::Stored);
        writer.add("empty", std::string_view());
        return writer.finish();
    };
    const std::vector<u8> archive = write();
    REQUIRE(!archive.empty());
    CHECK(write() == archive);

    std::string error;
    const std::optional<zip::Reader> reader = zip::Reader::Open(archive, &error);
    REQUIRE(reader.has_value());
    REQUIRE(reader->entries().size() == 4);
    const zip::EntryInfo* entry = reader->find("FOLDER/Big.txt");
    REQUIRE(entry != nullptr);
    CHECK(entry->method == 8);
    CHECK(entry->compressedSize < entry->size);
    const auto read = reader->read(*entry, &error);
    REQUIRE(read.has_value());
    CHECK(std::string(read->begin(), read->end()) == big);
    const auto first = reader->read(*reader->find("/first.txt"));
    REQUIRE(first.has_value());
    CHECK(std::string(first->begin(), first->end()) == "hello");
    const auto empty = reader->read(*reader->find("empty"));
    REQUIRE(empty.has_value());
    CHECK(empty->empty());
}

TEST_CASE("zip: damage is refused, never trusted", "[zip]") {
    zip::Writer writer;
    writer.add("a.txt", std::string(5000, 'x'));
    std::vector<u8> archive = writer.finish();
    CHECK(!zip::Reader::Open(std::span<const u8>(archive).first(10)).has_value());
    // A flipped byte in the stored data fails the entry's CRC or its inflate.
    std::vector<u8> damaged = archive;
    damaged[40] ^= 0x5A;
    const std::optional<zip::Reader> reader = zip::Reader::Open(damaged);
    REQUIRE(reader.has_value());
    std::string error;
    CHECK(!reader->read(reader->entries().front(), &error).has_value());
    CHECK(!error.empty());
}

TEST_CASE("3mf: fixed-point numbers are on the grid and locale-free", "[3mf]") {
    const auto fixed = [](f64 v, u32 d) {
        std::string s;
        threemf::AppendFixed(s, v, d);
        return s;
    };
    CHECK(fixed(12.3456, 4) == "12.3456");
    CHECK(fixed(12.34561, 4) == "12.3456");
    CHECK(fixed(-0.5, 4) == "-0.5");
    CHECK(fixed(0.00004, 4) == "0");
    CHECK(fixed(100.0, 4) == "100");
    CHECK(fixed(0.000001, 6) == "0.000001");
    CHECK(fixed(1.23456789 * 10.0, 4) == "12.3457");
    CHECK(fixed(-0.00006, 4) == "-0.0001");
}

TEST_CASE("3mf: the paint code numbers filaments as the slicers do", "[3mf]") {
    CHECK(PaintCodeForFilament(0).empty());
    CHECK(PaintCodeForFilament(1) == "4");
    CHECK(PaintCodeForFilament(2) == "8");
    CHECK(PaintCodeForFilament(3) == "0C");
    CHECK(PaintCodeForFilament(4) == "1C");
    CHECK(PaintCodeForFilament(17) == "EC");
    CHECK(PaintCodeForFilament(18) == "0FC");
}

TEST_CASE("3mf: a package reads back what was written (W1)", "[3mf]") {
    threemf::Package package;
    threemf::ModelPart& part = package.model;
    part.metadata.push_back({"Title", "a <test> & \"quotes\""});
    threemf::BaseMaterials bases;
    bases.id = 1;
    bases.bases.push_back({"Body", {0x8A, 0x7F, 0x74, 255}});
    part.baseMaterials.push_back(bases);
    threemf::ColorGroup colors;
    colors.id = 2;
    colors.colors = {{255, 0, 0, 255}, {0, 255, 0, 128}};
    part.colorGroups.push_back(colors);
    threemf::Texture2D texture;
    texture.id = 3;
    texture.path = "/3D/Textures/colour.png";
    texture.tileU = threemf::TileStyle::Clamp;
    part.textures.push_back(texture);
    threemf::Texture2DGroup group;
    group.id = 4;
    group.texture = 3;
    group.coords = {{0.125f, 0.8125f}, {0.5f, 0.25f}, {1.0f, 0.0f}};
    part.textureGroups.push_back(group);
    threemf::Object object;
    object.id = 5;
    object.name = "thing";
    object.pid = 1;
    object.pindex = 0;
    threemf::Mesh mesh;
    mesh.vertices = {{0, 0, 0}, {10.5f, 0, 0}, {0, 20.25f, 0}, {0, 0, 30.0001f}};
    threemf::Triangle t0;
    t0.v = {0, 2, 1};
    t0.pid = 4;
    t0.p = {0, 1, 2};
    threemf::Triangle t1;
    t1.v = {0, 1, 3};
    t1.pid = 2;
    t1.p = {1, 1, 1};
    t1.paint = "8";
    threemf::Triangle t2;
    t2.v = {1, 2, 3};
    threemf::Triangle t3;
    t3.v = {0, 3, 2};
    t3.pid = 1;
    t3.p = {0, threemf::kNone, threemf::kNone};
    mesh.triangles = {t0, t1, t2, t3};
    object.mesh = mesh;
    part.objects.push_back(object);
    threemf::Item item;
    item.object = 5;
    item.transform.m[9] = 5.0f;
    part.build.push_back(item);
    threemf::Attachment image;
    image.path = "/3D/Textures/colour.png";
    image.bytes = {0x89, 'P', 'N', 'G', 1, 2, 3};
    package.attachments.push_back(image);

    const std::vector<u8> bytes = threemf::Writer::ToBytes(package);
    REQUIRE(!bytes.empty());
    CHECK(threemf::Writer::ToBytes(package) == bytes);

    const threemf::ParseOutcome parsed = threemf::Parser::FromBytes(bytes);
    REQUIRE(parsed.ok());
    CHECK(parsed.warnings.empty());
    const threemf::ModelPart& back = parsed.package->model;
    CHECK(back.unit == threemf::Unit::Millimeter);
    REQUIRE(back.metadata.size() == 1);
    CHECK(back.metadata[0].value == "a <test> & \"quotes\"");
    REQUIRE(back.baseMaterials.size() == 1);
    CHECK(back.baseMaterials[0].bases[0].display == threemf::Color{0x8A, 0x7F, 0x74, 255});
    REQUIRE(back.colorGroups.size() == 1);
    CHECK(back.colorGroups[0].colors[1] == threemf::Color{0, 255, 0, 128});
    REQUIRE(back.textures.size() == 1);
    CHECK(back.textures[0].tileU == threemf::TileStyle::Clamp);
    REQUIRE(back.textureGroups.size() == 1);
    CHECK(back.textureGroups[0].coords[0].y == 0.8125f);
    REQUIRE(back.objects.size() == 1);
    const threemf::Mesh& backMesh = *back.objects[0].mesh;
    REQUIRE(backMesh.vertices.size() == 4);
    CHECK(backMesh.vertices[3].z == 30.0001f);
    REQUIRE(backMesh.triangles.size() == 4);
    CHECK(backMesh.triangles[0].p == std::array<u32, 3>{0, 1, 2});
    CHECK(backMesh.triangles[1].paint == "8");
    CHECK(backMesh.triangles[1].p[0] == 1);
    CHECK(backMesh.triangles[2].pid == threemf::kNone);
    REQUIRE(back.build.size() == 1);
    CHECK(back.build[0].transform.m[9] == 5.0f);
    REQUIRE(parsed.package->attachments.size() == 1);
    CHECK(parsed.package->attachments[0].bytes == image.bytes);
}

TEST_CASE("3mf: the model's XML is written in en-US whatever the locale", "[3mf]") {
    threemf::ModelPart part;
    threemf::Object object;
    object.id = 1;
    object.mesh.emplace();
    object.mesh->vertices = {{1.5f, 2.25f, -3.125f}};
    part.objects.push_back(object);
    const std::string before = threemf::Writer::ModelToText(part);
    const char* previous = std::setlocale(LC_NUMERIC, nullptr);
    const std::string saved = previous != nullptr ? previous : "C";
    if (std::setlocale(LC_NUMERIC, "de_DE.UTF-8") != nullptr ||
        std::setlocale(LC_NUMERIC, "German_Germany.1252") != nullptr) {
        CHECK(threemf::Writer::ModelToText(part) == before);
    }
    std::setlocale(LC_NUMERIC, saved.c_str());
    CHECK(before.find("x=\"1.5\" y=\"2.25\" z=\"-3.125\"") != std::string::npos);
}

TEST_CASE("3mf: a hostile model is trimmed with warnings, never trusted", "[3mf]") {
    const char* text = R"(<?xml version="1.0"?>
<model unit="millimeter" xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02"
       xmlns:m="http://schemas.microsoft.com/3dmanufacturing/material/2015/02"
       xmlns:x="urn:unknown">
 <resources>
  <m:colorgroup id="1"><m:color color="#FF0000"/></m:colorgroup>
  <x:mystery id="9"><x:child/></x:mystery>
  <object id="2" type="model">
   <mesh>
    <vertices><vertex x="0" y="0" z="0"/><vertex x="1" y="0" z="0"/><vertex x="0" y="1" z="0"/></vertices>
    <triangles>
     <triangle v1="0" v2="1" v3="2" pid="1" p1="0"/>
     <triangle v1="0" v2="1" v3="7"/>
     <triangle v1="0" v2="2" v3="1" pid="1" p1="5"/>
    </triangles>
   </mesh>
  </object>
 </resources>
 <build><item objectid="2"/></build>
</model>)";
    const threemf::ParseOutcome parsed = threemf::Parser::ModelFromText(text);
    REQUIRE(parsed.ok());
    const threemf::Mesh& mesh = *parsed.package->model.objects[0].mesh;
    CHECK(mesh.triangles.size() == 2);
    CHECK(mesh.triangles[1].pid == threemf::kNone);
    CHECK(parsed.warnings.size() >= 3);

    CHECK(!threemf::Parser::ModelFromText("<model><resources></model>").ok());
    CHECK(!threemf::Parser::ModelFromText("<notamodel/>").ok());
    CHECK(!threemf::Parser::FromBytes(Bytes("PK not really")).ok());
}

TEST_CASE("stl: binary round-trips; ASCII reads; a short or lying file is refused", "[stl]") {
    stl::Asset asset;
    asset.name = "solid looking header";
    stl::Triangle t;
    t.normal = {0, 0, 1};
    t.corners = {Vector3f{0, 0, 0}, Vector3f{1, 0, 0}, Vector3f{0, 1, 0}};
    asset.triangles = {t, t};
    const std::vector<u8> bytes = stl::Writer::ToBinary(asset);
    REQUIRE(bytes.size() == 84 + 2 * 50);
    CHECK(std::memcmp(bytes.data(), "solid", 5) != 0);
    const stl::ParseOutcome back = stl::Parser::FromBytes(bytes);
    REQUIRE(back.ok());
    CHECK(!back.asset->ascii);
    CHECK(back.asset->triangles.size() == 2);
    CHECK(back.asset->triangles[1].corners[2].y == 1.0f);

    const std::string ascii = "solid thing\n facet normal 0 0 1\n  outer loop\n   vertex 0 0 0\n"
                              "   vertex 1 0 0\n   vertex 0 1 0\n  endloop\n endfacet\n"
                              " facet normal 0 0 1\n  outer loop\n   vertex 0 0\n  endloop\n endfacet\n"
                              "endsolid thing\n";
    const stl::ParseOutcome text = stl::Parser::FromBytes(Bytes(ascii));
    REQUIRE(text.ok());
    CHECK(text.asset->ascii);
    CHECK(text.asset->name == "thing");
    CHECK(text.asset->triangles.size() == 1);
    CHECK(!text.warnings.empty());

    std::vector<u8> lying = bytes;
    lying[80] = 99;
    CHECK(!stl::Parser::FromBytes(lying).ok());
    CHECK(!stl::Parser::FromBytes(Bytes("abc")).ok());
}

TEST_CASE("stl converter: millimetres and 3MF's frame out, a welded mesh back", "[stl]") {
    const Document cube = CubeDocument(2.0f); // 2 cm
    const StlConverter converter;
    StlWriteOptions write;
    write.documentUnit = LengthUnit::Centimetre;
    Result<stl::Asset> out = converter.toStl(cube, ProfileId::Generic, write);
    REQUIRE(out.ok());
    REQUIRE(out->triangles.size() == 12);
    Vector3f low{1e9f, 1e9f, 1e9f};
    Vector3f high{-1e9f, -1e9f, -1e9f};
    for (const stl::Triangle& t : out->triangles) {
        for (const Vector3f& p : t.corners) {
            low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
        }
    }
    CHECK(high.z - low.z == Catch::Approx(20.0f));
    // ZUpMax: file x = WEM y, file y = -WEM x.
    CHECK(low.y == Catch::Approx(-20.0f));
    CHECK(high.y == Catch::Approx(0.0f));

    // Every facet normal points out of the cube's centre.
    const Vector3f centre{(low.x + high.x) / 2, (low.y + high.y) / 2, (low.z + high.z) / 2};
    for (const stl::Triangle& t : out->triangles) {
        const Vector3f mid = (t.corners[0] + t.corners[1] + t.corners[2]) * (1.0f / 3.0f) - centre;
        CHECK(mid.x * t.normal.x + mid.y * t.normal.y + mid.z * t.normal.z > 0.0f);
    }

    const Result<Document> back = converter.fromStl(*out.value);
    REQUIRE(back.ok());
    REQUIRE(back->models.size() == 1);
    const Mesh& mesh = back->models[0].meshes.at(0);
    CHECK(mesh.vertexCount() == 8);
    CHECK(mesh.faceCount() == 12);
    CHECK(mesh.bounds.maximum.z - mesh.bounds.minimum.z == Catch::Approx(2.0f));
}

TEST_CASE("3mf converter: a document crosses as one closed object with its colours", "[3mf]") {
    const Document cube = CubeDocument(2.0f);
    const ThreeMfConverter converter;

    ThreeMfWriteOptions write;
    write.documentUnit = LengthUnit::Centimetre;
    write.colour = PrintColour::Texture;
    Result<ThreeMfExport> out = converter.toThreeMf(cube, ProfileId::Generic, write);
    REQUIRE(out.ok());
    const threemf::ModelPart& part = out->package.model;
    REQUIRE(part.objects.size() == 1);
    REQUIRE(part.build.size() == 1);
    const threemf::Mesh& mesh = *part.objects[0].mesh;
    CHECK(mesh.vertices.size() == 8);
    CHECK(mesh.triangles.size() == 12);
    // No texture on the material: every face takes the flat red base.
    REQUIRE(part.baseMaterials.size() == 1);
    CHECK(part.baseMaterials[0].bases[0].display == threemf::Color{255, 0, 0, 255});
    CHECK(part.objects[0].pid == part.baseMaterials[0].id);

    // Every edge is shared by exactly two triangles, in opposite order.
    std::vector<std::pair<u32, u32>> edges;
    for (const threemf::Triangle& t : mesh.triangles) {
        for (u32 k = 0; k < 3; ++k) {
            edges.emplace_back(t.v[k], t.v[(k + 1) % 3]);
        }
    }
    for (const auto& [a, b] : edges) {
        CHECK(std::count(edges.begin(), edges.end(), std::make_pair(a, b)) == 1);
        CHECK(std::count(edges.begin(), edges.end(), std::make_pair(b, a)) == 1);
    }

    const std::vector<u8> bytes = threemf::Writer::ToBytes(out->package);
    const threemf::ParseOutcome parsed = threemf::Parser::FromBytes(bytes);
    REQUIRE(parsed.ok());
    Result<ThreeMfImport> back = converter.fromThreeMf(*parsed.package);
    REQUIRE(back.ok());
    const Model& model = back->document.models.at(0);
    REQUIRE(model.meshes.size() == 1);
    CHECK(model.meshes[0].faceCount() == 12);
    CHECK(model.meshes[0].bounds.maximum.x - model.meshes[0].bounds.minimum.x == Catch::Approx(2.0f));

    // Filaments: the face layer picks the base, the paint code follows.
    write.colour = PrintColour::Filaments;
    write.slicerPaint = true;
    write.filaments = {{255, 255, 255, 255}, {0, 0, 0, 255}};
    Document striped = cube;
    Mesh& source = striped.models[0].meshes[0];
    std::span<u32> layer =
        source.attributes.getOrCreate<u32>(kPrintFilamentLayer, geom::Domain::Face, geom::AttrType::U32);
    for (std::size_t f = 0; f < layer.size(); ++f) {
        layer[f] = static_cast<u32>(f % 2);
    }
    Result<ThreeMfExport> painted = converter.toThreeMf(striped, ProfileId::Generic, write);
    REQUIRE(painted.ok());
    const threemf::Mesh& paintedMesh = *painted->package.model.objects[0].mesh;
    u32 second = 0;
    for (const threemf::Triangle& t : paintedMesh.triangles) {
        CHECK(t.paint == (t.p[0] == 0 ? "4" : "8"));
        second += t.p[0] == 1 ? 1 : 0;
    }
    CHECK(second == 6);
}

TEST_CASE("posed walk: alpha is read at the pose, global loops on the world clock", "[3mf][posed]") {
    const Document document = LoopAndFadeDocument();
    const auto walk = [&](f32 seconds, f32 world, std::vector<u32> silenced = {}) {
        std::vector<std::pair<u32, f32>> seen; // mesh, lowest x
        Diagnostics diagnostics;
        ForEachPosedMesh(document, ProfileId::Generic, PoseAt{0, seconds, world, std::move(silenced)}, true,
                         diagnostics,
                         [&](const PosedMesh& posed) {
                             f32 low = 1e9f;
                             for (const Vector3f& p : posed.positions) {
                                 low = std::min(low, p.x);
                             }
                             seen.emplace_back(posed.mesh, low);
                         });
        return seen;
    };

    // Before the fade both cubes print; the loop stands at rest without a clock.
    auto seen = walk(0.25f, -1.0f);
    REQUIRE(seen.size() == 2);
    CHECK(seen[0].second == Catch::Approx(0.0f));
    // After it, the faded cube is left out: its default look would keep it.
    seen = walk(0.75f, -1.0f);
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].first == 0);
    // Half a second on the world clock slides the skinned cube 5 along.
    seen = walk(0.25f, 0.5f);
    REQUIRE(seen.size() == 2);
    CHECK(seen[0].second == Catch::Approx(5.0f).margin(1e-4));
    CHECK(seen[1].second == Catch::Approx(0.0f));
    // A silenced loop stays at rest on any clock.
    seen = walk(0.25f, 0.5f, {1});
    REQUIRE(seen.size() == 2);
    CHECK(seen[0].second == Catch::Approx(0.0f));
}

TEST_CASE("posed walk: a child model plays the clip its caller names", "[3mf][posed]") {
    // The slid and faded cubes become the child, hung on a parent's attachment.
    Document document = LoopAndFadeDocument();
    Model parent;
    parent.name = "parent";
    Node hand;
    hand.name = "hand";
    hand.kind = NodeKind::Attachment;
    hand.resetPayloadForKind();
    std::get<AttachmentPayload>(hand.payload).model = 0;
    parent.nodes.add(hand);
    parent.nodes.poseSchema = document.models[0].nodes.poseSchema;
    parent.nodes.authoritativePose = 0;
    parent.nodes.conformPoses();
    parent.nodes.nodes[0].poseMatrices.assign(1, Matrix44f::identity());
    parent.nodes.nodes[0].poses[0] = FromMatrix(Matrix44f::identity());
    document.models.push_back(std::move(parent));

    const auto walk = [&](std::optional<PoseAt> child) {
        PosedMeshOptions options;
        options.childPose = [&](u32 model) { return model == 0 ? child : std::nullopt; };
        u32 meshes = 0;
        f32 low = 1e9f; // the slid cube's lowest x
        Diagnostics diagnostics;
        ForEachPosedMesh(document, ProfileId::Generic, options, diagnostics, [&](const PosedMesh& posed) {
            CHECK(posed.model == 0);
            ++meshes;
            if (posed.mesh == 0) {
                for (const Vector3f& p : posed.positions) {
                    low = std::min(low, p.x);
                }
            }
        });
        return std::pair<u32, f32>{meshes, low};
    };

    // Unposed, the child hangs at its bind pose.
    auto seen = walk(std::nullopt);
    CHECK(seen.first == 2);
    CHECK(seen.second == Catch::Approx(0.0f));
    // At its own pose its loop slides it and its fade leaves the second cube out.
    seen = walk(PoseAt{0, 0.75f, 0.5f});
    CHECK(seen.first == 1);
    CHECK(seen.second == Catch::Approx(5.0f).margin(1e-4));
}
