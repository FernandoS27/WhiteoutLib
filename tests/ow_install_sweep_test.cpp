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

/// Runs @p parse over every file of @p type on several threads. It returns an
/// empty string, or what is wrong.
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
                if (const std::string wrong = parse(parser, bytes); !wrong.empty()) {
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
        const auto sets = group->shaders.size() > place
                              ? parser.parseShaderUvSets(read(group->shaders[place]))
                              : std::nullopt;
        (!sets || *sets == 0 ? unknown : *sets == 1 ? first : later) += materials;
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
