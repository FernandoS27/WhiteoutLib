// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// ow_install_sweep_test: every Overwatch file of the kinds the reader knows,
/// read from the install.
///
/// A file may be locked (its key is not in the install) and that is counted; a
/// file that opens has to parse. The totals are pinned on one build.

#include "ow_install.h"

#include <whiteout/models/ow/ow.h>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cmath>
#include <map>
#include <array>
#include <bit>
#include <type_traits>
#include <mutex>
#include <set>

using namespace whiteout;
using models::ow::AssetType;
using models::ow::Guid;

namespace {

class Install {
public:
    static Install* get() {
        static Install install;
        return install.storage_ ? &install : nullptr;
    }

    const storages::casc::Storage& storage() const {
        return *storage_;
    }
    const std::vector<Guid>& of(AssetType type) const {
        static const std::vector<Guid> none;
        const auto it = files_.find(type);
        return it == files_.end() ? none : it->second;
    }
    bool pinned() const {
        return pinned_;
    }

private:
    Install() : storage_(test::ow::openInstall()) {
        if (!storage_) {
            return;
        }
        const auto product = storage_->product();
        pinned_ = product && product->version.ends_with(test::ow::kPinnedBuild);
        WARN("build " << (product ? product->version : "unknown"));
        storage_->enumerate([&](const storages::casc::EnumerateEntry& e) {
            if (e.path.starts_with("contentmanifestfiles")) {
                if (const Guid guid = models::ow::guidOfPath(e.path); guid != 0) {
                    files_[models::ow::assetType(guid)].push_back(guid);
                }
            }
            return true;
        });
    }

    std::optional<storages::casc::Storage> storage_;
    std::map<AssetType, std::vector<Guid>> files_;
    bool pinned_ = false;
};

#define REQUIRE_INSTALL(name)                                                                      \
    Install* const name = Install::get();                                                          \
    if (name == nullptr) {                                                                         \
        WARN("no Overwatch install: MADE NO CLAIMS");                                              \
        return;                                                                                    \
    }

struct Tally {
    size_t read = 0;
    size_t locked = 0;
    struct Failure {
        size_t count = 0;
        Guid example = 0;
    };
    std::map<std::string, Failure> failures; ///< By issue.
};

/// Runs @p parse over every file of @p type on several threads, with its GUID
/// when it takes one. It returns an empty string, or what is wrong.
template <typename Parse>
Tally sweep(const Install& install, AssetType type, Parse&& parse) {
    const std::vector<Guid>& files = install.of(type);
    Tally tally;
    std::mutex mutex;
    std::atomic<size_t> next{0};
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < std::clamp(std::thread::hardware_concurrency() / 2, 2u, 16u); ++t) {
        threads.emplace_back([&] {
            models::ow::Parser parser;
            Tally mine;
            for (size_t i = next++; i < files.size(); i = next++) {
                const std::vector<u8> bytes = test::ow::readAsset(install.storage(), files[i]);
                if (bytes.empty()) {
                    ++mine.locked;
                    continue;
                }
                ++mine.read;
                const std::string wrong = [&] {
                    if constexpr (std::is_invocable_v<Parse&, models::ow::Parser&,
                                                      const std::vector<u8>&, Guid>) {
                        return parse(parser, bytes, files[i]);
                    } else {
                        return parse(parser, bytes);
                    }
                }();
                if (!wrong.empty()) {
                    ++mine.failures[wrong].count;
                    mine.failures[wrong].example = files[i];
                }
            }
            const std::scoped_lock lock(mutex);
            tally.read += mine.read;
            tally.locked += mine.locked;
            for (const auto& [why, failure] : mine.failures) {
                tally.failures[why].count += failure.count;
                tally.failures[why].example = failure.example;
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    for (const auto& [why, failure] : tally.failures) {
        WARN(failure.count << " x " << why << ", such as "
                           << models::ow::assetPath(failure.example));
    }
    WARN(std::hex << static_cast<u32>(type) << std::dec << ": " << tally.read << " read, "
                  << tally.locked << " locked, " << tally.failures.size() << " kinds of failure");
    return tally;
}

std::string firstIssue(const models::ow::Parser& parser) {
    return parser.hasIssues() ? parser.getIssues().front() : "failed without an issue";
}

bool isUnit(const Quaternion& q) {
    return std::abs(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w - 1.0f) < 1e-2f;
}

/// What a model has to hold beyond having parsed.
std::atomic<size_t> clothBones{0}, heldBones{0};

std::string checkModel(const models::ow::Model& model) {
    for (const models::ow::Submesh& mesh : model.submeshes) {
        const size_t count = mesh.positions.size();
        if (mesh.material >= model.materialKeys.size()) {
            return "a submesh has no material key";
        }
        if (mesh.lods == 0) {
            return "a submesh has no level of detail";
        }
        // A file with only the finest level leaves the list to the one with the others.
        if (mesh.parts != models::ow::Submesh::kNoPart && !model.partIds.empty() &&
            (mesh.parts == 0 || mesh.parts >> model.partIds.size() != 0)) {
            return "a submesh is of a part the model lacks";
        }
        if (mesh.normals.size() != count && !mesh.normals.empty()) {
            return "normals are missing";
        }
        for (const u32 index : mesh.indices) {
            if (index >= count) {
                return "an index is out of range";
            }
        }
        for (const Vector3f& p : mesh.positions) {
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
                return "a position is not finite";
            }
        }
        for (const models::ow::Influence& influence : mesh.influences) {
            f32 total = 0.0f;
            for (const f32 weight : influence.weights) {
                total += weight;
            }
            if (std::abs(total - 1.0f) > 1e-3f) {
                return "weights do not add up";
            }
        }
    }
    for (const models::ow::Cloth& cloth : model.cloths) {
        for (const models::ow::Cloth::Link& link : cloth.links) {
            // Batches are filled up to whole fours with links between spare particles.
            if (link.a >= cloth.particles.size() || link.b >= cloth.particles.size()) {
                return "a cloth's link is out of range";
            }
        }
        for (const models::ow::Cloth::Capsule& capsule : cloth.capsules) {
            if (!isUnit({capsule.rotation.x, capsule.rotation.y, capsule.rotation.z,
                         capsule.rotation.w}) ||
                capsule.bone >= model.skeleton.bones.size()) {
                return "a cloth's capsule is broken";
            }
        }
        for (const models::ow::Cloth::Plane& plane : cloth.planes) {
            if (!isUnit(
                    {plane.rotation.x, plane.rotation.y, plane.rotation.z, plane.rotation.w}) ||
                // One of no bone is a floor.
                (plane.bone != models::ow::Cloth::kNone &&
                 plane.bone >= model.skeleton.bones.size())) {
                return "a cloth's plane is broken";
            }
        }
    }
    for (const models::ow::Bone& bone : model.skeleton.bones) {
        if (!isUnit(bone.local.rotation) || !isUnit(bone.world.rotation)) {
            return "a bone's rotation is not a unit quaternion";
        }
        const f32 held = bone.hold.weights[0] + bone.hold.weights[1] + bone.hold.weights[2] +
                         bone.hold.weights[3];
        if (held != 0.0f && (!bone.cloth || std::abs(held - 1.0f) > 1e-3f)) {
            return "a cloth bone's hold does not add up";
        }
        clothBones += bone.cloth;
        heldBones += held != 0.0f;
    }
    return {};
}

std::string parseModel(const Install& install, models::ow::Parser& parser,
                       const std::vector<u8>& bytes) {
    const auto fetch = [&](Guid guid) { return test::ow::readAsset(install.storage(), guid); };
    const auto model = parser.parseModel(bytes, fetch);
    if (!model || parser.hasIssues()) {
        return firstIssue(parser);
    }
    return checkModel(*model);
}

} // namespace

TEST_CASE("OW sweep: hero models and skeletons", "[ow][install]") {
    REQUIRE_INSTALL(install);
    const Tally heroes =
        sweep(*install, AssetType::HeroModel,
              [&](auto& parser, const auto& bytes) { return parseModel(*install, parser, bytes); });
    CHECK(heroes.failures.empty());
    const Tally skeletons =
        sweep(*install, AssetType::Skeleton, [](auto& parser, const auto& bytes) {
            const auto skeleton = parser.parseSkeleton(bytes);
            return skeleton ? std::string() : firstIssue(parser);
        });
    CHECK(skeletons.failures.empty());
}

TEST_CASE("OW sweep: models", "[ow][install][models]") {
    REQUIRE_INSTALL(install);
    const Tally models = sweep(*install, AssetType::Model, [&](auto& parser, const auto& bytes) {
        return parseModel(*install, parser, bytes);
    });
    CHECK(models.failures.empty());
    std::printf("[ow] %zu of %zu cloth bones say what holds them\n", heldBones.load(),
                clothBones.load());
}

TEST_CASE("OW sweep: a model's finest level fits the model", "[ow][install][finest]") {
    REQUIRE_INSTALL(install);
    using namespace models::ow;
    const auto read = [&](Guid guid) { return test::ow::readAsset(install->storage(), guid); };
    std::atomic<size_t> more{0}, keys{0}, own{0}, skinned{0}, asNear{0}, notNear{0}, bothMasks{0},
        anyOf{0}, inModels{0};
    for (const AssetType type : {AssetType::Model, AssetType::HeroModel}) {
        CHECK(sweep(*install, type, [&](auto& parser, const auto& bytes, Guid guid) -> std::string {
                  const auto finest = parser.parseModel(bytes, read, kMostDetailed);
                  if (!finest) {
                      return {}; // another case's
                  }
                  size_t several = 0;
                  for (const Submesh& mesh : finest->submeshes) {
                      const bool any = mesh.parts != Submesh::kNoPart && std::popcount(mesh.parts) > 1;
                      several += any && mesh.neededParts == 0;
                      bothMasks += mesh.neededParts != 0;
                  }
                  anyOf += several;
                  inModels += several != 0;
                  if (!isFinestLevel(guid)) {
                      return {};
                  }
                  const std::vector<u8> base = read(guid & ~kFinestLevel);
                  auto model = parser.parseModel(base, read, kAllLods);
                  const auto next = parser.parseModel(base, read, kMostDetailed);
                  if (!model || !next) {
                      return "its model cannot be read";
                  }
                  const auto triangles = [](const Model& m) {
                      size_t n = 0;
                      for (const Submesh& mesh : m.submeshes) {
                          n += mesh.indices.size() / 3;
                      }
                      return n;
                  };
                  own += std::ranges::any_of(model->submeshes, [](const Submesh& mesh) {
                      return (mesh.lods & kFinestLod) != 0;
                  });
                  const auto joined =
                      parser.parseModel(bytes, read, kMostDetailed, &model->skeleton);
                  if (!joined || !finest->skeleton.bones.empty()) {
                      return "it does not fit its model's skeleton";
                  }
                  const size_t had = model->materialKeys.size();
                  model->setFinestLevel(*joined);
                  keys += model->materialKeys.size() == had;
                  more += triangles(*model) >= triangles(*next);
                  // A vertex hangs from the bone of the vertex next to it on the level below.
                  const auto strongest = [](const Influence& influence) {
                      const auto at = std::ranges::max_element(influence.weights);
                      return influence.bones[static_cast<size_t>(at - influence.weights.begin())];
                  };
                  bool all = true;
                  for (const Submesh& mesh : model->submeshes) {
                      all = all && mesh.influences.size() == mesh.positions.size();
                      const auto like = std::ranges::find_if(next->submeshes, [&](const auto& other) {
                          return next->materialKeys[other.material] ==
                                     model->materialKeys[mesh.material] &&
                                 other.parts == mesh.parts && !other.influences.empty();
                      });
                      if (like == next->submeshes.end() || mesh.influences.empty()) {
                          continue;
                      }
                      for (size_t v = 0; v < mesh.positions.size();
                           v += 1 + mesh.positions.size() / 16) {
                          size_t near = 0;
                          float best = 1e30f;
                          for (size_t o = 0; o < like->positions.size(); ++o) {
                              const auto d = like->positions[o] - mesh.positions[v];
                              const float length = d.x * d.x + d.y * d.y + d.z * d.z;
                              if (length < best) {
                                  best = length, near = o;
                              }
                          }
                          const bool same = strongest(like->influences[near]) ==
                                            strongest(mesh.influences[v]);
                          ++(same ? asNear : notNear);
                      }
                  }
                  skinned += all;
                  return {};
              }).failures.empty());
    }
    WARN(more << " have more triangles than the model without it, " << skinned
              << " are skinned throughout, " << keys << " have only its keys; " << own
              << " models have some of that level; " << asNear << " of " << asNear + notNear
              << " vertices hang from the bone of the one next to them; " << anyOf
              << " submeshes of " << inModels << " models are shown with any of several parts, "
              << bothMasks << " need one");
    CHECK(notNear * 5 < asNear);
    if (install->pinned()) {
        CHECK(more == 640);
        CHECK(skinned == 640);
        CHECK(inModels == 83);
    }
}

TEST_CASE("OW sweep: clips", "[ow][install][clips]") {
    REQUIRE_INSTALL(install);
    std::atomic<size_t> second{0};
    const Tally clips =
        sweep(*install, AssetType::Animation, [&](auto& parser, const auto& bytes) -> std::string {
            const auto clip = parser.parseClip(bytes);
            if (!clip) {
                return firstIssue(parser);
            }
            // The bit that says the clip is one stream.
            second += (bytes[1] & 0x80) != 0;
            for (const models::ow::Track& track : clip->tracks) {
                for (const Quaternion& q : track.rotation.values) {
                    if (!isUnit(q)) {
                        return "a rotation is not a unit quaternion";
                    }
                }
                for (const Vector3f& p : track.translation.values) {
                    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
                        return "a translation is not finite";
                    }
                }
                for (const auto& frames :
                     {track.scale.frames, track.rotation.frames, track.translation.frames}) {
                    if (!frames.empty() && frames.back() > clip->info.frameCount) {
                        return "a key is past the end";
                    }
                }
            }
            return {};
        });
    CHECK(clips.failures.empty());
    WARN(second.load() << " clips are one stream");
    CHECK(second.load() * 100 < clips.read); // a rarity, not a wrong reading of the flag
}

TEST_CASE("OW sweep: looks, materials and their data", "[ow][install][materials]") {
    REQUIRE_INSTALL(install);
    const auto plain = [](auto method) {
        return [method](models::ow::Parser& parser, const std::vector<u8>& bytes) {
            return (parser.*method)(bytes) ? std::string() : firstIssue(parser);
        };
    };
    CHECK(sweep(*install, AssetType::Look, plain(&models::ow::Parser::parseLook)).failures.empty());
    CHECK(sweep(*install, AssetType::HeroLook, plain(&models::ow::Parser::parseLook))
              .failures.empty());
    CHECK(sweep(*install, AssetType::Material, plain(&models::ow::Parser::parseMaterial))
              .failures.empty());
    CHECK(sweep(*install, AssetType::MaterialData, plain(&models::ow::Parser::parseMaterialData))
              .failures.empty());
    CHECK(sweep(*install, AssetType::ClothSettings, plain(&models::ow::Parser::parseClothSettings))
              .failures.empty());
    CHECK(sweep(*install, AssetType::ClipEffect, plain(&models::ow::Parser::parseClipEffect))
              .failures.empty());
}

// A graph's constants are stored as its program has them in memory: a wrong place
// in the file, or a wrong program, gives another size.
TEST_CASE("OW sweep: a graph's constants fill the buffer of its program",
          "[ow][install][shaders]") {
    REQUIRE_INSTALL(install);
    using namespace models::ow;
    const auto read = [&](Guid guid) { return test::ow::readAsset(install->storage(), guid); };
    std::mutex mutex;
    std::set<Guid> seen;
    struct Block {
        u32 reg;
        size_t size;
    };
    std::map<Guid, std::vector<Block>> graphs; // by group: those of its materials
    size_t others = 0, runtime = 0, longOnes = 0, sets[4] = {};
    sweep(*install, AssetType::Material, [&](auto& parser, const auto& bytes, Guid guid) {
        const auto material = parser.parseMaterial(bytes);
        const auto data = material ? parser.parseMaterialData(read(material->data)) : std::nullopt;
        if (!data) {
            return std::string();
        }
        const std::scoped_lock lock(mutex);
        if (!seen.insert(guid).second) {
            return std::string();
        }
        for (const ConstantBlock& block : data->blocks) {
            others += &block != data->graph();
        }
        if (data->graph()) {
            graphs[material->shaderGroup].push_back({data->graph()->reg, data->graph()->bytes.size()});
        }
        runtime += !data->runtime.empty();
        ++sets[std::min<u8>(material->uvSets, 3)];
        longOnes += std::ranges::any_of(data->constants,
                                        [](const Constant& c) { return c.value.size() > 12; });
        return std::string();
    });
    // By the register: a surface's is 5, an effect's 4.
    enum { Filled, OtherSize, NotRead, NoProgram, Locked, Cases };
    std::map<u32, std::array<size_t, Cases>> fill;
    size_t registers = 0, unknown = 0;
    std::map<u32, size_t> passes;
    Parser parser;
    for (const auto& [guid, blocks] : graphs) {
        const auto count = [&](size_t what) {
            for (const Block& block : blocks) {
                ++fill[block.reg][what];
            }
        };
        const auto group = parser.parseShaderGroup(read(guid));
        const ShaderProgram* program = group ? group->main() : nullptr;
        if (!program) {
            count(group ? NoProgram : Locked);
            continue;
        }
        ++passes[program->pass];
        const std::vector<u8> shader = read(program->shader);
        const std::vector<u8> layout = read(program->reflection);
        if (shader.empty() || layout.empty()) {
            count(Locked);
            continue;
        }
        const auto reflection = parser.parseShaderReflection(layout, shader);
        REQUIRE(reflection);
        const auto code = parser.parseShader(shader);
        REQUIRE(code);
        CHECK(code->stage == ShaderCode::Stage::Pixel);
        for (const ShaderReflection::Texture& texture : reflection->textures) {
            ++(texture.reg ? registers : unknown);
        }
        for (const Block& block : blocks) {
            const auto buffer =
                std::ranges::find(reflection->buffers, block.reg, &ShaderReflection::Buffer::reg);
            ++fill[block.reg][buffer == reflection->buffers.end() ? NotRead
                              : buffer->size == block.size        ? Filled
                                                                  : OtherSize];
        }
    }
    std::string of;
    for (const auto& [pass, count] : passes) {
        of += " " + std::to_string(pass >> 24) + "/" + std::to_string(pass & 0xFFFFFF) + ":" + std::to_string(count);
    }
    for (const auto& [reg, n] : fill) {
        WARN("graphs on register " << reg << ": " << n[Filled] << " fill the buffer, "
                                   << n[OtherSize] << " do not, " << n[NotRead]
                                   << " are not read, " << n[NoProgram] << " have no program, "
                                   << n[Locked] << " a locked one");
        CHECK(n[OtherSize] == 0);
    }
    WARN(seen.size() << " materials; " << others
                     << " other blocks; " << runtime << " with values of the running game; "
                     << longOnes << " with a long constant; UV sets " << sets[0] << " " << sets[1]
                     << " " << sets[2] << " " << sets[3] << "; textures " << registers << ", "
                     << unknown << " without a register; main passes" << of);
    CHECK(fill[5][Filled] > 0);
    CHECK(fill[5][NoProgram] == 0);
    if (install->pinned()) {
        CHECK(fill[5][Filled] == 22770);
        CHECK(fill[5][NotRead] == 4897);
    }
    CHECK(unknown == 0);
}

TEST_CASE("OW sweep: what maps and effects place", "[ow][install][placements]") {
    REQUIRE_INSTALL(install);
    using namespace models::ow;
    std::mutex mutex;
    std::set<Guid> seen;
    std::map<PlacementKind, std::array<size_t, 3>> counts; // records, placed, with a look
    size_t wrongModel = 0, wrongLook = 0;
    const auto count = [&](PlacementKind kind, const std::vector<Placement>& placed) {
        auto& [records, stands, dressed] = counts[kind];
        records += placed.size();
        for (const Placement& p : placed) {
            stands += p.count;
            dressed += p.look != 0;
            const AssetType type = assetType(p.object), look = assetType(p.look);
            wrongModel += type != AssetType::Model && type != AssetType::HeroModel &&
                          type != AssetType::Entity;
            wrongLook += p.look != 0 && look != AssetType::Look && look != AssetType::HeroLook;
        }
    };
    CHECK(sweep(*install, AssetType::MapPlacements, [&](auto& parser, const auto& bytes, Guid guid) {
              const PlacementKind kind = placementKind(guid);
              if (kind != PlacementKind::ModelGroups && kind != PlacementKind::Models &&
                  kind != PlacementKind::Entities) {
                  return std::string();
              }
              const auto placed = parser.parsePlacements(bytes, kind);
              if (!placed) {
                  return firstIssue(parser);
              }
              const std::scoped_lock lock(mutex);
              if (seen.insert(guid).second) {
                  count(kind, *placed);
              }
              return std::string();
          }).failures.empty());
    for (const auto& [kind, n] : counts) {
        WARN("kind " << static_cast<u32>(kind) << ": " << n[0] << " records, " << n[1]
                     << " placed, " << n[2] << " with a look");
    }
    if (install->pinned()) {
        CHECK(counts[PlacementKind::ModelGroups][1] == 5810461);
        CHECK(counts[PlacementKind::Models][0] == 2063);
        CHECK(counts[PlacementKind::Entities][0] == 1821252);
        CHECK(counts[PlacementKind::Entities][2] == 649982);
    }
    counts.clear();
    for (const AssetType type : {AssetType::Effect, AssetType::EffectPart, AssetType::ClipEffect}) {
        CHECK(sweep(*install, type, [&](auto& parser, const auto& bytes, Guid guid) {
                  const auto models = parser.parseEffectModels(bytes);
                  const std::scoped_lock lock(mutex);
                  if (models && seen.insert(guid).second) {
                      count(PlacementKind::Models, *models);
                  }
                  return models ? std::string() : firstIssue(parser);
              }).failures.empty());
    }
    WARN("effects: " << counts[PlacementKind::Models][0] << " models drawn");
    CHECK(wrongModel == 0);
    CHECK(wrongLook == 0);
    if (install->pinned()) {
        CHECK(counts[PlacementKind::Models][0] == 3430);
    }
}

// Hair names no UV set for its opacity, but its depth shader reads one.
TEST_CASE("OW sweep: hair's shaders say where its opacity is", "[ow][install][materials]") {
    REQUIRE_INSTALL(install);
    const auto read = [&](Guid guid) { return test::ow::readAsset(install->storage(), guid); };
    std::mutex mutex;
    std::map<Guid, size_t> groups;
    sweep(*install, AssetType::Material, [&](auto& parser, const auto& bytes) {
        const auto material = parser.parseMaterial(bytes);
        const auto data = material ? parser.parseMaterialData(read(material->data)) : std::nullopt;
        if (data && data->texture(models::ow::slots::kStrandNoise) != 0) {
            const std::scoped_lock lock(mutex);
            ++groups[material->shaderGroup];
        }
        return std::string();
    });
    models::ow::Parser parser;
    size_t first = 0, later = 0, unknown = 0;
    for (const auto& [guid, materials] : groups) {
        const auto group = parser.parseShaderGroup(read(guid));
        REQUIRE(group);
        const size_t place = models::ow::ShaderGroup::kDepth;
        const auto sets = group->programs.size() > place
                              ? parser.parseShaderInputs(read(group->programs[place].shader))
                              : std::nullopt;
        (!sets || sets->uvSets == 0 ? unknown : sets->uvSets == 1 ? first : later) += materials;
    }
    WARN(groups.size() << " groups; opacity on the first set " << first << ", on a later one "
                       << later << ", unknown " << unknown);
    CHECK(first > 0);
    CHECK(later > first);
    CHECK(unknown * 100 < first + later);
}

// Every environment reads, and the maps that name one name a cube with it.
TEST_CASE("OW sweep: maps and environments", "[ow][install][maps]") {
    REQUIRE_INSTALL(install);
    std::atomic<size_t> sunny{0}, lit{0};
    const Tally environments =
        sweep(*install, AssetType::Environment, [&](auto& parser, const auto& bytes) {
            const auto read = parser.parseEnvironment(bytes);
            if (!read) {
                return firstIssue(parser);
            }
            sunny += read->sun.x + read->sun.y + read->sun.z > 0.0f;
            const models::ow::ToneCurve& t = read->tone;
            const auto curve = [&](f32 x) {
                return (x * (t.a * x + t.c * t.b) + t.d * t.e) / (x * (t.a * x + t.b) + t.d * t.f) -
                       t.e / t.f;
            };
            return read->exposure > 0.0f && curve(t.white) > curve(t.white * 0.5f)
                       ? std::string()
                       : std::string("a curve that does not rise");
        });
    CHECK(environments.failures.empty());
    CHECK(sunny * 2 > environments.read);
    const Tally maps = sweep(*install, AssetType::Map, [&](auto& parser, const auto& bytes) {
        if (const auto map = parser.parseMap(bytes)) {
            lit += map->reflections != 0 && map->environment != 0;
        }
        return std::string();
    });
    WARN(sunny << " suns, " << lit << " lit maps");
    CHECK(lit * 2 > maps.read);
}

TEST_CASE("OW sweep: blend trees and their sets", "[ow][install][trees]") {
    REQUIRE_INSTALL(install);
    using Kind = models::ow::BlendNode::Kind;
    std::atomic<size_t> machines{0}, states{0}, clips{0}, once{0}, treeTests{0}, setTests{0};
    std::atomic<size_t> items{0}, roots{0};
    const auto testsFit = [](const std::vector<models::ow::TreeTest>& tests) {
        for (const models::ow::TreeTest& test : tests) {
            for (const models::ow::TreeTest::Part& part : test.parts) {
                if (part.test >= tests.size()) {
                    return false;
                }
            }
        }
        return true;
    };
    const Tally trees =
        sweep(*install, AssetType::BlendTree, [&](auto& parser, const auto& bytes) -> std::string {
            const auto tree = parser.parseBlendTree(bytes);
            if (!tree) {
                return firstIssue(parser);
            }
            treeTests += tree->tests.size();
            for (const models::ow::BlendNode& node : tree->nodes) {
                machines += node.kind == Kind::StateMachine;
                states += node.kind == Kind::StateMachine ? node.children.size() : 0;
                clips += node.kind == Kind::Clip;
                once += node.kind == Kind::Clip && !node.loops;
                for (const auto* list : {&node.children, &node.transitions, &node.layers}) {
                    for (const models::ow::BlendNode::Child& child : *list) {
                        if (child.condition.value_or(0) > static_cast<i32>(tree->tests.size())) {
                            return "a condition past the tree's tests";
                        }
                    }
                }
            }
            return testsFit(tree->tests) ? "" : "a part past the tree's tests";
        });
    CHECK(trees.failures.empty());
    const Tally sets = sweep(
        *install, AssetType::BlendTreeSet, [&](auto& parser, const auto& bytes) -> std::string {
            const auto set = parser.parseBlendTreeSet(bytes);
            if (!set) {
                return firstIssue(parser);
            }
            items += set->items.size();
            roots += set->root != 0;
            setTests += set->tests.size();
            if (set->root != 0 && set->find(set->root) != &set->items.front()) {
                return "a root that is not the first item";
            }
            return testsFit(set->tests) ? "" : "a part past the set's tests";
        });
    CHECK(sets.failures.empty());
    WARN(trees.read << " trees: " << machines << " state machines with " << states << " states, "
                    << clips << " clips, " << once << " of them played once, " << treeTests
                    << " tests; " << sets.read << " sets: " << items << " items, " << roots
                    << " roots, " << setTests << " tests");
    CHECK(states > 2 * machines);
    CHECK(once > 0);
    CHECK(once < clips);
    if (install->pinned()) {
        CHECK(machines == 920);
        CHECK(states == 2278);
        CHECK(clips == 4100);
        CHECK(treeTests == 3067);
        CHECK(setTests == 97);
        CHECK(items == 15991);
        CHECK(roots == 654);
    } else {
        WARN("not build " << test::ow::kPinnedBuild << ": the totals MADE NO CLAIMS");
    }
}

// The chain a viewer walks, from the hero list to a texture that is there.
TEST_CASE("OW sweep: heroes lead to models, materials and clips", "[ow][install][heroes]") {
    REQUIRE_INSTALL(install);
    const auto read = [&](Guid guid) { return test::ow::readAsset(install->storage(), guid); };
    CHECK(sweep(*install, AssetType::Entity, [](auto& parser, const auto& bytes) {
              return parser.parseEntity(bytes) ? std::string() : firstIssue(parser);
          }).failures.empty());
    CHECK(sweep(*install, AssetType::BlendTreeSet, [](auto& parser, const auto& bytes) {
              return parser.parseBlendTreeSet(bytes) ? std::string() : firstIssue(parser);
          }).failures.empty());

    models::ow::Parser parser;
    size_t playable = 0, drawn = 0, moving = 0;
    for (const Guid guid : install->of(AssetType::Hero)) {
        const auto hero = parser.parseHero(read(guid));
        if (!hero || !hero->playable) {
            continue;
        }
        ++playable;
        const auto entity = parser.parseEntity(read(hero->entity));
        if (!entity || entity->model == 0) {
            continue;
        }
        const auto model = parser.parseModel(read(entity->model), read, models::ow::kMostDetailed);
        const auto look = parser.parseLook(read(entity->look));
        if (!model || !look || model->submeshes.empty()) {
            continue;
        }
        size_t shown = 0;
        for (const models::ow::Submesh& mesh : model->submeshes) {
            shown += look->find(model->materialKeys[mesh.material]) != 0;
        }
        INFO(models::ow::assetPath(entity->model));
        // Only a hero model has parts for the player's own view.
        CHECK((shown == model->submeshes.size() ||
               (shown > 0 && models::ow::assetType(entity->model) == AssetType::HeroModel)));
        drawn += shown > 0;
        const auto set = parser.parseBlendTreeSet(read(entity->blendTreeSet));
        moving += set && !set->clips.empty();
    }
    WARN(playable << " playable heroes, " << drawn << " with a model, " << moving << " with clips");
    CHECK(playable > 0);
    CHECK(drawn == playable);
    CHECK(moving == playable);
    if (install->pinned()) {
        CHECK(playable == 54);
    } else {
        WARN("not build " << test::ow::kPinnedBuild << ": the totals MADE NO CLAIMS");
    }
}

TEST_CASE("OW sweep: heroes' unlocks lead to emotes, intros and poses", "[ow][install][unlocks]") {
    REQUIRE_INSTALL(install);
    const auto read = [&](Guid guid) { return test::ow::readAsset(install->storage(), guid); };
    models::ow::Parser parser;
    size_t emotes = 0, intros = 0;
    std::set<Guid> posing;
    for (const Guid guid : install->of(AssetType::Hero)) {
        const auto hero = parser.parseHero(read(guid));
        if (!hero || !hero->playable) {
            continue;
        }
        INFO(models::ow::assetPath(guid));
        CHECK(hero->galleryEntity != 0);
        CHECK(hero->emoteEntity != 0);
        const auto unlocks = parser.parseHeroUnlocks(read(hero->unlocks));
        REQUIRE(unlocks);
        size_t itsEmotes = 0;
        for (const Guid file : *unlocks) {
            CHECK(models::ow::assetType(file) == AssetType::Unlock);
            const std::vector<u8> bytes = read(file);
            if (bytes.empty()) {
                continue; // encrypted: not out yet
            }
            const auto unlock = parser.parseUnlock(bytes);
            REQUIRE(unlock);
            itsEmotes += models::ow::assetType(unlock->emote) == AssetType::BlendTreeSet;
            intros += models::ow::assetType(unlock->intro) == AssetType::Animation;
            if (unlock->pose != 0) {
                CHECK(models::ow::assetType(unlock->pose) == AssetType::HeroPose);
                const auto pose = parser.parseHeroPose(read(unlock->pose));
                REQUIRE(pose);
                posing.insert(pose->begin(), pose->end());
            }
        }
        CHECK(itsEmotes > 0);
        emotes += itsEmotes;
    }
    WARN(emotes << " emotes, " << intros << " highlight intros, " << posing.size()
                << " clips of poses");
    if (install->pinned()) {
        CHECK(emotes == 761);
        CHECK(intros == 392);
        CHECK(posing.size() == 837);
    } else {
        WARN("not build " << test::ow::kPinnedBuild << ": the totals MADE NO CLAIMS");
    }
}
