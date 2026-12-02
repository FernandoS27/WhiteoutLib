// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "granny_views.h"

#include <algorithm>
#include <map>
#include <set>

#include "granny_layout.h"
#include "variant_data.h"

namespace whiteout::models::d2r {

namespace {

bool equalsIgnoringCase(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
               return lower(x) == lower(y);
           });
}

struct TechniqueName {
    std::string_view name;
    Technique technique;
};

constexpr TechniqueName kTechniques[] = {
    {"StandardMaterial", Technique::Standard},
    {"StandardColor", Technique::StandardColor},
    {"StandardHair", Technique::StandardHair},
    {"AlphaThresholdMaterial", Technique::AlphaThreshold},
    {"VariantMaterial", Technique::Variant},
    {"FoliageMaterial", Technique::Foliage},
    {"GrungeMaterial", Technique::Grunge},
    {"TerrainMaterial", Technique::Terrain},
    {"GlassMaterial", Technique::Glass},
    {"DetailNormalMaterial", Technique::DetailNormal},
    {"ClutterMaterial", Technique::Clutter},
    {"LavaMaterial", Technique::Lava},
};

} // namespace

std::optional<u32> Skeleton::find(std::string_view boneName) const {
    for (u32 i = 0; i < bones.size(); ++i) {
        if (bones[i].name == boneName) {
            return i;
        }
    }
    return std::nullopt;
}

std::optional<u32> Skeleton::findIgnoringCase(std::string_view boneName) const {
    if (auto exact = find(boneName)) {
        return exact;
    }
    for (u32 i = 0; i < bones.size(); ++i) {
        if (equalsIgnoringCase(bones[i].name, boneName)) {
            return i;
        }
    }
    return std::nullopt;
}

const std::string* Material::texture(std::string_view role) const {
    for (const TextureBinding& t : textures) {
        if (t.role == role) {
            return &t.path;
        }
    }
    return nullptr;
}

std::optional<f32> Material::scalar(std::string_view scalarName) const {
    for (const auto& [n, v] : scalars) {
        if (n == scalarName) {
            return v;
        }
    }
    return std::nullopt;
}

const std::string* Material::string(std::string_view stringName) const {
    for (const auto& [n, v] : strings) {
        if (n == stringName) {
            return &v;
        }
    }
    return nullptr;
}

const char* techniqueName(Technique technique) {
    for (const TechniqueName& t : kTechniques) {
        if (t.technique == technique) {
            return t.name.data();
        }
    }
    return "Other";
}

namespace detail {
namespace L = layout;

u32 fnv1a(std::string_view text) {
    u32 h = 2166136261u;
    for (char c : text) {
        h = (h ^ static_cast<u8>(c)) * 16777619u;
    }
    return h;
}

BoneTransform readTransform(const GrannyFile& file, u64 at) {
    BoneTransform t;
    t.flags = file.get<u32>(at + L::transform::Flags);
    const u64 p = at + L::transform::Position;
    t.position = Vector3f(file.get<f32>(p), file.get<f32>(p + 4), file.get<f32>(p + 8));
    const u64 q = at + L::transform::Orientation;
    t.orientation = Quaternion(file.get<f32>(q), file.get<f32>(q + 4), file.get<f32>(q + 8), file.get<f32>(q + 12));
    for (u32 i = 0; i < 9; ++i) {
        t.scaleShear[i] = file.get<f32>(at + L::transform::ScaleShear + 4 * i);
    }
    return t;
}

bool readSkeleton(const GrannyFile& file, u64 skeleton, Skeleton& out) {
    if (skeleton == GrannyFile::kNull) {
        return false;
    }
    out.name = std::string(file.str(skeleton + L::skeleton::Name));
    const GrannyFile::Array bones = file.array(skeleton + L::skeleton::Bones);
    out.bones.resize(bones.count);
    for (u32 i = 0; i < bones.count; ++i) {
        const u64 b = bones.data + u64{i} * L::bone::Stride;
        Bone& bone = out.bones[i];
        bone.name = std::string(file.str(b + L::bone::Name));
        bone.parent = file.get<i32>(b + L::bone::Parent);
        bone.local = readTransform(file, b + L::bone::Transform);
        for (u32 k = 0; k < 16; ++k) {
            bone.inverseWorld[k] = file.get<f32>(b + L::bone::InverseWorld + 4 * k);
        }
        if (bone.parent < -1 || bone.parent >= static_cast<i32>(i)) {
            return false; // parents come before children
        }
    }
    return !file.damaged();
}

namespace {

/// The distinct objects an ArrayOfReferences holds, in order.
std::vector<u64> references(const GrannyFile& file, u64 slot) {
    std::vector<u64> out;
    const GrannyFile::Array a = file.array(slot);
    for (u32 i = 0; i < a.count; ++i) {
        const u64 at = file.ref(a.data + u64{i} * 8);
        if (at != GrannyFile::kNull && std::find(out.begin(), out.end(), at) == out.end()) {
            out.push_back(at);
        }
    }
    return out;
}

Material readMaterial(const GrannyFile& file, u64 at) {
    Material m;
    m.name = std::string(file.str(at + L::material::Name));
    const GrannyFile::Array maps = file.array(at + L::material::Maps);
    for (u32 i = 0; i < maps.count; ++i) {
        const u64 e = maps.data + u64{i} * L::material::MapStride;
        const u64 node = file.ref(e + L::material::MapMaterial);
        const u64 texture = node == GrannyFile::kNull ? GrannyFile::kNull : file.ref(node + L::material::Texture);
        const std::string_view path = texture == GrannyFile::kNull ? std::string_view{}
                                                                   : file.str(texture + L::texture::FromFileName);
        if (!path.empty()) {
            m.textures.push_back({std::string(file.str(e + L::material::MapUsage)), std::string(path)});
        }
    }
    const VariantReader extended(file, file.variant(at + L::material::ExtendedData));
    m.techniqueName = std::string(extended.string("technique"));
    m.techniqueHash = m.techniqueName.empty() ? 0 : fnv1a(m.techniqueName);
    for (const TechniqueName& t : kTechniques) {
        if (t.name == m.techniqueName) {
            m.technique = t.technique;
        }
    }
    for (const Member& member : extended.members()) {
        if (auto v = extended.scalar(member)) {
            m.scalars.emplace_back(std::string(member.name), *v);
        } else if (member.kind == MemberKind::String && member.width == 0) {
            const std::string_view text = extended.string(member.name);
            if (!text.empty()) {
                m.strings.emplace_back(std::string(member.name), std::string(text));
            }
        }
    }
    return m;
}

bool fail(std::string* error, std::string why) {
    if (error) {
        *error = std::move(why);
    }
    return false;
}

} // namespace

bool readModel(const GrannyFile& file, ModelFile& out, std::string* error) {
    const u64 root = file.rootObject();
    out.sourceName = std::string(file.str(root + L::file::FromFileName));
    const u64 artTool = file.ref(root + L::file::ArtToolInfo);
    if (artTool != GrannyFile::kNull) {
        out.unitsPerMeter = file.get<f32>(artTool + L::art_tool::UnitsPerMeter);
    }
    const VariantReader fileExtended(file, file.variant(root + L::file::ExtendedData));
    out.modelType = static_cast<u32>(fileExtended.integer("modelType").value_or(0));
    out.meshFlipbook = fileExtended.integer("isMeshFlipbook").value_or(0) != 0;

    // A `_lodN.model` holds its LOD's models and then the next LOD's again; a
    // LOD may be several models (Evil Hut's props, the Fetish Shaman's rider).
    const std::vector<u64> all = references(file, root + L::file::Models);
    if (all.empty()) {
        return fail(error, "the file has no model");
    }
    auto lodOf = [&](u64 model) {
        const VariantReader extended(file, file.variant(model + L::model::ExtendedData));
        return static_cast<u32>(extended.integer("lodLevel").value_or(0));
    };
    out.lodLevel = lodOf(all.front());
    for (u64 model : all) {
        out.lodLevel = std::min(out.lodLevel, lodOf(model));
    }
    std::vector<u64> models;
    for (u64 model : all) {
        if (lodOf(model) == out.lodLevel) {
            models.push_back(model);
        }
    }
    out.modelName = std::string(file.str(models.front() + L::model::Name));
    // The LOD's models' bones, merged by name: a prop model binds its mesh to a
    // bone only its own skeleton has.
    for (u64 model : models) {
        const u64 skeleton = file.ref(model + L::model::Skeleton);
        Skeleton part;
        if (skeleton == GrannyFile::kNull) {
            continue;
        }
        if (!readSkeleton(file, skeleton, part)) {
            return fail(error, "a model's skeleton does not read");
        }
        if (out.skeleton.bones.empty()) {
            out.skeleton = std::move(part);
            continue;
        }
        for (const Bone& bone : part.bones) {
            if (out.skeleton.find(bone.name)) {
                continue;
            }
            Bone merged = bone;
            merged.parent = -1;
            if (bone.parent >= 0) {
                if (auto p = out.skeleton.find(part.bones[static_cast<u32>(bone.parent)].name)) {
                    merged.parent = static_cast<i32>(*p);
                }
            }
            out.skeleton.bones.push_back(std::move(merged));
        }
    }

    std::vector<u64> meshes;
    for (u64 model : models) {
        const GrannyFile::Array bindings = file.array(model + L::model::MeshBindings);
        for (u32 i = 0; i < bindings.count; ++i) {
            const u64 mesh = file.ref(bindings.data + u64{i} * 8);
            if (mesh != GrannyFile::kNull && std::find(meshes.begin(), meshes.end(), mesh) == meshes.end()) {
                meshes.push_back(mesh);
            }
        }
    }

    std::map<u64, u32> materialIndex;
    for (u64 at : meshes) {
        Mesh mesh;
        mesh.name = std::string(file.str(at + L::mesh::Name));
        const u64 vertexData = file.ref(at + L::mesh::VertexData);
        if (vertexData == GrannyFile::kNull) {
            return fail(error, "mesh " + mesh.name + " has no vertices");
        }
        std::string why;
        if (!decodeVertices(file, file.variantArray(vertexData + L::vertex_data::Vertices), mesh, &why)) {
            return fail(error, "mesh " + mesh.name + ": " + why);
        }
        const u32 vertexCount = static_cast<u32>(mesh.positions.size());

        const u64 topology = file.ref(at + L::mesh::Topology);
        if (topology != GrannyFile::kNull) {
            const GrannyFile::Array i16 = file.array(topology + L::topology::Indices16);
            const GrannyFile::Array i32s = file.array(topology + L::topology::Indices);
            if (i16.count) {
                mesh.indices.resize(i16.count);
                for (u32 i = 0; i < i16.count; ++i) {
                    mesh.indices[i] = file.get<u16>(i16.data + u64{i} * 2);
                }
            } else {
                mesh.indices.resize(i32s.count);
                for (u32 i = 0; i < i32s.count; ++i) {
                    mesh.indices[i] = file.get<u32>(i32s.data + u64{i} * 4);
                }
            }
            const GrannyFile::Array groups = file.array(topology + L::topology::Groups);
            for (u32 i = 0; i < groups.count; ++i) {
                const u64 g = groups.data + u64{i} * L::topology::GroupStride;
                mesh.groups.push_back({file.get<u32>(g), file.get<u32>(g + 4), file.get<u32>(g + 8)});
            }
        }
        if (mesh.indices.size() % 3 != 0) {
            return fail(error, "mesh " + mesh.name + " has a partial triangle");
        }
        for (u32 index : mesh.indices) {
            if (index >= vertexCount) {
                return fail(error, "mesh " + mesh.name + " indexes past its vertices");
            }
        }

        const GrannyFile::Array materials = file.array(at + L::mesh::MaterialBindings);
        for (u32 i = 0; i < materials.count; ++i) {
            const u64 material = file.ref(materials.data + u64{i} * 8);
            if (material == GrannyFile::kNull) {
                mesh.materials.push_back(0);
                continue;
            }
            auto [it, added] = materialIndex.emplace(material, static_cast<u32>(out.materials.size()));
            if (added) {
                out.materials.push_back(readMaterial(file, material));
            }
            mesh.materials.push_back(it->second);
        }
        const u64 triangles = mesh.indices.size() / 3;
        for (const TriangleGroup& g : mesh.groups) {
            if (u64{g.firstTriangle} + g.triangleCount > triangles ||
                (g.material >= mesh.materials.size() && !mesh.materials.empty())) {
                return fail(error, "mesh " + mesh.name + " has a triangle group out of range");
            }
        }

        const GrannyFile::Array bones = file.array(at + L::mesh::BoneBindings);
        for (u32 i = 0; i < bones.count; ++i) {
            mesh.boneNames.emplace_back(file.str(bones.data + u64{i} * L::mesh::BoneBindingStride));
        }
        if (mesh.layout == VertexLayout::Skinned) {
            for (u32 v = 0; v < vertexCount; ++v) {
                for (u32 k = 0; k < 4; ++k) {
                    if (mesh.boneWeights[v].data[k] > 0.0f && mesh.boneIndices[v][k] >= mesh.boneNames.size()) {
                        return fail(error, "mesh " + mesh.name + " skins to a bone it does not bind");
                    }
                }
            }
        }

        const VariantReader extended(file, file.variant(at + L::mesh::ExtendedData));
        mesh.renderLayer = static_cast<u32>(extended.integer("meshRenderLayer").value_or(0));
        mesh.singleJointSkinning = extended.integer("needsSingleJointSkinning").value_or(0) != 0;
        mesh.vertexScale = extended.real("VertexScale").value_or(1.0f);
        mesh.boundsMin = extended.real3("bbMin").value_or(Vector3f(0.0f, 0.0f, 0.0f));
        mesh.boundsMax = extended.real3("bbMax").value_or(Vector3f(0.0f, 0.0f, 0.0f));
        out.meshes.push_back(std::move(mesh));
    }
    if (file.damaged()) {
        return fail(error, "the file reads out of range");
    }
    return true;
}

bool readUnitSkeleton(const GrannyFile& file, Skeleton& out, std::string* error) {
    const u64 root = file.rootObject();
    for (u64 model : references(file, root + L::file::Models)) {
        if (file.str(model + L::model::Name) == "root") {
            if (!readSkeleton(file, file.ref(model + L::model::Skeleton), out)) {
                return fail(error, "the skeleton does not read");
            }
            return true;
        }
    }
    return fail(error, "no Granny model named root");
}

bool readClips(const GrannyFile& file, std::vector<Clip>& out, std::vector<AnimationData::ClipTracks>& tracks,
               std::string* error) {
    const u64 root = file.rootObject();
    for (u64 a : references(file, root + L::file::Animations)) {
        AnimationData::ClipTracks clipTracks;
        clipTracks.animation = a;
        Clip clip;
        clip.name = std::string(file.str(a + L::animation::Name));
        clip.duration = file.get<f32>(a + L::animation::Duration);
        clip.timeStep = file.get<f32>(a + L::animation::TimeStep);
        clip.oversampling = file.get<f32>(a + L::animation::Oversampling);
        clip.defaultLoopCount = file.get<i32>(a + L::animation::DefaultLoopCount);
        clip.flags = file.get<u32>(a + L::animation::Flags);
        for (u64 group : references(file, a + L::animation::TrackGroups)) {
            const std::string_view groupName = file.str(group + L::track_group::Name);
            clip.trackGroups.emplace_back(groupName);
            if (groupName == "root" && clipTracks.rootGroup == GrannyFile::kNull) {
                clipTracks.rootGroup = group;
                clip.rootAccumulation = file.get<u32>(group + L::track_group::AccumulationFlags);
                const GrannyFile::Array transforms = file.array(group + L::track_group::TransformTracks);
                for (u32 i = 0; i < transforms.count; ++i) {
                    const u64 t = transforms.data + u64{i} * L::transform_track::Stride;
                    clipTracks.tracks.push_back({std::string(file.str(t + L::transform_track::Name)), t});
                }
            }
        }
        const VariantReader extended(file, file.variant(a + L::animation::ExtendedData));
        const auto lo = extended.real3("bbAnimMin");
        const auto hi = extended.real3("bbAnimMax");
        if (lo && hi) {
            clip.hasBounds = true;
            clip.boundsMin = *lo;
            clip.boundsMax = *hi;
        }
        out.push_back(std::move(clip));
        tracks.push_back(std::move(clipTracks));
    }
    if (file.damaged()) {
        return fail(error, "the file reads out of range");
    }
    return true;
}

namespace {

void layoutOf(const GrannyFile& file, u64 type, const std::string& path, std::map<u64, std::string>& seen,
              std::vector<std::string>& out) {
    if (type == GrannyFile::kNull) {
        return;
    }
    if (auto it = seen.find(type); it != seen.end()) {
        if (it->second != path) {
            out.push_back(path + "=>" + it->second);
        }
        return;
    }
    seen.emplace(type, path);
    std::vector<std::pair<u64, std::string>> subs;
    for (const Member& m : file.members(type)) {
        out.push_back(path + "|" + std::to_string(m.offset) + "|" + std::to_string(static_cast<i32>(m.kind)) + "|" +
                      std::string(m.name) + "|" + std::to_string(m.width));
        const bool follows = m.kind == MemberKind::Inline || m.kind == MemberKind::Reference ||
                             m.kind == MemberKind::ReferenceToArray || m.kind == MemberKind::ArrayOfReferences;
        if (follows && m.type != GrannyFile::kNull) {
            subs.emplace_back(m.type, path + "." + std::string(m.name));
        }
    }
    for (const auto& [sub, subPath] : subs) {
        layoutOf(file, sub, subPath, seen, out);
    }
}

} // namespace

std::vector<std::string> layoutLines(const GrannyFile& file) {
    std::vector<std::string> out;
    std::map<u64, std::string> seen;
    layoutOf(file, file.rootType(), "root", seen, out);
    return out;
}

namespace {

/// A layout listing: each path's members, and the paths that alias another.
struct LayoutTable {
    std::map<std::string, std::vector<std::string>, std::less<>> members;
    std::map<std::string, std::string, std::less<>> aliases;

    template <class Lines>
    explicit LayoutTable(const Lines& lines) {
        for (std::string_view line : lines) {
            if (const std::size_t arrow = line.find("=>"); arrow != std::string_view::npos) {
                aliases.emplace(std::string(line.substr(0, arrow)), std::string(line.substr(arrow + 2)));
            } else if (const std::size_t bar = line.find('|'); bar != std::string_view::npos) {
                members[std::string(line.substr(0, bar))].emplace_back(line.substr(bar + 1));
            }
        }
    }

    /// Follows aliases segment by segment: `root.Materials.Maps.Map.Maps` may be
    /// `root.Materials.Maps` in a file whose `Map` type is `Materials`.
    std::string resolve(std::string_view path) const {
        std::string current;
        std::size_t start = 0;
        while (start <= path.size()) {
            const std::size_t dot = std::min(path.find('.', start), path.size());
            std::string next = current.empty() ? std::string(path.substr(start, dot - start))
                                               : current + "." + std::string(path.substr(start, dot - start));
            for (u32 hops = 0; hops < 64; ++hops) {
                auto it = aliases.find(next);
                if (it == aliases.end()) {
                    break;
                }
                next = it->second;
            }
            current = std::move(next);
            start = dot + 1;
        }
        return current;
    }

    const std::vector<std::string>* at(std::string_view path) const {
        auto it = members.find(resolve(path));
        return it == members.end() ? nullptr : &it->second;
    }
};

} // namespace

bool sameLayout(const std::vector<std::string>& lines, std::span<const char* const> expected, std::string* where) {
    const LayoutTable file(lines);
    const LayoutTable want(expected);
    std::set<std::string> paths;
    for (const LayoutTable* t : {&file, &want}) {
        for (const auto& [p, m] : t->members) {
            paths.insert(p);
        }
        for (const auto& [p, a] : t->aliases) {
            paths.insert(p);
        }
    }
    for (const std::string& p : paths) {
        const std::vector<std::string>* a = file.at(p);
        const std::vector<std::string>* b = want.at(p);
        if (!a || !b || *a != *b) {
            if (where) {
                *where = p;
            }
            return false;
        }
    }
    return true;
}

} // namespace detail
} // namespace whiteout::models::d2r
