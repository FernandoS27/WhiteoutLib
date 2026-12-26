// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// WEM v3 P5 — `M2Converter` on hand-built models.
///
/// The three claims a green parse would not check: the skin profile's vertex
/// indirection is flattened (and the *indices* address the skin, not the model),
/// an attachment becomes a child of its bone rather than a loose model-space
/// point, and a multi-pass submesh keeps every batch's material even though only
/// one of them can be the section's.

#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/wem/converters.h>
#include <whiteout/models/wem/materials/ops.h>
#include <whiteout/models/wem/parser.h>
#include <whiteout/models/wem/writer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::models::wem;

namespace {

/// Two bones, six global vertices of which a skin uses the last four, one
/// submesh, one batch.
m2::Model makeModel() {
    m2::Model model;
    model.modelName = "creature";
    model.bounding.minimum = Vector3f{-1, -1, 0};
    model.bounding.maximum = Vector3f{1, 1, 0};

    m2::Texture texture;
    texture.filename = "creature/body.blp";
    texture.type = 0;
    model.textures.push_back(texture);

    m2::Bone root;
    root.parentBoneId = -1;
    root.pivot = Vector3f{0, 0, 0};
    m2::Bone child;
    child.parentBoneId = 0;
    child.pivot = Vector3f{0, 0, 5};
    model.bones.push_back(root);
    model.bones.push_back(child);

    // Two vertices nothing references, so the flattening is visible: a skin
    // vertex index of 0 must reach global vertex 2, not global vertex 0.
    for (int i = 0; i < 2; ++i) {
        m2::Vertex filler;
        filler.position = Vector3f{99, 99, 99};
        model.vertices.push_back(filler);
    }
    const Vector3f corners[4] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
    for (const Vector3f& corner : corners) {
        m2::Vertex vertex;
        vertex.position = corner;
        vertex.normal = Vector3f{0, 0, 1};
        vertex.texCoords[0] = Vector2f{0.25f, 0.5f};
        vertex.boneIndices = {1, 0, 0, 0};
        vertex.boneWeights = {255, 0, 0, 0};
        model.vertices.push_back(vertex);
    }

    m2::Material material;
    material.blendingMode = 0;
    model.materials.push_back(material);
    model.textureCombos = {0};
    model.textureWeightCombos = {0};
    model.textureTransformCombos = {0};

    m2::SkinProfile skin;
    skin.vertices = {2, 3, 4, 5};
    skin.indices = {0, 1, 2, 0, 2, 3};
    m2::SkinSection submesh;
    submesh.skinSectionId = 7;
    submesh.vertexStart = 0;
    submesh.vertexCount = 4;
    submesh.indexStart = 0;
    submesh.indexCount = 6;
    skin.submeshes.push_back(submesh);

    m2::Batch batch;
    batch.skinSectionIndex = 0;
    batch.materialIndex = 0;
    batch.textureCount = 1;
    skin.batches.push_back(batch);
    model.skinProfiles.push_back(skin);

    m2::Attachment attachment;
    attachment.id = 12;
    attachment.boneId = 1;
    attachment.position = Vector3f{0, 0, 8};
    model.attachments.push_back(attachment);

    return model;
}

/// `makeModel` with three skin profiles, each its own submesh id, as a model
/// whose profiles are material variations rather than levels of detail.
m2::Model makeThreeProfiles() {
    m2::Model model = makeModel();
    const m2::SkinProfile first = model.skinProfiles[0];
    for (u16 s = 1; s < 3; ++s) {
        m2::SkinProfile skin = first;
        skin.submeshes[0].skinSectionId = static_cast<u16>(7 + s);
        model.skinProfiles.push_back(skin);
    }
    return model;
}

Document viaWem(const Document& document) {
    Writer writer;
    const std::vector<u8> bytes = writer.write(document);
    Parser parser;
    std::optional<Document> read = parser.parse(std::span<const u8>(bytes.data(), bytes.size()));
    REQUIRE(read.has_value());
    return std::move(*read);
}

i64 profileOf(const Mesh& mesh) {
    return mesh.sections.empty() ? -1 : mesh.sections[0].native.value("m2SkinProfile", -1);
}

} // namespace

TEST_CASE("wem m2 import flattens the skin's vertex indirection", "[wem][convert][m2]") {
    const M2Converter converter;
    Result<Document> result = converter.fromM2(makeModel());
    REQUIRE(result.ok());
    const Model& model = result->models.front();

    REQUIRE(model.meshes.size() == 1);
    const Mesh& mesh = model.meshes[0];
    CHECK(mesh.vertexCount() == 4);
    CHECK(mesh.faceCount() == 2);

    // Skin vertex 0 is global vertex 2, which is the quad's first corner —
    // reading the indices as global would have picked up the (99,99,99) filler.
    const std::span<const Vector3f> positions =
        mesh.attributes.get<Vector3f>(geom::names::kPosition, geom::Domain::Vertex);
    REQUIRE(positions.size() == 4);
    CHECK(positions[0].x == 0.0f);
    CHECK(positions[0].y == 0.0f);
}

TEST_CASE("wem m2 attachments become bone children", "[wem][convert][m2][nodes]") {
    const M2Converter converter;
    Result<Document> result = converter.fromM2(makeModel());
    REQUIRE(result.ok());
    const NodeTree& nodes = result->models.front().nodes;

    // Two bones, then the attachment.
    REQUIRE(nodes.size() == 3);
    const Node& attachment = nodes.nodes[2];
    CHECK(attachment.kind == NodeKind::Attachment);
    CHECK(attachment.parent == 1);
    // The equip slot is the point of an M2 attachment, so it has to survive.
    CHECK(attachment.native.value("m2AttachmentId") == 12);
    // Model-space z=8 under a bone pivoted at z=5 is a local z=3, and the world
    // bind pose puts it back where the file had it.
    CHECK(attachment.local.translation.z == 3.0f);
    CHECK(nodes.worldBind(2).translation.z == 8.0f);
}

TEST_CASE("wem m2 a bone that ignores its parent's translation keeps its pivot whole",
          "[wem][convert][m2][nodes]") {
    // The game puts every bone on its pivot at rest. `worldBind` composes
    // nothing of the parent's position onto this one, so a pivot difference
    // would put it, and the attachment under it, the parent's pivot short.
    m2::Model source = makeModel();
    source.bones[0].pivot = Vector3f{0, 0, 2};
    source.bones[1].flags = static_cast<u32>(m2::BoneFlag::IgnoreParentTranslate);

    const M2Converter converter;
    Result<Document> result = converter.fromM2(source);
    REQUIRE(result.ok());
    const NodeTree& nodes = result->models.front().nodes;
    REQUIRE(nodes.size() == 3);
    CHECK(nodes.worldBind(0).translation.z == 2.0f);
    CHECK(nodes.worldBind(1).translation.z == 5.0f);
    CHECK(nodes.worldBind(2).translation.z == 8.0f);
}

TEST_CASE("wem m2 a camera keeps where it looks", "[wem][convert][m2][nodes]") {
    m2::Model source = makeModel();
    m2::Camera camera;
    camera.type = 0;
    camera.fieldOfView = 0.9f;
    camera.nearClip = 0.5f;
    camera.farClip = 300.0f;
    camera.positionBase = Vector3f{6, -2, 3};
    camera.targetPositionBase = Vector3f{0, 0, 1.5f};
    source.cameras.push_back(camera);

    const M2Converter converter;
    Result<Document> imported = converter.fromM2(source);
    REQUIRE(imported.ok());
    Result<m2::Model> exported = converter.toM2(*imported, ProfileId::Wow);
    REQUIRE(exported.ok());
    REQUIRE(exported->cameras.size() == 1);
    CHECK(exported->cameras[0].positionBase == camera.positionBase);
    CHECK(exported->cameras[0].targetPositionBase == camera.targetPositionBase);
}

TEST_CASE("wem m2 keeps a multi-pass batch's material", "[wem][convert][m2][materials]") {
    m2::Model source = makeModel();
    m2::Batch second = source.skinProfiles[0].batches[0];
    second.materialLayer = 1;
    source.skinProfiles[0].batches.push_back(second);

    const M2Converter converter;
    Result<Document> result = converter.fromM2(source);
    REQUIRE(result.ok());
    const Model& model = result->models.front();

    // Both batches are slots and both are bound; the section draws the base one.
    REQUIRE(model.materialSlots.size() == 2);
    CHECK(Resolve(model, 0, ProfileId::Wow) != nullptr);
    CHECK(Resolve(model, 1, ProfileId::Wow) != nullptr);
    REQUIRE(model.meshes[0].sections.size() == 1);
    CHECK(model.meshes[0].sections[0].materialSlot == 0);
    // And the second pass says out loud that nothing draws it.
    CHECK(result.diagnostics.countOf(DiagCode::MaterialSlotUnused) == 1);
}

TEST_CASE("wem m2 has no byte import and says so", "[wem][convert][m2]") {
    const M2Converter converter;
    CHECK_FALSE(converter.supportsImport());
    const u8 bytes[4] = {'M', 'D', '2', '0'};
    Result<Document> result = converter.importFromBytes(std::span<const u8>(bytes, 4));
    CHECK_FALSE(result.ok());
    CHECK(result.diagnostics.countOf(DiagCode::OperationUnsupported) == 1);
}

TEST_CASE("wem m2 round trip keeps geometry and the bone join", "[wem][convert][m2]") {
    const M2Converter converter;
    Result<Document> imported = converter.fromM2(makeModel());
    REQUIRE(imported.ok());

    Result<m2::Model> exported = converter.toM2(*imported, ProfileId::Wow);
    REQUIRE(exported.ok());
    const m2::Model& out = *exported;

    CHECK(out.modelName == "creature");
    REQUIRE(out.bones.size() == 2);
    CHECK(out.bones[1].parentBoneId == 0);
    CHECK(out.bones[1].pivot.z == 5.0f);
    REQUIRE(out.attachments.size() == 1);
    CHECK(out.attachments[0].id == 12);
    CHECK(out.attachments[0].boneId == 1);
    CHECK(out.attachments[0].position.z == 8.0f);

    REQUIRE(out.skinProfiles.size() == 1);
    CHECK(out.skinProfiles[0].vertices.size() == 4);
    CHECK(out.skinProfiles[0].indices.size() == 6);
    REQUIRE(out.skinProfiles[0].submeshes.size() == 1);
    // The submesh id rides `native` rather than being re-derived, so it comes
    // back as 7 and not as an ordinal.
    CHECK(out.skinProfiles[0].submeshes[0].skinSectionId == 7);
    // The export writes only the four vertices the skin used; the two fillers
    // nothing referenced are gone, which is a de-duplication and not a loss.
    CHECK(out.vertices.size() == 4);
}

// ============================================================================
// Skin profiles are not levels of detail (EDIT_MODE_MODELLING_DESIGN.md §8.1)
// ============================================================================

TEST_CASE("wem m2 every skin profile is kept through import, .wem and toM2",
          "[wem][convert][m2][lod]") {
    const M2Converter converter;
    const Result<Document> imported = converter.fromM2(makeThreeProfiles());
    REQUIRE(imported.ok());
    CHECK(imported.diagnostics.countOf(DiagCode::LevelOfDetailDropped) == 0u);
    // At the import itself, and not only once the reader has re-keyed it.
    REQUIRE(imported->models[0].meshes.size() == 3);
    for (u32 s = 0; s < 3; ++s) {
        CHECK(imported->models[0].meshes[s].lodLevel == 0);
        CHECK(profileOf(imported->models[0].meshes[s]) == s);
    }

    const Document read = viaWem(*imported);
    const Model& model = read.models[0];
    REQUIRE(model.meshes.size() == 3);
    for (u32 s = 0; s < 3; ++s) {
        CHECK(model.meshes[s].lodLevel == 0);
        CHECK(profileOf(model.meshes[s]) == s);
    }

    const Result<m2::Model> exported = converter.toM2(read, ProfileId::Wow);
    REQUIRE(exported.ok());
    REQUIRE(exported->skinProfiles.size() == 3);
    for (u16 s = 0; s < 3; ++s) {
        REQUIRE(exported->skinProfiles[s].submeshes.size() == 1);
        CHECK(exported->skinProfiles[s].submeshes[0].skinSectionId == 7 + s);
    }
}

TEST_CASE("wem m2 a .wem that kept profiles on lodLevel loads them keyed", "[wem][convert][m2][lod]") {
    // What a `.wem` of an `.m2` held before the drop: profile s at level s, and
    // no key. The drop must not take profiles 1 and 2 for levels of detail.
    const M2Converter converter;
    Result<Document> imported = converter.fromM2(makeThreeProfiles());
    REQUIRE(imported.ok());
    Document document = std::move(*imported.value);
    for (u32 s = 0; s < 3; ++s) {
        Mesh& mesh = document.models[0].meshes[s];
        mesh.lodLevel = s;
        for (MeshSection& section : mesh.sections) {
            std::erase_if(section.native.entries,
                          [](const NativeBag::Entry& e) { return e.name == "m2SkinProfile"; });
        }
    }
    REQUIRE(document.defaultProfile == ProfileId::Wow);

    const Document read = viaWem(document);
    REQUIRE(read.models[0].meshes.size() == 3);
    for (u32 s = 0; s < 3; ++s) {
        CHECK(read.models[0].meshes[s].lodLevel == 0);
        CHECK(profileOf(read.models[0].meshes[s]) == s);
    }
}

TEST_CASE("wem m2 toM2 writes one profile's meshes as one skin's submeshes",
          "[wem][convert][m2][lod]") {
    // Five meshes, none keyed after the first -- as a document from another
    // game arrives. Profile 0 is every one of them, and each submesh reads
    // its own slice of the skin's vertex list.
    const M2Converter converter;
    Result<Document> imported = converter.fromM2(makeModel());
    REQUIRE(imported.ok());
    Document document = std::move(*imported.value);
    Model& model = document.models[0];
    REQUIRE(model.meshes.size() == 1);
    for (u32 copy = 1; copy < 5; ++copy) {
        Mesh mesh = model.meshes[0];
        for (MeshSection& section : mesh.sections) {
            std::erase_if(section.native.entries,
                          [](const NativeBag::Entry& e) { return e.name == "m2SkinProfile"; });
        }
        model.meshes.push_back(std::move(mesh));
    }

    const Result<m2::Model> exported = converter.toM2(document, ProfileId::Wow);
    REQUIRE(exported.ok());
    REQUIRE(exported->skinProfiles.size() == 1);
    const m2::SkinProfile& skin = exported->skinProfiles[0];
    REQUIRE(skin.submeshes.size() == 5);
    CHECK(skin.vertices.size() == 20);
    for (u32 i = 0; i < 5; ++i) {
        const m2::SkinSection& submesh = skin.submeshes[i];
        CHECK(submesh.vertexStart == 4 * i);
        CHECK(submesh.vertexCount == 4);
        for (u32 k = 0; k < submesh.indexCount; ++k) {
            const u16 index = skin.indices[submesh.indexStart + k];
            CHECK(index >= submesh.vertexStart);
            CHECK(index < submesh.vertexStart + submesh.vertexCount);
        }
        CHECK(skin.batches[i].skinSectionIndex == i);
    }
}

// ============================================================================
// What a model put together from others asks of the writer
// ============================================================================

TEST_CASE("wem m2 a bone under a helper follows it", "[wem][convert][m2][nodes]") {
    const M2Converter converter;
    Result<Document> imported = converter.fromM2(makeModel());
    REQUIRE(imported.ok());
    NodeTree& tree = imported->models[0].nodes;

    Node point;
    point.name = "hand";
    point.kind = NodeKind::Helper;
    point.resetPayloadForKind();
    point.parent = 2; // the attachment, which sits on bone 1
    point.pivot = Vector3f{0, 0, 8};
    const u32 helper = tree.add(std::move(point));
    Node blade;
    blade.name = "blade";
    blade.kind = NodeKind::Bone;
    blade.resetPayloadForKind();
    blade.parent = helper;
    blade.pivot = Vector3f{0, 0, 9};
    tree.add(std::move(blade));

    const Result<m2::Model> exported = converter.toM2(*imported, ProfileId::Wow);
    REQUIRE(exported.ok());
    REQUIRE(exported->bones.size() == 4);
    CHECK(exported->bones[2].parentBoneId == 1);
    CHECK(exported->bones[2].pivot.z == 8.0f);
    CHECK(exported->bones[3].parentBoneId == 2);
}

TEST_CASE("wem m2 past 256 bones the skinned ones come first", "[wem][convert][m2][nodes]") {
    const M2Converter converter;
    Result<Document> imported = converter.fromM2(makeModel());
    REQUIRE(imported.ok());
    Model& model = imported->models[0];
    const auto add = [&](u32 parent) {
        Node bone;
        bone.name = "extra_" + std::to_string(model.nodes.size());
        bone.kind = NodeKind::Bone;
        bone.resetPayloadForKind();
        bone.parent = parent;
        bone.pivot = Vector3f{0, 0, static_cast<f32>(model.nodes.size())};
        return model.nodes.add(std::move(bone));
    };
    for (int i = 0; i < 300; ++i) {
        add(0);
    }
    const u32 arm = add(0), hand = add(arm);
    const std::vector<geom::Influence> onHand = {{hand, 1.0f}};
    model.meshes[0].skin.assignVertex(0, onHand);

    const Result<m2::Model> exported = converter.toM2(*imported, ProfileId::Wow);
    REQUIRE(exported.ok());
    CHECK(exported.diagnostics.countOf(DiagCode::IndexWidthExceeded) == 0u);
    REQUIRE(exported->bones.size() == 304);
    // Every parent is before its bone, as the client asserts.
    for (std::size_t b = 0; b < exported->bones.size(); ++b) {
        CHECK(exported->bones[b].parentBoneId < static_cast<i16>(b));
    }
    const m2::Vertex& vertex = exported->vertices[0];
    REQUIRE(vertex.boneWeights[0] == 255);
    const m2::Bone& read = exported->bones[vertex.boneIndices[0]];
    CHECK(read.pivot.z == static_cast<f32>(hand));
    CHECK(exported->bones[static_cast<std::size_t>(read.parentBoneId)].pivot.z == static_cast<f32>(arm));
}

TEST_CASE("wem m2 a hidden section is written and drawn by nothing", "[wem][convert][m2]") {
    const M2Converter converter;
    Result<Document> imported = converter.fromM2(makeModel());
    REQUIRE(imported.ok());
    imported->models[0].meshes[0].sections[0].flags |= SectionFlags::Hidden;
    const Result<m2::Model> exported = converter.toM2(*imported, ProfileId::Wow);
    REQUIRE(exported.ok());
    REQUIRE(exported->skinProfiles.size() == 1);
    CHECK(exported->skinProfiles[0].submeshes.size() == 1);
    CHECK(exported->skinProfiles[0].batches.empty());
}

TEST_CASE("wem m2 a particle emitter goes out as it came in", "[wem][convert][m2][particles]") {
    m2::Model source = makeModel();
    source.sequences.resize(2);
    source.sequences[0].duration = 1000;
    source.sequences[1].duration = 500;
    source.sequences[1].id = 4;
    const auto share = [](u16 raw) {
        unorm16 value;
        value.value = raw;
        return value;
    };
    const auto constant = [](f32 value) {
        m2::AnimationTrack<f32> track;
        track.timestamps = {{0}};
        track.values = {{value}};
        return track;
    };
    m2::ParticleEmitter emitter;
    emitter.particleId = 0xFFFFFFFFu;
    emitter.flags = static_cast<m2::ParticleFlag>(static_cast<u32>(m2::ParticleFlag::CompressedGravity) |
                                                  static_cast<u32>(m2::ParticleFlag::HeadStyle));
    emitter.boneId = 1;
    emitter.position = Vector3f{1, 2, 7};
    emitter.textureId = 0;
    emitter.blendingType = static_cast<m2::ParticleBlending>(4);
    emitter.emitterType = m2::ParticleEmitterType::Sphere;
    emitter.textureTilerotation = 3;
    emitter.rows = 4;
    emitter.columns = 2;
    emitter.emissionSpeed = constant(2.5f);
    emitter.lifespan = constant(1.5f);
    emitter.emissionRate.timestamps = {{0, 400}, {0}};
    emitter.emissionRate.values = {{10.0f, 0.0f}, {4.0f}};
    // Down and to one side: x 32/128, y -16/128, 100 steps, below.
    const i8 way[2] = {32, -16};
    const i16 steps = -100;
    f32 gravity = 0.0f;
    std::memcpy(&gravity, way, 2);
    std::memcpy(reinterpret_cast<u8*>(&gravity) + 2, &steps, 2);
    emitter.gravity = constant(gravity);
    emitter.colorTrack.timestamps = {share(0), share(16384), share(32767)};
    emitter.colorTrack.values = {{255, 128, 0}, {10, 20, 30}, {0, 0, 0}};
    emitter.alphaTrack.timestamps = {share(0), share(32767)};
    emitter.alphaTrack.values = {share(32767), share(0)};
    emitter.scaleTrack.timestamps = {share(0)};
    emitter.scaleTrack.values = {{0.25f, 0.5f}};
    emitter.headUVScroll.timestamps = {share(0), share(32767)};
    emitter.headUVScroll.values = {share(0), share(7)};
    emitter.multiTexScale[0] = fixed8_5::from_raw(static_cast<i8>(200));
    emitter.multiTexScrollMid[1][0] = fixed16_9::from_raw(static_cast<u16>(0x8000u | 77u));
    emitter.drag = 0.5f;
    emitter.enabledIn.timestamps = {{0, 100}, {}};
    emitter.enabledIn.values = {{1, 0}, {}};
    emitter.extension = m2::ParticleEmitterExtension{};
    emitter.extension->zSource = 4.0f;
    emitter.extension->colorMult = 2.0f;
    emitter.extension->alphaMult = 0.75f;
    source.particleEmitters.push_back(emitter);
    source.geometryParticleModelIds = {1234};

    const M2Converter converter;
    const Result<Document> imported = converter.fromM2(source);
    REQUIRE(imported.ok());
    const Result<m2::Model> exported = converter.toM2(viaWem(*imported), ProfileId::Wow);
    REQUIRE(exported.ok());
    REQUIRE(exported->particleEmitters.size() == 1);
    const m2::ParticleEmitter& out = exported->particleEmitters[0];

    CHECK(out.particleId == emitter.particleId);
    CHECK(out.flags == emitter.flags);
    CHECK(out.boneId == 1);
    CHECK(out.position.z == 7.0f);
    CHECK(out.textureId == 0);
    CHECK(out.blendingType == emitter.blendingType);
    CHECK(out.emitterType == emitter.emitterType);
    CHECK(out.textureTilerotation == 3);
    CHECK(out.rows == 4);
    CHECK(out.columns == 2);
    CHECK(out.emissionSpeed.values[0][0] == 2.5f);
    CHECK(out.lifespan.values[0][0] == 1.5f);
    REQUIRE(out.emissionRate.values.size() == 2);
    CHECK(out.emissionRate.timestamps[0] == std::vector<u32>{0, 400});
    CHECK(out.emissionRate.values[0] == std::vector<f32>{10.0f, 0.0f});
    CHECK(out.emissionRate.values[1] == std::vector<f32>{4.0f});
    // The packed key bit for bit, which a float compare of a NaN would miss.
    CHECK(std::memcmp(&out.gravity.values[0][0], &gravity, 4) == 0);
    REQUIRE(out.colorTrack.values.size() == 3);
    CHECK(out.colorTrack.timestamps[1].value == 16384);
    CHECK(std::abs(out.colorTrack.values[0].y - 128.0f) < 1e-3f);
    CHECK(out.alphaTrack.values[0].value == 32767);
    CHECK(out.scaleTrack.values[0].y == 0.5f);
    CHECK(out.headUVScroll.values[1].value == 7);
    CHECK(out.multiTexScale[0].raw == static_cast<i8>(200));
    CHECK(out.multiTexScrollMid[1][0].raw == (0x8000u | 77u));
    CHECK(out.drag == 0.5f);
    CHECK(out.enabledIn.values[0] == std::vector<u8>{1, 0});
    REQUIRE(out.extension.has_value());
    CHECK(out.extension->zSource == 4.0f);
    CHECK(out.extension->colorMult == 2.0f);
    CHECK(out.extension->alphaMult == 0.75f);
    CHECK(exported->geometryParticleModelIds == std::vector<u32>{1234});
    CHECK(exported->recursiveParticleModelIds.empty());
}

TEST_CASE("wem m2 two files' tracks stay apart in one model", "[wem][convert][m2][materials]") {
    const M2Converter converter;
    Result<Document> host = converter.fromM2(makeModel()), donor = converter.fromM2(makeModel());
    REQUIRE(host.ok());
    REQUIRE(donor.ok());
    RenumberM2Tracks(*donor, *host);
    const auto unitOf = [](const Document& document) {
        return std::get<native::M2Material>(document.models[0].profileSets[0].materials[0].Native()).units[0];
    };
    CHECK(unitOf(*host).weight == 0);
    CHECK(unitOf(*donor).weight == 1);
    CHECK(unitOf(*donor).transform == unitOf(*host).transform + 1);
}
