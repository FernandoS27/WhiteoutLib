// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// A damaged `.mdx` or `.wem` is refused or opened with what it still holds: it
/// never crashes, hangs or takes the machine's memory.
///
/// One small model of each format is written, and every 4-byte word of the file
/// is replaced in turn, so each count, size, offset and index gets a wrong value
/// once. What still opens is converted, because that is where a wrong index is
/// followed.

#include <catch2/catch_test_macros.hpp>

#include <whiteout/models/mdx/parser.h>
#include <whiteout/models/mdx/writer.h>
#include <whiteout/models/wem/converters.h>
#include <whiteout/models/wem/nodes/references.h>
#include <whiteout/models/wem/parser.h>
#include <whiteout/models/wem/writer.h>

#include "whiteout/common/issue_log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <new>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::models::wem;

// ---------------------------------------------------------------------------
// What a case may take
// ---------------------------------------------------------------------------

namespace {

std::atomic<std::size_t> g_taken{0};
std::atomic<std::size_t> g_largest{0};

void* Take(std::size_t size) {
    g_taken += size;
    std::size_t largest = g_largest;
    while (size > largest && !g_largest.compare_exchange_weak(largest, size)) {
    }
    if (void* memory = std::malloc(size == 0 ? 1 : size)) {
        return memory;
    }
    std::abort();
}

} // namespace

void* operator new(std::size_t size) {
    return Take(size);
}
void* operator new[](std::size_t size) {
    return Take(size);
}
void operator delete(void* memory) noexcept {
    std::free(memory);
}
void operator delete[](void* memory) noexcept {
    std::free(memory);
}
void operator delete(void* memory, std::size_t) noexcept {
    std::free(memory);
}
void operator delete[](void* memory, std::size_t) noexcept {
    std::free(memory);
}

namespace {

/// Both files are a few kilobytes: a hundred times what the sound one takes.
constexpr std::size_t kMostAtOnce = 8u << 20;
constexpr std::size_t kMostTaken = 64u << 20;
constexpr std::chrono::seconds kLongest{2};

template <typename T>
mdx::Track<T> TrackOf(std::vector<T> keys, mdx::InterpolationType how = mdx::InterpolationType::Linear) {
    mdx::Track<T> track;
    track.isUsed = true;
    track.interpolationType = how;
    track.keyCount = static_cast<u32>(keys.size());
    for (u32 i = 0; i < track.keyCount; ++i) {
        track.timestamps.push_back(i * 500);
    }
    track.keys_data = std::move(keys);
    return track;
}

mdx::Node NodeOf(const std::string& name, u32 id, u32 parent = 0) {
    mdx::Node node;
    node.name = name;
    node.objectId = id;
    node.parentId = parent;
    return node;
}

/// One of most things an `.mdx` holds, two bones deep and a second long.
mdx::Model SmallModel() {
    mdx::Model model;
    model.version = 1200;
    model.modelName = "small";

    mdx::Sequence stand;
    stand.name = "Stand";
    stand.intervalEnd = 1000;
    model.sequences = {stand};
    model.globalSequences = {700};
    mdx::Texture texture;
    texture.fileName = "textures/body.blp";
    model.textures = {texture, texture};

    mdx::Material material;
    material.layers.resize(2);
    material.layers[0].alphaTracks = TrackOf<f32>({1.0f, 0.5f, 1.0f});
    material.layers[1].textureId = 1;
    model.materials = {material};
    mdx::TextureAnimation scroll;
    scroll.translationTracks = TrackOf<Vector3f>({Vector3f{0, 0, 0}, Vector3f{1, 0, 0}});
    model.textureAnimations = {scroll};

    mdx::Bone root;
    root.node = NodeOf("root", 0, mdx::Node::NO_PARENT);
    root.node.translationTracks = TrackOf<Vector3f>({Vector3f{0, 0, 0}, Vector3f{0, 0, 5}});
    mdx::Bone child;
    child.node = NodeOf("child", 1);
    child.node.rotationTracks = TrackOf<Quaternion>({Quaternion{0, 0, 0, 1}, Quaternion{0, 0, 1, 0}});
    model.bones = {root, child};
    mdx::Helper helper;
    helper.node = NodeOf("helper", 2);
    model.helpers = {helper};
    mdx::Attachment hand;
    hand.node = NodeOf("hand", 3, 1);
    model.attachments = {hand};
    mdx::Light light;
    light.node = NodeOf("light", 4);
    light.visibilityTracks = TrackOf<f32>({1.0f, 0.0f});
    model.lights = {light};
    mdx::ParticleEmitter2 dust;
    dust.node = NodeOf("dust", 5, 1);
    dust.emissionRateTracks = TrackOf<f32>({10.0f, 0.0f});
    model.particleEmitters2 = {dust};
    mdx::RibbonEmitter trail;
    trail.node = NodeOf("trail", 6, 1);
    model.ribbonEmitters = {trail};
    mdx::EventObject step;
    step.node = NodeOf("SNDxAAAA", 7);
    step.eventTrackTimes = {100, 600};
    model.eventObjects = {step};
    mdx::CollisionShape hull;
    hull.node = NodeOf("hull", 8);
    hull.type = mdx::CollisionShape::ShapeType::Sphere;
    hull.vertices = {Vector3f{0, 0, 0}};
    hull.radius = 10.0f;
    model.collisionShapes = {hull};
    model.pivotPoints.assign(9, Vector3f{0, 0, 1});
    mdx::Camera portrait;
    portrait.name = "portrait";
    model.cameras = {portrait};

    mdx::Geoset geoset;
    geoset.lodName = "body";
    geoset.vertexPositions = {Vector3f{0, 0, 0}, Vector3f{1, 0, 0}, Vector3f{1, 1, 0}, Vector3f{0, 1, 0}};
    geoset.vertexNormals.assign(4, Vector3f{0, 0, 1});
    geoset.textureCoordinateSets = {{Vector2f{0, 0}, Vector2f{1, 0}, Vector2f{1, 1}, Vector2f{0, 1}}};
    geoset.faces = {0, 1, 2, 0, 2, 3};
    geoset.faceTypeGroups = {4};
    geoset.faceGroups = {6};
    geoset.vertexGroups = {0, 0, 1, 1};
    geoset.matrixGroups = {1, 1};
    geoset.matrixIndices = {0, 1};
    model.geosets = {geoset, geoset};
    mdx::GeosetAnimation fade;
    fade.geosetId = 1;
    fade.alphaTracks = TrackOf<f32>({1.0f, 0.0f});
    model.geosetAnimations = {fade};
    return model;
}

std::vector<u8> MdxBytes() {
    mdx::Writer writer;
    return writer.write(SmallModel());
}

Document SmallDocument() {
    Result<Document> made = MdxConverter().fromMdx(SmallModel());
    REQUIRE(made.ok());
    return made.take();
}

std::vector<u8> WemBytes(const Document& document) {
    Writer writer;
    return writer.write(document);
}

/// @p open on @p sound with each word replaced in turn, one case per value.
void ReplaceEachWord(const std::vector<u8>& sound, const std::function<void(const std::vector<u8>&)>& open) {
    // A sound file is what the limits are measured from, so it opens within them.
    open(sound);
    std::vector<u8> damaged = sound;
    for (std::size_t at = 4; at + 4 <= sound.size(); at += 4) {
        u32 word = 0;
        std::memcpy(&word, sound.data() + at, 4);
        for (const u32 value : {0u, ~0u, 0x7fffffffu, 0x20000000u, word + 1, word - 1}) {
            if (value == word) {
                continue;
            }
            std::memcpy(damaged.data() + at, &value, 4);
            g_taken = 0;
            g_largest = 0;
            const auto began = std::chrono::steady_clock::now();
            open(damaged);
            const auto took = std::chrono::steady_clock::now() - began;
            const std::size_t taken = g_taken;
            const std::size_t largest = g_largest;
            if (took > kLongest || largest > kMostAtOnce || taken > kMostTaken) {
                FAIL_CHECK("word " << value << " at byte " << at << ": "
                                   << std::chrono::duration<f64>(took).count() << " s, " << taken
                                   << " bytes taken, " << largest << " at once");
            }
        }
        std::memcpy(damaged.data() + at, &word, 4);
    }
}

void OpenMdx(const std::vector<u8>& bytes) {
    mdx::Parser parser;
    const mdx::Model model = parser.parse(bytes);
    if (parser.lastParseFailed()) {
        return;
    }
    const Result<Document> imported = MdxConverter().fromMdx(model);
    if (imported.ok()) {
        (void)MdxConverter().toMdx(*imported, ProfileId::Wc3Classic);
    }
}

void OpenWem(const std::vector<u8>& bytes) {
    Parser parser;
    const std::optional<Document> document = parser.parse(bytes);
    if (!document) {
        CHECK(parser.diagnostics().hasErrors());
        return;
    }
    for (const ProfileId profile : {ProfileId::Wc3Classic, ProfileId::Wc3Reforged}) {
        (void)MdxConverter().toMdx(*document, profile);
    }
    (void)WemBytes(*document);
}

} // namespace

TEST_CASE("damaged .mdx: every word replaced opens or is refused", "[damaged][mdx]") {
    const std::vector<u8> sound = MdxBytes();
    mdx::Parser parser;
    CHECK(parser.parse(sound).bones.size() == 2);
    CHECK_FALSE(parser.hasIssues());
    ReplaceEachWord(sound, OpenMdx);
}

TEST_CASE("damaged .mdx: cut anywhere opens or is refused", "[damaged][mdx]") {
    const std::vector<u8> sound = MdxBytes();
    for (std::size_t size = 0; size < sound.size(); size += 3) {
        OpenMdx(std::vector<u8>(sound.begin(), sound.begin() + static_cast<std::ptrdiff_t>(size)));
    }
}

TEST_CASE("damaged .wem: every word replaced opens or is refused", "[damaged][wem]") {
    const std::vector<u8> sound = WemBytes(SmallDocument());
    Parser parser;
    CHECK(parser.parse(sound).has_value());
    CHECK_FALSE(parser.diagnostics().hasErrors());
    ReplaceEachWord(sound, OpenWem);
}

TEST_CASE("damaged .wem: cut anywhere is refused", "[damaged][wem]") {
    const std::vector<u8> sound = WemBytes(SmallDocument());
    for (std::size_t size = 0; size < sound.size(); size += 7) {
        Parser parser;
        CHECK_FALSE(parser.parse(std::vector<u8>(sound.begin(), sound.begin() + static_cast<std::ptrdiff_t>(size)))
                        .has_value());
    }
}

TEST_CASE("a .wem whose own indices point outside is refused", "[damaged][wem]") {
    const auto refused = [](const std::function<void(Document&)>& damage) {
        Document document = SmallDocument();
        damage(document);
        Parser parser;
        const bool opened = parser.parse(WemBytes(document)).has_value();
        return !opened && parser.diagnostics().hasErrors();
    };
    CHECK_FALSE(refused([](Document&) {}));
    CHECK(refused([](Document& d) { d.models[0].nodes.nodes[1].parent = 500; }));
    CHECK(refused([](Document& d) { d.clips.at(0).model = 3; }));
    CHECK(refused([](Document& d) { d.models[0].meshes[0].skin.offsets.set(1, 5000); }));
    CHECK(refused([](Document& d) { d.models[0].meshes[0].skin.offsets.write()->pop_back(); }));
}

TEST_CASE("a .wem that names a node it does not have opens without it", "[damaged][wem]") {
    Document document = SmallDocument();
    Model& model = document.models[0];
    const auto child = std::find_if(model.nodes.nodes.begin(), model.nodes.nodes.end(),
                                    [](const Node& node) { return node.name == "child"; });
    REQUIRE(child != model.nodes.nodes.end());
    child->skin.mirror = 900;
    bool moved = false;
    for (AnimChannel& channel : model.animChannels.channels) {
        if (!moved && channel.target.kind == TrackTarget::Kind::Node) {
            channel.target.node = 900;
            moved = true;
        }
    }
    REQUIRE(moved);

    Parser parser;
    const std::optional<Document> read = parser.parse(WemBytes(document));
    REQUIRE(read.has_value());
    CHECK_FALSE(parser.diagnostics().hasErrors());
    CHECK(parser.diagnostics().countOf(DiagCode::DanglingNodeReference) != 0);
    CHECK(parser.diagnostics().countOf(DiagCode::AnimChannelInvalidated) != 0);
    ForEachLinkNodeReference(read->models[0].nodes, [&](NodeReference, const u32& node, u32, u32) {
        CHECK((node == kInvalidNode || node < read->models[0].nodes.size()));
    });
    ForEachChannelNodeReference(read->models[0].animChannels, [&](NodeReference, const u32& node, u32, u32) {
        CHECK((node == kInvalidNode || node < read->models[0].nodes.size()));
    });
}

TEST_CASE("a parse lists so many issues and counts the rest", "[damaged]") {
    common::IssueLog log;
    for (std::size_t i = 0; i < common::IssueLog::kListed + 40; ++i) {
        log.add("issue");
    }
    log.close();
    log.close();
    REQUIRE(log.lines().size() == common::IssueLog::kListed + 1);
    CHECK(log.lines().back() == "and 40 more");
}
