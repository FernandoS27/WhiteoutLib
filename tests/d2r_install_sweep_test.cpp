// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// The whole install through the D2R reader. The full arms are hidden
// ([.d2r-sweep]: run them with `d2r_install_sweep_test "[.d2r-sweep]"`); a 40-file
// arm runs by default. The counts of missing references are pinned for the
// measured build, 3.3.93847: stale references are normal, a different count is not.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <whiteout/models/d2r/d2r.h>
#include <whiteout/models/gltf/json.h>
#include <whiteout/utils/simple_thread_pool.h>

#include "../src/whiteout/models/d2r/curves.h"
#include "../src/whiteout/models/d2r/granny_file.h"
#include "../src/whiteout/models/d2r/granny_layout.h"
#include "../src/whiteout/models/d2r/granny_views.h"
#include "../src/whiteout/models/d2r/json_readers.h"
#include "d2r_install.h"

using namespace whiteout;
using namespace whiteout::models::d2r;
using whiteout::models::d2r::detail::GrannyFile;
using whiteout::models::d2r::detail::lowerPath;

namespace {

/// The install's file list, by lower-case game path (`data/hd/...`).
struct Listing {
    std::unordered_set<std::string> paths;
    std::vector<std::string> granny;
    std::vector<std::string> json;

    bool shipped(std::string_view gamePath) const {
        return paths.count(lowerPath(gamePath)) != 0;
    }
    /// A model path without its LOD suffix: shipped when any LOD is.
    bool modelShipped(std::string_view modelPath) const {
        for (u32 lod = 0; lod < 5; ++lod) {
            if (shipped(lodPath(modelPath, lod))) {
                return true;
            }
        }
        return false;
    }
};

std::string casc(std::string_view gamePath) {
    return "data:" + std::string(gamePath);
}

Listing listInstall(const storages::casc::Storage& storage) {
    Listing l;
    storage.enumerate([&](const storages::casc::EnumerateEntry& e) {
        std::string_view p = e.path;
        if (p.substr(0, 5) == "data:") {
            p.remove_prefix(5);
        }
        std::string game = lowerPath(p);
        auto ends = [&](std::string_view s) { return game.size() >= s.size() && game.ends_with(s); };
        if (ends(".model") || ends(".skeleton") || ends(".animations")) {
            l.granny.push_back(game);
        } else if (ends(".json") && (game.starts_with("data/hd/character/") || game.starts_with("data/hd/items/"))) {
            l.json.push_back(game);
        }
        l.paths.insert(std::move(game));
        return true;
    });
    std::sort(l.granny.begin(), l.granny.end());
    std::sort(l.json.begin(), l.json.end());
    return l;
}

bool measuredBuild(const storages::casc::Storage& storage) {
    auto product = storage.product();
    return product && product->version.find("93847") != std::string::npos;
}

std::vector<u8> read(const storages::casc::Storage& storage, std::string_view gamePath) {
    return test::d2r::readInstallFile(storage, casc(gamePath));
}

bool layoutMatches(const GrannyFile& file, std::string* where) {
    return detail::sameLayout(detail::layoutLines(file), detail::layout::kExpected, where);
}

/// A unit file sits directly in data/hd/character/{enemy,npc,player}/.
bool isUnitPath(std::string_view p) {
    for (std::string_view dir : {"data/hd/character/enemy/", "data/hd/character/npc/", "data/hd/character/player/"}) {
        if (p.starts_with(dir) && p.find('/', dir.size()) == std::string_view::npos) {
            return true;
        }
    }
    return false;
}

template <class Map>
std::string census(const Map& m) {
    std::ostringstream s;
    for (const auto& [k, v] : m) {
        s << "  " << k << ": " << v << "\n";
    }
    return s.str();
}

} // namespace

TEST_CASE("D2R sweep: every Granny file reads at the layout table", "[.d2r-sweep]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    const Listing listing = listInstall(*storage);
    REQUIRE(listing.granny.size() > 50000);

    std::mutex lock;
    std::vector<std::string> failures, layoutFailures, boundsMisses, multiModel;
    std::map<std::string, u32> techniques, renderLayers, layouts;
    std::atomic<u64> meshes{0}, clips{0}, bytes{0};
    std::size_t looseBounds = 0;
    const auto start = std::chrono::steady_clock::now();
    {
        utils::SimpleThreadPool pool(std::max(2u, std::thread::hardware_concurrency()));
        for (const std::string& path : listing.granny) {
            pool.submit({[&, path] {
                const std::vector<u8> data = read(*storage, path);
                bytes += data.size();
                GrannyFile file;
                std::string why;
                if (!file.read(data, &why)) {
                    std::lock_guard g(lock);
                    failures.push_back(path + ": " + why);
                    return;
                }
                if (std::string where; !layoutMatches(file, &where)) {
                    std::lock_guard g(lock);
                    layoutFailures.push_back(path + " at " + where);
                }
                if (path.ends_with(".model")) {
                    ModelFile model;
                    if (!detail::readModel(file, model, &why)) {
                        std::lock_guard g(lock);
                        failures.push_back(path + ": " + why);
                        return;
                    }
                    std::lock_guard g(lock);
                    meshes += model.meshes.size();
                    for (const Mesh& mesh : model.meshes) {
                        ++layouts[mesh.layout == VertexLayout::Rigid     ? "rigid 20"
                                  : mesh.layout == VertexLayout::Skinned ? "skinned 28"
                                  : mesh.layout == VertexLayout::Colored ? "colored 24"
                                                                         : "skinned colored 32"];
                        ++renderLayers[std::to_string(mesh.renderLayer)];
                        const Vector3f lo = mesh.boundsMin, hi = mesh.boundsMax;
                        const f32 extent = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z, 0.0f});
                        if (extent <= 0.0f) {
                            continue;
                        }
                        // The stored bounds are loose (hundreds of meshes overshoot by under
                        // 5% of their size); a wrong decode would be off by a factor.
                        f32 worst = 0.0f;
                        for (const Vector3f& p : mesh.positions) {
                            worst = std::max({worst, lo.x - p.x, p.x - hi.x, lo.y - p.y, p.y - hi.y, lo.z - p.z,
                                              p.z - hi.z});
                        }
                        if (worst > 1e-3f * std::max(1.0f, extent)) {
                            ++looseBounds;
                        }
                        if (worst > 0.05f * extent + 1e-3f) {
                            boundsMisses.push_back(path + " " + mesh.name + " by " + std::to_string(worst) +
                                                   " of extent " + std::to_string(extent));
                        }
                    }
                    for (const Material& m : model.materials) {
                        ++techniques[m.techniqueName.empty() ? "<none>" : m.techniqueName];
                    }
                } else if (path.ends_with(".skeleton")) {
                    Skeleton skeleton;
                    if (!detail::readUnitSkeleton(file, skeleton, &why)) {
                        std::lock_guard g(lock);
                        failures.push_back(path + ": " + why);
                    }
                } else {
                    std::vector<Clip> found;
                    std::vector<AnimationData::ClipTracks> tracks;
                    if (!detail::readClips(file, found, tracks, &why)) {
                        std::lock_guard g(lock);
                        failures.push_back(path + ": " + why);
                    }
                    clips += found.size();
                }
            }});
        }
        pool.waitIdle();
    }
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start).count();
    std::sort(boundsMisses.begin(), boundsMisses.end());
    WARN("Granny sweep: " << listing.granny.size() << " files, " << bytes / (1024 * 1024) << " MB, " << meshes
                          << " meshes, " << clips << " clips in " << seconds << " s\nvertex layouts:\n"
                          << census(layouts) << "techniques:\n"
                          << census(techniques) << "meshRenderLayer:\n"
                          << census(renderLayers));
    for (std::size_t i = 0; i < failures.size() && i < 20; ++i) {
        UNSCOPED_INFO(failures[i]);
    }
    CHECK(failures.empty());
    for (std::size_t i = 0; i < layoutFailures.size() && i < 20; ++i) {
        UNSCOPED_INFO("layout: " << layoutFailures[i]);
    }
    CHECK(layoutFailures.empty());
    std::ostringstream misses;
    for (const std::string& m : boundsMisses) {
        misses << "  " << m << "\n";
    }
    WARN(looseBounds << " meshes overshoot their stored bounds by more than 1e-3, none by 5% of their size:\n"
                     << misses.str());
    CHECK(boundsMisses.empty());
}

TEST_CASE("D2R sweep: unit files, items and state machines", "[.d2r-sweep]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    const Listing listing = listInstall(*storage);
    Parser parser;

    std::map<std::string, UnitDefinition> units, items;
    std::map<std::string, StateMachine> machines;
    std::vector<std::string> failures;
    for (const std::string& path : listing.json) {
        const std::vector<u8> data = read(*storage, path);
        switch (Parser::detect(data)) {
        case FileKind::Unit:
            if (auto u = parser.parseUnit(data)) {
                (path.starts_with("data/hd/items/") ? items : units)[path] = std::move(*u);
            } else {
                failures.push_back(path + ": " + parser.getIssues().front());
            }
            break;
        case FileKind::StateMachine:
            if (auto m = parser.parseStateMachine(data)) {
                machines[path] = std::move(*m);
            } else {
                failures.push_back(path + ": " + parser.getIssues().front());
            }
            break;
        default:
            break;
        }
    }
    for (std::size_t i = 0; i < failures.size() && i < 20; ++i) {
        UNSCOPED_INFO(failures[i]);
    }
    CHECK(failures.empty());

    std::size_t unitFiles = 0;
    for (const auto& [path, unit] : units) {
        unitFiles += isUnitPath(path);
    }

    // What the unit files name, and what is shipped.
    std::size_t modelRefs = 0, missingModels = 0, missingSkeletons = 0, drawable = 0, missingFolders = 0;
    std::size_t itemModelRefs = 0, missingItemModels = 0, itemsWithSkeleton = 0;
    std::size_t unresolvedBones = 0, caseOnlyBones = 0, partsDifferingBinds = 0, partsChecked = 0;
    std::size_t clipsByFile = 0, clipsByName = 0, clipsMissing = 0;
    std::vector<std::string> unresolvedExamples;
    std::size_t graftedBones = 0;
    std::set<std::string> graftUnits;
    std::map<std::string, u32> visibleLayers;
    std::vector<std::string> notDrawable, readFailures;
    std::map<std::string, std::optional<Skeleton>> skeletonCache;
    std::map<std::string, std::optional<AnimationSet>> setCache;
    auto skeletonOf = [&](const std::string& path) -> const std::optional<Skeleton>& {
        auto it = skeletonCache.find(lowerPath(path));
        if (it == skeletonCache.end()) {
            std::optional<Skeleton> s;
            if (listing.shipped(path)) {
                s = parser.parseSkeleton(read(*storage, lowerPath(path)));
                if (!s) {
                    readFailures.push_back(path + ": " + parser.getIssues().front());
                }
            }
            it = skeletonCache.emplace(lowerPath(path), std::move(s)).first;
        }
        return it->second;
    };
    auto setOf = [&](const std::string& path) -> const std::optional<AnimationSet>& {
        auto it = setCache.find(lowerPath(path));
        if (it == setCache.end()) {
            std::optional<AnimationSet> s;
            if (listing.shipped(path)) {
                s = parser.parseAnimations(read(*storage, lowerPath(path)));
                if (!s) {
                    readFailures.push_back(path + ": " + parser.getIssues().front());
                }
            }
            it = setCache.emplace(lowerPath(path), std::move(s)).first;
        }
        return it->second;
    };

    for (const auto& [path, unit] : units) {
        if (!isUnitPath(path)) {
            continue;
        }
        bool anyModel = false;
        for (const Entity& e : unit.entities) {
            if (!e.model) {
                continue;
            }
            ++modelRefs;
            ++visibleLayers[std::to_string(e.model->visibleLayers)];
            if (listing.modelShipped(e.model->path)) {
                anyModel = true;
            } else {
                ++missingModels;
            }
        }
        const bool skeletonShipped = !unit.skeletonPath.empty() && listing.shipped(unit.skeletonPath);
        if (!unit.skeletonPath.empty() && !skeletonShipped) {
            ++missingSkeletons;
        }
        const bool isDrawable = skeletonShipped && anyModel;
        if (!isDrawable) {
            notDrawable.push_back(unit.name);
            continue;
        }
        ++drawable;

        // Every bone a part's mesh binds to is in the unit skeleton.
        const std::optional<Skeleton>& skeleton = skeletonOf(unit.skeletonPath);
        REQUIRE(skeleton.has_value());
        for (const Entity& e : unit.entities) {
            if (!e.model || !listing.shipped(lodPath(e.model->path, 0))) {
                continue;
            }
            auto model = parser.parseModel(read(*storage, lowerPath(lodPath(e.model->path, 0))));
            if (!model) {
                readFailures.push_back(e.model->path + ": " + parser.getIssues().front());
                continue;
            }
            for (const Mesh& mesh : model->meshes) {
                for (const std::string& bone : mesh.boneNames) {
                    if (skeleton->find(bone)) {
                        continue;
                    }
                    // A bone only the part's own skeleton has is grafted in (P4).
                    if (model->skeleton.find(bone)) {
                        ++graftedBones;
                        graftUnits.insert(unit.name);
                    } else if (skeleton->findIgnoringCase(bone)) {
                        ++caseOnlyBones;
                    } else {
                        ++unresolvedBones;
                        if (unresolvedExamples.size() < 40) {
                            unresolvedExamples.push_back(unit.name + " " + e.model->path + " " + mesh.name + " " + bone);
                        }
                    }
                }
            }
            bool differs = false;
            for (const Bone& b : model->skeleton.bones) {
                if (auto i = skeleton->find(b.name)) {
                    for (u32 k = 0; k < 16; ++k) {
                        differs = differs || std::fabs(b.inverseWorld[k] - skeleton->bones[*i].inverseWorld[k]) > 1e-4f;
                    }
                }
            }
            ++partsChecked;
            partsDifferingBinds += differs;
        }

        // The state machine's folders, and its clips found in them.
        if (unit.stateMachinePath.empty() || !listing.shipped(unit.stateMachinePath)) {
            continue;
        }
        auto it = machines.find(lowerPath(unit.stateMachinePath));
        REQUIRE(it != machines.end());
        const StateMachine& machine = it->second;
        for (const std::string& folder : machine.animationsPaths()) {
            if (!listing.shipped(folder)) {
                ++missingFolders;
            }
        }
        for (const StateMachineClip& c : machine.clips) {
            const std::optional<AnimationSet>& set = setOf(c.animationsPath());
            if (!set) {
                continue;
            }
            if (set->find(c.animation)) {
                ++clipsByFile;
            } else if (set->find(c.name)) {
                ++clipsByName;
            } else {
                ++clipsMissing; // stale: monsters' machines list every mode, players' every class
            }
        }
    }

    for (const auto& [path, item] : items) {
        itemsWithSkeleton += !item.skeletonPath.empty();
        for (const Entity& e : item.entities) {
            if (e.model) {
                ++itemModelRefs;
                missingItemModels += !listing.modelShipped(e.model->path);
            }
        }
    }

    std::ostringstream names;
    for (const std::string& n : notDrawable) {
        names << n << " ";
    }
    WARN("units: " << unitFiles << " unit files, " << drawable << " drawable; not drawable: " << names.str()
                   << "\nunit model references " << modelRefs << ", not shipped " << missingModels
                   << "\nunit skeletons not shipped " << missingSkeletons << "\nanimation folders not shipped "
                   << missingFolders << " (per unit)\nitems " << items.size() << ", with a skeleton "
                   << itemsWithSkeleton << ", model references " << itemModelRefs << ", not shipped "
                   << missingItemModels << "\nstate machines " << machines.size() << "\nclips found by file name "
                   << clipsByFile << ", only by item name " << clipsByName << ", missing " << clipsMissing
                   << "\nmesh bones: unresolved " << unresolvedBones << ", resolved only ignoring case "
                   << caseOnlyBones << "\nparts checked " << partsChecked << ", inverse binds differing from the unit "
                   << partsDifferingBinds << "\nvisibleLayers:\n"
                   << census(visibleLayers));
    for (std::size_t i = 0; i < readFailures.size() && i < 20; ++i) {
        UNSCOPED_INFO(readFailures[i]);
    }
    CHECK(readFailures.empty());
    std::ostringstream examples;
    for (const std::string& s : unresolvedExamples) {
        examples << "  " << s << "\n";
    }
    std::ostringstream grafts;
    for (const std::string& u : graftUnits) {
        grafts << u << " ";
    }
    WARN("mesh bones only a part's skeleton has: " << graftedBones << ", in " << grafts.str()
                                                   << "\nunresolved:\n"
                                                   << examples.str());
    CHECK(unresolvedBones == 0);
    CHECK(clipsByName == 0); // clips are found by their file's name
    if (measuredBuild(*storage)) {
        CHECK(unitFiles == 283);
        CHECK(drawable == 260);
        CHECK(missingModels == 210);
        CHECK(missingSkeletons == 22);
        CHECK(missingFolders == 12);
        CHECK(clipsMissing == 3065);
    }
}

TEST_CASE("D2R sweep: every clip samples to finite transforms", "[.d2r-sweep]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    const Listing listing = listInstall(*storage);
    std::vector<std::string> paths;
    for (const std::string& p : listing.granny) {
        if (p.ends_with(".animations")) {
            paths.push_back(p);
        }
    }

    std::mutex lock;
    std::vector<std::string> failures, nonFinite;
    std::map<std::string, u64> formats;
    std::map<std::string, std::string> whereSeen; // a file per census row
    std::atomic<u64> clips{0}, samples{0}, curves{0}, badControls{0};
    auto finite = [](const f32* v, u32 n) {
        for (u32 i = 0; i < n; ++i) {
            if (!std::isfinite(v[i])) {
                return false;
            }
        }
        return true;
    };
    const auto start = std::chrono::steady_clock::now();
    {
        utils::SimpleThreadPool pool(std::max(2u, std::thread::hardware_concurrency()));
        for (const std::string& path : paths) {
            pool.submit({[&, path] {
                const std::vector<u8> data = read(*storage, path);
                GrannyFile file;
                std::string why;
                if (!file.read(data, &why)) {
                    std::lock_guard g(lock);
                    failures.push_back(path + ": " + why);
                    return;
                }
                // Every curve of every group, vector tracks included: decode, census,
                // and the vector curves at start, middle and end.
                std::map<std::string, u64> mine;
                namespace L = detail::layout;
                const GrannyFile::Array animations =
                    file.array(file.rootObject() + L::file::Animations);
                for (u32 a = 0; a < animations.count; ++a) {
                    const u64 animation = file.ref(animations.data + u64{a} * 8);
                    const f32 duration = file.get<f32>(animation + L::animation::Duration);
                    const f32 step = file.get<f32>(animation + L::animation::TimeStep);
                    const GrannyFile::Array groups =
                        file.array(animation + L::animation::TrackGroups);
                    for (u32 g = 0; g < groups.count; ++g) {
                        const u64 group = file.ref(groups.data + u64{g} * 8);
                        std::vector<std::pair<u64, bool>> slots; // curve slot, vector track
                        const GrannyFile::Array tt =
                            file.array(group + L::track_group::TransformTracks);
                        for (u32 t = 0; t < tt.count; ++t) {
                            const u64 at = tt.data + u64{t} * L::transform_track::Stride;
                            for (u64 off :
                                 {L::transform_track::Position, L::transform_track::Orientation,
                                  L::transform_track::ScaleShear}) {
                                slots.emplace_back(at + off, false);
                            }
                        }
                        const GrannyFile::Array vt =
                            file.array(group + L::track_group::VectorTracks);
                        for (u32 v = 0; v < vt.count; ++v) {
                            slots.emplace_back(vt.data + u64{v} * L::vector_track::Stride +
                                                   L::vector_track::Curve,
                                               true);
                        }
                        for (const auto& [slot, vector] : slots) {
                            detail::Curve c;
                            if (!detail::decodeCurve(file, slot, c, &why)) {
                                std::lock_guard lg(lock);
                                failures.push_back(path + ": " + why);
                                continue;
                            }
                            ++curves;
                            ++mine[std::string(
                                       detail::curveFormatName(static_cast<u32>(c.format))) +
                                   " degree " + std::to_string(c.degree) + " dimension " +
                                   std::to_string(c.dimension)];
                            if (!finite(c.knots.data(), static_cast<u32>(c.knots.size())) ||
                                !finite(c.controls.data(), static_cast<u32>(c.controls.size()))) {
                                ++badControls;
                            }
                            if (!vector || c.dimension <= 0) {
                                continue;
                            }
                            std::vector<f32> out(static_cast<std::size_t>(c.dimension));
                            const std::vector<f32> identity(out.size(), 0.0f);
                            for (f32 t : {0.0f, duration * 0.5f, duration}) {
                                for (bool looping : {false, true}) {
                                    detail::evaluateCurve(
                                        detail::sampleParams(duration, step, t, looping),
                                        c.dimension, c, out.data(), identity.data(), false);
                                    if (!finite(out.data(), static_cast<u32>(out.size()))) {
                                        std::lock_guard lg(lock);
                                        nonFinite.push_back(path + " vector curve at " +
                                                            std::to_string(t));
                                    }
                                }
                            }
                        }
                    }
                }

                // Every clip through the public API.
                Parser parser;
                auto set = parser.parseAnimations(data);
                if (!set) {
                    std::lock_guard g(lock);
                    failures.push_back(path + ": " + parser.getIssues().front());
                    return;
                }
                for (u32 clip = 0; clip < set->clips().size(); ++clip) {
                    if (!set->prepare(clip, &why)) {
                        std::lock_guard g(lock);
                        failures.push_back(path + ": " + why);
                        continue;
                    }
                    const std::vector<std::string> names = set->boneTracks(clip);
                    std::vector<i32> binding(names.size());
                    for (std::size_t i = 0; i < names.size(); ++i) {
                        binding[i] = static_cast<i32>(i);
                    }
                    std::vector<BoneTransform> pose(names.size());
                    const f32 duration = set->clips()[clip].duration;
                    for (f32 t : {0.0f, duration * 0.5f, duration}) {
                        for (bool looping : {false, true}) {
                            set->sample(clip, t, looping, binding, pose);
                            samples += pose.size();
                            for (std::size_t i = 0; i < pose.size(); ++i) {
                                const BoneTransform& b = pose[i];
                                if (!finite(b.position.data.data(), 3) ||
                                    !finite(b.orientation.data.data(), 4) ||
                                    !finite(b.scaleShear.data(), 9)) {
                                    std::lock_guard g(lock);
                                    nonFinite.push_back(path + " " + set->clips()[clip].name + " " +
                                                        names[i] + " at " + std::to_string(t));
                                }
                            }
                        }
                    }
                    ++clips;
                }
                std::lock_guard g(lock);
                for (const auto& [k, v] : mine) {
                    formats[k] += v;
                    whereSeen.emplace(k, path);
                }
            }});
        }
        pool.waitIdle();
    }
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start)
            .count();
    WARN("animation sweep: " << paths.size() << " files, " << clips << " clips, " << curves
                             << " curves, " << samples << " bone samples in " << seconds
                             << " s\ncurve format, degree, dimension:\n"
                             << census(formats));
    std::ostringstream rare;
    for (const auto& [k, v] : formats) {
        if (v < 100) {
            rare << "  " << k << ": " << whereSeen[k] << "\n";
        }
    }
    WARN("rare rows, first seen in:\n" << rare.str());
    for (std::size_t i = 0; i < failures.size() && i < 20; ++i) {
        UNSCOPED_INFO(failures[i]);
    }
    CHECK(failures.empty());
    for (std::size_t i = 0; i < nonFinite.size() && i < 20; ++i) {
        UNSCOPED_INFO("not finite: " << nonFinite[i]);
    }
    CHECK(nonFinite.empty());
    CHECK(badControls == 0);
    if (measuredBuild(*storage)) {
        CHECK(paths.size() == 455);
    }
}

TEST_CASE("D2R install: forty Granny files read at the layout table", "[d2r][install]") {
    auto storage = test::d2r::openInstall();
    if (!storage) {
        WARN("no Diablo II Resurrected install; set WHITEOUT_CASC_D2R");
        return;
    }
    auto doc = models::gltf::json::Parse(test::d2r::readTestData("bitknit_golden.json"));
    REQUIRE(doc.ok());
    const auto& files = doc.value->arrayOf("files");
    Parser parser;
    for (std::size_t i = 0; i < files.size(); i += 14) {
        const std::string& path = files.at(i).stringOf("path");
        INFO(path);
        const std::vector<u8> data = test::d2r::readInstallFile(*storage, path);
        REQUIRE(Parser::detect(data) == FileKind::Granny);
        const bool same = parser.checkLayout(data);
        INFO((parser.hasIssues() ? parser.getIssues().front() : std::string()));
        CHECK(same);
        if (path.ends_with(".model")) {
            CHECK(parser.parseModel(data).has_value());
        } else if (path.ends_with(".skeleton")) {
            CHECK(parser.parseSkeleton(data).has_value());
        } else {
            CHECK(parser.parseAnimations(data).has_value());
        }
    }
}
