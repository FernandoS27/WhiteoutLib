// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// The whole Diablo IV install through the SNO reader's counters
// (SnoReadDiagnostics). The full arm is hidden: run it with
// `d4_install_sweep_test "[.d4-sweep]"`; a 40-file arm runs by default. The
// whole-install counts are pinned for test::d4::kPinnedBuild.
//
// What a clean read means: every polymorphic element is a known subtype, every
// tag map ends inside the padding before its stored end, every array, map and
// polymorphic descriptor holds zero in its 8 pointer bytes, and no data block
// runs past its buffer. Sound banks (.wsb) are known to be misread and are only
// counted.
//
// The views read every file of the groups they cover, parsed and dropped, with
// no issue. An appearance's LOD-0 sub-objects reproduce their box from the
// decoded positions; a deeper LOD's sub-object reproduces its own box or
// carries its LOD-0 sub-object's. Skinned vertices index inside their palette
// and weigh 255; with an empty palette, all of it on index 0. Every animation
// curve decodes, its frames below the clip's keyframe count, and every
// permutation samples to finite transforms at its start, middle and end.

#include <catch2/catch_test_macros.hpp>

#include <whiteout/sno/d4/actor.h>
#include <whiteout/sno/d4/animation.h>
#include <whiteout/sno/d4/appearance.h>
#include <whiteout/sno/d4/effect.h>
#include <whiteout/sno/d4/game.h>
#include <whiteout/sno/d4/material.h>
#include <whiteout/sno/d4/particle.h>
#include <whiteout/sno/d4/player.h>
#include <whiteout/utils/simple_thread_pool.h>

#include "d4_install.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace whiteout;
using namespace whiteout::sno;

namespace {

/// Groups whose polymorphic arrays must all read as known subtypes.
const SnoGroup kPolyGroups[] = {SnoGroup::Actor,    SnoGroup::EffectGroup, SnoGroup::Particle,
                                SnoGroup::Rope,     SnoGroup::Trail,       SnoGroup::Material};

/// One eVBFormat's buffers, and what its sub-objects decode to.
struct FormatResult {
    u64 buffers = 0, subObjects = 0, vertices = 0;
    u64 decodeFailed = 0;
    u64 lod0Bounds = 0;  ///< LOD-0 sub-objects whose positions do not reproduce their box
    u64 lodBounds = 0;   ///< Deeper ones that reproduce neither their box nor their LOD-0 one's
    u64 baseBoxes = 0;   ///< Deeper ones that carry their LOD-0 sub-object's box
    u64 pastBaseBox = 0; ///< ...with positions past it (decimation moves a few)
    u64 outsidePalette = 0, badWeights = 0, indicesOutside = 0;
    /// Skinned segments with an empty palette, and those with a vertex not weighing 255 on index 0
    u64 rigid = 0, notRigid = 0;

    void merge(const FormatResult& o) {
        rigid += o.rigid;
        notRigid += o.notRigid;
        buffers += o.buffers;
        subObjects += o.subObjects;
        vertices += o.vertices;
        decodeFailed += o.decodeFailed;
        lod0Bounds += o.lod0Bounds;
        lodBounds += o.lodBounds;
        baseBoxes += o.baseBoxes;
        pastBaseBox += o.pastBaseBox;
        outsidePalette += o.outsidePalette;
        badWeights += o.badWeights;
        indicesOutside += o.indicesOutside;
    }
};

/// What a group's view made of its files.
struct ViewResult {
    u64 read = 0, failed = 0, withIssues = 0;
    std::map<std::string, u64> issues; ///< Files by issue text, the first 50 texts
    u64 badBufferRefs = 0;             ///< Sub-objects naming a vertex buffer the chunk lacks
    std::map<i32, FormatResult> formats;
    // Animation: curves that decode but break a rule, counted per curve
    u64 permutations = 0, permutationsFailed = 0, curves = 0;
    u64 framesPast = 0, notUnit = 0, notPerBone = 0, notRising = 0;
    u64 samples = 0, notFinite = 0; ///< Bones sampled at a clip's start, middle and end
    /// Appearances of 190 base bones or more: a hash of their first 190
    /// bones' hashes, what a player part binds to the body by (P8.3).
    std::map<i32, u64> rigOf;

    void merge(const ViewResult& o) {
        rigOf.insert(o.rigOf.begin(), o.rigOf.end());
        read += o.read;
        failed += o.failed;
        withIssues += o.withIssues;
        for (const auto& [text, n] : o.issues) {
            if (issues.size() < 50 || issues.count(text)) {
                issues[text] += n;
            }
        }
        badBufferRefs += o.badBufferRefs;
        for (const auto& [f, r] : o.formats) {
            formats[f].merge(r);
        }
        permutations += o.permutations;
        permutationsFailed += o.permutationsFailed;
        curves += o.curves;
        framesPast += o.framesPast;
        notUnit += o.notUnit;
        notPerBone += o.notPerBone;
        notRising += o.notRising;
        samples += o.samples;
        notFinite += o.notFinite;
    }
};

struct GroupResult {
    u64 files = 0;
    u64 missing = 0; ///< In the CoreTOC, but no meta file in the storage
    u64 failed = 0;  ///< Meta present, but parse() refused it
    SnoReadDiagnostics diag;
    std::vector<std::string> unclean; ///< Files whose own counts were not clean (first 20)
    u64 uncleanFiles = 0;
    // Weather values: flag-named ints outside 0/1, distribution functions outside 0..10
    u64 flags = 0, badFlags = 0, paths = 0, badPaths = 0;
    ViewResult view;

    void merge(const GroupResult& o) {
        files += o.files;
        missing += o.missing;
        failed += o.failed;
        diag.merge(o.diag);
        uncleanFiles += o.uncleanFiles;
        for (const std::string& f : o.unclean) {
            if (unclean.size() < 20) {
                unclean.push_back(f);
            }
        }
        flags += o.flags;
        badFlags += o.badFlags;
        paths += o.paths;
        badPaths += o.badPaths;
        view.merge(o.view);
    }
};

/// References out of the view groups' files, by target id.
struct RefCount {
    i32 group = -1; ///< As the reference names it
    u64 count = 0;
};
using RefMap = std::unordered_map<i32, RefCount>;

struct SweepResult {
    std::map<SnoGroup, GroupResult> groups;
    RefMap refs;
    std::set<i32> missingIds; ///< Ids whose meta file the storage lacks
};

bool isFlagName(const std::string& k) {
    return k.size() > 1 && (k[0] == 'b' || k[0] == 'f') && k[1] >= 'A' && k[1] <= 'Z';
}

/// Weather's tag maps hold paths and flags; a misplaced value shows as a
/// flag outside 0/1 or a distribution function outside 0..10.
void walkValues(const SnoValue& v, GroupResult& r) {
    if (v.isObject()) {
        for (const auto& [k, c] : v.asObject()) {
            if (k == "nDistributionFunction" && c.isInt()) {
                ++r.paths;
                r.badPaths += c.asInt() < 0 || c.asInt() > 10;
            } else if (isFlagName(k) && c.isInt()) {
                ++r.flags;
                r.badFlags += c.asInt() != 0 && c.asInt() != 1;
            }
            walkValues(c, r);
        }
    } else if (v.isArray()) {
        const SnoArray& a = v.asArray();
        if (a.kind() == SVT_ARRAY || a.kind() == SVT_OBJECT) {
            for (const SnoValue& e : a.asValueData()) {
                walkValues(e, r);
            }
        }
    }
}

/// Every group with an extension and files in the CoreTOC.
std::vector<SnoGroup> allGroups(const d4::Game& game) {
    std::vector<SnoGroup> out;
    for (i32 i = 1; i < 256; ++i) {
        auto g = static_cast<SnoGroup>(i);
        if (snoGroupExtension(g) && !game.toc().entriesForGroup(g).empty()) {
            out.push_back(g);
        }
    }
    return out;
}

struct Box {
    Vector3f lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};

    void add(const Vector3f& p) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
};

/// How far the box lies from the stored one, and past it, relative to its size.
void compare(const Box& b, const d4::Aabb& s, f32& apart, f32& past) {
    Vector3f const lo = s.center - s.extent, hi = s.center + s.extent;
    f32 size = 1.f;
    apart = past = 0.f;
    for (int k = 0; k < 3; ++k) {
        size = std::max({size, std::fabs(lo.data[k]), std::fabs(hi.data[k])});
        apart = std::max({apart, std::fabs(b.lo.data[k] - lo.data[k]), std::fabs(b.hi.data[k] - hi.data[k])});
        past = std::max({past, lo.data[k] - b.lo.data[k], b.hi.data[k] - hi.data[k]});
    }
    apart /= size;
    past /= size;
}

bool sameBox(const d4::Aabb& a, const d4::Aabb& b) {
    for (int k = 0; k < 3; ++k) {
        if (std::fabs(a.center.data[k] - b.center.data[k]) > 1e-5f ||
            std::fabs(a.extent.data[k] - b.extent.data[k]) > 1e-5f) {
            return false;
        }
    }
    return true;
}

/// Decode every sub-object of every LOD (§3.2 of the design).
void checkGeometry(const d4::Appearance& app, ViewResult& r) {
    constexpr f32 kTolerance = 2e-3f; // f16 positions
    if (app.skeleton.baseBoneCount >= 190 && app.skeleton.bones.size() >= 190) {
        u64 h = 1469598103934665603ull;
        for (size_t b = 0; b < 190; ++b) {
            h = (h ^ app.skeleton.bones[b].hash) * 1099511628211ull;
        }
        r.rigOf[app.snoId] = h;
    }
    for (const d4::Chunk& ch : app.chunks) {
        for (const d4::VertexBuffer& vb : ch.vertexBuffers) {
            ++r.formats[vb.format].buffers;
        }
        for (size_t lod = 0; lod < ch.lods.size(); ++lod) {
            for (const d4::SubObject& so : ch.lods[lod].subObjects) {
                if (so.vertexBuffer < 0 || static_cast<size_t>(so.vertexBuffer) >= ch.vertexBuffers.size()) {
                    ++r.badBufferRefs;
                    continue;
                }
                const d4::VertexBuffer& vb = ch.vertexBuffers[so.vertexBuffer];
                FormatResult& f = r.formats[vb.format];
                ++f.subObjects;
                std::span<const u16> ib;
                if (so.indexBuffer >= 0 && static_cast<size_t>(so.indexBuffer) < ch.indexBuffers.size()) {
                    ib = ch.indexBuffers[so.indexBuffer].indices;
                }
                Box box;
                bool any = false, failed = false;
                for (const d4::Segment& s : so.segments) {
                    if (!s.vertexCount) {
                        continue;
                    }
                    auto v = d4::decodeVertices(vb, s.firstVertex, s.vertexCount);
                    if (!v) {
                        failed = true;
                        continue;
                    }
                    f.vertices += s.vertexCount;
                    for (const Vector3f& p : v->positions) {
                        box.add(p);
                    }
                    any = true;
                    // An empty palette over skinned vertices: every vertex weighs 255 on index 0.
                    bool const rigid = s.boneIds.empty() && !v->blendWeights.empty();
                    bool palette = false, weights = false, notRigid = false;
                    for (size_t k = 0; k < v->blendWeights.size(); ++k) {
                        int sum = 0;
                        for (int c = 0; c < 4; ++c) {
                            sum += v->blendWeights[k][c];
                            palette |= v->blendWeights[k][c] && v->blendIndices[k][c] >= s.boneIds.size();
                            notRigid |= v->blendWeights[k][c] && v->blendIndices[k][c] != 0;
                        }
                        weights |= sum != 255;
                    }
                    f.rigid += rigid;
                    f.notRigid += rigid && notRigid;
                    f.outsidePalette += !rigid && palette;
                    f.badWeights += weights;
                    if (static_cast<u64>(s.indexOffset) + s.indexCount > ib.size()) {
                        ++f.indicesOutside;
                    } else {
                        auto const first = ib.begin() + s.indexOffset;
                        f.indicesOutside += std::any_of(first, first + s.indexCount,
                                                        [&](u16 i) { return i >= s.vertexCount; });
                    }
                }
                f.decodeFailed += failed;
                if (!any) {
                    continue;
                }
                f32 apart = 0.f, past = 0.f;
                compare(box, so.bounds, apart, past);
                if (apart <= kTolerance) {
                    continue;
                }
                const auto& lod0 = ch.lods[0].subObjects;
                if (lod == 0) {
                    ++f.lod0Bounds;
                } else if (so.baseLodSubObject >= 0 && static_cast<size_t>(so.baseLodSubObject) < lod0.size() &&
                           sameBox(lod0[so.baseLodSubObject].bounds, so.bounds)) {
                    ++f.baseBoxes;
                    f.pastBaseBox += past > kTolerance;
                } else {
                    ++f.lodBounds;
                }
            }
        }
    }
}

/// Decode every permutation's curves (parsed and dropped, so not through the
/// view's cache).
void checkAnimation(const d4::Animation& a, ViewResult& r, std::vector<std::string>& issues) {
    for (const d4::Permutation& perm : a.permutations) {
        ++r.permutations;
        auto c = d4::decodeCurves(perm, &issues);
        if (!c) {
            ++r.permutationsFailed;
            continue;
        }
        r.notPerBone += c->rotation.size() != perm.boneHashes.size();
        u32 const frames = static_cast<u32>(std::max(perm.keyframeCount, 1));
        for (const auto* set : {&c->translation, &c->rotation, &c->scale}) {
            for (const d4::AnimCurve& cv : *set) {
                if (cv.frames.empty()) {
                    continue;
                }
                ++r.curves;
                bool past = false, falls = false, notUnit = false;
                for (size_t k = 0; k < cv.frames.size(); ++k) {
                    past |= cv.frames[k] >= frames;
                    falls |= k > 0 && cv.frames[k] <= cv.frames[k - 1];
                }
                if (set == &c->rotation) {
                    for (const Vector4f& q : cv.values) {
                        notUnit |= std::fabs(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w - 1.f) > 1e-3f;
                    }
                }
                r.framesPast += past;
                r.notRising += falls;
                r.notUnit += notUnit;
            }
        }
        std::vector<d4::SampledBone> pose;
        for (f32 const t : {0.f, perm.duration() * 0.5f, perm.duration()}) {
            d4::samplePermutation(perm, *c, t, pose);
            for (const d4::SampledBone& b : pose) {
                const d4::Prs& p = b.prs;
                f32 const v[10] = {p.q.x, p.q.y, p.q.z, p.q.w, p.translation.x, p.translation.y, p.translation.z,
                                   p.scale.x, p.scale.y, p.scale.z};
                bool finite = true;
                for (f32 const x : v)
                    finite = finite && std::isfinite(x);
                ++r.samples;
                r.notFinite += !finite;
            }
        }
    }
}

void countRef(const SnoRef& ref, RefMap& refs) {
    if (ref.snoId <= 0) {
        return;
    }
    RefCount& c = refs[ref.snoId];
    c.group = ref.group;
    ++c.count;
}

void countRefs(const SnoValue& v, RefMap& refs) {
    if (v.isRef()) {
        countRef(v.asRef(), refs);
    } else if (v.isObject()) {
        for (const auto& [k, c] : v.asObject()) {
            countRefs(c, refs);
        }
    } else if (v.isArray()) {
        const SnoArray& a = v.asArray();
        if (a.kind() == SVT_REF) {
            for (const SnoRef& ref : a.asRefData()) {
                countRef(ref, refs);
            }
        } else if (a.kind() == SVT_ARRAY || a.kind() == SVT_OBJECT) {
            for (const SnoValue& e : a.asValueData()) {
                countRefs(e, refs);
            }
        }
    }
}

/// Read a file through its group's view: false when the group has none.
bool readView(const d4::Game& game, SnoGroup group, std::shared_ptr<const SnoFile> file, ViewResult& r) {
    std::vector<std::string> issues;
    bool ok = true;
    switch (group) {
    case SnoGroup::Appearance:
        if (auto a = d4::readAppearance(game, std::move(file), &issues)) {
            checkGeometry(*a, r);
        } else {
            ok = false;
        }
        break;
    case SnoGroup::Animation:
        if (auto a = d4::readAnimation(game, std::move(file), &issues)) {
            checkAnimation(*a, r, issues);
        } else {
            ok = false;
        }
        break;
    case SnoGroup::Actor:
        ok = d4::readActor(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::AnimSet:
        ok = d4::readAnimSet(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::Material:
        ok = d4::readMaterial(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::Particle:
        ok = d4::readParticleSystem(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::EffectGroup:
        ok = d4::readEffectGroup(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::Trail:
        ok = d4::readTrail(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::Rope:
        ok = d4::readRope(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::Physics:
        ok = d4::readPhysics(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::Light:
        ok = d4::readLight(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::HoudiniParticlesSim:
        ok = d4::readHoudiniSim(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::PlayerClass:
        ok = d4::readPlayerClass(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::Item:
        ok = d4::readItem(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::ItemType:
        ok = d4::readItemType(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::AppearanceSet:
        ok = d4::readAppearanceSet(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::Dye:
        ok = d4::readDye(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::Face:
    case SnoGroup::HairStyle:
    case SnoGroup::FacialHair:
    case SnoGroup::Jewelry:
        ok = d4::readCustomization(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::NpcComponentSet:
        ok = d4::readNpcComponentSet(game, std::move(file), &issues).has_value();
        break;
    case SnoGroup::VectorField:
        ok = d4::readVectorField(game, std::move(file), &issues).has_value();
        break;
    default:
        return false;
    }
    ++r.read;
    r.failed += !ok;
    r.withIssues += !issues.empty();
    std::set<std::string> const distinct(issues.begin(), issues.end());
    for (const std::string& text : distinct) {
        if (r.issues.size() < 50 || r.issues.count(text)) {
            ++r.issues[text];
        }
    }
    return true;
}

/// Read every listed file on the thread pool, and each through its view; the
/// file is dropped after.
SweepResult sweep(const d4::Game& game, const std::vector<const TocEntry*>& entries) {
    SweepResult out;
    std::mutex mutex;
    utils::SimpleThreadPool pool(std::max(2u, std::thread::hardware_concurrency()));
    constexpr size_t kChunk = 64;
    for (size_t begin = 0; begin < entries.size(); begin += kChunk) {
        size_t const end = std::min(entries.size(), begin + kChunk);
        pool.submit({[&, begin, end] {
            std::map<SnoGroup, GroupResult> local;
            RefMap refs;
            std::vector<i32> missing;
            for (size_t i = begin; i < end; ++i) {
                const TocEntry& e = *entries[i];
                GroupResult& r = local[e.group];
                ++r.files;
                SnoReadDiagnostics d;
                auto file = game.parseEntry(e, &d);
                if (!file) {
                    if (game.read(e)) {
                        ++r.failed;
                    } else {
                        ++r.missing;
                        missing.push_back(e.snoId);
                    }
                    continue;
                }
                if (!d.clean()) {
                    ++r.uncleanFiles;
                    if (r.unclean.size() < 20) {
                        r.unclean.push_back(e.name);
                    }
                }
                if (e.group == SnoGroup::Weather) {
                    walkValues(file->root, r);
                }
                r.diag.merge(d);
                RefMap fileRefs;
                countRefs(file->root, fileRefs);
                if (readView(game, e.group, std::make_shared<const SnoFile>(std::move(*file)), r.view)) {
                    for (const auto& [id, c] : fileRefs) {
                        RefCount& to = refs[id];
                        to.group = c.group;
                        to.count += c.count;
                    }
                }
            }
            std::lock_guard lock(mutex);
            for (auto& [g, r] : local) {
                out.groups[g].merge(r);
            }
            for (const auto& [id, c] : refs) {
                RefCount& to = out.refs[id];
                to.group = c.group;
                to.count += c.count;
            }
            out.missingIds.insert(missing.begin(), missing.end());
        }});
    }
    pool.waitIdle();
    return out;
}

/// References from the view groups' files that lead nowhere: to an id the
/// CoreTOC lacks, or to one whose meta file the storage lacks. By the
/// referenced group.
struct MissingRefs {
    u64 refs = 0, notInToc = 0, noMeta = 0;
    std::map<std::string, std::pair<u64, u64>> byGroup;
};

MissingRefs missingRefs(const d4::Game& game, const SweepResult& s) {
    MissingRefs m;
    for (const auto& [id, c] : s.refs) {
        m.refs += c.count;
        const TocEntry* e = game.find(id);
        if (!e) {
            m.notInToc += c.count;
            const char* dir = snoGroupDir(static_cast<SnoGroup>(c.group));
            m.byGroup[dir ? dir : std::to_string(c.group)].first += c.count;
        } else if (s.missingIds.count(id)) {
            m.noMeta += c.count;
            m.byGroup[snoGroupDir(e->group)].second += c.count;
        }
    }
    return m;
}

void print(const std::map<SnoGroup, GroupResult>& results) {
    std::printf("%-26s %8s %6s %6s %8s %9s %7s %9s %9s %6s %6s\n", "group", "files", "miss", "fail",
                "unclean", "poly", "maps", "arrays", "drift", "oob", "noPay");
    for (const auto& [g, r] : results) {
        const SnoReadDiagnostics& d = r.diag;
        std::printf("%-26s %8llu %6llu %6llu %8llu %9llu %7llu %9llu %9llu %6llu %6llu\n", snoGroupDir(g),
                    (unsigned long long)r.files, (unsigned long long)r.missing, (unsigned long long)r.failed,
                    (unsigned long long)r.uncleanFiles, (unsigned long long)d.polyElements,
                    (unsigned long long)d.tagMaps, (unsigned long long)d.arrayDescriptors,
                    (unsigned long long)(d.arrayDrift + d.mapDrift + d.polyDrift),
                    (unsigned long long)d.outOfBounds, (unsigned long long)d.externalWithoutPayload);
        for (const auto& [base, n] : d.baseTypeFallbacks) {
            std::printf("    fallback %s %llu\n", base.c_str(), (unsigned long long)n);
        }
        for (const auto& [t, n] : d.unknownSubtypes) {
            std::printf("    unknown subtype 0x%08x %llu\n", t, (unsigned long long)n);
        }
        if (d.tagMapsUnclosed || d.polyTablesNonzero) {
            std::printf("    unclosed maps %llu, nonzero tables %llu\n", (unsigned long long)d.tagMapsUnclosed,
                        (unsigned long long)d.polyTablesNonzero);
        }
        for (size_t i = 0; i < r.unclean.size() && i < 5; ++i) {
            std::printf("    unclean %s\n", r.unclean[i].c_str());
        }
        if (g == SnoGroup::Weather) {
            std::printf("    flags %llu (not 0/1: %llu), paths %llu (outside 0..10: %llu)\n",
                        (unsigned long long)r.flags, (unsigned long long)r.badFlags,
                        (unsigned long long)r.paths, (unsigned long long)r.badPaths);
        }
        const ViewResult& v = r.view;
        if (v.read) {
            std::printf("    view: read %llu, failed %llu, with issues %llu\n", (unsigned long long)v.read,
                        (unsigned long long)v.failed, (unsigned long long)v.withIssues);
            for (const auto& [text, n] : v.issues) {
                std::printf("      %6llu  %s\n", (unsigned long long)n, text.c_str());
            }
        }
        if (v.permutations) {
            std::printf("    permutations %llu (failed %llu), curves %llu: frames past the clip %llu, rotations "
                        "not unit %llu, not one per bone %llu, frames not rising %llu; bones sampled %llu, "
                        "not finite %llu\n",
                        (unsigned long long)v.permutations, (unsigned long long)v.permutationsFailed,
                        (unsigned long long)v.curves, (unsigned long long)v.framesPast, (unsigned long long)v.notUnit,
                        (unsigned long long)v.notPerBone, (unsigned long long)v.notRising,
                        (unsigned long long)v.samples, (unsigned long long)v.notFinite);
        }
    }
}

/// The eVBFormat census and each format's geometry checks.
void printFormats(const std::map<SnoGroup, GroupResult>& results) {
    auto it = results.find(SnoGroup::Appearance);
    if (it == results.end()) {
        return;
    }
    std::printf("%6s %8s %8s %11s %6s %6s %6s %8s %6s %6s %6s %6s %6s\n", "eVBFmt", "buffers", "subobjs", "vertices",
                "dfail", "lod0", "lodN", "baseBox", "past", "pal", "wts", "idx", "rigid");
    for (const auto& [fmt, f] : it->second.view.formats) {
        std::printf("%6d %8llu %8llu %11llu %6llu %6llu %6llu %8llu %6llu %6llu %6llu %6llu %6llu\n", fmt,
                    (unsigned long long)f.buffers, (unsigned long long)f.subObjects, (unsigned long long)f.vertices,
                    (unsigned long long)f.decodeFailed, (unsigned long long)f.lod0Bounds,
                    (unsigned long long)f.lodBounds, (unsigned long long)f.baseBoxes,
                    (unsigned long long)f.pastBaseBox, (unsigned long long)f.outsidePalette,
                    (unsigned long long)f.badWeights, (unsigned long long)f.indicesOutside, (unsigned long long)f.rigid);
    }
    if (it->second.view.badBufferRefs) {
        std::printf("    sub-objects naming a missing buffer: %llu\n", (unsigned long long)it->second.view.badBufferRefs);
    }
}

/// Every polymorphic array's elements by subtype.
void printSubtypes(const std::map<SnoGroup, GroupResult>& results) {
    for (const auto& [g, r] : results) {
        if (r.diag.subtypes.empty() || g == SnoGroup::wWiseSoundBank) {
            continue;
        }
        std::printf("subtypes in %s:\n", snoGroupDir(g));
        for (const auto& [name, n] : r.diag.subtypes) {
            std::printf("    %9llu  %s\n", (unsigned long long)n, name.c_str());
        }
    }
}

void printRefs(const MissingRefs& m) {
    std::printf("references from the view groups: %llu; to ids not in the CoreTOC %llu, to files with no meta %llu\n",
                (unsigned long long)m.refs, (unsigned long long)m.notInToc, (unsigned long long)m.noMeta);
    for (const auto& [dir, n] : m.byGroup) {
        std::printf("    %-26s not in the CoreTOC %8llu, no meta %8llu\n", dir.c_str(), (unsigned long long)n.first,
                    (unsigned long long)n.second);
    }
}

/// The checks both arms make.
void checkClean(const std::map<SnoGroup, GroupResult>& results) {
    for (SnoGroup g : kPolyGroups) {
        auto it = results.find(g);
        if (it == results.end()) {
            continue;
        }
        INFO(snoGroupDir(g));
        CHECK(it->second.diag.baseTypeFallbacks.empty());
        CHECK(it->second.diag.unknownSubtypes.empty());
    }
    if (auto w = results.find(SnoGroup::Weather); w != results.end()) {
        CHECK(w->second.badFlags == 0);
        CHECK(w->second.badPaths == 0);
        CHECK(w->second.paths > 0);
    }
    for (const auto& [g, r] : results) {
        if (g == SnoGroup::wWiseSoundBank) {
            continue;
        }
        INFO(snoGroupDir(g) << ": first unclean file " << (r.unclean.empty() ? "-" : r.unclean[0]));
        CHECK(r.diag.tagMapsUnclosed == 0);
        CHECK(r.diag.arrayDrift == 0);
        CHECK(r.diag.mapDrift == 0);
        CHECK(r.diag.polyDrift == 0);
        CHECK(r.diag.polyTablesNonzero == 0);
        CHECK(r.diag.outOfBounds == 0);
        CHECK(r.failed == 0);
    }

    // The views.
    for (const auto& [g, r] : results) {
        const ViewResult& v = r.view;
        if (!v.read) {
            continue;
        }
        INFO(snoGroupDir(g) << " view: first issue " << (v.issues.empty() ? "-" : v.issues.begin()->first));
        CHECK(v.read == r.files - r.missing - r.failed);
        CHECK(v.failed == 0);
        CHECK(v.withIssues == 0);
        CHECK(v.badBufferRefs == 0);
        for (const auto& [fmt, f] : v.formats) {
            INFO("eVBFormat " << fmt);
            CHECK(f.decodeFailed == 0);
            CHECK(f.lod0Bounds == 0);
            CHECK(f.lodBounds == 0);
            CHECK(f.outsidePalette == 0);
            CHECK(f.notRigid == 0);
            CHECK(f.badWeights == 0);
            CHECK(f.indicesOutside == 0);
        }
        CHECK(v.permutationsFailed == 0);
        CHECK(v.framesPast == 0);
        CHECK(v.notUnit == 0);
        CHECK(v.notPerBone == 0);
        CHECK(v.notFinite == 0);
    }
}

struct Opened {
    std::optional<test::d4::Install> install;
    std::optional<d4::Game> game;
};

/// The pinned install's Game, or nothing (with a warning).
const d4::Game* openPinned(Opened& o) {
    o.install = test::d4::openInstall();
    if (!o.install) {
        WARN("no Diablo IV install (set WHITEOUT_CASC_D4): MADE NO CLAIMS");
        return nullptr;
    }
    if (!o.install->pinned()) {
        WARN("Diablo IV build " << o.install->build << " is not " << test::d4::kPinnedBuild << ": MADE NO CLAIMS");
        return nullptr;
    }
    o.game = test::d4::openGame(*o.install);
    REQUIRE(o.game.has_value());
    return &*o.game;
}

} // namespace

TEST_CASE("d4 sweep: 40 files of the render groups read clean", "[sno][d4][install]") {
    Opened o;
    const d4::Game* game = openPinned(o);
    if (!game) {
        return;
    }
    const SnoGroup groups[] = {SnoGroup::Actor,    SnoGroup::Appearance, SnoGroup::EffectGroup, SnoGroup::Particle,
                               SnoGroup::Rope,     SnoGroup::Trail,      SnoGroup::Material,    SnoGroup::Weather};
    std::vector<const TocEntry*> entries;
    for (SnoGroup g : groups) {
        auto list = game->toc().entriesForGroup(g);
        for (size_t k = 0; k < 5 && !list.empty(); ++k) {
            entries.push_back(&list[k * (list.size() - 1) / 4]);
        }
    }
    REQUIRE(entries.size() == 40);
    SweepResult s = sweep(*game, entries);
    print(s.groups);
    printFormats(s.groups);
    printSubtypes(s.groups);
    // Over 40 files the missing ids are only these files' own: "no meta" undercounts.
    printRefs(missingRefs(*game, s));
    checkClean(s.groups);
    u64 read = 0;
    for (const auto& [g, r] : s.groups) {
        read += r.view.read;
    }
    CHECK(read > 0);
}

TEST_CASE("d4 sweep: every file of every group", "[.d4-sweep]") {
    Opened o;
    const d4::Game* game = openPinned(o);
    if (!game) {
        return;
    }
    std::vector<const TocEntry*> entries;
    for (SnoGroup g : allGroups(*game)) {
        for (const TocEntry& e : game->toc().entriesForGroup(g)) {
            entries.push_back(&e);
        }
    }
    auto t0 = std::chrono::steady_clock::now();
    SweepResult s = sweep(*game, entries);
    double const secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%zu files in %.0f s\n", entries.size(), secs);
    std::map<SnoGroup, GroupResult>& results = s.groups;
    print(results);
    printFormats(results);
    printSubtypes(results);
    MissingRefs const refs = missingRefs(*game, s);
    printRefs(refs);
    checkClean(results);

    // The first full run took 1345 s on 32 threads, Appearance most of it
    // (1322 s alone). Missing: CoreTOC entries the storage holds no meta for.
    u64 files = 0, missing = 0;
    for (const auto& [g, r] : results) {
        files += r.files;
        missing += r.missing;
    }
    CHECK(files == entries.size());
    CHECK(files == 886381);
    CHECK(missing == 8738);
    // The sound banks are misread (design §3.1): counted, not checked.
    const GroupResult& wsb = results[SnoGroup::wWiseSoundBank];
    CHECK(wsb.files == 33093);
    CHECK(wsb.uncleanFiles == 24623);
    CHECK(wsb.diag.arrayDrift + wsb.diag.mapDrift + wsb.diag.polyDrift == 20253);
    CHECK(wsb.diag.outOfBounds == 11538);

    // The views (P2's first full run, 1383 s). A new vertex format, or one whose
    // geometry moved, shows here first.
    const ViewResult& app = results[SnoGroup::Appearance].view;
    CHECK(app.read == 68790);
    // Every player's set appearance binds its first 190 bones to the body's,
    // by hash and in order (P8.3): those with 190 base bones match; the rest
    // (fewer base bones) are counted.
    {
        u64 players = 0, bound = 0, unbound = 0, mismatched = 0;
        for (const TocEntry& e : game->toc().entriesForGroup(SnoGroup::PlayerClass)) {
            const auto pc = game->playerClass(e.snoId);
            if (!pc) {
                continue;
            }
            for (const i32 id : {pc->actorMale, pc->actorFemale}) {
                const auto actor = id >= 0 ? game->actor(id) : std::nullopt;
                const auto body = actor ? app.rigOf.find(actor->appearance) : app.rigOf.end();
                if (body == app.rigOf.end()) {
                    continue;
                }
                ++players;
                for (const i32 setId : actor->appearanceSets) {
                    const auto set = game->appearanceSet(setId);
                    for (const i32 part : set ? set->appearances : std::vector<i32>{}) {
                        const auto it = app.rigOf.find(part);
                        if (it == app.rigOf.end()) {
                            ++unbound;
                        } else if (it->second != body->second) {
                            ++mismatched;
                        } else {
                            ++bound;
                        }
                    }
                }
            }
        }
        std::printf("player set appearances: %llu players, %llu bound, %llu unbound, %llu mismatched\n",
                    static_cast<unsigned long long>(players), static_cast<unsigned long long>(bound),
                    static_cast<unsigned long long>(unbound), static_cast<unsigned long long>(mismatched));
        CHECK(players == 16);
        CHECK(bound == 10718);
        CHECK(unbound == 114);
        CHECK(mismatched == 0);
    }
    std::map<i32, u64> buffers, past;
    u64 rigid = 0;
    for (const auto& [fmt, f] : app.formats) {
        buffers[fmt] = f.buffers;
        if (f.pastBaseBox) {
            past[fmt] = f.pastBaseBox;
        }
        rigid += f.rigid;
    }
    CHECK(buffers == std::map<i32, u64>{{4, 91612}, {6, 51347}, {12, 1},  {17, 296},  {19, 192},
                                        {27, 224},  {28, 123},  {29, 3954}, {30, 459}, {32, 124}});
    CHECK(past == std::map<i32, u64>{{4, 336}, {6, 201}, {17, 1}, {19, 4}, {28, 17}});
    CHECK(rigid == 50);
    const ViewResult& anim = results[SnoGroup::Animation].view;
    CHECK(anim.read == 46453);
    CHECK(anim.permutations == 57775);
    CHECK(anim.curves == 12396440);
    // Repeated or falling key frames in 5 clips: data the game's bracket search walks as is.
    CHECK(anim.notRising == 15);
    // P4.7: every permutation at its start, middle and end.
    CHECK(anim.samples == 19013718);
    CHECK(refs.refs == 4963498);
    CHECK(refs.notInToc == 38660);
    CHECK(refs.noMeta == 500);
}
