// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/**
 * @file m3_converter.cpp
 * @brief `.m3` <-> `Document` (design §14, §10.7, §6.2).
 *
 * ### The profile is the version
 *
 * `MODL` v30 and up is Heroes of the Storm, where the loader turns every
 * material into a `DataDrivenMaterial` and `MADD` is the load-time truth; below
 * that is StarCraft II. Both are the same *format*, which is why one converter
 * serves two profiles and the caller may override the guess — content moved
 * between the two games exists, and a version number is a strong signal, not a
 * proof.
 *
 * ### The rebase is exact
 *
 * SC2 authors in Max's basis — `-Y` forward, `+X` left — and WEM's canonical
 * space is Blizzard's `+X` forward, `+Y` left. The change of basis is
 * `(x, y, z) -> (-y, x, z)`: an axis permutation with two sign flips,
 * determinant +1. That matters twice — it is bit-exact in floating point, so a
 * round trip loses nothing, and it is a rotation rather than a mirror, so
 * winding is preserved and no index reversal is needed.
 *
 * ### Two indirections, both easy to get backwards
 *
 * A region's face values are **region-local** — indices into that region's own
 * vertex slice, not into the division's buffer. And a vertex's bone index is an
 * offset into its region's `boneLookup` window, not a bone id. Reading either as
 * global produces a model that parses, builds, and is wrong.
 */

#include "whiteout/models/m3/engine_compat.h"
#include "whiteout/models/m3/parser.h"
#include "whiteout/models/m3/physics_upgrade.h"
#include "whiteout/models/m3/vertex_encoding.h"
#include "whiteout/models/m3/writer.h"
#include "whiteout/models/wem/anim/rests.h"
#include "whiteout/models/wem/converters.h"
#include "whiteout/models/wem/game_minimum.h"
#include "whiteout/models/wem/geometry/builder.h"
#include "whiteout/models/wem/geometry/render_view.h"
#include "whiteout/models/wem/meshes/remove.h"
#include "whiteout/models/wem/nodes/presence.h"
#include "whiteout/models/wem/nodes/remove.h"
#include "whiteout/models/wem/physics/references.h"
#include "whiteout/models/wem/skinning/quantize.h"

#include "../materials/m3_core.h"
#include "../native/m3_copy.h"
#include "m3_anim.h"
#include "m3_behaviors.h"
#include "m3_emitters.h"
#include "m3_physics.h"
#include "skin_skeleton.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>

namespace whiteout {
namespace models {
namespace wem {

namespace {

constexpr ProfileId kM3Profiles[] = {ProfileId::Sc2, ProfileId::Heroes};

/// A node bag key: where its bone's `BBSC` stood in the file it came from, as
/// text -- a comma-separated list, because a few of Blizzard's Warcraft III
/// ports state one bone's record twice.
constexpr i64 kNoBillboardOrder = 0x7FFFFFFF;

/// The first `MODL` version whose loader builds `MADD` (§7.2.6).
constexpr u32 kHeroesModlVersion = 30;

/// The animId every shipped model's `MSEC` bounds channel carries.
constexpr u32 kModelBoundsAnimId = 0x001F9BD2;

/// What MODL's attachment-point and camera addon arrays hold: 5,998 of 5,998
/// shipped attachment addons and every camera one measured is 0xFFFF.
constexpr u16 kNoAddon = 0xFFFFu;

/// The two things a `PROJ` owes the game that no edit states. The game builds
/// a projector's box only from edges that are "live": played by a track, or
/// valued unlike their null (`sub_1025DDE60`), so an edge at its null never
/// draws. Every shipped null is 0; an edge that is 0 itself takes 1. And flag
/// 0x4 is the terrain bake's: on all 7,593 shipped `STBM` projectors and on
/// no other.
void SettleProjectors(m3::Model& out) {
    std::set<u32> played;
    for (const m3::SubTrackContainer& stc : out.subTrackCollections) {
        played.insert(stc.animIds.begin(), stc.animIds.end());
    }
    for (m3::Projector& p : out.projections) {
        for (m3::AnimRef<f32>* edge : {&p.boxOffsetXLeft, &p.boxOffsetXRight, &p.boxOffsetYFront, &p.boxOffsetYBack,
                                       &p.boxOffsetZBottom, &p.boxOffsetZTop}) {
            // Flags 0x2: driven, by a track here or in an `.m3a`.
            if (played.count(edge->animId) == 0 && (edge->flags & 0x2u) == 0) {
                edge->nullValue = edge->initValue == 0.0f ? 1.0f : 0.0f;
            }
        }
        const bool bake = p.materialReferenceIndex < out.materialMaps.size() &&
                          out.materialMaps[p.materialReferenceIndex].materialType == m3::MaterialType::SplatTerrainBake;
        const u32 flags = static_cast<u32>(p.flags) & ~static_cast<u32>(m3::ProjectorFlag::UnknownFlag0x4);
        p.flags = static_cast<m3::ProjectorFlag>(bake ? flags | static_cast<u32>(m3::ProjectorFlag::UnknownFlag0x4)
                                                      : flags);
    }
}

/// Reorders `MATM` so every composite follows the entries its sections name,
/// and repoints everything that indexes the map. The editor builds the map in
/// index order and resolves a section through the material it already built at
/// that index, so a section naming a later entry hands it a null material
/// (SC2Editor 5.0.16: `ACCESS_VIOLATION reading 0x78`). No shipped file does:
/// 2,519 composites over 40,036 models, each right after its sections. `toM3`
/// numbers a slot's entry by the slot and appends the sections after every
/// slot, so it runs last -- everything before it reads a map index as a slot.
void PlaceSectionsFirst(m3::Model& out) {
    const std::size_t count = out.materialMaps.size();
    std::vector<u32> order;
    order.reserve(count);
    std::vector<u8> placed(count, 0);
    const auto place = [&](u32 m) {
        if (!placed[m]) {
            placed[m] = 1;
            order.push_back(m);
        }
    };
    for (u32 m = 0; m < count; ++m) {
        const m3::MaterialMap& map = out.materialMaps[m];
        if (map.materialType == m3::MaterialType::Composite &&
            map.materialIndex < out.compositeMaterials.size()) {
            for (const m3::CompositeSection& section :
                 out.compositeMaterials[map.materialIndex].sections) {
                // A composite never nests another (0 in either corpus).
                if (section.materialIndex < count &&
                    out.materialMaps[section.materialIndex].materialType !=
                        m3::MaterialType::Composite) {
                    place(section.materialIndex);
                }
            }
        }
        place(m);
    }

    std::vector<u32> remap(count);
    bool moved = false;
    for (u32 k = 0; k < count; ++k) {
        remap[order[k]] = k;
        moved = moved || order[k] != k;
    }
    if (!moved) {
        return;
    }
    std::vector<m3::MaterialMap> maps;
    maps.reserve(count);
    for (const u32 m : order) {
        maps.push_back(out.materialMaps[m]);
    }
    out.materialMaps = std::move(maps);

    const auto repoint = [&](u32 index) { return index < count ? remap[index] : index; };
    for (m3::CompositeMaterial& composite : out.compositeMaterials) {
        for (m3::CompositeSection& section : composite.sections) {
            section.materialIndex = repoint(section.materialIndex);
        }
    }
    for (m3::MeshDivision& division : out.divisions) {
        for (m3::Batch& batch : division.batches) {
            batch.materialIndex = static_cast<u16>(repoint(batch.materialIndex));
        }
    }
    for (m3::ParticleEmitter& emitter : out.particleEmitters) {
        emitter.materialIndex = repoint(emitter.materialIndex);
    }
    for (m3::RibbonEmitter& ribbon : out.ribbonEmitters) {
        ribbon.materialIndex = repoint(ribbon.materialIndex);
    }
    for (m3::Projector& projector : out.projections) {
        projector.materialReferenceIndex = repoint(projector.materialReferenceIndex);
    }
}

/// A shipped `.m3` string carries its terminator inside the `std::string` — the
/// `Reference` count includes it — so anything comparing or storing one has to
/// drop it first.
std::string TrimNuls(std::string value) {
    while (!value.empty() && value.back() == '\0') {
        value.pop_back();
    }
    return value;
}

/// SC2's basis into WEM's canonical one. See the file comment.
Vector3f Rebase(const Vector3f& v) {
    return Vector3f{-v.y, v.x, v.z};
}

Vector3f Unrebase(const Vector3f& v) {
    return Vector3f{v.y, -v.x, v.z};
}

/// A bone's scale through the same change. The quarter turn about Z trades a
/// componentwise scale's X and Y, without a sign, so this is its own inverse.
Vector3f RebaseScale(const Vector3f& v) {
    return Vector3f{v.y, v.x, v.z};
}

/// A model-space matrix from SC2's basis into WEM's. A change of basis is a
/// conjugation, and this is the direction that agrees with `Rebase` on the
/// translation, on the rotation, **and** on the scale — which the per-component
/// route does not, since a 90 degree turn about Z swaps a non-uniform x and y.
/// Done by index and sign rather than as a product, so `-0.0` survives.
Matrix44f RebaseMatrix(const Matrix44f& m) {
    return m3_physics::RebaseConjugate(m);
}

Matrix44f UnrebaseMatrix(const Matrix44f& m) {
    return m3_physics::UnrebaseConjugate(m);
}

/// What node @p n's BONE values are: the pose the game shows where nothing
/// keys it. Each transform channel's `initValue` where it has one -- an `.m3`
/// import keeps them there, apart from the T-pose `local` -- and the rest
/// where it has none.
Transform UnkeyedLocal(const Model& model, u32 n) {
    Transform out = model.nodes.nodes[n].local;
    for (const AnimChannel& channel : model.animChannels.channels) {
        if (channel.target.kind != TrackTarget::Kind::Node || channel.target.node != n ||
            channel.target.sub != 0 || !channel.hasInitValue()) {
            continue;
        }
        const u8* bytes = channel.initValue.data();
        if (channel.target.channel == Channel::Translation && channel.valueType == geom::AttrType::F32x3) {
            std::memcpy(&out.translation, bytes, sizeof(Vector3f));
        } else if (channel.target.channel == Channel::Rotation && channel.valueType == geom::AttrType::Quat) {
            std::memcpy(&out.rotation, bytes, sizeof(Quaternion));
        } else if (channel.target.channel == Channel::Scale && channel.valueType == geom::AttrType::F32x3) {
            std::memcpy(&out.scale, bytes, sizeof(Vector3f));
        }
    }
    return out;
}

/// Whether @p m is the identity, to within what an edit leaves.
bool IsIdentityFrame(const Matrix44f& m) {
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            if (std::fabs(m.data[r][c] - (r == c ? 1.0f : 0.0f)) > 1e-6f) {
                return false;
            }
        }
    }
    return true;
}

Extent ToExtent(const m3::Extent& source) {
    Extent out;
    const Vector3f a = Rebase(source.min);
    const Vector3f b = Rebase(source.max);
    // The rebase is a rotation, so a corner can swap sides; min/max are
    // recomputed rather than mapped.
    out.minimum = Vector3f{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
    out.maximum = Vector3f{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
    out.sphereRadius = source.radius;
    return out;
}

m3::Extent FromExtent(const Extent& source) {
    m3::Extent out;
    const Vector3f a = Unrebase(source.minimum);
    const Vector3f b = Unrebase(source.maximum);
    out.min = Vector3f{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
    out.max = Vector3f{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
    out.radius = source.sphereRadius;
    if (out.radius <= 0.0f) {
        // A source that states no radius still needs one here: StarCraft II's
        // is the sphere around the box, not around the origin. Measured on 377
        // shipped bounds, every one is |(max - min) / 2| to within a thousandth
        // (the 18 that read zero have a zero box).
        const Vector3f half{(out.max.x - out.min.x) * 0.5f, (out.max.y - out.min.y) * 0.5f,
                            (out.max.z - out.min.z) * 0.5f};
        out.radius = std::sqrt(half.x * half.x + half.y * half.y + half.z * half.z);
    }
    return out;
}

/// `BONE.flags` carries nothing `NodeFlags` can say.
///
/// It looks as though it does: `InheritTranslation`, `InheritScale` and
/// `InheritRotation` read as the positive spelling of MDX's three opt-outs. But
/// StarCraft II never asks. The evaluator composes every chain unconditionally
/// and the only bits it reads out of this word are the two billboard ones,
/// which are themselves dead (`m3_model_adapter.cpp`; billboards come from
/// `BBSC`). And the three are set on **no bone at all** — 0 of 50,771 across
/// 4,000 corpus `.m3` files — so mapping their absence hands every bone of
/// every `.m3` in existence all three suppressions, in a document a
/// pivot-relative target *does* honour. That detached every bone from its
/// parent the moment a `.m3` was opened as Warcraft III.
///
/// So the word stays native: `m3FlagBits` round-trips it verbatim and no
/// `NodeFlags` bit is derived from it.
NodeFlags ToNodeFlags(m3::BoneFlag) {
    return NodeFlags::None;
}

m3::BoneFlag FromNodeFlags(NodeFlags, u32 rawFallback) {
    return static_cast<m3::BoneFlag>(rawFallback);
}

std::string SlotName(std::size_t materialMapIndex) {
    return "material_" + std::to_string(materialMapIndex);
}

/// The UV pair a region reads its vertices at (REGN v5).
struct RegionUvPair {
    f32 scale = m3::kStockUvSpan;
    f32 offset = 0.0f;
    bool stock() const {
        return scale == m3::kStockUvSpan && offset == 0.0f;
    }
};

/// One vertex of the `.m3` blob, as the parser reads it back.
///
/// The layout is not declared anywhere in the file — it is derived from
/// `MODL.vertexFlags` and hard-coded in `m3::VertexBuffer::initialize`, so this
/// is that function read backwards. Position f32x3 at 0, weights and indices as
/// raw bytes at 12 and 16, the normal as UNORM bytes at 20 with the tangent's
/// handedness in its fourth, then one i16 pair per UV layer at 1/2048 units, and
/// the tangent last in the same UNORM encoding. Each value is encoded by
/// `vertex_encoding.h`, which a renderer patching a record in place shares.
struct M3VertexEncoder {
    static constexpr std::size_t kBaseSize = 24;
    static constexpr std::size_t kMaxUvSets = 5;

    std::vector<u8> data;
    std::size_t stride = 0;
    std::size_t uvCount = 1;
    bool hasColor = false;

    M3VertexEncoder(std::size_t uvSets, bool colored) : uvCount(uvSets), hasColor(colored) {
        stride = kBaseSize + (hasColor ? 4 : 0) + uvCount * 4 + 4;
    }

    using UvPair = RegionUvPair;

    void push(const Vector3f& position, const Vector3f& normal, const Vector4f& tangent,
              const std::array<Vector2f, kMaxUvSets>& uvs, const std::array<u8, 4>& color,
              const std::array<u8, 4>& boneIndices, const std::array<u8, 4>& boneWeights, UvPair pair = {}) {
        const std::size_t base = data.size();
        data.resize(base + stride, 0);
        u8* out = data.data() + base;
        std::memcpy(out + 0, &position, sizeof(Vector3f));
        std::memcpy(out + 12, boneWeights.data(), 4);
        std::memcpy(out + 16, boneIndices.data(), 4);
        // The bitangent's handedness rides the normal's fourth byte, not the
        // tangent's -- the tangent's own is unused and shipped as 255.
        m3::EncodeNormal(out + 20, normal, tangent.w);
        std::size_t at = kBaseSize;
        if (hasColor) {
            out[at + 0] = color[2]; // The blob is BGRA; the layer is RGBA.
            out[at + 1] = color[1];
            out[at + 2] = color[0];
            out[at + 3] = color[3];
            at += 4;
        }
        for (std::size_t set = 0; set < uvCount; ++set) {
            if (pair.stock()) {
                m3::EncodeStockUv(out + at, uvs[set]);
            } else {
                m3::EncodeRegionUv(out + at, uvs[set], pair.scale, pair.offset);
            }
            at += 4;
        }
        m3::EncodeTangent(out + stride - 4, Vector3f{tangent.x, tangent.y, tangent.z});
    }
};

/// What the model's one vertex declaration holds.
///
/// It follows the meshes, not a default: an `.m3` may carry none, one or five
/// UV sets and an optional colour, and writing the one shape this converter
/// used to assume both dropped sets a material samples and invented one for a
/// model that had none. The buffer is one declaration for every mesh, so it
/// takes the widest: a count that followed the last mesh dropped the flowing
/// light Zhao Yun's spear reads from its one geoset with a second set, and
/// every later geoset had one.
struct M3Declaration {
    std::size_t uvSets = 0;
    bool color = false;
};

M3Declaration DeclarationOf(const Model& model, ProfileId profile) {
    const std::size_t maxUvSets =
        std::min<std::size_t>(Profile(profile).maxUvSets, M3VertexEncoder::kMaxUvSets);
    M3Declaration out;
    for (const Mesh& mesh : model.meshes) {
        for (std::size_t u = 0; u < maxUvSets; ++u) {
            if (mesh.attributes.has(geom::names::uv(static_cast<u32>(u)), geom::Domain::Halfedge) ||
                mesh.attributes.has(geom::names::uv(static_cast<u32>(u)), geom::Domain::Vertex)) {
                out.uvSets = std::max(out.uvSets, u + 1);
            }
        }
        out.color = out.color || mesh.attributes.has(geom::names::color(0), geom::Domain::Halfedge) ||
                    mesh.attributes.has(geom::names::color(0), geom::Domain::Vertex);
    }
    return out;
}

/// The render view a region is cut from, without its skin: every attribute the
/// record holds, which is what decides the corners that share a vertex.
geom::RenderMeshDesc RegionDesc(const M3Declaration& declaration) {
    geom::RenderMeshDesc desc;
    desc.attributes = {
        {geom::names::kPosition, utils::AttributeClass::Position, utils::AttributeEncoding::Float32,
         3, 0},
        {geom::names::kNormal, utils::AttributeClass::Normal, utils::AttributeEncoding::Float32, 3,
         0},
        {geom::names::kTangent, utils::AttributeClass::Tangent,
         utils::AttributeEncoding::Float32, 4, 0},
    };
    for (std::size_t u = 0; u < declaration.uvSets; ++u) {
        desc.attributes.push_back({geom::names::uv(static_cast<u32>(u)),
                                   utils::AttributeClass::UV,
                                   utils::AttributeEncoding::Float32, 2, 0});
    }
    if (declaration.color) {
        desc.attributes.push_back({geom::names::color(0), utils::AttributeClass::Color,
                                   utils::AttributeEncoding::UInt8, 4, 0});
    }
    return desc;
}

/// The multiply/add that turns a raw i16 UV unit into a texture coordinate.
///
/// A REGN v5 states the pair itself, in SNORM space -- so the stock 16.0 is
/// `16 / 32767`, which is the same `1 / 2048` every older region implies and
/// what makes the flat divide look right on most models. It is not right on all
/// of them: shipped Heroes regions carry scales from 0.26 to 17, and reading one
/// at 1/2048 puts a body authored for [0,1] anywhere in [-16, 16]. The renderer
/// has always done this (`m3_surface_table.cpp`); the converter had not, and the
/// export only looked correct because a clamped sampler hid it.
Vector2f UvDecodeFor(const m3::Region& region) {
    if (region.getVersion() >= 5 && region.uvScale > 0.0f) {
        return Vector2f{region.uvScale / 32767.0f, region.uvOffset};
    }
    return Vector2f{1.0f / 2048.0f, 0.0f};
}

/// A record kept whole beside the node it rides (S1.5), with the version it
/// was read at.
template <class Mirror, class Record>
Mirror MirrorOf(const Record& record) {
    Mirror mirror;
    CopyToNative(record, mirror);
    mirror.sourceVersion = static_cast<u32>(std::max(record.getVersion(), 0));
    return mirror;
}

/// The record a mirror holds, at the version it was read at.
template <class Record, class Mirror>
Record RecordOf(const Mirror& mirror) {
    Record record;
    CopyFromNative(mirror, record);
    record.setVersion(static_cast<i32>(mirror.sourceVersion));
    return record;
}

/// As `RecordOf`, for a kind no shipped file holds at v0 (`LITE` is v7 on all
/// 783 sampled, `SSGS` v1 on all 1,009): a mirror stating 0 is one the editor
/// made, and goes out at the writer's current version, not as a v0 chunk.
template <class Record, class Mirror>
Record MadeRecordOf(const Mirror& mirror) {
    if (mirror.sourceVersion != 0) {
        return RecordOf<Record>(mirror);
    }
    Record record;
    CopyFromNative(mirror, record);
    return record;
}

/// A hit test (`SSGS`) as the collision-shape node it imports as, at identity
/// under its bone: the shape's own frame stays in the record.
Node HitTestNode(const m3::HitTestShape& shape, Sc2HitTest role, u32 boneCount, std::string name) {
    Node node;
    node.name = std::move(name);
    node.kind = NodeKind::CollisionShape;
    node.resetPayloadForKind();
    node.parent = shape.boneIndex < boneCount ? shape.boneIndex : kInvalidNode;
    CollisionShapeDesc& desc = std::get<CollisionPayload>(node.payload).shape;
    switch (shape.shapeType) {
    case m3::HitTestShapeType::Box:
        desc.kind = CollisionShapeKind::Box;
        break;
    case m3::HitTestShapeType::Capsule:
        desc.kind = CollisionShapeKind::Capsule;
        break;
    case m3::HitTestShapeType::Cylinder:
        desc.kind = CollisionShapeKind::Cylinder;
        break;
    case m3::HitTestShapeType::Mesh:
        desc.kind = CollisionShapeKind::Hull;
        break;
    default:
        desc.kind = CollisionShapeKind::Sphere;
        break;
    }
    desc.sphere.radius = shape.sizeX;
    desc.height = shape.sizeY;
    desc.box.minimum = Vector3f{-shape.sizeY, -shape.sizeX, -shape.sizeZ};
    desc.box.maximum = Vector3f{shape.sizeY, shape.sizeX, shape.sizeZ};
    desc.hitTest = role;
    desc.sc2 = MirrorOf<native::M3HitTest>(shape);
    return node;
}

/// The local that `Compose(parent, local)` takes to @p world: the tree composes
/// TRS by TRS, which a matrix quotient does not match under a parent scaled
/// unevenly.
Transform RestUnder(const Transform& parent, const Transform& world) {
    const Quaternion undo = parent.rotation.inverse();
    const auto over = [](f32 v, f32 s) { return s != 0.0f ? v / s : 0.0f; };
    const Vector3f moved = undo.rotate_vector(world.translation - parent.translation);
    Transform local;
    local.translation = Vector3f{over(moved.x, parent.scale.x), over(moved.y, parent.scale.y),
                                 over(moved.z, parent.scale.z)};
    local.rotation = undo * world.rotation;
    local.scale = Vector3f{over(world.scale.x, parent.scale.x), over(world.scale.y, parent.scale.y),
                           over(world.scale.z, parent.scale.z)};
    return local;
}

NodeTree ImportNodes(const m3::Model& source) {
    NodeTree tree;

    // `IREF` is the one pose M3 carries: the inverse model-space bind pose, one
    // matrix per bone. Stored AS a matrix, because 23 of 250 corpus models hold
    // shear in it that no TRS reproduces -- see `PoseStorage`.
    PoseSchema schema;
    schema.name = "iref";
    schema.space = PoseSpace::Model;
    schema.inverse = true;
    schema.storage = PoseStorage::Matrix;
    tree.poseSchema.push_back(schema);
    tree.authoritativePose = 0;
    tree.rig = RigConvention::ExplicitBind;

    for (std::size_t b = 0; b < source.bones.size(); ++b) {
        const m3::Bone& bone = source.bones[b];
        Node node;
        node.name = TrimNuls(bone.name);
        node.kind = NodeKind::Bone;
        node.resetPayloadForKind();
        node.flags = ToNodeFlags(bone.flags);
        node.parent = bone.parentIndex == 0xFFFFu ? kInvalidNode : bone.parentIndex;
        node.native.set("m3FlagBits", static_cast<i64>(static_cast<u32>(bone.flags)));

        // The BONE values, in the source's own parent-relative terms --
        // rebased, because a translation is a vector in the basis being
        // changed: the pose the game shows where nothing keys the bone.
        Transform init;
        init.translation = Rebase(bone.position.initValue);
        const Quaternion& rotation = bone.rotation.initValue;
        // The same change of basis applied to a quaternion's vector part; the
        // scalar is invariant under a rotation of the frame.
        init.rotation = Quaternion{-rotation.y, rotation.x, rotation.z, rotation.w};
        init.scale = RebaseScale(bone.scale.initValue);

        // The bind is IREF itself. The rest is the T-pose it states, which is
        // the pose the mesh is stored in, so every skin matrix at rest is the
        // identity. The BONE values are not that pose (up to 2.2 units off on
        // `Marine.m3`, 43.8 on `DarkTemplar_00.m3`); every shipped bone keeps
        // them as its channels' `initValue`, which `toM3` writes back. A bone
        // past the end of IREF gets identity, which is what the renderer would
        // have bound anyway, and rests at its BONE values.
        const bool bound = b < source.initialReference.size();
        const Matrix44f iref = bound ? RebaseMatrix(source.initialReference[b].matrix) : Matrix44f::identity();
        node.local = bound ? RestUnder(node.parent < b ? tree.worldBind(node.parent) : Transform::identity(),
                                       FromMatrix(Matrix44f::inverse(iref)))
                           : init;
        // A value with no animId has no channel to hold it, and the game
        // shows it in every clip: that part of the rest is the BONE's. A baked
        // effect plane rests scaled or turned off its bind this way.
        if (bound) {
            if (!bone.position.isAnimated()) {
                node.local.translation = init.translation;
            }
            if (!bone.rotation.isAnimated()) {
                node.local.rotation = init.rotation;
            }
            if (!bone.scale.isAnimated()) {
                node.local.scale = init.scale;
            }
        }
        node.poseMatrices.push_back(iref);
        // Derived, and never read back: it is what a TRS-only consumer gets.
        node.poses.push_back(FromMatrix(iref));
        tree.add(std::move(node));
    }

    const u32 boneCount = tree.size();

    // A `BBSC` is its bone's billboard (EDIT_MODE_SC2_PROFILE_PLAN.md S1.3):
    // kept whole, with the shared flags it means.
    constexpr NodeFlags kBillboardFlags = NodeFlags::Billboarded | NodeFlags::BillboardLockX |
                                          NodeFlags::BillboardLockY | NodeFlags::BillboardLockZ;
    for (std::size_t r = 0; r < source.billboardBehaviors.size(); ++r) {
        const m3::BillboardBehavior& record = source.billboardBehaviors[r];
        if (record.boneIndex >= boneCount) {
            continue;
        }
        Node& node = tree.nodes[record.boneIndex];
        Sc2Billboard billboard;
        billboard.type = record.billboardType;
        billboard.cameraLookAt = record.cameraLookAt != 0;
        billboard.up = record.up;
        billboard.forward = record.forward;
        billboard.dependents = record.dependents;
        // The file's order, which is the authoring order and not the bones'.
        billboard.place = static_cast<u32>(r);
        if (node.sc2Billboards.empty()) {
            node.flags = (node.flags & ~kBillboardFlags) | Sc2BillboardFlags(record.billboardType);
        }
        node.sc2Billboards.push_back(std::move(billboard));
    }

    for (const m3::AttachmentPoint& point : source.attachmentPoints) {
        Node node;
        node.name = TrimNuls(point.name);
        node.kind = NodeKind::Attachment;
        node.resetPayloadForKind();
        node.parent = point.boneIndex < boneCount ? point.boneIndex : kInvalidNode;
        tree.add(std::move(node));
    }
    // An attachment volume rides the point on its bone (S1.0: every shipped
    // one names the bone of the point it belongs to, three times over).
    for (std::size_t v = 0; v < source.attachmentVolumes.size(); ++v) {
        const m3::AttachmentVolume& volume = source.attachmentVolumes[v];
        for (u32 a = boneCount; a < tree.size(); ++a) {
            if (tree.nodes[a].parent == volume.boneIndex) {
                auto& payload = std::get<AttachmentPayload>(tree.nodes[a].payload);
                payload.sc2Volumes.push_back(MirrorOf<native::M3AttachmentVolume>(volume));
                const u32 low = v < source.attachmentVolumesAddon0.size() ? source.attachmentVolumesAddon0[v] : 0u;
                const u32 high = v < source.attachmentVolumesAddon1.size() ? source.attachmentVolumesAddon1[v] : 0u;
                payload.sc2VolumeAddons.push_back(low | (high << 16));
                break;
            }
        }
    }
    // A shadow box rides its bone.
    for (const m3::ShadowBox& box : source.shadowBoxes) {
        if (box.boneIndex < boneCount) {
            tree.nodes[box.boneIndex].sc2ShadowBox = MirrorOf<native::M3ShadowBox>(box);
        }
    }

    for (std::size_t l = 0; l < source.lights.size(); ++l) {
        const m3::Light& light = source.lights[l];
        Node node;
        node.name = "light_" + std::to_string(l);
        node.kind = NodeKind::Light;
        node.resetPayloadForKind();
        node.parent = light.boneIndex < boneCount ? light.boneIndex : kInvalidNode;
        auto& payload = std::get<LightPayload>(node.payload);
        switch (light.lightType) {
        case m3::LightType::Spot:
            payload.kind = LightKind::Spot;
            break;
        case m3::LightType::Directional:
            payload.kind = LightKind::Directional;
            break;
        default:
            payload.kind = LightKind::Omni;
            break;
        }
        payload.color = light.diffuseColor.initValue;
        payload.intensity = light.intensityMultiplier.initValue;
        payload.attenuationStart = light.attenuationStart.initValue;
        payload.attenuationEnd = light.attenuationEnd;
        payload.hotSpot = light.hotSpot.initValue;
        payload.falloff = light.falloff.initValue;
        payload.sc2 = MirrorOf<native::M3Light>(light);
        node.native.set("m3LightFlags", static_cast<i64>(static_cast<u32>(light.flags)));
        tree.add(std::move(node));
    }

    for (const m3::Camera& camera : source.cameras) {
        Node node;
        node.name = TrimNuls(camera.name);
        node.kind = NodeKind::Camera;
        node.resetPayloadForKind();
        node.parent = camera.boneIndex < boneCount ? camera.boneIndex : kInvalidNode;
        auto& payload = std::get<CameraPayload>(node.payload);
        payload.fov = camera.fieldOfView.initValue;
        payload.nearClip = camera.nearClip.initValue;
        payload.farClip = camera.farClip.initValue;
        payload.sc2 = MirrorOf<native::M3Camera>(camera);
        tree.add(std::move(node));
    }

    // The emitter systems (§10.9), whole: each record a node under the bone it
    // names, at identity, since the placement is the bone's. A `PARC` is an
    // emission point of its source's system and imports as a node of the same
    // kind naming the source; copies follow every `PAR_`, each in its
    // `copyIndices` order, which is the slot order the engine numbers them in.
    // `m3_anim::NodeBases` states the same order.
    const m3_anim::NodeBases bases = m3_anim::NodeBases::Of(source);
    m3_emitters::ImportLinks links;
    links.boneCount = boneCount;
    links.particleBase = bases.particle;
    links.particleCount = static_cast<u32>(source.particleEmitters.size());
    links.ribbonBase = bases.ribbon;
    links.ribbonCount = static_cast<u32>(source.ribbonEmitters.size());
    links.projectorBase = bases.projector;
    links.projectorCount = static_cast<u32>(source.projections.size());

    for (std::size_t p = 0; p < source.particleEmitters.size(); ++p) {
        const m3::ParticleEmitter& emitter = source.particleEmitters[p];
        Node node;
        node.name = "particle_" + std::to_string(p);
        node.kind = NodeKind::Sc2ParticleEmitter;
        node.parent = links.bone(emitter.boneIndex);
        node.payload = m3_emitters::ImportParticle(emitter, links);
        tree.add(std::move(node));
    }
    for (std::size_t p = 0; p < source.particleEmitters.size(); ++p) {
        u32 slot = 0;
        for (const u32 copy : source.particleEmitters[p].copyIndices) {
            if (copy >= source.particleEmitterCopies.size()) {
                continue;
            }
            const m3::ParticleEmitterCopy& record = source.particleEmitterCopies[copy];
            Node node;
            node.name = "particle_" + std::to_string(p) + "_copy_" + std::to_string(++slot);
            node.kind = NodeKind::Sc2ParticleEmitter;
            node.parent = links.bone(record.boneIndex);
            node.payload = m3_emitters::ImportCopy(record, bases.particle + static_cast<u32>(p));
            tree.add(std::move(node));
        }
    }

    for (std::size_t r = 0; r < source.ribbonEmitters.size(); ++r) {
        const m3::RibbonEmitter& ribbon = source.ribbonEmitters[r];
        Node node;
        node.name = "ribbon_" + std::to_string(r);
        node.kind = NodeKind::Sc2RibbonEmitter;
        node.parent = links.bone(ribbon.boneIndex);
        node.payload = m3_emitters::ImportRibbon(ribbon, links);
        tree.add(std::move(node));
    }

    // Force fields and vertex warps (WEM_PHYSICS_DESIGN.md §3.8), placed as the
    // emitters are: under the bone they name, at identity.
    for (std::size_t f = 0; f < source.forces.size(); ++f) {
        const m3::Force& force = source.forces[f];
        Node node;
        node.name = "force_" + std::to_string(f);
        node.kind = NodeKind::ForceField;
        node.parent = links.bone(force.boneIndex);
        node.payload = m3_physics::ImportForce(force);
        tree.add(std::move(node));
    }
    for (std::size_t w = 0; w < source.warps.size(); ++w) {
        const m3::Warp& warp = source.warps[w];
        Node node;
        node.name = "warp_" + std::to_string(w);
        node.kind = NodeKind::VertexWarp;
        node.parent = links.bone(warp.boneIndex);
        node.payload = m3_physics::ImportWarp(warp);
        tree.add(std::move(node));
    }

    // The hit tests (`SSGS`), last, so no channel target before them moves:
    // the model's tight one, then its fuzzy ones.
    tree.add(HitTestNode(source.tightHitTestObject, Sc2HitTest::Tight, boneCount, "hit_test"));
    for (std::size_t h = 0; h < source.fuzzyHitTestObjects.size(); ++h) {
        tree.add(HitTestNode(source.fuzzyHitTestObjects[h], Sc2HitTest::Fuzzy, boneCount,
                             "hit_test_fuzzy_" + std::to_string(h)));
    }
    // The projectors, after them: a node each under the bone it casts from,
    // its record kept whole. A material map index is the slot the import made.
    for (std::size_t p = 0; p < source.projections.size(); ++p) {
        const m3::Projector& record = source.projections[p];
        Node node;
        node.name = "projector_" + std::to_string(p);
        node.kind = NodeKind::Projector;
        node.resetPayloadForKind();
        node.parent = record.bone < boneCount ? record.bone : kInvalidNode;
        auto& payload = std::get<ProjectorPayload>(node.payload);
        payload.record = MirrorOf<native::M3Projector>(record);
        payload.materialSlot = record.materialReferenceIndex;
        tree.add(std::move(node));
    }

    return tree;
}

/// One mesh a division becomes: its regions in file order, and whether each
/// keeps a section of its own (`M3ImportOptions::splitByMaterial`).
struct DivisionPart {
    std::vector<u32> regions;
    bool sectionEach = true;
};

/// The whole division as one mesh, a section per region: the file's shape.
std::vector<DivisionPart> WholeDivision(const m3::MeshDivision& division) {
    DivisionPart part;
    for (u32 r = 0; r < division.regions.size(); ++r) {
        part.regions.push_back(r);
    }
    return {std::move(part)};
}

/// The division as one mesh per material and gate, in the order each one's
/// first region stands. Regions share a mesh when their batch draws the same
/// material under the same gate bone, their flags agree and the same mesh
/// emitters name them -- so an emitter still emits from the surface it did.
/// The cloth regions share one mesh, a section each: a cage and the regions it
/// drives are one vertex space.
std::vector<DivisionPart> SplitDivision(const m3::Model& source, std::size_t d,
                                        const std::vector<u32>& batchOfRegion) {
    const m3::MeshDivision& division = source.divisions[d];
    // A `PAR_` names regions of the division the game draws, which is the first.
    std::vector<std::vector<u32>> emitters(division.regions.size());
    if (d == 0) {
        for (u32 p = 0; p < source.particleEmitters.size(); ++p) {
            for (const u32 r : source.particleEmitters[p].shapeRegions) {
                if (r < emitters.size() && (emitters[r].empty() || emitters[r].back() != p)) {
                    emitters[r].push_back(p);
                }
            }
        }
    }
    using Key = std::tuple<bool, u32, u32, u32, std::vector<u32>>;
    std::map<Key, u32> partOf;
    std::vector<DivisionPart> parts;
    for (u32 r = 0; r < division.regions.size(); ++r) {
        const m3::Region& region = division.regions[r];
        const bool cloth = hasFlag(region.flags, m3::RegionFlag::ClothSimulated) ||
                           hasFlag(region.flags, m3::RegionFlag::ClothInfluenced);
        const u32 batch = batchOfRegion[r];
        const m3::Batch* drawn = batch != kInvalidIndex ? &division.batches[batch] : nullptr;
        Key key = cloth ? Key{true, 0u, 0u, 0u, {}}
                        : Key{false, drawn ? static_cast<u32>(drawn->materialIndex) : kInvalidIndex,
                              drawn ? static_cast<u32>(drawn->boneCount) : kInvalidIndex,
                              static_cast<u32>(region.flags), emitters[r]};
        const auto [at, fresh] = partOf.emplace(std::move(key), static_cast<u32>(parts.size()));
        if (fresh) {
            parts.push_back(DivisionPart{{}, cloth});
        }
        parts[at->second].regions.push_back(r);
    }
    if (parts.empty()) {
        parts.emplace_back();
    }
    return parts;
}

bool IsIdentityLocal(const Transform& local) {
    constexpr f32 e = 1e-6f;
    const Vector3f& t = local.translation;
    const Quaternion& r = local.rotation;
    const Vector3f& s = local.scale;
    return std::fabs(t.x) < e && std::fabs(t.y) < e && std::fabs(t.z) < e && std::fabs(r.x) < e &&
           std::fabs(r.y) < e && std::fabs(r.z) < e && std::fabs(std::fabs(r.w) - 1.0f) < e &&
           std::fabs(s.x - 1.0f) < e && std::fabs(s.y - 1.0f) < e && std::fabs(s.z - 1.0f) < e;
}

/// The kinds `ImportNodes` hangs under a bone at identity, which may take that
/// bone's place.
bool FoldsIntoBone(NodeKind kind) {
    switch (kind) {
    case NodeKind::Attachment:
    case NodeKind::Light:
    case NodeKind::Camera:
    case NodeKind::Sc2ParticleEmitter:
    case NodeKind::Sc2RibbonEmitter:
    case NodeKind::ForceField:
    case NodeKind::VertexWarp:
    case NodeKind::CollisionShape:
    case NodeKind::Projector:
        return true;
    default:
        return false;
    }
}

/// `M3ImportOptions::foldRecordBones` on model @p modelIndex: each record that
/// is its bone's only child becomes the bone, in the bone's place, so every
/// bone keeps its index -- an `.m3a` merged later names bones by it. The record
/// keeps its kind and payload; an attachment and a camera keep the name the
/// game finds them by, the rest take the bone's over the import's numbered
/// one. Returns how many folded.
/// What keeps each of @p model's bones a bone: anything but its own keys, its
/// bounds and the events it fires -- it skins, roots a region, gates a draw, or
/// carries a stage or physics.
std::vector<u8> HeldBones(const Model& model) {
    const u32 count = model.nodes.size();
    std::vector<u8> held(count, 0);
    ForEachNodeReference(model.nodes, std::span<const Mesh>(model.meshes), &model.animChannels, &model.poseStages,
                         &model.physics, std::span<const Clip>(),
                         [&](NodeReference row, const u32& node, u32, u32) {
                             switch (row) {
                             case NodeReference::Channel:
                             case NodeReference::MeshBounds:
                             case NodeReference::NodeLink:
                             case NodeReference::ClipEvent:
                             case NodeReference::ClipWorldCentre:
                                 return;
                             default:
                                 if (node < count) {
                                     held[node] = 1;
                                 }
                             }
                         });
    return held;
}

u32 FoldRecordBones(Document& document, u32 modelIndex, Diagnostics& out) {
    Model& model = document.models[modelIndex];
    NodeTree& tree = model.nodes;
    const u32 count = tree.size();
    std::vector<u32> children(count, 0);
    for (const Node& node : tree.nodes) {
        if (node.parent < count) {
            ++children[node.parent];
        }
    }
    // The record takes the bone's keys, bounds and events over with it.
    const std::vector<u8> held = HeldBones(model);
    std::vector<std::vector<std::pair<Channel, u32>>> keyed(count);
    for (const AnimChannel& channel : model.animChannels.channels) {
        if (channel.target.kind == TrackTarget::Kind::Node && channel.target.node < count) {
            keyed[channel.target.node].emplace_back(channel.target.channel, channel.target.sub);
        }
    }

    std::vector<u32> into(count, kInvalidNode);
    u32 folded = 0;
    for (u32 n = 0; n < count; ++n) {
        const Node& record = tree.nodes[n];
        const u32 p = record.parent;
        if (!FoldsIntoBone(record.kind) || p >= count || children[p] != 1 || children[n] != 0 ||
            held[p] != 0 || tree.nodes[p].kind != NodeKind::Bone || !IsIdentityLocal(record.local)) {
            continue;
        }
        const bool clash = std::any_of(keyed[n].begin(), keyed[n].end(), [&](const auto& own) {
            return std::find(keyed[p].begin(), keyed[p].end(), own) != keyed[p].end();
        });
        if (!clash) {
            into[n] = p;
            ++folded;
        }
    }
    if (folded == 0) {
        return 0;
    }
    // Where every record stood, which is the order the export writes them in.
    for (u32 n = 0; n < count; ++n) {
        if (tree.nodes[n].kind != NodeKind::Bone) {
            tree.nodes[n].native.set(kNodeM3Place, n);
        }
    }
    for (u32 n = 0; n < count; ++n) {
        if (into[n] == kInvalidNode) {
            continue;
        }
        Node& record = tree.nodes[n];
        Node& bone = tree.nodes[into[n]];
        if (record.kind == NodeKind::Attachment || record.kind == NodeKind::Camera) {
            if (record.name != bone.name) {
                bone.native.setText(kNodeM3BoneName, bone.name);
            }
            bone.name = record.name;
        }
        bone.kind = record.kind;
        bone.payload = std::move(record.payload);
        bone.flags = bone.flags | record.flags;
        bone.display = record.display;
        bone.native.set(kNodeM3Bone, 1);
        for (const NativeBag::Entry& entry : record.native.entries) {
            bone.native.set(entry.name, entry.value);
            if (!entry.text.empty()) {
                bone.native.setText(entry.name, entry.text);
            }
        }
    }

    std::vector<u32> remap(count, kInvalidNode);
    u32 next = 0;
    for (u32 n = 0; n < count; ++n) {
        if (into[n] == kInvalidNode) {
            remap[n] = next++;
        }
    }
    for (u32 n = 0; n < count; ++n) {
        if (into[n] != kInvalidNode) {
            remap[n] = remap[into[n]];
        }
    }
    std::vector<Node> kept;
    kept.reserve(next);
    for (u32 n = 0; n < count; ++n) {
        if (into[n] != kInvalidNode) {
            continue;
        }
        Node node = std::move(tree.nodes[n]);
        node.parent = node.parent < count ? remap[node.parent] : kInvalidNode;
        kept.push_back(std::move(node));
    }
    tree.nodes = std::move(kept);
    tree.invalidateHierarchy();
    NodeReferencers referencers;
    referencers.meshes = model.meshes;
    referencers.channels = &model.animChannels;
    referencers.stages = &model.poseStages;
    referencers.physics = &model.physics;
    referencers.poses = &model.poses;
    RemapNodeReferencers(tree, remap, referencers, out);
    for (Clip& clip : document.clips) {
        if (clip.model == modelIndex) {
            RemapClipNodes(clip, remap);
        }
    }
    return folded;
}

/// `M3ImportOptions::foldRecordBones`' event half on model @p modelIndex: a
/// leaf bone named `Evt_<event>[ ...]` that fires that event alone, with one
/// option, becomes an event object -- what every shipped event bone is. It
/// keeps its place, its keys and its bone (`kNodeM3Bone`); a bone that skins or
/// carries anything else stays a bone. Returns how many became events.
u32 EventBones(Document& document, u32 modelIndex) {
    Model& model = document.models[modelIndex];
    NodeTree& tree = model.nodes;
    const u32 count = tree.size();
    std::vector<u32> children(count, 0);
    for (const Node& node : tree.nodes) {
        if (node.parent < count) {
            ++children[node.parent];
        }
    }
    const std::vector<u8> held = HeldBones(model);
    u32 made = 0;
    for (u32 n = 0; n < count; ++n) {
        Node& node = tree.nodes[n];
        const std::string fired = node.name.substr(0, node.name.find(' '));
        if (node.kind != NodeKind::Bone || children[n] != 0 || held[n] != 0 || fired.size() <= 4 ||
            fired.compare(0, 4, "Evt_") != 0 || fired == "Evt_SeqEnd") {
            continue;
        }
        // What its keys fire, which an `.m3a` may bring later instead, and
        // whether they all sit at the origin.
        bool agrees = true;
        bool atOrigin = true;
        const ClipEvent* first = nullptr;
        for (const Clip& clip : document.clips) {
            for (const ClipEvent& event : clip.events) {
                if (clip.model != modelIndex || event.node != n) {
                    continue;
                }
                first = first != nullptr ? first : &event;
                agrees = agrees && event.name == fired && event.option == first->option;
                atOrigin = atOrigin && IsIdentityFrame(event.transform);
            }
        }
        if (!agrees) {
            continue;
        }
        EventPayload payload;
        payload.sc2Event = fired;
        payload.sc2Option = first != nullptr ? first->option : std::string();
        node.kind = NodeKind::Event;
        node.payload = std::move(payload);
        node.native.set(kNodeM3Bone, 1);
        if (first != nullptr && atOrigin) {
            node.native.set(kNodeM3EventAtOrigin, 1);
        }
        ++made;
    }
    return made;
}

} // namespace

ProfileId M3Converter::ProfileForVersion(u32 modelVersion) {
    return modelVersion >= kHeroesModlVersion ? ProfileId::Heroes : ProfileId::Sc2;
}

u32 M3Converter::ExportVersionFor(ProfileId profile) {
    return profile == ProfileId::Heroes ? kHeroesModlVersion : static_cast<u32>(m3::SC2_MAX_MODEL_VERSION);
}

M3ExportMap M3ExportMapOf(const Document& document, ProfileId profile) {
    M3ExportMap map;
    (void)M3Converter{}.toM3(document, profile, 0, {}, &map);
    return map;
}

Vector3f M3VertexBasis(const Vector3f& v) {
    return Unrebase(v);
}

geom::RenderMeshDesc M3RegionRenderDesc(const Model& model, ProfileId profile) {
    return RegionDesc(DeclarationOf(model, profile));
}

// ============================================================================
// fromM3
// ============================================================================

Result<Document> M3Converter::fromM3(const m3::Model& source, ProfileId profileOverride,
                                     const M3ImportOptions& options) const {
    Result<Document> result;
    Diagnostics& diagnostics = result.diagnostics;

    const u32 modelVersion =
        source.getVersion() < 0 ? kHeroesModlVersion : static_cast<u32>(source.getVersion());
    const ProfileId profile =
        profileOverride == ProfileId::Count ? ProfileForVersion(modelVersion) : profileOverride;

    Document document;
    document.name = TrimNuls(source.name);
    document.bounds = ToExtent(source.bounds);
    document.space = CoordSpace::Blizzard;
    document.declare(profile);
    document.defaultProfile = profile;

    Model model;
    model.name = document.name;
    model.bounds = document.bounds;
    model.nodes = ImportNodes(source);

    // --- materials ----------------------------------------------------------
    //
    // A region names a `MaterialMap` entry, so the slot list is index-aligned
    // with `materialMaps` and a batch's `materialIndex` is the slot directly.
    m3_core::Context context;
    context.modelVersion = modelVersion;
    context.internUnknownPaths = true;

    ProfileMaterialSet set;
    set.profile = profile;
    set.looks.looks.push_back(Look{});
    // The `MODL` tail is profile-scoped (§6.3) -- it describes how this game
    // reads the model, not the geometry both games would share.
    set.native.set("modelVersion", static_cast<i64>(modelVersion));
    set.native.set("modelFlags", static_cast<i64>(static_cast<u32>(source.flags)));
    // The vertex declaration, kept whole. Only its UV and colour bits describe
    // the layout this reader understands; the rest tell the engine how to bind
    // the buffer, and an export that rebuilt the word from what it could name
    // would quietly re-declare every model as the one shape it knows.
    set.native.set("vertexFlags", static_cast<i64>(static_cast<u32>(source.vertices.flags)));
    // The 30 shipped models with no geometry and no `MSEC` (the story-mode
    // cameras): the export writes their empty division as the game does.
    if (!source.divisions.empty() &&
        std::all_of(source.divisions.begin(), source.divisions.end(),
                    [](const m3::MeshDivision& d) { return d.regions.empty() && d.msec.empty(); })) {
        set.native.set("m3NoMeshBounds", 1);
    }
    for (std::size_t m = 0; m < source.materialMaps.size(); ++m) {
        model.materialSlots.push_back(SlotName(m));
    }
    set.resizeBindings(model.materialSlots.size());
    std::vector<std::vector<u32>> layerOrdinals(source.materialMaps.size());
    for (std::size_t m = 0; m < source.materialMaps.size(); ++m) {
        Material material = m3_core::ImportMaterial(source, source.materialMaps[m], profile,
                                                    context, diagnostics, &layerOrdinals[m]);
        material.name = TrimNuls(material.name);
        if (material.name.empty()) {
            material.name = SlotName(m);
        }
        set.slotBindings[m].byLook[0] = static_cast<u32>(set.materials.size());
        set.materials.push_back(std::move(material));
    }

    // The texture table is whatever the materials interned, in first-use order.
    for (const auto& [path, index] : context.texturesByPath) {
        if (index != document.textures.size()) {
            diagnostics.warn(DiagCode::TextureUnresolved,
                             "texture table went out of order interning " + path);
        }
        TextureRef ref;
        ref.path = path;
        ref.key = TexturePath{path};
        document.textures.push_back(std::move(ref));
    }

    // --- geometry -----------------------------------------------------------
    const std::vector<Vector3f> positions = source.vertices.getPositions();
    const std::vector<Vector3f> normals = source.vertices.getNormals();
    // The `.m3` tangent is three UNORM bytes at the end of the vertex; its `w`
    // is the bitangent handedness, which lives in the normal's fourth byte.
    // Nothing recomputes it as well as the file states it -- a rebuilt tangent
    // frame disagrees with the one the artist's normal map was baked against.
    const std::vector<Vector4f> tangents = source.vertices.getTangents();
    const std::vector<m3::ColorBGRA> colors = source.vertices.getColors();
    const std::size_t uvCount = source.vertices.UVsNum();
    // RAW i16 units, because the coordinate is not a property of the blob: a
    // REGN v5 states its own `uvScale`/`uvOffset` and only a stock one carries
    // 16 and 0 -- the pair that reproduces the flat `raw / 2048` older regions
    // imply. Alexstrasza's four regions carry 0.92/1.07, 0.26/0.26, 0.94/0.94
    // and 0.32/0.34, so decoding her at 1/2048 spreads a body meant for [0,1]
    // across the whole +-16 range. `UvDecodeFor` does the per-region half.
    std::vector<std::vector<Vector2f>> uvSets;
    for (std::size_t u = 0; u < uvCount; ++u) {
        uvSets.push_back(source.vertices.getUVs(u, 1.0f, 0.0f));
    }
    // Both come back as raw bytes: an index is region-local and a weight is
    // 0..255, so the divide is the converter's to do.
    const std::vector<std::array<u8, 4>> boneIndices = source.vertices.getBoneIndices();
    const std::vector<std::array<u8, 4>> boneWeights = source.vertices.getBoneWeights();

    // Per region of division 0, the mesh and section it became: a cloth and a
    // mesh emitter name a region, and a split moves it.
    std::vector<SectionRef> regionSection(source.divisions.empty() ? 0 : source.divisions[0].regions.size());
    // A split mesh is named for the material it draws; a second one drawing
    // it under another gate, by its place.
    std::map<std::string, u32> meshNames;
    const auto partName = [&](const DivisionPart& part, const std::vector<u32>& batchOfRegion,
                              const m3::MeshDivision& division) {
        std::string name = "mesh";
        if (part.sectionEach && !part.regions.empty()) {
            name = "cloth";
        } else if (!part.regions.empty() && batchOfRegion[part.regions.front()] == kInvalidIndex) {
            name = "undrawn";
        } else if (!part.regions.empty()) {
            const u32 slot = division.batches[batchOfRegion[part.regions.front()]].materialIndex;
            name = slot < set.materials.size() ? set.materials[slot].name : SlotName(slot);
        }
        const u32 seen = ++meshNames[name];
        return seen == 1 ? name : name + "_" + std::to_string(seen);
    };

    for (std::size_t d = 0; d < source.divisions.size(); ++d) {
        const m3::MeshDivision& division = source.divisions[d];

        // The batch that draws each region, and therefore the material its
        // section binds. A region no batch names is imported and marked
        // undrawn rather than dropped.
        std::vector<u32> batchOfRegion(division.regions.size(), kInvalidIndex);
        for (std::size_t b = 0; b < division.batches.size(); ++b) {
            const m3::Batch& batch = division.batches[b];
            if (batch.regionIndex < batchOfRegion.size() &&
                batchOfRegion[batch.regionIndex] == kInvalidIndex) {
                batchOfRegion[batch.regionIndex] = static_cast<u32>(b);
            }
        }

        // A division's regions select ranges of the global vertex buffer;
        // rebasing to the lowest one makes the mesh self-contained.
        u32 lowest = 0xFFFFFFFFu;
        u32 highest = 0;
        for (const m3::Region& region : division.regions) {
            lowest = std::min(lowest, region.firstVertex);
            highest = std::max(highest, region.firstVertex + region.vertexCount);
        }
        if (lowest > highest) {
            lowest = 0;
            highest = 0;
        }

        // Cloth (WEM_PHYSICS_DESIGN.md §3.7): only division 0 draws, and only
        // it carries PHCL. A cage vertex's anchors become its skin, its
        // movability a layer, and a bound vertex's PHAC lanes the cage
        // vertices it names.
        m3_physics::ClothVertices cloth;
        if (d == 0) {
            cloth = m3_physics::PlanClothVertices(source, division, lowest, highest - lowest,
                                                  diagnostics);
        }

        const auto sectionOf = [&](std::size_t r) {
            const m3::Region& region = division.regions[r];
            MeshSection section;
            section.name = "region_" + std::to_string(r);
            // Bones import as the first nodes, in order, so a bone index is
            // its node's.
            section.native.set(kSectionRootBone, static_cast<i64>(region.rootBone));
            section.native.set("regionFlags", static_cast<i64>(static_cast<u32>(region.flags)));
            // `Hidden` never appears alone. Measured over 111,743 shipped
            // regions — 36,712 Heroes and 75,031 StarCraft II — it is 189 + 189
            // and 27 + 27, in pairs: one `Hidden|ClothSimulated` beside one
            // `Hidden|Placeholder|ClothInfluenced`. The first is the simulation
            // cage and is not drawn; the second IS the cape, and reading its
            // `Hidden` bit as "do not draw" exported Alexstrasza's cloak and
            // Artanis's cloth as nothing at all.
            if (hasFlag(region.flags, m3::RegionFlag::ClothSimulated)) {
                section.flags |= SectionFlags::ClothSimulated;
            }
            if (hasFlag(region.flags, m3::RegionFlag::ClothInfluenced)) {
                section.flags |= SectionFlags::ClothInfluenced;
            }
            if (hasFlag(region.flags, m3::RegionFlag::Hidden) &&
                !hasFlag(region.flags, m3::RegionFlag::ClothInfluenced)) {
                section.flags |= SectionFlags::Hidden;
            }
            const u32 batch = batchOfRegion[r];
            if (batch == kInvalidIndex) {
                section.profiles = kNoProfiles;
                diagnostics.info(DiagCode::SectionUndrawn,
                                 "region " + std::to_string(r) + " has no batch",
                                 ElementRef(ElementKind::Section, static_cast<u32>(r)), profile);
            } else {
                const m3::Batch& record = division.batches[batch];
                if (record.materialIndex < model.materialSlots.size()) {
                    section.materialSlot = record.materialIndex;
                } else {
                    diagnostics.warn(DiagCode::IndexOutOfRange,
                                     "batch names material map entry " +
                                         std::to_string(record.materialIndex) + ", past the end",
                                     ElementRef(ElementKind::Section, static_cast<u32>(r)),
                                     profile);
                }
                // §16's measured finding: `boneCount` is a bone *index* whose
                // animated visibility gates the batch, and 0xFFFF means always
                // drawn. It is section state, not a count.
                section.native.set(kSectionVisibilityNode, static_cast<i64>(record.boneCount));
            }
            return section;
        };

        const std::vector<DivisionPart> parts = options.splitByMaterial
                                                    ? SplitDivision(source, d, batchOfRegion)
                                                    : WholeDivision(division);
        // Division-local vertex -> the vertex of the part being built.
        std::vector<u32> localOf(highest - lowest, kInvalidIndex);
        const auto local = [&](u32 v) { return v < localOf.size() ? localOf[v] : kInvalidIndex; };
        for (std::size_t k = 0; k < parts.size(); ++k) {
            const DivisionPart& part = parts[k];
            const u32 meshIndex = static_cast<u32>(model.meshes.size());
            geom::MeshBuilder builder;
            // The part's vertices in the division's order: the whole slice for
            // the division as one mesh, its regions' own slices for a part.
            std::vector<u32> mine;
            if (options.splitByMaterial) {
                for (const u32 r : part.regions) {
                    const m3::Region& region = division.regions[r];
                    for (u32 v = region.firstVertex; v < region.firstVertex + region.vertexCount && v < highest; ++v) {
                        mine.push_back(v - lowest);
                    }
                }
                std::sort(mine.begin(), mine.end());
                mine.erase(std::unique(mine.begin(), mine.end()), mine.end());
            } else {
                mine.resize(highest - lowest);
                for (u32 v = 0; v < mine.size(); ++v) {
                    mine[v] = v;
                }
            }
            for (const u32 v : mine) {
                localOf[v] = static_cast<u32>(builder.vertexCount());
                builder.addVertex(v + lowest < positions.size() ? Rebase(positions[v + lowest]) : Vector3f{0, 0, 0});
            }

            // A cage vertex's lanes name cage vertices of the same part: the
            // cloth regions are one part.
            const bool clothPart = !options.splitByMaterial || part.sectionEach;
            for (const u32 v : clothPart ? std::span<const u32>(mine) : std::span<const u32>()) {
                const u32 at = localOf[v];
                if (cloth.anyCage && cloth.movable[v] != 0xFFu) {
                    builder.setVertexAttr(geom::VertexId(at), geom::names::kClothMovable,
                                          static_cast<u8>(cloth.movable[v]));
                }
                if (cloth.anyBinding) {
                    std::array<u32, 4> lanes = cloth.bindVertex[v];
                    for (u32& lane : lanes) {
                        lane = lane == geom::kInvalidId ? geom::kInvalidId : local(lane);
                    }
                    builder.setVertexAttr(geom::VertexId(at), geom::names::kClothBindVertex, lanes);
                    builder.setVertexAttr(geom::VertexId(at), geom::names::kClothBindWeight,
                                          cloth.bindWeight[v]);
                }
            }

            // A section each, or one for the part: its regions share the
            // material, gate and flags, and the root where they agree on one.
            std::vector<u32> sectionOfRegion(division.regions.size(), 0);
            if (part.sectionEach) {
                for (const u32 r : part.regions) {
                    sectionOfRegion[r] = builder.addSection(sectionOf(r));
                }
            } else {
                MeshSection merged = sectionOf(part.regions.front());
                for (std::size_t i = 1; i < part.regions.size(); ++i) {
                    (void)sectionOf(part.regions[i]);
                    if (division.regions[part.regions[i]].rootBone !=
                        division.regions[part.regions.front()].rootBone) {
                        std::erase_if(merged.native.entries, [](const NativeBag::Entry& entry) {
                            return entry.name == kSectionRootBone;
                        });
                    }
                }
                const u32 into = builder.addSection(std::move(merged));
                for (const u32 r : part.regions) {
                    sectionOfRegion[r] = into;
                }
            }
            if (d == 0) {
                for (const u32 r : part.regions) {
                    regionSection[r] = SectionRef{meshIndex, sectionOfRegion[r]};
                }
            }

            for (const u32 r : part.regions) {
                const m3::Region& region = division.regions[r];
                const Vector2f uvDecode = UvDecodeFor(region);
                const u32 base = region.firstVertex - lowest;
                const std::size_t first = region.firstIndex;
                const std::size_t last = first + region.indexCount;
                for (std::size_t i = first; i + 2 < last && i + 2 < division.faces.size(); i += 3) {
                    // Division-local: the vertex a corner names, before the part
                    // renumbers it.
                    const std::array<u32, 3> corners = {static_cast<u32>(division.faces[i + 0]) + base,
                                                        static_cast<u32>(division.faces[i + 1]) + base,
                                                        static_cast<u32>(division.faces[i + 2]) + base};
                    const std::array<u32, 3> ids = {local(corners[0]), local(corners[1]), local(corners[2])};
                    if (ids[0] == kInvalidIndex || ids[1] == kInvalidIndex || ids[2] == kInvalidIndex) {
                        diagnostics.warn(DiagCode::IndexOutOfRange,
                                         "region face corner past the division's vertex slice",
                                         ElementRef(ElementKind::Mesh, static_cast<u32>(d)));
                        continue;
                    }
                    const geom::FaceId face =
                        builder.addTriangle(geom::VertexId(ids[0]), geom::VertexId(ids[1]),
                                            geom::VertexId(ids[2]), sectionOfRegion[r]);
                    for (u32 c = 0; c < 3; ++c) {
                        const u32 global = corners[c] + lowest;
                        if (global < normals.size()) {
                            builder.setCornerAttr(face, c, geom::names::kNormal,
                                                  Rebase(normals[global]));
                        }
                        if (global < colors.size()) {
                            // Stored RGBA, which is what a `U8x4` colour layer means
                            // everywhere else; the `.m3` blob is BGRA.
                            const m3::ColorBGRA& color = colors[global];
                            const std::array<u8, 4> rgba{color.r, color.g, color.b, color.a};
                            builder.setCornerAttr(face, c, geom::names::color(0), rgba);
                        }
                        if (global < tangents.size()) {
                            const Vector4f& tangent = tangents[global];
                            const Vector3f axis =
                                Rebase(Vector3f{tangent.x, tangent.y, tangent.z});
                            builder.setCornerAttr(face, c, geom::names::kTangent,
                                                  Vector4f{axis.x, axis.y, axis.z, tangent.w});
                        }
                        for (std::size_t u = 0; u < uvSets.size(); ++u) {
                            if (global < uvSets[u].size()) {
                                const Vector2f& raw = uvSets[u][global];
                                builder.setCornerAttr(
                                    face, c, geom::names::uv(static_cast<u32>(u)),
                                    Vector2f{raw.x * uvDecode.x + uvDecode.y,
                                             raw.y * uvDecode.x + uvDecode.y});
                            }
                        }
                    }
                }

                // Skinning, through the region's own bone-lookup window. A cage
                // vertex's is its PHCL anchors instead: the client never draws the
                // cage, so its region skin is otherwise unread.
                for (u32 v = 0; v < region.vertexCount; ++v) {
                    const u32 global = region.firstVertex + v;
                    const u32 at = global >= lowest ? local(global - lowest) : kInvalidIndex;
                    if (at == kInvalidIndex) {
                        continue;
                    }
                    if (cloth.hasAnchors(global - lowest)) {
                        const auto& anchors =
                            cloth.anchors[static_cast<std::size_t>(cloth.anchorOf[global - lowest])];
                        for (u32 b = 0; b < anchors.count; ++b) {
                            if (anchors.bones[b] < model.nodes.size()) {
                                builder.addInfluence(geom::VertexId(at), anchors.bones[b], anchors.weights[b]);
                            }
                        }
                        continue;
                    }
                    if (global >= boneIndices.size() || global >= boneWeights.size()) {
                        break;
                    }
                    // The pairs the region says its vertices use. The rest of the
                    // four hold whatever the exporter left there -- full weights on
                    // lookup slots past the region's window, in the merged doodads
                    // -- and the game reads none of it.
                    const std::size_t pairs =
                        region.boneWeightPairs == 0 ? 4 : std::min<std::size_t>(region.boneWeightPairs, 4);
                    for (std::size_t p = 0; p < pairs; ++p) {
                        const f32 weight = static_cast<f32>(boneWeights[global][p]) / 255.0f;
                        if (weight <= 0.0f) {
                            continue;
                        }
                        // An index past the region's own window reads into the next
                        // region's lookup, which is not this region's skin; the root
                        // is the bone the region names for itself.
                        const std::size_t slot = region.firstBoneLookup + boneIndices[global][p];
                        const u32 bone = boneIndices[global][p] < region.boneLookupCount &&
                                                 slot < source.boneLookup.size()
                                             ? source.boneLookup[slot]
                                             : region.rootBone;
                        if (bone >= model.nodes.size()) {
                            diagnostics.warn(DiagCode::DanglingNodeReference,
                                             "bone lookup names bone " + std::to_string(bone),
                                             ElementRef(ElementKind::Mesh, static_cast<u32>(d)));
                            continue;
                        }
                        builder.addInfluence(geom::VertexId(at), bone, weight);
                    }
                }
            }

            geom::MeshBuilder::BuildOutcome outcome = builder.build();
            // The division's bounds records, as read, on its first mesh; bones
            // import as the first nodes, so a bone index is its node's.
            if (k == 0) {
                for (const m3::MeshSection& bounds : division.msec) {
                    outcome.mesh.sc2Bounds.push_back(MirrorOf<native::M3MeshSection>(bounds));
                }
            }
            outcome.mesh.name = options.splitByMaterial ? partName(part, batchOfRegion, division)
                                                        : "division_" + std::to_string(d);
            outcome.mesh.lodLevel = static_cast<u32>(d);
            outcome.mesh.recomputeBounds();
            model.meshes.push_back(std::move(outcome.mesh));
            for (const u32 v : mine) {
                localOf[v] = kInvalidIndex;
            }
        }
    }

    model.profileSets.push_back(std::move(set));
    // The physics records (WEM_PHYSICS_DESIGN.md §6), after the meshes they
    // name. A PHCT ships in no model and nothing reads it; the parser has
    // already dropped it and said so.
    const m3_physics::ImportedIds physicsIds = m3_physics::Import(source, model, diagnostics);
    // Both name a region as a section of mesh 0, which a split moved.
    if (options.splitByMaterial) {
        const auto moved = [&](SectionRef& ref) {
            if (ref.mesh == 0 && ref.section < regionSection.size()) {
                ref = regionSection[ref.section];
            }
        };
        for (Cloth& record : model.physics.cloths) {
            moved(record.cage);
            for (ClothBinding& binding : record.bindings) {
                moved(binding.section);
            }
        }
        for (Node& node : model.nodes.nodes) {
            auto* emitter = std::get_if<Sc2ParticleEmitterPayload>(&node.payload);
            if (emitter == nullptr) {
                continue;
            }
            std::vector<u32> sections;
            for (const u32 r : emitter->shapeSections) {
                const u32 entry = r < regionSection.size()
                                      ? Sc2ShapeSection(regionSection[r].mesh, regionSection[r].section)
                                      : r;
                if (std::find(sections.begin(), sections.end(), entry) == sections.end()) {
                    sections.push_back(entry);
                }
            }
            emitter->shapeSections = std::move(sections);
        }
    }
    // Leg IK and turrets, as the stages the game runs (S1.4).
    m3_behaviors::Import(source, model, diagnostics);
    m3_anim::Context animContext;
    animContext.profile = profile;
    animContext.bases = m3_anim::NodeBases::Of(source);
    animContext.layerOrdinals = std::move(layerOrdinals);
    animContext.bodyIds = physicsIds.bodies;
    animContext.clothIds = physicsIds.cloths;

    const u32 modelIndex = static_cast<u32>(document.models.size());
    document.models.push_back(std::move(model));
    m3_anim::Import(source, animContext, document, modelIndex, diagnostics);
    // Divisions after the first are levels of detail (§8.1); `toM3` writes one.
    DropLevelsOfDetail(document, diagnostics);
    // Last, over the keys the animation import declared on the bones.
    if (options.foldRecordBones) {
        FoldRecordBones(document, modelIndex, diagnostics);
        EventBones(document, modelIndex);
    }

    result.value = std::move(document);
    return result;
}

// ============================================================================
// toM3
// ============================================================================

Result<m3::Model> M3Converter::toM3(const Document& document, ProfileId profile,
                                    u32 targetVersion, const M3ExportSettings& settings,
                                    M3ExportMap* map) const {
    Result<m3::Model> result;
    if (!checkExportProfile(document, profile, result.diagnostics)) {
        return result;
    }
    checkRigConvention(document, profile, result.diagnostics);
    checkNodeKinds(document, profile, result.diagnostics);

    Diagnostics& diagnostics = result.diagnostics;
    m3::Model out;
    // 0 means "whatever this profile's own game reads". The MODL version is the
    // one chunk version the caller has always chosen, because it is also how
    // `ProfileForVersion` decides which game a file came from.
    out.setVersion(static_cast<i32>(targetVersion != 0 ? targetVersion : ExportVersionFor(profile)));
    // No tight hit test until a node states one. Bone 0xFFFF is the game's
    // "none" (1,338 of 1,500 shipped models), which sends its tight test to the
    // drawn mesh; the struct's bone 0 was a zero sphere nothing hits.
    out.tightHitTestObject.boneIndex = 0xFFFFu;
    if (document.models.empty()) {
        result.value = std::move(out);
        return result;
    }

    const Model& model = document.models.front();
    out.name = document.name.empty() ? model.name : document.name;
    out.bounds = FromExtent(model.bounds);
    // `collisionBounds` goes with the collision mesh, and a model that carries
    // no `collisionVerts` states no volume for it: all 2,448 shipped v29 models
    // leave it zero, this converter emits no collision mesh, and copying the
    // render bounds there claimed one that does not exist.
    const ProfileMaterialSet* set = model.setFor(profile);
    // Only when the bag actually carried it. A Warcraft III source reaches here
    // with a StarCraft II set the material pass built and no `modelFlags` in
    // it, and reading the absent key as 0 wiped the struct's own default.
    if (set != nullptr && set->native.find("modelFlags") != nullptr) {
        out.flags = static_cast<m3::ModelFlag>(static_cast<u32>(set->native.value("modelFlags")));
    }

    // Where each node lands, for the animation export below: an `.m3` keeps a
    // property's AnimRef ON the record that owns the property.
    m3_anim::ExportContext animContext;
    animContext.profile = profile;
    animContext.nodeSlots.assign(model.nodes.size(), m3_anim::ExportContext::NodeSlot{});

    // --- bones and the records that hang off them ---------------------------
    //
    // Which nodes become `BONE` records. An `.m3` has one node vocabulary --
    // the bone -- so every transform-bearing node crosses as one: a HELPER is
    // an articulation joint that merely does not skin (Warcraft III rigs
    // interleave them as parents of half the skeleton, and Blizzard's own
    // Warcraft III conversions write them all as bones -- the Footman's 47),
    // and an attachment, light or camera that carries a rest offset needs a
    // bone to keep it on. The identity-transform carrier nodes the m3 import
    // itself creates for ATT_/LITE/CAM_ stay boneless, so an m3 round trip
    // does not grow a bone per pass.
    std::vector<u32> boneOf(model.nodes.size(), 0xFFFFu);
    const auto identityLocal = [](const Node& node) {
        const Vector3f& t = node.local.translation;
        const Quaternion& r = node.local.rotation;
        const Vector3f& sc = node.local.scale;
        constexpr f32 e = 1e-6f;
        return std::fabs(t.x) < e && std::fabs(t.y) < e && std::fabs(t.z) < e &&
               std::fabs(r.x) < e && std::fabs(r.y) < e && std::fabs(r.z) < e &&
               std::fabs(std::fabs(r.w) - 1.0f) < e && std::fabs(sc.x - 1.0f) < e &&
               std::fabs(sc.y - 1.0f) < e && std::fabs(sc.z - 1.0f) < e;
    };
    // Parents before children -- the format's contract, not a preference: the
    // engine (and this build's renderer, built from its decompile) resolves
    // the hierarchy in ONE linear pass and reads a forward parent reference
    // as a root, so a child stored before its parent re-roots at the origin
    // with its whole subtree. The document keeps its source order and MDX
    // promises nothing (`SEAltarOfStars` parents node 5 to node 35), so the
    // bone indices are assigned in breadth-first order instead; siblings keep
    // their source order.
    std::vector<u32> topological;
    topological.reserve(model.nodes.size());
    // Only when the source order actually violates the contract: a shipped
    // `.m3` is already parents-first and keeps its exact order (a batch's
    // visibility-gate bone is an index into that order), so reordering one
    // would be churn with a hostage.
    bool ordered = true;
    for (u32 n = 0; n < model.nodes.size() && ordered; ++n) {
        const u32 parent = model.nodes.nodes[n].parent;
        ordered = parent == kInvalidNode || parent < n;
    }
    if (ordered) {
        for (u32 n = 0; n < model.nodes.size(); ++n) {
            topological.push_back(n);
        }
    } else {
        std::vector<std::vector<u32>> children(model.nodes.size());
        for (u32 n = 0; n < model.nodes.size(); ++n) {
            const u32 parent = model.nodes.nodes[n].parent;
            if (parent == kInvalidNode || parent >= model.nodes.size()) {
                topological.push_back(n);
            } else {
                children[parent].push_back(n);
            }
        }
        for (std::size_t head = 0; head < topological.size(); ++head) {
            for (u32 child : children[topological[head]]) {
                topological.push_back(child);
            }
        }
        // A parent cycle is a damaged document; the stragglers still get
        // bones (as roots) rather than vanishing.
        if (topological.size() < model.nodes.size()) {
            std::vector<bool> seen(model.nodes.size(), false);
            for (u32 n : topological) {
                seen[n] = true;
            }
            for (u32 n = 0; n < model.nodes.size(); ++n) {
                if (!seen[n]) {
                    topological.push_back(n);
                }
            }
        }
    }
    if (!ordered) {
        diagnostics.info(DiagCode::RigConventionChanged,
                         "bones reordered parents-first (the engine resolves the "
                         "hierarchy in one pass)",
                         ElementRef(ElementKind::Document, 0), profile);
    }
    // What each node keys: a node whose transform moves needs a bone of its
    // own to move, and an identity attachment, light or camera that rides its
    // parent's bone would otherwise take its keys nowhere -- an editor key on
    // a StarCraft II camera as much as a Warcraft III carrier. For those
    // carriers a visibility moves it too, and one that rests hidden counts --
    // it has to hide something.
    const std::size_t nodeCount = model.nodes.size();
    std::vector<u8> keyedTransform(nodeCount, 0);
    std::vector<u8> keyedVisibility(nodeCount, 0);
    for (const AnimChannel& channel : model.animChannels.channels) {
        if (channel.target.kind != TrackTarget::Kind::Node || channel.target.node >= nodeCount) {
            continue;
        }
        switch (channel.target.channel) {
        case Channel::Translation:
        case Channel::Rotation:
        case Channel::Scale:
            keyedTransform[channel.target.node] = 1;
            break;
        case Channel::Visibility:
            keyedVisibility[channel.target.node] = settings.effectNodeBones ? 1 : 0;
            break;
        default:
            break;
        }
    }
    if (settings.effectNodeBones) {
        for (u32 n = 0; n < nodeCount; ++n) {
            if (VisibilityRest(model, n) <= 0.5f) {
                keyedVisibility[n] = 1;
            }
        }
    }
    // A node the profile does not hold writes no record (presence.h). It stays
    // a bone where something hangs off it -- a placement, or a bone that may
    // skin -- so the hierarchy and the skin keep their transforms. An IK goal
    // or pole skins nothing: its stage is keys by now.
    const std::vector<NodePresence> presence = NodePresenceIn(model.nodes, profile);
    const auto held = [&](std::size_t n) { return n >= presence.size() || presence[n] == NodePresence::Present; };
    // A projector or an emitter set to no material draws nothing, in the game
    // as here, and is not written: a projector's old index would name another
    // material, an emitter's -1 none. An index a file stated is kept as read.
    const auto noMaterial = [&](std::size_t n) {
        const Node& node = model.nodes.nodes[n];
        switch (node.kind) {
        case NodeKind::Projector: {
            const auto* payload = std::get_if<ProjectorPayload>(&node.payload);
            return payload != nullptr && payload->materialSlot == kInvalidIndex;
        }
        case NodeKind::Sc2ParticleEmitter: {
            const auto* payload = std::get_if<Sc2ParticleEmitterPayload>(&node.payload);
            return payload != nullptr && !payload->isCopy() && payload->materialSlot == kInvalidIndex;
        }
        case NodeKind::Sc2RibbonEmitter: {
            const auto* payload = std::get_if<Sc2RibbonEmitterPayload>(&node.payload);
            return payload != nullptr && payload->materialSlot == kInvalidIndex;
        }
        default:
            return false;
        }
    };
    for (const u32 n : topological) {
        const Node& node = model.nodes.nodes[n];
        // A record the import folded into its bone is that bone too.
        bool carries = node.native.find(kNodeM3Bone) != nullptr;
        if (!held(n)) {
            if (presence[n] == NodePresence::Placement || carries ||
                ((node.kind == NodeKind::Bone || node.kind == NodeKind::Helper) && !IsAuthoringNode(node))) {
                boneOf[n] = static_cast<u32>(out.bones.size());
                out.bones.emplace_back();
            }
            continue;
        }
        switch (carries ? NodeKind::Bone : node.kind) {
        case NodeKind::Bone:
        case NodeKind::Helper:
            carries = true;
            break;
        case NodeKind::Attachment:
        case NodeKind::Light:
        case NodeKind::Camera:
            carries = !identityLocal(node) || keyedTransform[n] || keyedVisibility[n];
            break;
        // A StarCraft II emitter record names a bone like those three do, and
        // the import puts it under that bone at identity. A Warcraft III
        // emitter crossed into one is its bone (§2.3), unless it is a second
        // record of its parent's system: at identity, keying nothing, drawn
        // only while the parent is (`cross/wc3_sc2_emitters`).
        case NodeKind::Sc2ParticleEmitter:
        case NodeKind::Sc2RibbonEmitter:
            carries = !identityLocal(node) || keyedTransform[n] ||
                      (settings.effectNodeBones &&
                       (keyedVisibility[n] || node.native.find(kNodeSharesParentVisibility) == nullptr));
            break;
        // A force field or a vertex warp names a bone as an emitter does, and
        // the import puts it under that bone at identity.
        case NodeKind::ForceField:
        case NodeKind::VertexWarp:
            carries = !identityLocal(node) || keyedTransform[n];
            break;
        case NodeKind::ParticleEmitter:
        case NodeKind::RibbonEmitter:
        case NodeKind::Wc3ParticleEmitter1:
        case NodeKind::Wc3ParticleEmitter2:
        case NodeKind::Wc3RibbonEmitter:
        case NodeKind::Wc3CornEmitter:
            // An emitter record names a bone, and a Warcraft III emitter moves
            // and hides on its own node: the bone is the node (§2.3).
            carries = settings.effectNodeBones;
            break;
        case NodeKind::CollisionShape: {
            // So does the hit test a Warcraft III collision shape crosses as
            // (C8.2). A StarCraft II hit test rides its bone at identity, and
            // one the editor moved or keyed gets a bone of its own to keep the
            // offset on (EDIT_MODE_SC2_PROFILE_PLAN.md S7.1).
            const auto* shape = std::get_if<CollisionPayload>(&node.payload);
            const bool hitTest = shape != nullptr && shape->shape.hitTest != Sc2HitTest::None;
            carries = settings.effectNodeBones || (hitTest && (!identityLocal(node) || keyedTransform[n]));
            break;
        }
        // A projector likewise; its record's own offset rides that bone.
        case NodeKind::Projector:
            carries = !identityLocal(node) || keyedTransform[n];
            break;
        // A StarCraft II event object fires from a bone of its own, as every
        // shipped one does; another game's fires from its nearest bone.
        case NodeKind::Event: {
            const auto* event = std::get_if<EventPayload>(&node.payload);
            carries = event != nullptr && !event->sc2Event.empty();
            break;
        }
        default:
            break;
        }
        if (carries) {
            boneOf[n] = static_cast<u32>(out.bones.size());
            out.bones.emplace_back();
        }
    }
    // The nearest ancestor that owns a bone -- a parent that stayed boneless
    // (an event node, say) must not re-root its children.
    // Bounded: a damaged document's parent past the table, or a loop of nodes
    // with no bone, ends the walk rather than reading past it or spinning.
    const auto nearestBone = [&](std::size_t n) -> u32 {
        std::size_t steps = 0;
        for (u32 p = model.nodes.nodes[n].parent; p < model.nodes.size() && steps <= model.nodes.size();
             p = model.nodes.nodes[p].parent, ++steps) {
            if (p < boneOf.size() && boneOf[p] != 0xFFFFu) {
                return boneOf[p];
            }
        }
        return 0xFFFFu;
    };
    // Skin influences on such a node, sent to `nearestBone` (the meshes below).
    u32 influencesRedirected = 0;
    for (std::size_t n = 0; n < model.nodes.size(); ++n) {
        if (boneOf[n] == 0xFFFFu) {
            continue;
        }
        const Node& node = model.nodes.nodes[n];
        // Transform tracks flow to the bone. A light keeps its Light slot (its
        // colour and falloff are the tracks an m3 light can state) and a
        // camera its Camera slot; both are assigned below.
        if (!held(n) || (node.kind != NodeKind::Light && node.kind != NodeKind::Camera)) {
            animContext.nodeSlots[n] = {m3_anim::ExportContext::Slot::Bone, boneOf[n]};
        }
        m3::Bone bone;
        // A bone with no name still names one: shipped files spell it as the
        // lone terminator, and an empty string is written as no name at all.
        // A folded record's bone keeps its own name where the record's differs,
        // and an event object's bone starts with its event.
        const auto* event = std::get_if<EventPayload>(&node.payload);
        const std::string boneName = !node.native.text(kNodeM3BoneName).empty() ? node.native.text(kNodeM3BoneName)
                                     : event != nullptr ? Sc2EventBoneName(node.name, *event)
                                                        : node.name;
        bone.name = boneName.empty() ? std::string(1, '\0') : boneName;
        bone.flags = FromNodeFlags(node.flags, static_cast<u32>(node.native.value("m3FlagBits")));
        // A `ModelSpace` node's local is its world (`NodeTree::worldBind` stops
        // there, and so does the IREF below): under a parent bone it would be
        // composed a second time.
        const u32 parentBone =
            hasFlag(node.flags, NodeFlags::ModelSpace) ? 0xFFFFu : nearestBone(n);
        bone.parentIndex = parentBone == 0xFFFFu ? u16(0xFFFFu) : static_cast<u16>(parentBone);
        Transform init = UnkeyedLocal(model, static_cast<u32>(n));
        // The boneless ancestors it hangs from (an event node a written-in
        // splat hangs from, say) keep their rests in it.
        for (u32 p = node.parent; !hasFlag(node.flags, NodeFlags::ModelSpace); p = model.nodes.nodes[p].parent) {
            if (p >= nodeCount || boneOf[p] != 0xFFFFu) {
                break;
            }
            init = Compose(UnkeyedLocal(model, p), init);
            if (hasFlag(model.nodes.nodes[p].flags, NodeFlags::ModelSpace)) {
                break;
            }
        }
        bone.position.initValue = Unrebase(init.translation);
        const Quaternion& rotation = init.rotation;
        bone.rotation.initValue = Quaternion{rotation.y, -rotation.x, rotation.z, rotation.w};
        bone.scale.initValue = RebaseScale(init.scale);
        // The batch gate reads this and nothing else when no clip drives it.
        bone.visibility.initValue =
            VisibilityRest(model, static_cast<u32>(n)) > 0.5f ? 1u : 0u;
        out.bones[boneOf[n]] = std::move(bone);

        // IREF, one matrix per bone and in the same order. `poseMatrixOf`
        // answers with the stored matrix when the document carries one and
        // otherwise composes the schema's own derivation -- the inverse of the
        // composed rest chain -- which is the only answer a document from
        // another format can give. Without this the renderer binds every bone
        // as identity and the skin explodes.
        m3::InitialReference reference;
        reference.matrix = UnrebaseMatrix(model.nodes.inverseBindMatrix(static_cast<u32>(n)));
        out.initialReference.resize(out.bones.size());
        out.initialReference[boneOf[n]] = reference;
    }
    // The visibility leaves (§2.3). A StarCraft II bone that is hidden hides
    // everything under it; a Warcraft III node's visibility hides that node
    // alone -- an attachment's children, an emitter's child emitters, keep
    // drawing. So a node that keys its visibility AND has children keeps its
    // transform on its own bone and moves the visibility onto an identity
    // child that nothing else hangs off: the shape of Blizzard's own
    // conversions, transform on the `_OffsetDummy`, visibility on the leaf.
    std::vector<u32> visBoneOf(nodeCount, 0xFFFFu);
    if (settings.effectNodeBones) {
        std::vector<u8> hasChildren(nodeCount, 0);
        for (u32 n = 0; n < nodeCount; ++n) {
            const Node& child = model.nodes.nodes[n];
            if (child.parent != kInvalidNode && child.parent < nodeCount &&
                child.native.find(kNodeSharesParentVisibility) == nullptr) {
                hasChildren[child.parent] = 1;
            }
        }
        for (const u32 n : topological) {
            const Node& node = model.nodes.nodes[n];
            const bool ownVisibility = node.kind == NodeKind::Attachment ||
                                       node.kind == NodeKind::Light || IsEmitterKind(node.kind);
            if (!ownVisibility || !held(n) || boneOf[n] == 0xFFFFu || !keyedVisibility[n] || !hasChildren[n]) {
                continue;
            }
            m3::Bone leaf;
            leaf.name = node.name + "_Vis";
            leaf.parentIndex = static_cast<u16>(boneOf[n]);
            leaf.rotation.initValue = Quaternion{0, 0, 0, 1};
            leaf.scale.initValue = Vector3f{1, 1, 1};
            leaf.visibility.initValue = out.bones[boneOf[n]].visibility.initValue;
            // The owner rests visible: its children are not what hides.
            out.bones[boneOf[n]].visibility.initValue = 1u;
            visBoneOf[n] = static_cast<u32>(out.bones.size());
            out.bones.push_back(std::move(leaf));
            // An identity child binds where its owner does.
            out.initialReference.push_back(out.initialReference[boneOf[n]]);
        }
    }
    // The bone each node's keys go to: its own, and its visibility leaf's.
    animContext.nodeBone.assign(nodeCount, kInvalidIndex);
    animContext.nodeVisBone.assign(nodeCount, kInvalidIndex);
    for (u32 n = 0; n < nodeCount; ++n) {
        if (boneOf[n] == 0xFFFFu) {
            continue;
        }
        animContext.nodeBone[n] = boneOf[n];
        animContext.nodeVisBone[n] = visBoneOf[n] != 0xFFFFu ? visBoneOf[n] : boneOf[n];
    }
    // A node a section's bag names, as the bone the region or batch stores:
    // its own, its visibility leaf for a gate, else its nearest ancestor's.
    // 0xFFFF for none, which a gate reads as "always drawn".
    const auto boneOfNode = [&](i64 stored, bool gate) -> u32 {
        if (stored < 0 || static_cast<u64>(stored) >= boneOf.size()) {
            return 0xFFFFu;
        }
        const std::size_t n = static_cast<std::size_t>(stored);
        if (gate && n < visBoneOf.size() && visBoneOf[n] != 0xFFFFu) {
            return visBoneOf[n];
        }
        return boneOf[n] != 0xFFFFu ? boneOf[n] : nearestBone(n);
    };
    // A force field turned in its node's frame rides a bone of its own under the
    // one it would name: `FOR_` has no matrix.
    std::vector<u32> frameBoneOf(nodeCount, 0xFFFFu);
    for (u32 n = 0; n < nodeCount; ++n) {
        const Node& node = model.nodes.nodes[n];
        const auto* field = node.kind == NodeKind::ForceField && held(n)
                                ? std::get_if<ForceFieldPayload>(&node.payload)
                                : nullptr;
        if (field == nullptr || IsIdentityFrame(field->transform)) {
            continue;
        }
        const u32 carrier = visBoneOf[n] != 0xFFFFu ? visBoneOf[n]
                            : boneOf[n] != 0xFFFFu  ? boneOf[n]
                                                    : nearestBone(n);
        const Transform local = FromMatrix(field->transform);
        m3::Bone bone;
        bone.name = node.name + "_Frame";
        bone.parentIndex = carrier == 0xFFFFu ? u16(0xFFFFu) : static_cast<u16>(carrier);
        bone.position.initValue = Unrebase(local.translation);
        bone.rotation.initValue =
            Quaternion{local.rotation.y, -local.rotation.x, local.rotation.z, local.rotation.w};
        bone.scale.initValue = RebaseScale(local.scale);
        bone.visibility.initValue = 1u;
        frameBoneOf[n] = static_cast<u32>(out.bones.size());
        out.bones.push_back(std::move(bone));
        m3::InitialReference reference;
        reference.matrix = UnrebaseMatrix(model.nodes.inverseBindMatrix(n) * AffineInverse(field->transform));
        out.initialReference.push_back(reference);
    }
    // A record with no bone at or above it (one made at the root, say) would
    // ride whatever bone 0 is. It rides a still root instead: bone 0 where
    // that is one, else a bone added for every such record.
    u32 originBone = 0xFFFFu;
    {
        const auto writesRecord = [&](u32 n) {
            const Node& node = model.nodes.nodes[n];
            switch (node.kind) {
            case NodeKind::Attachment:
            case NodeKind::Projector:
            case NodeKind::Light:
            case NodeKind::Camera:
            case NodeKind::Sc2ParticleEmitter:
            case NodeKind::Sc2RibbonEmitter:
            case NodeKind::ForceField:
            case NodeKind::VertexWarp:
                return true;
            case NodeKind::CollisionShape: {
                // A fuzzy hit test; a tight one on no bone states none.
                const auto* collision = std::get_if<CollisionPayload>(&node.payload);
                return collision != nullptr && collision->shape.sc2 &&
                       collision->shape.hitTest == Sc2HitTest::Fuzzy;
            }
            default:
                return node.sc2ShadowBox.has_value();
            }
        };
        bool orphan = false;
        for (u32 n = 0; n < nodeCount && !orphan; ++n) {
            orphan = held(n) && writesRecord(n) && !noMaterial(n) && boneOf[n] == 0xFFFFu &&
                     visBoneOf[n] == 0xFFFFu && frameBoneOf[n] == 0xFFFFu && nearestBone(n) == 0xFFFFu;
        }
        const auto still = [&](u32 owner) {
            const m3::Bone& bone = out.bones[0];
            const auto is = [](f32 a, f32 b) { return std::abs(a - b) <= 1e-6f; };
            const Vector3f& t = bone.position.initValue;
            const Quaternion& r = bone.rotation.initValue;
            const Vector3f& s = bone.scale.initValue;
            if (bone.parentIndex != 0xFFFFu || bone.visibility.initValue != 1u || keyedTransform[owner] ||
                !is(t.x, 0) || !is(t.y, 0) || !is(t.z, 0) || !is(r.x, 0) || !is(r.y, 0) || !is(r.z, 0) ||
                !is(std::abs(r.w), 1) || !is(s.x, 1) || !is(s.y, 1) || !is(s.z, 1)) {
                return false;
            }
            for (const AnimChannel& channel : model.animChannels.channels) {
                if (channel.target.kind == TrackTarget::Kind::Node && channel.target.node == owner &&
                    channel.target.channel == Channel::Visibility) {
                    return false;
                }
            }
            return true;
        };
        if (orphan) {
            u32 owner = kInvalidNode;
            for (u32 n = 0; n < nodeCount && owner == kInvalidNode; ++n) {
                owner = boneOf[n] == 0u ? n : kInvalidNode;
            }
            if (owner != kInvalidNode && still(owner)) {
                originBone = 0;
            } else {
                m3::Bone origin;
                origin.name = "Origin";
                origin.parentIndex = 0xFFFFu;
                origin.rotation.initValue = Quaternion{0, 0, 0, 1};
                origin.scale.initValue = Vector3f{1, 1, 1};
                origin.visibility.initValue = 1u;
                originBone = static_cast<u32>(out.bones.size());
                out.bones.push_back(std::move(origin));
                m3::InitialReference reference;
                reference.matrix = Matrix44f::identity();
                out.initialReference.push_back(reference);
                diagnostics.info(DiagCode::RigConventionChanged,
                                 "records with no bone above them ride an added still root bone, 'Origin'",
                                 ElementRef(ElementKind::Document, 0), profile);
            }
        }
    }
    // The bone a record rides when nothing above it has one.
    const auto boneOrOrigin = [originBone](u32 bone) -> u32 {
        return bone != 0xFFFFu ? bone : originBone != 0xFFFFu ? originBone : 0u;
    };
    out.skinBoneCount = static_cast<u32>(out.bones.size());

    // --- billboards (WC3_TO_SC2_COMPLETION_PLAN.md §4.2) ---------------------
    //
    // A Warcraft III node states which way it billboards in its flags; a
    // StarCraft II bone states it in a BBSC record. Both evaluate in model
    // space, before the children compose onto the result, and both face
    // against the camera's LOOK, not toward the eye -- the Warcraft III client
    // builds every billboard from `normalize(target - eye)`, one direction per
    // model -- so a record asks `cameraLookAt` only for a camera-anchored node,
    // which is what Blizzard's own conversions chose too.
    //
    // The axes cross through the basis change: Warcraft III's +X (the facing
    // axis) is StarCraft II's -Y and its +Y is +X, so a node locked to its Y
    // is a bone locked to X (type 0) and one locked to its X is a bone locked
    // to Y (type 1). Measured in `wc3_sc2_equivalence_test` (E1), which also
    // found that Warcraft III's frame for a lock on X is left-handed: no
    // rotation reproduces it, and type 1 unturned is the one that keeps the
    // facing and standing axes, mirroring the locked one. The locked types
    // hold the MODEL's axis where Warcraft III holds the node's own current
    // one; the two agree while nothing above the node turns it, and a turning
    // ancestor is reported.
    //
    // A node that carries StarCraft II's own record writes it as it is
    // (EDIT_MODE_SC2_PROFILE_PLAN.md P2); any other crosses from its flags --
    // but for a World of Warcraft bone locked to its X or Y, which turns
    // another side to the camera until `CrossM2Billboards` has restated it.
    std::vector<i64> billboardOrder;
    {
        constexpr i64 kCameraAnchored = 0x80;
        const auto rotates = [&](u32 n) {
            for (u32 p = n; p != kInvalidNode && p < nodeCount; p = model.nodes.nodes[p].parent) {
                for (const AnimChannel& channel : model.animChannels.channels) {
                    if (channel.target.kind == TrackTarget::Kind::Node && channel.target.node == p &&
                        channel.target.channel == Channel::Rotation) {
                        return true;
                    }
                }
            }
            return false;
        };
        for (const u32 n : topological) {
            const Node& node = model.nodes.nodes[n];
            if (!node.sc2Billboards.empty()) {
                if (boneOf[n] == 0xFFFFu) {
                    continue;
                }
                for (const Sc2Billboard& billboard : node.sc2Billboards) {
                    m3::BillboardBehavior record;
                    record.boneIndex = static_cast<u16>(boneOf[n]);
                    record.billboardType = billboard.type;
                    record.cameraLookAt = billboard.cameraLookAt ? 1 : 0;
                    record.up = billboard.up;
                    record.forward = billboard.forward;
                    record.dependents = billboard.dependents;
                    billboardOrder.push_back(billboard.place == 0xFFFFFFFFu ? kNoBillboardOrder
                                                                            : static_cast<i64>(billboard.place));
                    out.billboardBehaviors.push_back(std::move(record));
                }
                continue;
            }
            const bool full = hasFlag(node.flags, NodeFlags::Billboarded);
            const bool lockX = hasFlag(node.flags, NodeFlags::BillboardLockX);
            const bool lockY = hasFlag(node.flags, NodeFlags::BillboardLockY);
            const bool lockZ = hasFlag(node.flags, NodeFlags::BillboardLockZ);
            if (!full && (lockX || lockY) && node.native.find("m2FlagBits") != nullptr) {
                diagnostics.warn(DiagCode::FeatureDropped,
                                 "node '" + node.name + "' is locked to an axis as World of Warcraft does it; "
                                                        "the bone does not face the camera",
                                 ElementRef(ElementKind::Node, n), profile);
                continue;
            }
            const bool anchored = (node.native.value("mdxFlagBits", 0) & kCameraAnchored) != 0;
            if (!full && !lockX && !lockY && !lockZ) {
                if (anchored) {
                    diagnostics.warn(DiagCode::FeatureDropped,
                                     "node '" + node.name +
                                         "' is camera-anchored without a billboard; StarCraft II "
                                         "has no spelling for the pivot sliding toward the eye",
                                     ElementRef(ElementKind::Node, n), profile);
                }
                continue;
            }
            if (boneOf[n] == 0xFFFFu) {
                continue;
            }
            m3::BillboardBehavior record;
            record.boneIndex = static_cast<u16>(boneOf[n]);
            // A camera-anchored node slides out along the ray to the eye, so it
            // is the one that faces the eye: Blizzard's lookAt 1 on 15 of 16.
            record.cameraLookAt = anchored ? 1 : 0;
            record.up = Quaternion{0, 0, 0, 1};
            record.forward = Quaternion{0, 0, 0, 1};
            // Warcraft III tests the free billboard first, then X, Y and Z.
            if (full) {
                record.billboardType = 6;
            } else if (lockX) {
                record.billboardType = 1;
            } else if (lockY) {
                record.billboardType = 0;
            } else {
                record.billboardType = 2;
            }
            if ((lockX || lockY) && !full && rotates(n)) {
                diagnostics.warn(DiagCode::AnimTrackApproximated,
                                 "node '" + node.name +
                                     "' locks its billboard to its own axis, which something "
                                     "above it turns; the bone locks the model's",
                                 ElementRef(ElementKind::Node, n), profile);
            }
            if (anchored) {
                diagnostics.warn(DiagCode::FeatureDropped,
                                 "node '" + node.name +
                                     "' is camera-anchored; the billboard crosses and the pivot "
                                     "sliding toward the eye does not",
                                 ElementRef(ElementKind::Node, n), profile);
            }
            billboardOrder.push_back(kNoBillboardOrder);
            out.billboardBehaviors.push_back(std::move(record));
        }
        // In the order the source wrote them; a record it did not write follows.
        std::vector<std::size_t> order(out.billboardBehaviors.size());
        for (std::size_t k = 0; k < order.size(); ++k) {
            order[k] = k;
        }
        std::stable_sort(order.begin(), order.end(),
                         [&](std::size_t a, std::size_t b) { return billboardOrder[a] < billboardOrder[b]; });
        std::vector<m3::BillboardBehavior> sorted;
        sorted.reserve(order.size());
        for (const std::size_t k : order) {
            sorted.push_back(std::move(out.billboardBehaviors[k]));
        }
        out.billboardBehaviors = std::move(sorted);
    }

    // Shadow boxes, on the bone of the node that holds one.
    for (const u32 n : topological) {
        const Node& node = model.nodes.nodes[n];
        if (!node.sc2ShadowBox || !held(n)) {
            continue;
        }
        m3::ShadowBox box = RecordOf<m3::ShadowBox>(*node.sc2ShadowBox);
        const u32 bone = boneOf[n] != 0xFFFFu ? boneOf[n] : nearestBone(n);
        box.boneIndex = static_cast<u16>(boneOrOrigin(bone));
        out.shadowBoxes.push_back(std::move(box));
    }

    // Leg IK and turrets: the stages the game runs, written as its records.
    m3_behaviors::Export(model, boneOf, out, diagnostics);

    // The emitter systems' record numbers, first, because they name one another
    // -- a trail, a collision spawn, a bounce's ribbon, a copy's source -- and a
    // node's number has to be known before the record that names it is
    // written. Node order is record order, which keeps a copy's slot.
    // A copy is numbered only when its source is a particle emitter that gets
    // a `PAR_` of its own, so a copy of nothing leaves no hole in `PARC`.
    std::vector<u32> particleOf(nodeCount, kInvalidIndex);
    std::vector<u32> copyRecordOf(nodeCount, kInvalidIndex);
    std::vector<u32> ribbonOf(nodeCount, kInvalidIndex);
    std::vector<u32> projectorOf(nodeCount, kInvalidIndex);
    std::vector<u32> recordBone(nodeCount, kInvalidIndex);
    // The bone a node's records ride: its visibility leaf, its own bone, or --
    // for one drawn only while its parent is -- the bone that hides the
    // parent; the nearest ancestor's otherwise.
    const auto recordBoneOf = [&](std::size_t n) -> u32 {
        if (visBoneOf[n] != 0xFFFFu) {
            return visBoneOf[n];
        }
        if (boneOf[n] != 0xFFFFu) {
            return boneOf[n];
        }
        const Node& node = model.nodes.nodes[n];
        if (node.native.find(kNodeSharesParentVisibility) != nullptr && node.parent < nodeCount &&
            visBoneOf[node.parent] != 0xFFFFu) {
            return visBoneOf[node.parent];
        }
        return nearestBone(n);
    };
    const auto particleAt = [&](std::size_t n) -> const Sc2ParticleEmitterPayload* {
        const Node& node = model.nodes.nodes[n];
        return node.kind == NodeKind::Sc2ParticleEmitter && held(n)
                   ? std::get_if<Sc2ParticleEmitterPayload>(&node.payload)
                   : nullptr;
    };
    // Each kind's records in the order the file had them: a fold put a
    // record's node in its bone's place, and the node keeps where it stood.
    std::vector<u32> recordOrder(nodeCount);
    {
        std::vector<i64> placeOf(nodeCount);
        for (u32 n = 0; n < nodeCount; ++n) {
            recordOrder[n] = n;
            placeOf[n] = model.nodes.nodes[n].native.value(kNodeM3Place, (i64{1} << 32) + n);
        }
        std::stable_sort(recordOrder.begin(), recordOrder.end(),
                         [&](u32 a, u32 b) { return placeOf[a] < placeOf[b]; });
    }
    u32 copyCount = 0;
    {
        u32 particles = 0;
        u32 ribbons = 0;
        u32 projectors = 0;
        for (const u32 n : recordOrder) {
            const Node& node = model.nodes.nodes[n];
            const u32 bone = recordBoneOf(n);
            recordBone[n] = bone == 0xFFFFu ? kInvalidIndex : bone;
            // Numbered never, so what names it names nothing and its copies go.
            if (held(n) && noMaterial(n)) {
                diagnostics.info(DiagCode::FeatureDropped,
                                 "'" + node.name + "' has no material, so it draws nothing; not written",
                                 ElementRef(ElementKind::Node, n), profile);
                continue;
            }
            if (const auto* particle = particleAt(n); particle != nullptr && !particle->isCopy()) {
                particleOf[n] = particles++;
            } else if (!held(n)) {
                continue;
            } else if (node.kind == NodeKind::Sc2RibbonEmitter &&
                       std::holds_alternative<Sc2RibbonEmitterPayload>(node.payload)) {
                ribbonOf[n] = ribbons++;
            } else if (node.kind == NodeKind::Projector && std::holds_alternative<ProjectorPayload>(node.payload)) {
                // The `PROJ` it becomes in the walk below, which a splat names.
                projectorOf[n] = projectors++;
            }
        }
        for (const u32 n : recordOrder) {
            const auto* particle = particleAt(n);
            if (particle != nullptr && particle->isCopy() && particle->copyOf < nodeCount &&
                particleOf[particle->copyOf] != kInvalidIndex) {
                copyRecordOf[n] = copyCount++;
            }
        }
    }
    out.particleEmitterCopies.resize(copyCount);
    if (map != nullptr) {
        map->nodeEmitter.assign(nodeCount, kInvalidIndex);
        for (std::size_t n = 0; n < nodeCount; ++n) {
            const auto* particle = particleAt(n);
            map->nodeEmitter[n] = particleOf[n] != kInvalidIndex ? particleOf[n]
                                  : copyRecordOf[n] != kInvalidIndex && particle != nullptr
                                      ? particleOf[particle->copyOf]
                                      : ribbonOf[n];
        }
    }
    // A Warcraft III projector (a splat written in) casts while what it hangs
    // from shows: the nearest keyed visibility at or above it is its `active`,
    // unless it keys its own.
    if (IsWc3(document.assetSource())) {
        std::vector<bool> wc3KeyedVisibility(nodeCount, false);
        std::vector<bool> ownActive(nodeCount, false);
        const u32 activeSub = EmitterPropertySub(static_cast<u32>(ProjectorProperty::Active));
        for (const AnimChannel& channel : model.animChannels.channels) {
            if (channel.target.kind != TrackTarget::Kind::Node || channel.target.node >= nodeCount) {
                continue;
            }
            if (channel.target.channel == Channel::Visibility) {
                wc3KeyedVisibility[channel.target.node] = true;
            } else if (channel.target.channel == Channel::EmitterProperty && channel.target.sub == activeSub) {
                ownActive[channel.target.node] = true;
            }
        }
        for (u32 n = 0; n < nodeCount; ++n) {
            if (projectorOf[n] == kInvalidIndex || ownActive[n]) {
                continue;
            }
            for (u32 up = n; up < nodeCount; up = model.nodes.nodes[up].parent) {
                if (wc3KeyedVisibility[up]) {
                    animContext.projectorSwitches[up].push_back(projectorOf[n]);
                    break;
                }
            }
        }
    }
    m3_emitters::ExportLinks emitterLinks;
    emitterLinks.particleOf = &particleOf;
    emitterLinks.ribbonOf = &ribbonOf;
    emitterLinks.boneOf = &recordBone;
    emitterLinks.projectorOf = &projectorOf;

    for (const std::size_t n : recordOrder) {
        const Node& node = model.nodes.nodes[n];
        // The node's own bone when the pass above gave it one (it carries a
        // rest offset), the nearest ancestor's otherwise -- and its visibility
        // leaf over both, since a record there hides with the node.
        const u32 carrier = boneOf[n] != 0xFFFFu ? boneOf[n] : nearestBone(n);
        const u32 parentBone = recordBoneOf(n);
        if (map != nullptr) {
            map->nodeBone.resize(nodeCount, kInvalidIndex);
            map->nodeVisBone.resize(nodeCount, kInvalidIndex);
            map->nodeBone[n] = carrier == 0xFFFFu ? kInvalidIndex : carrier;
            map->nodeVisBone[n] = parentBone == 0xFFFFu ? kInvalidIndex : parentBone;
        }
        if (!held(n)) {
            continue;
        }
        switch (node.kind) {
        case NodeKind::Attachment: {
            // An ATT_ has no model slot: what a Warcraft III point spawns is the
            // game's to attach, unless a model particle under the point shows
            // it (`cross::CrossWc3Emitters`).
            const auto shownByChild = [&] {
                for (u32 c = 0; c < nodeCount; ++c) {
                    const Node& child = model.nodes.nodes[c];
                    if (child.parent == n && held(c) && child.kind == NodeKind::Sc2ParticleEmitter) {
                        return true;
                    }
                }
                return false;
            };
            if (const auto* payload = std::get_if<AttachmentPayload>(&node.payload);
                payload != nullptr && !payload->asset.path.empty() && !shownByChild()) {
                diagnostics.info(DiagCode::FeatureDropped,
                                 "attachment '" + node.name + "' spawns '" + payload->asset.path +
                                     "'; an ATT_ names no model, so it is not attached",
                                 ElementRef(ElementKind::Node, static_cast<u32>(n)), profile);
            }
            m3::AttachmentPoint point;
            // -1, as every shipped ATT_ states it.
            point.unknown = 0xFFFFFFFFu;
            point.name = node.name;
            point.boneIndex = boneOrOrigin(parentBone);
            if (boneOf[n] == 0xFFFFu) {
                animContext.nodeSlots[n] = {m3_anim::ExportContext::Slot::Attachment,
                                            static_cast<u32>(out.attachmentPoints.size())};
            }
            // Its volumes, on its bone; the addons name that bone and count.
            if (const auto* payload = std::get_if<AttachmentPayload>(&node.payload)) {
                for (std::size_t k = 0; k < payload->sc2Volumes.size(); ++k) {
                    m3::AttachmentVolume volume = RecordOf<m3::AttachmentVolume>(payload->sc2Volumes[k]);
                    volume.bone1 = point.boneIndex;
                    volume.bone2 = point.boneIndex;
                    volume.boneIndex = static_cast<u16>(point.boneIndex);
                    const bool read = k < payload->sc2VolumeAddons.size();
                    out.attachmentVolumesAddon0.push_back(
                        static_cast<u16>(read ? payload->sc2VolumeAddons[k] & 0xFFFFu : point.boneIndex));
                    out.attachmentVolumesAddon1.push_back(static_cast<u16>(
                        read ? payload->sc2VolumeAddons[k] >> 16 : out.attachmentVolumes.size()));
                    out.attachmentVolumes.push_back(std::move(volume));
                }
            }
            out.attachmentPoints.push_back(std::move(point));
            break;
        }
        case NodeKind::Projector: {
            const auto* payload = std::get_if<ProjectorPayload>(&node.payload);
            if (payload == nullptr || projectorOf[n] == kInvalidIndex) {
                break;
            }
            m3::Projector projector = RecordOf<m3::Projector>(payload->record);
            projector.bone = boneOrOrigin(parentBone);
            projector.materialReferenceIndex = payload->materialSlot;
            animContext.nodeSlots[n] = {m3_anim::ExportContext::Slot::Projector, projectorOf[n]};
            out.projections.push_back(std::move(projector));
            break;
        }
        case NodeKind::CollisionShape: {
            // A StarCraft II hit test goes back to its slot; any other
            // collision shape is the Warcraft III crossing's (`CrossHitTests`).
            const auto* payload = std::get_if<CollisionPayload>(&node.payload);
            if (payload == nullptr || payload->shape.hitTest == Sc2HitTest::None || !payload->shape.sc2) {
                break;
            }
            m3::HitTestShape shape = MadeRecordOf<m3::HitTestShape>(*payload->shape.sc2);
            if (payload->shape.hitTest != Sc2HitTest::Tight) {
                // The game tests a fuzzy shape on its bone: one on no bone
                // rides the still root, as every other record does.
                shape.boneIndex = static_cast<u16>(boneOrOrigin(parentBone));
                out.fuzzyHitTestObjects.push_back(std::move(shape));
                break;
            }
            // 0xFFFF is the unset tight shape's own "no bone".
            shape.boneIndex = static_cast<u16>(parentBone);
            // `MODL` holds one tight shape. One on no bone states none (the
            // import's for a model without), so any other takes the slot; of
            // two on bones the first keeps it and the next is tested fuzzy.
            if (out.tightHitTestObject.boneIndex == 0xFFFFu) {
                out.tightHitTestObject = std::move(shape);
            } else if (shape.boneIndex != 0xFFFFu) {
                diagnostics.warn(DiagCode::LossyKindConversion,
                                 "hit test '" + node.name +
                                     "' is a second tight one; the model holds one, so it is written fuzzy",
                                 ElementRef(ElementKind::Node, static_cast<u32>(n)), profile);
                out.fuzzyHitTestObjects.push_back(std::move(shape));
            }
            break;
        }
        case NodeKind::Light: {
            const auto* read = std::get_if<LightPayload>(&node.payload);
            // The record as read when there is one; the fields the document
            // edits go over it.
            m3::Light light = read != nullptr && read->sc2 ? MadeRecordOf<m3::Light>(*read->sc2) : m3::Light{};
            light.boneIndex = static_cast<u16>(boneOrOrigin(parentBone));
            // The record's flags are the ones the editor edits. Without one,
            // the import's copy of them; without that, LightOpaque, which
            // every shipped light states (0x08 on 1,440 of 1,440, Blizzard's
            // two War3_* lights included).
            if (read == nullptr || !read->sc2) {
                light.flags = static_cast<m3::LightFlag>(
                    node.native.find("m3LightFlags") != nullptr
                        ? static_cast<u32>(node.native.value("m3LightFlags"))
                        : static_cast<u32>(m3::LightFlag::LightOpaque));
            }
            if (const auto* payload = std::get_if<LightPayload>(&node.payload)) {
                switch (payload->kind) {
                case LightKind::Spot:
                    light.lightType = m3::LightType::Spot;
                    break;
                case LightKind::Directional:
                    light.lightType = m3::LightType::Directional;
                    break;
                case LightKind::Ambient:
                    diagnostics.warn(DiagCode::FeatureDropped,
                                     "M3 has no ambient light; written as omni",
                                     ElementRef(ElementKind::Node, static_cast<u32>(n)), profile);
                    [[fallthrough]];
                default:
                    light.lightType = m3::LightType::Omni;
                    break;
                }
                light.diffuseColor.initValue = payload->color;
                light.intensityMultiplier.initValue = payload->intensity;
                light.attenuationStart.initValue = payload->attenuationStart;
                light.attenuationEnd = payload->attenuationEnd;
                // The far attenuation's AnimRef rests at the same distance: the
                // struct's `decay` is that AnimRef, not an exponent -- its init
                // equals the plain float on 1,947 of 2,001 sampled shipped
                // lights, the two histograms identical. Left at zero it stated
                // a light that reaches nowhere. A light read from a `LITE`
                // keeps its own range.
                if (!payload->sc2) {
                    light.decay.initValue = payload->attenuationEnd;
                    light.decay.nullValue = payload->attenuationEnd;
                }
                light.hotSpot.initValue = payload->hotSpot;
                light.falloff.initValue = payload->falloff;
            }
            animContext.nodeSlots[n] = {m3_anim::ExportContext::Slot::Light,
                                        static_cast<u32>(out.lights.size())};
            out.lights.push_back(std::move(light));
            break;
        }
        case NodeKind::Camera: {
            const auto* read = std::get_if<CameraPayload>(&node.payload);
            m3::Camera camera = read != nullptr && read->sc2 ? RecordOf<m3::Camera>(*read->sc2) : m3::Camera{};
            camera.name = node.name;
            camera.boneIndex = boneOrOrigin(parentBone);
            if (const auto* payload = std::get_if<CameraPayload>(&node.payload)) {
                camera.fieldOfView.initValue = payload->fov;
                camera.nearClip.initValue = payload->nearClip;
                camera.farClip.initValue = payload->farClip;
            }
            animContext.nodeSlots[n] = {m3_anim::ExportContext::Slot::Camera,
                                        static_cast<u32>(out.cameras.size())};
            out.cameras.push_back(std::move(camera));
            break;
        }
        case NodeKind::Sc2ParticleEmitter: {
            const auto* payload = std::get_if<Sc2ParticleEmitterPayload>(&node.payload);
            if (payload == nullptr) {
                break;
            }
            // The record's own properties are AnimRefs on it, so the slot is the
            // record's even where the node has a bone of its own: its
            // transform rides that bone through `nodeBone` like a light's.
            if (payload->isCopy()) {
                if (copyRecordOf[n] == kInvalidIndex) {
                    diagnostics.warn(DiagCode::DanglingNodeReference,
                                     "particle copy '" + node.name +
                                         "' copies no particle emitter; not written",
                                     ElementRef(ElementKind::Node, static_cast<u32>(n)), profile);
                    break;
                }
                m3::ParticleEmitterCopy copy = m3_emitters::ExportCopy(*payload);
                copy.boneIndex = boneOrOrigin(parentBone);
                animContext.nodeSlots[n] = {m3_anim::ExportContext::Slot::ParticleCopy,
                                            copyRecordOf[n]};
                out.particleEmitterCopies[copyRecordOf[n]] = std::move(copy);
                break;
            }
            if (particleOf[n] == kInvalidIndex) {
                break;
            }
            m3::ParticleEmitter emitter = m3_emitters::ExportParticle(*payload, emitterLinks);
            emitter.boneIndex = boneOrOrigin(parentBone);
            // A copy names its source, and the source lists its copies: every
            // node copying this one, in record order -- the slot order.
            for (const u32 c : recordOrder) {
                const auto* other = particleAt(c);
                if (other != nullptr && copyRecordOf[c] != kInvalidIndex && other->copyOf == n) {
                    emitter.copyIndices.push_back(copyRecordOf[c]);
                }
            }
            animContext.nodeSlots[n] = {m3_anim::ExportContext::Slot::ParticleEmitter,
                                        particleOf[n]};
            out.particleEmitters.push_back(std::move(emitter));
            break;
        }
        case NodeKind::Sc2RibbonEmitter: {
            const auto* payload = std::get_if<Sc2RibbonEmitterPayload>(&node.payload);
            if (payload == nullptr || ribbonOf[n] == kInvalidIndex) {
                break;
            }
            m3::RibbonEmitter ribbon = m3_emitters::ExportRibbon(*payload, emitterLinks);
            ribbon.boneIndex = static_cast<u16>(boneOrOrigin(parentBone));
            animContext.nodeSlots[n] = {m3_anim::ExportContext::Slot::RibbonEmitter,
                                        ribbonOf[n]};
            out.ribbonEmitters.push_back(std::move(ribbon));
            break;
        }
        case NodeKind::ForceField: {
            const auto* payload = std::get_if<ForceFieldPayload>(&node.payload);
            if (payload == nullptr) {
                break;
            }
            m3::Force force = m3_physics::ExportForce(*payload);
            force.boneIndex = frameBoneOf[n] != 0xFFFFu ? frameBoneOf[n] : boneOrOrigin(parentBone);
            force.forceVersion(m3::kCurrentForceVersion);
            animContext.nodeSlots[n] = {m3_anim::ExportContext::Slot::Force,
                                        static_cast<u32>(out.forces.size())};
            out.forces.push_back(std::move(force));
            break;
        }
        case NodeKind::VertexWarp: {
            const auto* payload = std::get_if<VertexWarpPayload>(&node.payload);
            if (payload == nullptr) {
                break;
            }
            m3::Warp warp = m3_physics::ExportWarp(*payload);
            warp.boneIndex = boneOrOrigin(parentBone);
            warp.forceVersion(m3::kCurrentWarpVersion);
            animContext.nodeSlots[n] = {m3_anim::ExportContext::Slot::Warp,
                                        static_cast<u32>(out.warps.size())};
            out.warps.push_back(std::move(warp));
            break;
        }
        default:
            break;
        }
    }


    // A system's fallback channels, which the runtime collects fields with, are
    // the exporter's: the local mask over the channels of the model's own
    // fields, and the world mask as it is (EDIT_MODE_SC2_EFFECTS_PLAN.md X0 L6;
    // all of 65,133 StarCraft II and 37,015 Heroes systems hold exactly that).
    // So a field made in the editor, or a mask edited, pushes in game.
    u32 fieldChannels = 0;
    for (const m3::Force& force : out.forces) {
        fieldChannels |= force.localChannels;
    }
    for (m3::ParticleEmitter& particle : out.particleEmitters) {
        particle.localForcesFallback = static_cast<u16>(particle.localForces & fieldChannels);
        particle.worldForcesFallback = particle.worldForces;
    }
    for (m3::RibbonEmitter& ribbon : out.ribbonEmitters) {
        ribbon.localForcesFallback = static_cast<u16>(ribbon.localForces & fieldChannels);
        ribbon.worldForcesFallback = ribbon.worldForces;
    }

    // --- materials ----------------------------------------------------------
    m3_core::Context context;
    // The version written, which is not `targetVersion` when that was 0.
    context.modelVersion = static_cast<u32>(out.getVersion());
    context.textureRefs = &document.textures;
    // The pass fold's inputs (WC3_SD_MATERIAL_TO_SC2_DESIGN.md §5): whether the
    // stacks are Warcraft III's, what the caller learned about the textures'
    // alpha, and where a composite's section entries may go -- after the slots.
    context.warcraftPasses = IsWc3(document.assetSource());
    context.exactPasses = settings.exactPasses;
    if (!settings.textureAlphaClasses.empty()) {
        context.textureAlphaClasses = &settings.textureAlphaClasses;
    }
    context.compositeSections = true;
    context.materialMapBase = static_cast<u32>(model.materialSlots.size());
    for (const TextureRef& ref : document.textures) {
        context.texturesByPath.emplace_back(ref.path,
                                            static_cast<u32>(context.texturesByPath.size()));
    }
    // One map entry per slot, so a batch's `materialIndex` is the slot index.
    // Resolved at the set's DEFAULT look, not look 0: a Diablo III document
    // carries one material per (slot, look) and the converter was told which
    // look this export wears (`D3ImportOptions::materialLook` set it).
    const ProfileMaterialSet* exportSet = model.setFor(profile);
    const u32 exportLook = exportSet != nullptr ? exportSet->defaultLook : 0u;
    // What a section that wears no material draws with, as `toMdx` writes one
    // blank for them: a slot this profile binds nothing to, and (below) a
    // section naming no slot, an editor's new mesh. A batch names a map entry;
    // 0xFFFF named none, so the region drew nowhere, and an unbound slot's empty
    // entry drew the first standard material, another slot's.
    std::optional<m3::MaterialMap> blank;
    const auto blankMap = [&]() {
        if (!blank) {
            blank = m3_core::ExportBlankMaterial(out, profile, diagnostics);
        }
        return *blank;
    };
    for (std::size_t slot = 0; slot < model.materialSlots.size(); ++slot) {
        const Material* material = Resolve(model, static_cast<u32>(slot), profile, exportLook);
        if (material == nullptr) {
            out.materialMaps.push_back(blankMap());
            animContext.materialOrdinals.emplace_back();
            diagnostics.warn(DiagCode::SlotNotBound,
                             "slot " + model.materialSlots[slot] + " has no material",
                             ElementRef(ElementKind::Slot, static_cast<u32>(slot)), profile);
            continue;
        }
        // Which of the material's passes carry an alpha or texture-id track:
        // the fold's coverage switch and flipbook rules read them.
        m3_core::ExportHints hints;
        for (const AnimChannel& entry : model.animChannels.channels) {
            if (entry.target.kind != TrackTarget::Kind::MaterialLayer ||
                entry.target.material.profile != profile ||
                entry.target.material.slot != static_cast<u32>(slot) ||
                entry.target.sub == kWholeMaterial || entry.target.sub >= 64) {
                continue;
            }
            if (entry.target.channel == Channel::Alpha) {
                hints.alphaTrackedOrdinals |= u64{1} << entry.target.sub;
            } else if (entry.target.channel == Channel::TextureIndex) {
                hints.textureIndexTrackedOrdinals |= u64{1} << entry.target.sub;
            }
        }
        std::vector<u32> slotOrdinals;
        m3_core::ExportReport report;
        out.materialMaps.push_back(m3_core::ExportMaterial(*material, profile, context, out,
                                                           diagnostics, &slotOrdinals, &hints,
                                                           &report));
        animContext.materialOrdinals.push_back(std::move(slotOrdinals));
        if (report.coverageSwitchOrdinal != kInvalidIndex) {
            animContext.coverageSwitches.emplace(static_cast<u32>(slot),
                                                 report.coverageSwitchOrdinal);
        }
    }
    // A composite's sections name map entries of their own; they go after the
    // slots so a batch's `materialIndex` stays the slot index.
    for (const m3::MaterialMap& trailing : context.trailingMaps) {
        out.materialMaps.push_back(trailing);
        animContext.materialOrdinals.emplace_back();
    }
    context.trailingMaps.clear();
    // A section naming no slot draws the blank through an entry after every
    // other, so that no slot's index moves.
    const u32 slotCount = static_cast<u32>(model.materialSlots.size());
    u32 blankEntry = kInvalidIndex;
    for (const Mesh& mesh : model.meshes) {
        bool unmaterialed = mesh.sections.empty() && slotCount == 0;
        for (const MeshSection& section : mesh.sections) {
            unmaterialed |= section.materialSlot >= slotCount && SectionDrawnIn(section, profile);
        }
        if (unmaterialed && blankEntry == kInvalidIndex) {
            blankEntry = static_cast<u32>(out.materialMaps.size());
            out.materialMaps.push_back(blankMap());
            animContext.materialOrdinals.emplace_back();
        }
    }
    // The entry a section's slot draws, before a tint's copy.
    const auto slotEntry = [slotCount, blankEntry](u32 slot) { return slot < slotCount ? slot : blankEntry; };

    // --- geometry -----------------------------------------------------------
    //
    // One division for the whole model, one region per mesh section. The game
    // (and this build's renderer) draws `divisions[0]` and nothing after it,
    // so a division per mesh silently dropped every mesh but the first the
    // moment a document carried more than one -- which a shipped `.m3` never
    // does (one division is the format's own shape; Blizzard's own Warcraft
    // III conversions put seven regions in one division) but every
    // cross-profile document did. Every region writes into the model's single
    // vertex buffer, so their `firstVertex` runs are the concatenation of the
    // meshes'.
    const M3Declaration declaration = DeclarationOf(model, profile);
    const std::size_t uvCount = declaration.uvSets;
    const bool hasColor = declaration.color;
    geom::RenderMeshDesc desc = RegionDesc(declaration);
    desc.includeSkin = true;
    desc.maxInfluences = Profile(profile).maxBoneInfluences;
    // Node indices, not bone slots: a byte wraps node 256 onto node 0 before
    // `boneOf` ever sees it.
    desc.blendIndexEncoding = utils::AttributeEncoding::UInt16;
    const SkinSkeleton skinSkeleton(model.nodes);
    skinSkeleton.describe(desc);

    M3VertexEncoder encoder(uvCount, hasColor);
    std::size_t writtenVertices = 0;
    m3::MeshDivision division;

    // Every standard material a slot draws with: one, or a composite's
    // sections -- a geoset's tint or fade reaches every pass.
    const auto standardsOf = [&out](u32 slot) {
        std::vector<u32> targets;
        const m3::MaterialMap& map = out.materialMaps[slot];
        if (map.materialType == m3::MaterialType::Standard) {
            targets.push_back(map.materialIndex);
        } else if (map.materialType == m3::MaterialType::Composite &&
                   map.materialIndex < out.compositeMaterials.size()) {
            for (const m3::CompositeSection& section :
                 out.compositeMaterials[map.materialIndex].sections) {
                if (section.materialIndex < out.materialMaps.size() &&
                    out.materialMaps[section.materialIndex].materialType ==
                        m3::MaterialType::Standard) {
                    targets.push_back(out.materialMaps[section.materialIndex].materialIndex);
                }
            }
        }
        return targets;
    };
    // The static half of a Warcraft III geoset animation, and its colour keys.
    // The tint rides a Color-flag emissive layer on the Mod op, which the
    // shader multiplies into the lit colour (or, after an additive emissive,
    // into the emissive) -- where every one of the 604 static geoset colours
    // found in Blizzard's own conversions sits. A partial static alpha rides
    // the alpha carrier a fade would.
    //
    // A material belongs to every geoset that draws with it, and a geoset
    // animation to one geoset. Where the sections drawing a standard material
    // disagree on their tint or their fade, each other signature draws a copy of
    // the material and carries its own (52 of the 751 tinted shipped geosets,
    // and 44 geosets on 17 materials a fade would otherwise take whole --
    // GryphonRider's body under one fading geoset). A composite keeps the old
    // rule: its carrier is planted only where every section agrees.
    const auto tintOf = [&model](const MeshSection& section, u32 mesh, u32 sectionIndex) {
        std::string signature;
        for (const char* name : {"geosetColorR", "geosetColorG", "geosetColorB", "geosetAlpha"}) {
            const NativeBag::Entry* entry = section.native.find(name);
            signature += entry != nullptr ? std::to_string(entry->value) : std::string("-");
            signature += ',';
        }
        for (const AnimChannel& entry : model.animChannels.channels) {
            if (entry.target.kind == TrackTarget::Kind::Section && entry.target.mesh == mesh &&
                entry.target.sub == sectionIndex && entry.target.channel == Channel::Color) {
                signature += "keyed" + std::to_string(entry.id);
            }
        }
        return signature;
    };
    // A Warcraft III geoset "visibility" arrives as a Section ALPHA channel
    // (GEOA is an alpha track). Only a binary, step-interpolated one is a gate;
    // a fade needs a layer alpha and drawing it un-faded beats hiding it
    // outright.
    const auto binaryStep = [&document](u32 channelId) {
        bool any = false;
        for (const Clip& clip : document.clips) {
            // Another model's clips key ids of its own table.
            if (clip.model != 0) {
                continue;
            }
            for (const SubTrackContainer& container : clip.containers) {
                for (const SubTrack& track : container.subTracks) {
                    if (track.channel != channelId) {
                        continue;
                    }
                    any = true;
                    const f32* values = reinterpret_cast<const f32*>(track.values.data());
                    const std::size_t perKey = ValuesPerKey(track.interp);
                    const std::size_t count = track.values.size() / (perKey * sizeof(f32));
                    // A one-key track steps by definition -- the WoW hide idiom
                    // is one zero key, tagged with whatever interp the file
                    // happened to carry.
                    if (track.interp != Interpolation::Step && count > 1) {
                        return false;
                    }
                    for (std::size_t k = 0; k < count; ++k) {
                        if (values[k * perKey] > 0.01f && values[k * perKey] < 0.99f) {
                            return false;
                        }
                    }
                }
            }
        }
        return any;
    };
    const auto fadeOf = [&model, &binaryStep](u32 mesh, u32 sectionIndex) {
        std::string signature;
        for (const AnimChannel& entry : model.animChannels.channels) {
            if (entry.target.kind == TrackTarget::Kind::Section && entry.target.mesh == mesh &&
                entry.target.sub == sectionIndex && entry.target.channel == Channel::Alpha &&
                !binaryStep(entry.id)) {
                signature += "fade" + std::to_string(entry.id);
            }
        }
        return signature;
    };
    const bool warcraftMaterials = IsWc3(document.assetSource());
    std::map<u32, std::string> slotTint;
    std::set<u32> slotTintShared;
    // The material map entry a section draws, where it is not its slot's.
    std::map<std::pair<u32, u32>, u32> sectionDrawSlot;
    std::map<std::pair<u32, std::string>, u32> slotCopy;
    for (std::size_t m = 0; m < model.meshes.size(); ++m) {
        const Mesh& mesh = model.meshes[m];
        for (std::size_t s = 0; s < mesh.sections.size(); ++s) {
            const u32 slot = slotEntry(mesh.sections[s].materialSlot);
            const std::string signature =
                tintOf(mesh.sections[s], static_cast<u32>(m), static_cast<u32>(s)) +
                (warcraftMaterials ? fadeOf(static_cast<u32>(m), static_cast<u32>(s))
                                   : std::string());
            const auto [entry, fresh] = slotTint.emplace(slot, signature);
            if (fresh || entry->second == signature) {
                continue;
            }
            if (!warcraftMaterials || slot >= out.materialMaps.size() ||
                out.materialMaps[slot].materialType != m3::MaterialType::Standard ||
                out.materialMaps[slot].materialIndex >= out.standardMaterials.size()) {
                slotTintShared.insert(slot);
                continue;
            }
            const auto [copy, made] = slotCopy.emplace(std::make_pair(slot, signature), 0u);
            if (made) {
                m3::MaterialMap copyMap = out.materialMaps[slot];
                m3::StandardMaterial material = out.standardMaterials[copyMap.materialIndex];
                material.name +=
                    "_" + std::to_string(animContext.materialClones[slot].size() + 1);
                copyMap.materialIndex = static_cast<u32>(out.standardMaterials.size());
                out.standardMaterials.push_back(std::move(material));
                copy->second = static_cast<u32>(out.materialMaps.size());
                out.materialMaps.push_back(copyMap);
                std::vector<u32> ordinals = slot < animContext.materialOrdinals.size()
                                                ? animContext.materialOrdinals[slot]
                                                : std::vector<u32>{};
                animContext.materialOrdinals.push_back(std::move(ordinals));
                animContext.materialClones[slot].push_back(copy->second);
            }
            sectionDrawSlot[{static_cast<u32>(m), static_cast<u32>(s)}] = copy->second;
        }
    }
    std::set<std::pair<u32, u32>> tinted;
    // Geoset fades reported as dropped, once each however many batches draw them.
    std::set<u32> fadesDropped;
    const auto plantGeosetTint = [&](m3::Model& target, const MeshSection& section, u32 mesh,
                                     u32 sectionIndex, u32 slot, u16 gate) {
        const auto floatOf = [&section](const char* name, f32& value) {
            const NativeBag::Entry* entry = section.native.find(name);
            if (entry == nullptr) {
                return false;
            }
            value = std::bit_cast<f32>(static_cast<u32>(entry->value));
            return true;
        };
        Vector3f rest{1.0f, 1.0f, 1.0f};
        const bool staticColor = floatOf("geosetColorR", rest.x) &&
                                 floatOf("geosetColorG", rest.y) &&
                                 floatOf("geosetColorB", rest.z);
        f32 alpha = 1.0f;
        const bool staticAlpha = floatOf("geosetAlpha", alpha);
        const AnimChannel* keyedColor = nullptr;
        bool keyedAlpha = false;
        for (const AnimChannel& entry : model.animChannels.channels) {
            if (entry.target.kind != TrackTarget::Kind::Section || entry.target.mesh != mesh ||
                entry.target.sub != sectionIndex) {
                continue;
            }
            if (entry.target.channel == Channel::Color) {
                keyedColor = &entry;
            } else if (entry.target.channel == Channel::Alpha) {
                keyedAlpha = true;
            }
        }
        const bool tint = staticColor || keyedColor != nullptr;
        const bool fadeOnly = staticAlpha && !keyedAlpha &&
                              gate == static_cast<u16>(kSectionAlwaysDrawn);
        if ((!tint && !fadeOnly) || !tinted.emplace(mesh, sectionIndex).second) {
            return;
        }
        if (slotTintShared.count(slot) != 0) {
            diagnostics.warn(DiagCode::FeatureDropped,
                             "geoset '" + section.name +
                                 "' is tinted or partly transparent, and shares its composite "
                                 "material with a geoset that is not; neither is written",
                             ElementRef(ElementKind::Mesh, mesh), profile);
            return;
        }
        const auto byte = [](f32 unit) {
            return static_cast<u8>(std::clamp(unit, 0.0f, 1.0f) * 255.0f + 0.5f);
        };
        for (const u32 matIndex : standardsOf(slot)) {
            if (matIndex >= target.standardMaterials.size()) {
                continue;
            }
            m3::StandardMaterial& mat = target.standardMaterials[matIndex];
            if (tint) {
                u8 which = 0;
                if (!mat.emissiveLayer1.has_value()) {
                    which = 1;
                } else if (!mat.emissiveLayer2.has_value()) {
                    which = 2;
                }
                if (which == 0) {
                    diagnostics.warn(DiagCode::FeatureDropped,
                                     "geoset '" + section.name +
                                         "' is tinted, and its material has no free emissive "
                                         "layer to carry the tint",
                                     ElementRef(ElementKind::Mesh, mesh), profile);
                } else {
                    m3::TextureLayer carrier;
                    carrier.flags = m3::TextureLayerFlag::Color;
                    carrier.color.initValue =
                        m3::ColorBGRA{byte(rest.z), byte(rest.y), byte(rest.x), 255};
                    // The null stays 0. The engine writes a layer colour only
                    // when its init differs from its null or it animates, so a
                    // still tint restated as its null was never written and the
                    // Mod multiplied whatever the slot held: an additive tinted
                    // geoset vanished in the editor.
                    carrier.rgbMultiply.initValue = 1.0f;
                    carrier.rgbMultiply.nullValue = 1.0f;
                    carrier.mapAlpha.initValue = 1.0f;
                    carrier.mapAlpha.nullValue = 1.0f;
                    (which == 1 ? mat.emissiveLayer1 : mat.emissiveLayer2) = std::move(carrier);
                    (which == 1 ? mat.emissiveBlendMode1 : mat.emissiveBlendMode2) =
                        m3::LayerBlendOp::Mod;
                    if (keyedColor != nullptr) {
                        animContext.sectionColorLayers[keyedColor->id].emplace_back(matIndex,
                                                                                     which);
                    }
                }
            }
            if (fadeOnly) {
                u8 which = 0;
                if (!mat.alphaLayer1.has_value()) {
                    which = 1;
                } else if (!mat.alphaLayer2.has_value()) {
                    which = 2;
                }
                if (which == 0) {
                    diagnostics.warn(DiagCode::FeatureDropped,
                                     "geoset '" + section.name +
                                         "' is partly transparent, and its material has no free "
                                         "alpha layer to carry it",
                                     ElementRef(ElementKind::Mesh, mesh), profile);
                    continue;
                }
                m3::TextureLayer carrier;
                carrier.flags = m3::TextureLayerFlag::Color;
                carrier.color.initValue = m3::ColorBGRA{255, 255, 255, 255};
                carrier.rgbMultiply.initValue = 1.0f;
                // Null 1, like the tint's: a still map alpha at its null is
                // never written.
                carrier.mapAlpha.initValue = alpha;
                (which == 1 ? mat.alphaLayer1 : mat.alphaLayer2) = std::move(carrier);
            }
        }
    };

    // Which sections are cloth (WEM_PHYSICS_DESIGN.md §6): a cage is one vertex
    // per mesh vertex, and neither a cage nor a bound section is split or
    // skipped, because each is ONE region a PHCL or a PHAC names.
    m3_physics::ClothEmission clothEmission = m3_physics::PlanClothEmission(model);
    // Every region each section became, for the mesh emitters that name it.
    std::map<std::pair<u32, u32>, std::vector<u32>> sectionRegions;
    if (map != nullptr) {
        map->sectionRegion.assign(model.meshes.size(), {});
        for (std::size_t m = 0; m < model.meshes.size(); ++m) {
            map->sectionRegion[m].assign(model.meshes[m].sections.size(), kInvalidIndex);
        }
        map->regionMesh.clear();
        map->regionSection.clear();
        map->regionElements.clear();
        map->regionPalette.clear();
        map->regionSkin.clear();
    }

    for (std::size_t m = 0; m < model.meshes.size(); ++m) {
        const Mesh& mesh = model.meshes[m];
        const bool warcraftDocument = IsWc3(document.assetSource());
        const geom::RenderMesh render = geom::BuildRenderMesh(mesh, desc);
        diagnostics.append(render.diagnostics);

        const std::vector<Vector3f> positions = render.vertices.getPositions();
        const std::vector<Vector3f> normals = render.vertices.getNormals();
        const std::vector<Vector4f> tangents = render.vertices.getTangents();
        std::array<std::vector<Vector2f>, M3VertexEncoder::kMaxUvSets> uvSets;
        for (std::size_t u = 0; u < uvCount; ++u) {
            uvSets[u] = render.vertices.getUVs(u);
        }
        // `UInt8` is an integer encoding: the components come back 0..255, not
        // 0..1, so they are the bytes the blob wants.
        const std::vector<Vector4f> colors =
            hasColor ? render.vertices.getColors() : std::vector<Vector4f>{};
        const std::vector<std::array<u32, 4>> boneIndices = render.vertices.getBoneIndices();
        const std::vector<std::array<f32, 4>> boneWeights = render.vertices.getBoneWeights();

        // The run each render vertex was last counted in, across every range.
        std::vector<u32> runOf(positions.size(), kInvalidIndex);
        u32 runCount = 0;
        for (const geom::RenderRange& range : render.ranges) {
            // What this export must NOT draw (D3_TO_SC2_DESIGN.md §4). A
            // cross-profile `Hidden` section is a variant that is not worn,
            // and it cannot ride `RegionFlag::Hidden` — StarCraft II reads
            // that bit as the cloth-pair marker, never as "do not draw", so a
            // flagged region draws anyway. Only an m3-native section (its bag
            // carries the verbatim `regionFlags`) keeps emitting under the
            // flag, because there the bit really is the pair marker the round
            // trip must preserve. The second rule is Diablo III's per-look
            // bit: `MaterialFlags::Invisible` is the material saying this
            // piece is not worn under the export's look.
            const bool cageRange = clothEmission.isCage(static_cast<u32>(m), range.section);
            const bool boundRange = clothEmission.isBound(static_cast<u32>(m), range.section);
            // Nothing to draw and no region of its own to keep: a division with
            // no regions (a decal's, a splat's, an emitter-only model's) reads
            // back as an empty mesh, and writing it a region would add one.
            if (range.indexCount == 0 &&
                (range.section >= mesh.sections.size() ||
                 mesh.sections[range.section].native.find("regionFlags") == nullptr)) {
                continue;
            }
            if (range.section < mesh.sections.size() && !cageRange && !boundRange) {
                const MeshSection& skipTest = mesh.sections[range.section];
                // A profile mask that leaves this profile out draws it nowhere
                // here, as `toMdx` reads it (a fracture's whole mesh behind its
                // pieces). An m3-native one keeps its region, batchless below.
                if ((hasFlag(skipTest.flags, SectionFlags::Hidden) || !SectionDrawnIn(skipTest, profile)) &&
                    skipTest.native.find("regionFlags") == nullptr) {
                    continue;
                }
            }
            if (const Material* bound =
                    Resolve(model, range.materialSlot, profile, exportLook);
                bound != nullptr &&
                hasFlag(bound->Common().flags, MaterialFlags::Invisible)) {
                continue;
            }
            // A region carries ONE bone palette, and the vertex shader holds a
            // fixed number of matrix registers for it: no shipped v5 region
            // names more than 63 bones -- exactly 63 in 436 of the corpus's
            // 67,320 regions and 64 in none of them -- and a draw whose palette
            // overruns the registers fails with D3DERR_INVALIDCALL. The Galaxy
            // editor answers that by queueing a device reset, so it recurs every
            // frame and the viewport stays black with the model loaded and no
            // complaint made about the model. A range whose skin needs more
            // bones is split into as many regions as it takes; they share the
            // material, so each gets its own batch naming it.
            const u32 paletteLimit = Profile(profile).maxBonesPerPalette;

            // The distinct bones one vertex skins to. A corner names at most
            // four, so a triangle names at most twelve, and no profile states a
            // cap under twelve -- one would be unsatisfiable.
            const auto bonesOf = [&](u32 source, std::array<u32, 4>& slots) -> std::size_t {
                std::size_t n = 0;
                for (std::size_t k = 0; k < 4; ++k) {
                    if (source >= boneIndices.size() || source >= boneWeights.size() ||
                        boneWeights[source][k] <= 0.0f) {
                        continue;
                    }
                    const u32 node = boneIndices[source][k];
                    const u32 bone = node < boneOf.size() ? boneOf[node] : 0xFFFFu;
                    if (bone != 0xFFFFu &&
                        std::find(slots.begin(), slots.begin() + n, bone) == slots.begin() + n) {
                        slots[n++] = bone;
                    }
                }
                return n;
            };

            // Whole triangles, in order, so every run is a contiguous slice of
            // the face buffer -- which is all a region's `firstIndex` can state.
            // A run also closes before it needs a 65,537th vertex: a face corner
            // is a u16 into its region's own slice, and a mesh made of several
            // shipped regions can hold more than one region may.
            std::vector<std::pair<u32, u32>> runs;
            {
                constexpr u32 kRegionVertices = 0x10000u;
                const u32 corners = range.indexCount - range.indexCount % 3;
                std::vector<u32> window;
                std::vector<u32> adding;
                u32 run = runCount++;
                u32 vertices = 0;
                u32 first = 0;
                for (u32 i = 0; i < corners; i += 3) {
                    // Twice at most: once against the running window, and again
                    // against an empty one after the run is closed.
                    u32 fresh = 0;
                    for (int pass = 0; pass < 2; ++pass) {
                        adding.clear();
                        fresh = 0;
                        for (u32 c = 0; c < 3; ++c) {
                            const u32 index = render.indices[range.firstIndex + i + c];
                            const bool repeat =
                                (c > 0 && render.indices[range.firstIndex + i] == index) ||
                                (c > 1 && render.indices[range.firstIndex + i + 1] == index);
                            if (index < runOf.size() && runOf[index] != run && !repeat) {
                                ++fresh;
                            }
                            std::array<u32, 4> slots{};
                            const std::size_t n =
                                index < positions.size() ? bonesOf(index, slots) : 0;
                            for (std::size_t s = 0; s < n; ++s) {
                                if (std::find(window.begin(), window.end(), slots[s]) ==
                                        window.end() &&
                                    std::find(adding.begin(), adding.end(), slots[s]) ==
                                        adding.end()) {
                                    adding.push_back(slots[s]);
                                }
                            }
                        }
                        const bool bonesFit = window.empty() || paletteLimit == 0 ||
                                              window.size() + adding.size() <= paletteLimit;
                        if (i == first || cageRange || boundRange ||
                            (bonesFit && vertices + fresh <= kRegionVertices)) {
                            break;
                        }
                        runs.emplace_back(first, i - first);
                        first = i;
                        window.clear();
                        run = runCount++;
                        vertices = 0;
                    }
                    window.insert(window.end(), adding.begin(), adding.end());
                    for (u32 c = 0; c < 3; ++c) {
                        const u32 index = render.indices[range.firstIndex + i + c];
                        if (index < runOf.size()) {
                            runOf[index] = run;
                        }
                    }
                    vertices += fresh;
                }
                // The tail, and with it any corners a range short of a whole
                // triangle left over: they stay on the last run, not dropped.
                runs.emplace_back(first, range.indexCount - first);
            }

            const std::size_t firstRegion = division.regions.size();
            for (const std::pair<u32, u32>& run : runs) {
                m3::Region region;
                region.index = static_cast<u32>(division.regions.size());
                region.firstVertex = static_cast<u32>(writtenVertices);
                region.firstIndex = static_cast<u32>(division.faces.size());
                region.indexCount = run.second;
                // `M3VertexEncoder` writes `uv * 2048`, so the pair that reads it
                // back is the stock one. Stated rather than left at the struct's
                // uninitialised float, which a v5 reader would take literally --
                // and the region says it is a v5 record, or nothing reads them.
                region.setVersion(5);
                region.uvScale = 16.0f;
                region.uvOffset = 0.0f;
                region.firstBoneLookup = static_cast<u16>(out.boneLookup.size());

                bool carriedRoot = false;
                if (range.section < mesh.sections.size()) {
                    const MeshSection& section = mesh.sections[range.section];
                    // The bag names a node; the region names that node's bone.
                    const u32 rootBone = boneOfNode(section.native.value(kSectionRootBone, -1), false);
                    carriedRoot = rootBone != 0xFFFFu;
                    if (carriedRoot) {
                        region.rootBone = static_cast<u16>(rootBone);
                    }
                    region.flags = static_cast<m3::RegionFlag>(
                        static_cast<u32>(section.native.value(
                            "regionFlags", hasFlag(section.flags, SectionFlags::Hidden)
                                               ? static_cast<i64>(m3::RegionFlag::Hidden)
                                               : 0)));
                }
                // The cloth pair's flags come from the cloth records: a cage
                // is Hidden|ClothSimulated, a bound region
                // Hidden|Placeholder|ClothInfluenced, and a region no cloth
                // names claims neither.
                {
                    constexpr u32 kClothBits = 0xFu;
                    u32 flags = static_cast<u32>(region.flags);
                    if (cageRange) {
                        flags = (flags & ~kClothBits) | 0x5u;
                    } else if (boundRange) {
                        flags = (flags & ~kClothBits) | 0xBu;
                    } else if ((flags & 0xCu) != 0) {
                        flags &= ~kClothBits;
                    }
                    region.flags = static_cast<m3::RegionFlag>(flags);
                }

                // A region owns its vertices. Its faces index them from its own
                // `firstVertex`, and -- the reason it must own them -- a vertex's
                // four bone indices are slots in *this* region's bone-lookup
                // window, so the same vertex shared by two regions with different
                // windows could not be encoded once. Regions therefore get
                // disjoint slices of the model's one buffer, exactly as a shipped
                // `.m3` has them, and a vertex two regions use is written twice.
                std::vector<u32> window;
                const auto slotFor = [&window](u32 bone) -> u8 {
                    for (std::size_t i = 0; i < window.size(); ++i) {
                        if (window[i] == bone) {
                            return static_cast<u8>(i);
                        }
                    }
                    window.push_back(bone);
                    return static_cast<u8>(window.size() - 1);
                };

                // Source order: the region's vertices in the order the mesh
                // numbers them, which for an `.m3` round trip is the file's own.
                // A cage keys by mesh vertex instead of render vertex: its
                // particles are its vertices, one each whatever its corners say,
                // and the client never draws it.
                const auto keyOf = [&](u32 index) {
                    return cageRange && index < render.vertexToWemVertex.size()
                               ? render.vertexToWemVertex[index]
                               : index;
                };
                u32 keySpace = static_cast<u32>(positions.size());
                if (cageRange) {
                    keySpace = 0;
                    for (const u32 wem : render.vertexToWemVertex) {
                        keySpace = std::max(keySpace, wem + 1);
                    }
                }
                std::vector<u32> firstOf(keySpace, kInvalidIndex);
                for (u32 i = 0; i < run.second; ++i) {
                    const u32 index = render.indices[range.firstIndex + run.first + i];
                    if (index < positions.size() && firstOf[keyOf(index)] == kInvalidIndex) {
                        firstOf[keyOf(index)] = index;
                    }
                }
                std::vector<u32> localOf(keySpace, kInvalidIndex);
                std::vector<u32> sourceOf;
                std::vector<u32> keyOfEmitted;
                for (u32 key = 0; key < keySpace; ++key) {
                    if (firstOf[key] != kInvalidIndex) {
                        localOf[key] = static_cast<u32>(sourceOf.size());
                        sourceOf.push_back(firstOf[key]);
                        keyOfEmitted.push_back(key);
                    }
                }
                for (u32 i = 0; i < run.second; ++i) {
                    const u32 index = render.indices[range.firstIndex + run.first + i];
                    if (index >= positions.size()) {
                        diagnostics.warn(
                            DiagCode::IndexOutOfRange, "face corner past the mesh's vertex buffer",
                            ElementRef(ElementKind::Mesh, static_cast<u32>(m)), profile);
                        division.faces.push_back(0);
                        continue;
                    }
                    division.faces.push_back(static_cast<u16>(localOf[keyOf(index)]));
                }
                m3_physics::CageRegion* cageRecord = nullptr;
                if (cageRange) {
                    cageRecord = &clothEmission.cages[{static_cast<u32>(m), range.section}];
                    cageRecord->region = static_cast<u32>(division.regions.size());
                    cageRecord->vertices = keyOfEmitted;
                } else if (boundRange) {
                    m3_physics::BoundRegion& bound =
                        clothEmission.bound[{static_cast<u32>(m), range.section}];
                    bound.region = static_cast<u32>(division.regions.size());
                    for (const u32 index : sourceOf) {
                        bound.vertices.push_back(index < render.vertexToWemVertex.size()
                                                     ? render.vertexToWemVertex[index]
                                                     : kInvalidIndex);
                    }
                }
                if (map != nullptr && range.section < map->sectionRegion[m].size() &&
                    map->sectionRegion[m][range.section] == kInvalidIndex) {
                    map->sectionRegion[m][range.section] = static_cast<u32>(division.regions.size());
                }
                if (sourceOf.size() > 0x10000u) {
                    diagnostics.warn(DiagCode::IndexWidthExceeded,
                                     "region needs " + std::to_string(sourceOf.size()) +
                                         " vertices, past the u16 index a face corner is",
                                     ElementRef(ElementKind::Mesh, static_cast<u32>(m)), profile);
                }

                // The stock pair spans [-16, 16); a region whose UVs leave it (a
                // texture tiled past 16 times) reads its own, centred on them,
                // where the stock one clamped them.
                M3VertexEncoder::UvPair uvPair;
                {
                    f32 lo = 0.0f;
                    f32 hi = 0.0f;
                    for (const u32 source : sourceOf) {
                        for (std::size_t u = 0; u < uvCount; ++u) {
                            if (source < uvSets[u].size()) {
                                const Vector2f& uv = uvSets[u][source];
                                lo = (std::min)({lo, uv.x, uv.y});
                                hi = (std::max)({hi, uv.x, uv.y});
                            }
                        }
                    }
                    if (lo < -m3::kStockUvSpan || hi >= m3::kStockUvSpan) {
                        uvPair.offset = 0.5f * (lo + hi);
                        uvPair.scale = 0.5f * (hi - lo);
                        region.uvScale = uvPair.scale;
                        region.uvOffset = uvPair.offset;
                    }
                }

                bool rigid = true;
                WrittenGeosetSkin writtenSkin;
                for (u32 source : sourceOf) {
                    // Packed into the leading slots -- an influence on a node that is not
                    // a bone leaves no gap -- so a one-bone vertex names its bone in slot 0.
                    std::array<std::pair<f32, u8>, 4> influences{};
                    std::array<u32, 4> globalBones{0, 0, 0, 0};
                    std::array<u32, 4> nodes{0, 0, 0, 0};
                    std::size_t count = 0;
                    for (std::size_t k = 0; k < 4; ++k) {
                        if (source >= boneIndices.size() || source >= boneWeights.size() ||
                            boneWeights[source][k] <= 0.0f) {
                            continue;
                        }
                        const u32 node = boneIndices[source][k];
                        u32 bone = node < boneOf.size() ? boneOf[node] : 0xFFFFu;
                        // A node with no bone of its own (an identity attachment,
                        // an event) moves with the nearest bone above it; dropped,
                        // its vertices lost that weight, or all of it.
                        if (bone == 0xFFFFu && node < model.nodes.size()) {
                            bone = nearestBone(node);
                            influencesRedirected += bone != 0xFFFFu ? 1u : 0u;
                        }
                        if (bone == 0xFFFFu) {
                            continue;
                        }
                        globalBones[count] = bone;
                        nodes[count] = node;
                        influences[count++] = {std::clamp(boneWeights[source][k], 0.0f, 1.0f),
                                               slotFor(bone)};
                    }
                    std::array<f32, 4> shares{0, 0, 0, 0};
                    std::array<u8, 4> indices{0, 0, 0, 0};
                    for (std::size_t k = 0; k < count; ++k) {
                        shares[k] = influences[k].first;
                        indices[k] = influences[k].second;
                    }
                    const std::array<u8, 4> weights = skinning::QuantizeWeights(shares, count);
                    if (map != nullptr) {
                        std::vector<WrittenInfluence>& said = writtenSkin.influences.emplace_back();
                        for (std::size_t k = 0; k < count; ++k) {
                            if (weights[k] != 0) {
                                said.push_back({nodes[k], static_cast<f32>(weights[k]) / 255.0f, weights[k]});
                            }
                        }
                        std::stable_sort(said.begin(), said.end(), [](const WrittenInfluence& a, const WrittenInfluence& b) {
                            return a.byte > b.byte;
                        });
                        if (count == 0) {
                            writtenSkin.unbound.push_back(static_cast<u32>(writtenSkin.influences.size() - 1));
                        }
                    }
                    // A cage vertex's skin is its particle's anchors, and PHCL
                    // states them as global bone bytes.
                    if (cageRecord != nullptr) {
                        u32 packedBones = 0;
                        u32 packedWeights = 0;
                        for (std::size_t k = 0; k < count; ++k) {
                            if (globalBones[k] > 0xFFu) {
                                diagnostics.warn(DiagCode::ClothAnchorBoneOutOfRange,
                                                 "a cloth anchor names bone " +
                                                     std::to_string(globalBones[k]) +
                                                     ", past the byte PHCL stores",
                                                 ElementRef(ElementKind::Mesh, static_cast<u32>(m)),
                                                 profile);
                                continue;
                            }
                            packedBones |= globalBones[k] << (8 * k);
                            packedWeights |= static_cast<u32>(weights[k]) << (8 * k);
                        }
                        cageRecord->bones.push_back(packedBones);
                        cageRecord->weights.push_back(packedWeights);
                    }
                    rigid = rigid && count <= 1;
                    // A mesh with no tangent layer -- one imported from a format that
                    // has none -- gets the neutral frame the format's own default is.
                    Vector4f tangent{1, 0, 0, 1};
                    if (source < tangents.size()) {
                        const Vector3f axis = Unrebase(
                            Vector3f{tangents[source].x, tangents[source].y, tangents[source].z});
                        tangent = Vector4f{axis.x, axis.y, axis.z, tangents[source].w};
                    }
                    std::array<Vector2f, M3VertexEncoder::kMaxUvSets> uvs{};
                    for (std::size_t u = 0; u < uvCount; ++u) {
                        if (source < uvSets[u].size()) {
                            uvs[u] = uvSets[u][source];
                        }
                    }
                    std::array<u8, 4> color{255, 255, 255, 255};
                    if (source < colors.size()) {
                        for (std::size_t c = 0; c < 4; ++c) {
                            color[c] = static_cast<u8>(
                                std::clamp(colors[source].data[c], 0.0f, 255.0f) + 0.5f);
                        }
                    }
                    encoder.push(Unrebase(positions[source]),
                                 source < normals.size() ? Unrebase(normals[source])
                                                         : Vector3f{0, 0, 1},
                                 tangent, uvs, color, indices, weights, uvPair);
                }
                region.vertexCount = static_cast<u32>(sourceOf.size());
                // One weight pair where no vertex blends: all 730 shipped regions whose
                // vertices each follow one bone say 1, blended ones 4.
                region.boneWeightPairs = rigid ? 1 : 4;
                // The index pairs follow the weight pairs: 829 of 840 shipped regions
                // state the two equal, 1/1 rigid and 4/4 blended.
                region.boneIndexPairs = region.boneWeightPairs;
                writtenVertices += sourceOf.size();

                // The split above is what keeps this quiet; it fires only for a
                // profile whose cap a single triangle could already break, or a
                // cloth section, which is never split.
                if (paletteLimit != 0 && window.size() > paletteLimit && (cageRange || boundRange)) {
                    diagnostics.warn(DiagCode::ClothSectionSplit,
                                     "a cloth region needs " + std::to_string(window.size()) +
                                         " bones, past one palette's " + std::to_string(paletteLimit),
                                     ElementRef(ElementKind::Section, range.section), profile);
                } else if (paletteLimit != 0 && window.size() > paletteLimit) {
                    diagnostics.warn(DiagCode::BonePaletteLimit,
                                     "region needs " + std::to_string(window.size()) +
                                         " bones, past the profile's " +
                                         std::to_string(paletteLimit),
                                     ElementRef(ElementKind::Mesh, static_cast<u32>(m)), profile);
                }
                for (u32 bone : window) {
                    out.boneLookup.push_back(static_cast<u16>(bone));
                }
                region.boneLookupCount = static_cast<u16>(window.size());
                // Every one of 840 shipped regions names its FIRST lookup bone here,
                // rigid and blended alike; a source with no region record of its own
                // (an .mdx) reached the engine naming bone 0 on all of them. A native
                // record keeps what it carried.
                if (!carriedRoot && !window.empty()) {
                    region.rootBone = static_cast<u16>(window.front());
                }
                // 874 of 874 shipped regions repeat the lookup count here.
                region.unknown2 = region.boneLookupCount;
                if (map != nullptr) {
                    map->regionMesh.push_back(static_cast<u32>(m));
                    map->regionSection.push_back(range.section);
                    DrawnElements& drawn = map->regionElements.emplace_back();
                    drawn.vertices.reserve(sourceOf.size());
                    drawn.halfedges.reserve(sourceOf.size());
                    for (const u32 source : sourceOf) {
                        drawn.vertices.push_back(source < render.vertexToWemVertex.size()
                                                     ? render.vertexToWemVertex[source]
                                                     : kInvalidIndex);
                        drawn.halfedges.push_back(source < render.vertexToWemHalfedge.size()
                                                      ? render.vertexToWemHalfedge[source]
                                                      : geom::HalfedgeId());
                    }
                    drawn.triangles.assign(division.faces.begin() + region.firstIndex, division.faces.end());
                    const u32 firstTriangle = (range.firstIndex + run.first) / 3;
                    for (u32 t = 0; t < run.second / 3; ++t) {
                        drawn.triangleFaces.push_back(firstTriangle + t < render.triangleFace.size()
                                                          ? render.triangleFace[firstTriangle + t]
                                                          : kInvalidIndex);
                    }
                    map->regionPalette.emplace_back(window.begin(), window.end());
                    writtenSkin.vertices = drawn.vertices;
                    map->regionSkin.push_back(std::move(writtenSkin));
                }
                sectionRegions[{static_cast<u32>(m), range.section}].push_back(region.index);
                division.regions.push_back(std::move(region));
            }
            const std::size_t regionCount = division.regions.size() - firstRegion;
            // A region no batch names, as the import read it: kept, never submitted.
            if (range.section < mesh.sections.size() && !cageRange && !boundRange &&
                !SectionDrawnIn(mesh.sections[range.section], profile)) {
                continue;
            }

            const auto drawn = sectionDrawSlot.find({static_cast<u32>(m), range.section});
            const u32 drawSlot = drawn != sectionDrawSlot.end() ? drawn->second : slotEntry(range.materialSlot);
            m3::Batch batch;
            batch.regionIndex = static_cast<u16>(firstRegion);
            batch.materialIndex = static_cast<u16>(drawSlot);
            batch.boneCount = 0xFFFFu;
            if (range.section < mesh.sections.size()) {
                const i64 gate = mesh.sections[range.section].native.value(kSectionVisibilityNode,
                                                                           kSectionAlwaysDrawn);
                if (gate != kSectionAlwaysDrawn) {
                    batch.boneCount = static_cast<u16>(boneOfNode(gate, true));
                }
            }
            // A section with a keyed visibility and no stored gate -- a
            // Warcraft III geoset animation -- gets a dedicated gate bone: the
            // batch gates on a BONE's visibility and nothing else, and hanging
            // the keys on a skinned bone would hide its subtree instead of the
            // draw. The bone is a root with an identity rest, appended after
            // `skinBoneCount` because it skins nothing; the anim export wires
            // its AnimRef to the channel's own stream (`sectionGateBones`).
            // A Warcraft III section that a node gates as well -- an attached
            // model written in, hidden with its helper -- keeps both: its gate
            // bone hangs under the node's, and a hidden bone hides its subtree.
            const u16 storedGate = batch.boneCount;
            if (batch.boneCount == static_cast<u16>(kSectionAlwaysDrawn) || warcraftDocument) {
                // A binary step gates (`binaryStep`, above); a fade rides the
                // material.
                const AnimChannel* vis = nullptr;
                const AnimChannel* fade = nullptr;
                for (const AnimChannel& entry : model.animChannels.channels) {
                    if (entry.target.kind != TrackTarget::Kind::Section ||
                        entry.target.mesh != static_cast<u32>(m) ||
                        entry.target.sub != range.section) {
                        continue;
                    }
                    if (entry.target.channel == Channel::Visibility ||
                        (entry.target.channel == Channel::Alpha && binaryStep(entry.id))) {
                        vis = &entry;
                        break;
                    }
                    if (entry.target.channel == Channel::Alpha) {
                        fade = &entry;
                    }
                }
                if (vis == nullptr) {
                    // WoW hides a batch through its MATERIAL: the element
                    // alpha (`M2Color` times the unit-0 weight, the shipped
                    // one-zero-key idiom) targets the material slot, not the
                    // section. A binary one is the same statement a geoset
                    // visibility makes, and the gate bone is the spelling
                    // retail's submission skip (and this build's renderer)
                    // actually reads; a fade keeps riding the carrier alpha
                    // layer the anim export plants. Only a channel that ever
                    // REACHES zero gates -- a constant-one weight is most
                    // batches, and a gate bone per batch would be noise.
                    const auto everZero = [&document](u32 channelId) {
                        for (const Clip& clip : document.clips) {
                            if (clip.model != 0) {
                                continue;
                            }
                            for (const SubTrackContainer& container : clip.containers) {
                                for (const SubTrack& track : container.subTracks) {
                                    if (track.channel != channelId) {
                                        continue;
                                    }
                                    const f32* values =
                                        reinterpret_cast<const f32*>(track.values.data());
                                    const std::size_t perKey = ValuesPerKey(track.interp);
                                    const std::size_t count = track.values.size() / (perKey * sizeof(f32));
                                    for (std::size_t k = 0; k < count; ++k) {
                                        if (values[k * perKey] <= 0.01f) {
                                            return true;
                                        }
                                    }
                                }
                            }
                        }
                        return false;
                    };
                    for (const AnimChannel& entry : model.animChannels.channels) {
                        if (entry.target.kind != TrackTarget::Kind::MaterialLayer ||
                            entry.target.material.profile != profile ||
                            entry.target.material.slot != range.materialSlot ||
                            entry.target.channel != Channel::Alpha) {
                            continue;
                        }
                        if (entry.target.sub != kWholeMaterial && entry.target.sub != 0) {
                            continue;
                        }
                        if (binaryStep(entry.id) && everZero(entry.id)) {
                            vis = &entry;
                            break;
                        }
                    }
                }
                // A fade cannot gate -- it rides the material as a Color-flag
                // alpha layer whose mapAlpha carries the keys (the layer the
                // oracle's own conversions animate). The construction smoke
                // over the Barracks is the canonical case: alpha 0 through
                // every Stand, easing in only while building.
                if (vis == nullptr && fade != nullptr && drawSlot < out.materialMaps.size() &&
                    animContext.sectionAlphaLayers.find(fade->id) ==
                        animContext.sectionAlphaLayers.end()) {
                    // Every standard material the slot draws with -- one, or
                    // a composite's sections: a geoset fade fades every pass.
                    std::vector<u32> targets;
                    const m3::MaterialMap& drawMap = out.materialMaps[drawSlot];
                    if (drawMap.materialType == m3::MaterialType::Standard) {
                        targets.push_back(drawMap.materialIndex);
                    } else if (drawMap.materialType == m3::MaterialType::Composite &&
                               drawMap.materialIndex < out.compositeMaterials.size()) {
                        for (const m3::CompositeSection& section :
                             out.compositeMaterials[drawMap.materialIndex].sections) {
                            if (section.materialIndex < out.materialMaps.size() &&
                                out.materialMaps[section.materialIndex].materialType ==
                                    m3::MaterialType::Standard) {
                                targets.push_back(
                                    out.materialMaps[section.materialIndex].materialIndex);
                            }
                        }
                    }
                    f32 rest = 1.0f;
                    if (fade->hasInitValue() && fade->initValue.size() >= sizeof(f32)) {
                        std::memcpy(&rest, fade->initValue.data(), sizeof(f32));
                    }
                    for (const u32 matIndex : targets) {
                        if (matIndex >= out.standardMaterials.size()) {
                            continue;
                        }
                        m3::StandardMaterial& mat = out.standardMaterials[matIndex];
                        // A free slot, or a Color-flag carrier the material
                        // fold planted for a static alpha: its multiply is
                        // the weight and its `mapAlpha` is free, so the two
                        // weights share the layer and multiply.
                        const auto shareable = [](const std::optional<m3::TextureLayer>& l) {
                            return l.has_value() &&
                                   hasFlag(l->flags, m3::TextureLayerFlag::Color) &&
                                   !l->mapAlpha.isAnimated();
                        };
                        u8 which = 0;
                        if (!mat.alphaLayer1.has_value()) {
                            which = 1;
                        } else if (!mat.alphaLayer2.has_value()) {
                            which = 2;
                        } else if (shareable(mat.alphaLayer1)) {
                            which = 1;
                        } else if (shareable(mat.alphaLayer2)) {
                            which = 2;
                        }
                        if (which == 0) {
                            if (!fadesDropped.insert(fade->id).second) {
                                continue;
                            }
                            diagnostics.warn(DiagCode::AnimTrackDropped,
                                             "a geoset fade found both alpha layers taken",
                                             ElementRef(ElementKind::Channel, fade->id), profile);
                            continue;
                        }
                        std::optional<m3::TextureLayer>& carrierSlot =
                            which == 1 ? mat.alphaLayer1 : mat.alphaLayer2;
                        if (!carrierSlot.has_value()) {
                            m3::TextureLayer carrier;
                            carrier.flags = m3::TextureLayerFlag::Color;
                            carrier.color.initValue = m3::ColorBGRA{255, 255, 255, 255};
                            carrier.rgbMultiply.initValue = 1.0f;
                            carrierSlot = std::move(carrier);
                        }
                        carrierSlot->mapAlpha.initValue = rest;
                        animContext.sectionAlphaLayers[fade->id].emplace_back(matIndex, which);
                    }
                }
                if (vis != nullptr) {
                    auto gate = animContext.sectionGateBones.find(vis->id);
                    if (gate == animContext.sectionGateBones.end()) {
                        m3::Bone bone;
                        bone.name = mesh.name.empty()
                                        ? "section_vis_" + std::to_string(m)
                                        : mesh.name + "_vis";
                        bone.parentIndex = storedGate;
                        bone.rotation.initValue = Quaternion{0, 0, 0, 1};
                        bone.scale.initValue = Vector3f{1, 1, 1};
                        f32 rest = 1.0f;
                        if (vis->hasInitValue() &&
                            vis->initValue.size() >= sizeof(f32)) {
                            std::memcpy(&rest, vis->initValue.data(), sizeof(f32));
                        }
                        bone.visibility.initValue = rest != 0.0f ? 1u : 0u;
                        const u32 index = static_cast<u32>(out.bones.size());
                        out.bones.push_back(std::move(bone));
                        m3::InitialReference reference;
                        reference.matrix = Matrix44f::identity();
                        out.initialReference.push_back(reference);
                        gate = animContext.sectionGateBones.emplace(vis->id, index).first;
                    }
                    batch.boneCount = static_cast<u16>(gate->second);
                }
            }
            // A Warcraft III geoset's tint -- GEOA's static colour or KGAC -- and
            // its static partial alpha (WC3_TO_SC2_COMPLETION_PLAN.md C2.3-C2.4).
            // Warcraft III multiplies both into every pass of the geoset.
            if (warcraftDocument && range.section < mesh.sections.size() &&
                drawSlot < out.materialMaps.size()) {
                plantGeosetTint(out, mesh.sections[range.section], static_cast<u32>(m),
                                range.section, drawSlot, batch.boneCount);
            }
            // One batch per region the range became: a split changed how many
            // draws the material takes, not which material it is.
            for (std::size_t r = 0; r < regionCount; ++r) {
                m3::Batch copy = batch;
                copy.regionIndex = static_cast<u16>(firstRegion + r);
                division.batches.push_back(copy);
            }
        }
    }
    // A mesh emitter names sections; its record names the regions they became.
    for (std::size_t n = 0; n < nodeCount; ++n) {
        const auto* particle = particleAt(n);
        if (particle == nullptr || particleOf[n] >= out.particleEmitters.size()) {
            continue;
        }
        std::vector<u32> regions;
        for (const u32 entry : particle->shapeSections) {
            const auto found =
                sectionRegions.find({Sc2ShapeSectionMesh(entry), Sc2ShapeSectionIndex(entry)});
            if (found != sectionRegions.end()) {
                regions.insert(regions.end(), found->second.begin(), found->second.end());
            } else if (Sc2ShapeSectionMesh(entry) == 0) {
                // A region the file named and no section holds goes back as read.
                regions.push_back(Sc2ShapeSectionIndex(entry));
            }
        }
        out.particleEmitters[particleOf[n]].shapeRegions = std::move(regions);
    }

    // Every division states its bounding volume, and StarCraft II reads it
    // without first asking whether there is one: an import with no `MSEC` at
    // all crashes the Galaxy editor on a null array. 33,030 of the 33,060
    // shipped models carry one, 32,714 of them exactly one record against node
    // 0 — and 24,270 leave it unkeyed, which is what this writes. The animated
    // refinement (a `BNDS` run per sequence behind an `SDMB`) is the part we
    // have nothing to say about.
    // An `.m3`'s own records go back as read -- their bone through the node it
    // is now, their bounds the model's when the geometry moved them.
    for (const Mesh& mesh : model.meshes) {
        for (const native::M3MeshSection& mirror : mesh.sc2Bounds) {
            m3::MeshSection section = RecordOf<m3::MeshSection>(mirror);
            const u32 node = section.nodeIndex;
            section.nodeIndex = node < boneOf.size() && boneOf[node] != 0xFFFFu ? boneOf[node] : 0u;
            const auto near = [](const Vector3f& a, const Vector3f& b) {
                const f32 scale = std::max({1.0f, std::abs(b.x), std::abs(b.y), std::abs(b.z)});
                return std::abs(a.x - b.x) <= 1e-3f * scale && std::abs(a.y - b.y) <= 1e-3f * scale &&
                       std::abs(a.z - b.z) <= 1e-3f * scale;
            };
            if (!near(section.bounds.initValue.min, out.bounds.min) ||
                !near(section.bounds.initValue.max, out.bounds.max)) {
                section.bounds.initValue = out.bounds;
            }
            division.msec.push_back(section);
        }
    }
    const bool unbounded =
        division.regions.empty() && set != nullptr && set->native.value("m3NoMeshBounds", 0) != 0;
    if (division.msec.empty() && !unbounded) {
        m3::MeshSection section;
        section.nodeIndex = 0;
        section.bounds.initValue = out.bounds;
        // The bounds channel's id is a fixed one — every shipped model states it,
        // keyed or not. Inert here (nothing keys it), but a reader that looks the
        // channel up by id finds the one it expects.
        section.bounds.animId = kModelBoundsAnimId;
        division.msec.push_back(section);
    }
    // A division states how many copies of itself the client draws, and 0 is
    // not "one": 5,502 of 5,502 shipped divisions say 1, and the Galaxy editor
    // reading a 0 builds no index buffer for the model -- it logs
    // "Index buffer not set" once per batch per frame and fails the draw with
    // D3DERR_INVALIDCALL, so the mesh is there, bound to nothing, and the
    // viewport stays black.
    division.instances = 1;
    if (influencesRedirected != 0) {
        diagnostics.info(DiagCode::RigConventionChanged,
                         std::to_string(influencesRedirected) +
                             " skin influence(s) named a node with no bone of its own; they ride the nearest "
                             "bone above it",
                         ElementRef(ElementKind::Document, 0), profile);
    }
    // A region names its first lookup entry and a batch its region in a u16:
    // past that the indices would wrap onto other regions' bones and faces.
    constexpr std::size_t kU16Indices = 0x10000;
    if (division.regions.size() > kU16Indices || out.boneLookup.size() > kU16Indices) {
        diagnostics.error(DiagCode::IndexWidthExceeded,
                          "the model needs " + std::to_string(division.regions.size()) + " regions and " +
                              std::to_string(out.boneLookup.size()) +
                              " bone lookup entries; an .m3 indexes 65,536 of each",
                          ElementRef(ElementKind::Document, 0), profile);
        return result;
    }
    out.divisions.push_back(std::move(division));

    // Last, because the gate bones the material pass raises are bones too.
    // `nullValue` is what a property rests at in a sequence whose `STC_` does
    // not name its `animId`, and it is a constant per property: all 736,433
    // bones in the corpus state these four and nothing else, so restating them
    // over a parsed model changes nothing. The struct's own default is zero --
    // a null rotation and a zero scale, which collapse whatever the bone skins
    // the moment one clip leaves it out.
    for (m3::Bone& bone : out.bones) {
        bone.position.nullValue = Vector3f{0, 0, 0};
        bone.rotation.nullValue = Quaternion{0, 0, 0, 1};
        bone.scale.nullValue = Vector3f{1, 1, 1};
        bone.visibility.nullValue = 1u;
    }

    // The declaration the source stated, with only the bits this converter can
    // actually account for rewritten.
    constexpr u32 kLayoutBits =
        static_cast<u32>(m3::VertexFormatFlag::VertexColor) |
        static_cast<u32>(m3::VertexFormatFlag::UV1) | static_cast<u32>(m3::VertexFormatFlag::UV2) |
        static_cast<u32>(m3::VertexFormatFlag::UV3) | static_cast<u32>(m3::VertexFormatFlag::UV4) |
        static_cast<u32>(m3::VertexFormatFlag::UV5);
    constexpr m3::VertexFormatFlag kUvBit[M3VertexEncoder::kMaxUvSets] = {
        m3::VertexFormatFlag::UV1, m3::VertexFormatFlag::UV2, m3::VertexFormatFlag::UV3,
        m3::VertexFormatFlag::UV4, m3::VertexFormatFlag::UV5};
    // What every shipped declaration states besides its layout: 0x01800061 is
    // set in all 5,510 corpus models and 0 of them omit any of its bits, so a
    // source with nothing to say about the format (anything but an `.m3`) is
    // given it rather than left declaring only its UV sets.
    constexpr u32 kBaseVertexFlags = 0x01800061u;
    u32 vertexFlags = kBaseVertexFlags;
    if (set != nullptr) {
        vertexFlags |= static_cast<u32>(set->native.value("vertexFlags", 0)) & ~kLayoutBits;
    }
    for (std::size_t u = 0; u < uvCount; ++u) {
        vertexFlags |= static_cast<u32>(kUvBit[u]);
    }
    if (hasColor) {
        vertexFlags |= static_cast<u32>(m3::VertexFormatFlag::VertexColor);
    }
    out.vertices.flags = static_cast<m3::VertexFormatFlag>(vertexFlags);
    out.vertices.data = std::move(encoder.data);
    out.vertices.initialize();

    // The physics records (WEM_PHYSICS_DESIGN.md §6), after the regions a cloth
    // names and before the animation export binds their switches.
    {
        const auto physicsBone = [&](u32 node) -> u32 {
            if (node >= boneOf.size()) {
                return 0xFFFFu;
            }
            return boneOf[node] != 0xFFFFu ? boneOf[node] : nearestBone(node);
        };
        const m3_physics::ExportRecords records =
            m3_physics::Export(model, profile, clothEmission, physicsBone, out, diagnostics);
        animContext.bodyRecord = records.bodyRecord;
        animContext.clothRecord = records.clothRecord;
    }

    // Last, because it re-imports the materials just written to recover which
    // ordinal each layer became, and puts an AnimRef back on the record that
    // owns the property.
    m3_anim::Export(document, 0, animContext, out, diagnostics, map);
    if (map != nullptr) {
        // Past every id a stream or AnimRef in the file names, the fixed ones
        // included, so a caller's new streams join nothing already there.
        u32 highest = kModelBoundsAnimId;
        for (const m3::SubTrackContainer& stc : out.subTrackCollections) {
            for (const u32 id : stc.animIds) {
                highest = (std::max)(highest, id);
            }
        }
        for (const AnimChannel& channel : model.animChannels.channels) {
            highest = (std::max)(highest, channel.id);
        }
        map->nextAnimId = highest + 1;
    }

    PlaceSectionsFirst(out);
    SettleProjectors(out);

    // The two parallel arrays MODL owes its scene objects. Every one of 1,535
    // shipped models with attachment points carries one addon entry per point
    // and every one of 343 with cameras carries one per camera -- always
    // 0xFFFF, no exceptions in either game. We wrote neither, leaving a count-0
    // Reference where the client walks an array in step with its owner.
    out.attachmentPointAddons.assign(out.attachmentPoints.size(), kNoAddon);
    out.camerasAddons.assign(out.cameras.size(), kNoAddon);

    // StarCraft II has no MADD at all, and a Heroes material reaches a
    // StarCraft II export unchanged from its native block. The game's own
    // reversal decides: what it approximates is said by name, and what it
    // cannot reverse fails the export by name rather than writing a model
    // StarCraft II refuses whole.
    if (profile == ProfileId::Sc2 && !out.dataDrivenMaterials.empty()) {
        m3::EngineConversion lowered = m3::toStarCraft2(out);
        if (!lowered.converted) {
            diagnostics.error(DiagCode::LossyKindConversion,
                              "a Heroes material has no StarCraft II form: " + lowered.blocker +
                                  "; convert it to Standard first, or export for Heroes",
                              ElementRef(ElementKind::Document, 0), profile);
            return result;
        }
        for (const std::string& loss : lowered.lossy) {
            diagnostics.warn(DiagCode::LossyKindConversion, "Heroes material to StarCraft II: " + loss,
                             ElementRef(ElementKind::Document, 0), profile);
        }
        out = std::move(lowered.model);
    }

    result.value = std::move(out);
    return result;
}

// ============================================================================
// FormatConverter
// ============================================================================

Result<u32> M3Converter::mergeAnimation(Document& document, u32 model,
                                        const m3::Model& external) const {
    Result<u32> result;
    if (model >= document.models.size()) {
        result.diagnostics.error(DiagCode::ClipTargetMissing,
                                 "model " + std::to_string(model) + " of " +
                                     std::to_string(document.models.size()),
                                 ElementRef(ElementKind::Document, model));
        return result;
    }
    result.value = m3_anim::Merge(external, document, model, result.diagnostics);
    return result;
}

std::string M3Converter::formatId() const {
    return "m3";
}

std::string M3Converter::formatName() const {
    return "StarCraft II / Heroes of the Storm M3";
}

std::span<const ProfileId> M3Converter::profiles() const {
    return kM3Profiles;
}

bool M3Converter::supportsImport() const {
    return true;
}

bool M3Converter::supportsExport() const {
    return true;
}

u32 M3Converter::defaultExportVersion() const {
    return kHeroesModlVersion;
}

Result<Document> M3Converter::importFromBytes(std::span<const u8> data) const {
    m3::Parser parser;
    const m3::Model source = parser.parse(data);
    Result<Document> result = fromM3(source);
    for (const std::string& issue : parser.getIssues()) {
        result.diagnostics.warn(DiagCode::Unspecified, issue);
    }
    return result;
}

Result<std::vector<u8>> M3Converter::exportToBytes(const Document& document, ProfileId profile,
                                                   u32 version) const {
    // A file: the bone and the animation every game needs, on a copy only
    // when the model lacks one.
    std::optional<Document> writable;
    Diagnostics minimum;
    if (NeedsGameMinimum(document, profile)) {
        writable = document;
        AddGameMinimum(*writable, profile, minimum);
    }
    Result<m3::Model> converted =
        toM3(writable ? *writable : document, profile, version);
    converted.diagnostics.append(minimum);
    Result<std::vector<u8>> result;
    result.diagnostics = std::move(converted.diagnostics);
    if (!converted.ok()) {
        return result;
    }
    m3::Writer writer;
    result.value = writer.write(*converted);
    return result;
}

namespace {

/// The material at @p index of @p set written as `toM3` writes the set, the
/// edited one replaced by @p block, and read back as `fromM3` reads it.
/// @p ordinals receives the ordinal each `StandardLayer` became.
Material ProjectM3Block(const Model& model, const ProfileMaterialSet& set, ProfileId profile, u32 index,
                        const native::M3Material& block, const m3_core::Context& context, Diagnostics& out,
                        std::vector<u32>& ordinals) {
    Material edited;
    edited.name = set.materials[index].name;
    edited.SetNativeInSync(block);
    // One map entry per slot, as the export writes them: a composite's
    // sections name entries by slot. The edited material, bound to no slot,
    // goes after them.
    m3::Model scratch;
    Diagnostics ignored;
    u32 entry = kInvalidIndex;
    for (u32 slot = 0; slot < model.materialSlots.size(); ++slot) {
        const Material* bound = Resolve(model, slot, profile, set.defaultLook);
        const bool mine = bound == &set.materials[index];
        if (mine && entry == kInvalidIndex) {
            entry = slot;
        }
        scratch.materialMaps.push_back(bound == nullptr ? m3::MaterialMap{}
                                                        : m3_core::ExportMaterial(mine ? edited : *bound, profile,
                                                                                  context, scratch, ignored));
    }
    if (entry == kInvalidIndex) {
        entry = static_cast<u32>(scratch.materialMaps.size());
        scratch.materialMaps.push_back(m3_core::ExportMaterial(edited, profile, context, scratch, ignored));
    }
    Material derived = m3_core::ImportMaterial(scratch, scratch.materialMaps[entry], profile, context, out, &ordinals);
    // The block as given: the projection's own copy of it is the import's.
    derived.SetNativeInSync(block);
    derived.name = set.materials[index].name;
    return derived;
}

bool BindsM3Material(const ProfileMaterialSet& set, u32 slot, u32 look, u32 material) {
    return slot < set.slotBindings.size() && look < set.slotBindings[slot].byLook.size() &&
           set.slotBindings[slot].byLook[look] == material;
}

} // namespace

MaterialBlockResult M3Converter::setMaterialBlock(Document& document, const M3MaterialBlockEdit& edit) const {
    MaterialBlockResult result;
    Diagnostics& out = result.diagnostics;
    const auto number = [](u64 value) { return std::to_string(value); };
    if (!IsStarCraft(edit.profile)) {
        out.error(DiagCode::OperationUnsupported,
                  std::string("an M3 block edits a StarCraft II or Heroes set, not ") + ToString(edit.profile),
                  ElementRef(), edit.profile);
        return result;
    }
    if (edit.model >= document.models.size()) {
        out.error(DiagCode::IndexOutOfRange, "model " + number(edit.model) + " of " + number(document.models.size()));
        return result;
    }
    Model& model = document.models[edit.model];
    ProfileMaterialSet* set = model.setFor(edit.profile);
    if (set == nullptr) {
        out.error(DiagCode::ProfileNotCarried,
                  std::string("the model carries no ") + ToString(edit.profile) + " material set", ElementRef(),
                  edit.profile);
        return result;
    }
    if (edit.material >= set->materials.size()) {
        out.error(DiagCode::IndexOutOfRange,
                  "material " + number(edit.material) + " of " + number(set->materials.size()),
                  ElementRef(ElementKind::Material, edit.material), edit.profile);
        return result;
    }
    Material& target = set->materials[edit.material];
    const native::M3Material* previous = std::get_if<native::M3Material>(&target.Native());
    if (previous == nullptr) {
        out.error(DiagCode::OperationUnsupported, "the material has no M3 block to edit",
                  ElementRef(ElementKind::Material, edit.material), edit.profile);
        return result;
    }

    // --- project, both sides: the import decides which ordinal a layer is ---
    m3_core::Context context;
    context.modelVersion = previous->sourceVersion;
    context.internUnknownPaths = true;
    for (const TextureRef& ref : document.textures) {
        context.texturesByPath.emplace_back(ref.path, static_cast<u32>(context.texturesByPath.size()));
    }
    // The old block on a copy: a path the table has since lost (a texture's
    // path edited under it) is not the new block's to intern.
    Diagnostics before;
    std::vector<u32> oldOrdinals;
    const m3_core::Context previousContext = context;
    ProjectM3Block(model, *set, edit.profile, edit.material, *previous, previousContext, before, oldOrdinals);
    std::vector<u32> newOrdinals;
    Material derived = ProjectM3Block(model, *set, edit.profile, edit.material, edit.block, context, out, newOrdinals);
    // A path no texture had joins the table, as `fromM3` builds it.
    for (std::size_t i = document.textures.size(); i < context.texturesByPath.size(); ++i) {
        TextureRef ref;
        ref.path = context.texturesByPath[i].first;
        ref.key = TexturePath{ref.path};
        document.textures.push_back(std::move(ref));
    }

    // Old ordinal -> its layer -> new ordinal: a layer IS its `MAT_` slot, or
    // its place in another kind's body, so across a change of kind none is.
    const bool sameKind = previous->bodyIndex() == edit.block.bodyIndex();
    const auto newOrdinalOf = [&](u32 oldOrdinal) -> u32 {
        if (oldOrdinal == kWholeMaterial) {
            return kWholeMaterial;
        }
        if (!sameKind) {
            return kInvalidIndex;
        }
        for (std::size_t layer = 0; layer < oldOrdinals.size() && layer < newOrdinals.size(); ++layer) {
            if (oldOrdinals[layer] == oldOrdinal) {
                return newOrdinals[layer];
            }
        }
        return kInvalidIndex;
    };

    // --- the features: the import makes none, the animation import does ----
    const std::vector<MaterialFeature>& oldFeatures = target.Common().features;
    CommonMaterial& common = derived.InitCommon();
    std::vector<u32> droppedIds;
    for (const MaterialFeature& old : oldFeatures) {
        const u32 layer = newOrdinalOf(old.layer);
        if (layer == kInvalidIndex) {
            droppedIds.push_back(old.id);
            out.warn(DiagCode::FeatureDropped,
                     std::string(ToString(old.kind())) + " feature " + number(old.id) + " was on a removed layer",
                     ElementRef(ElementKind::Feature, edit.material, old.id), edit.profile);
            continue;
        }
        MaterialFeature kept = old;
        kept.layer = layer;
        common.features.push_back(std::move(kept));
    }

    // --- the channels ---------------------------------------------------------
    for (AnimChannel& channel : model.animChannels.channels) {
        TrackTarget& t = channel.target;
        if (!IsMaterialTarget(t.kind) || t.material.profile != edit.profile ||
            !BindsM3Material(*set, t.material.slot, t.material.look, edit.material)) {
            continue;
        }
        bool dead = false;
        if (t.kind == TrackTarget::Kind::MaterialLayer) {
            if (!NamesOrdinal(t)) {
                continue;
            }
            const u32 to = newOrdinalOf(t.sub);
            dead = to == kInvalidIndex;
            if (!dead && to != t.sub) {
                t.sub = to;
                ++result.channelsRemapped;
            }
        } else {
            dead = std::find(droppedIds.begin(), droppedIds.end(), t.sub) != droppedIds.end();
        }
        if (!dead) {
            continue;
        }
        // Invalidated, never dropped: an id is never reused.
        t.material.slot = kInvalidIndex;
        ++result.channelsInvalidated;
        out.warn(DiagCode::AnimChannelInvalidated, "channel " + number(channel.id) + " animated a removed layer",
                 ElementRef(ElementKind::Channel, channel.id), edit.profile);
    }

    target = std::move(derived);
    result.ok = true;
    return result;
}

u32 M3Converter::adoptNativeBlocks(Document& document, u32 modelIndex, ProfileId profile, Diagnostics& out,
                                   const std::vector<u8>* textureAlphaClasses) const {
    if (!IsStarCraft(profile) || modelIndex >= document.models.size()) {
        return 0;
    }
    Model& model = document.models[modelIndex];
    ProfileMaterialSet* set = model.setFor(profile);
    if (set == nullptr) {
        return 0;
    }
    // `toM3`'s own context, so the block is the one the file would hold.
    m3_core::Context context;
    context.modelVersion = ExportVersionFor(profile);
    context.textureRefs = &document.textures;
    context.warcraftPasses = IsWc3(document.assetSource());
    context.compositeSections = true;
    context.internUnknownPaths = true;
    context.textureAlphaClasses = textureAlphaClasses;
    for (const TextureRef& ref : document.textures) {
        context.texturesByPath.emplace_back(ref.path, static_cast<u32>(context.texturesByPath.size()));
    }
    const auto binds = [&](const MaterialChannelRef& ref, u32 material) {
        return ref.profile == profile && BindsM3Material(*set, ref.slot, ref.look, material);
    };
    u32 adopted = 0;
    for (u32 m = 0; m < set->materials.size(); ++m) {
        Material& material = set->materials[m];
        if (material.nativeKind() == NativeKind::M3) {
            continue;
        }
        m3_core::ExportHints hints;
        bool featureKeyed = false;
        for (const AnimChannel& channel : model.animChannels.channels) {
            const TrackTarget& t = channel.target;
            if (!IsMaterialTarget(t.kind) || !binds(t.material, m)) {
                continue;
            }
            featureKeyed = featureKeyed || t.kind == TrackTarget::Kind::MaterialFeature;
            if (t.kind == TrackTarget::Kind::MaterialLayer && t.sub != kWholeMaterial && t.sub < 64) {
                if (t.channel == Channel::Alpha) {
                    hints.alphaTrackedOrdinals |= u64{1} << t.sub;
                } else if (t.channel == Channel::TextureIndex) {
                    hints.textureIndexTrackedOrdinals |= u64{1} << t.sub;
                }
            }
        }
        // A feature channel joins its feature by id, which a block read back
        // numbers afresh.
        if (featureKeyed) {
            out.info(DiagCode::OperationUnsupported,
                     "'" + material.name + "' keys a feature; it keeps the common view until edited",
                     ElementRef(ElementKind::Material, m), profile);
            continue;
        }
        m3::Model scratch;
        Diagnostics ignored;
        std::vector<u32> exported;
        const m3::MaterialMap entry =
            m3_core::ExportMaterial(material, profile, context, scratch, ignored, &exported, &hints);
        if (entry.materialType != m3::MaterialType::Standard ||
            exported.size() != static_cast<std::size_t>(m3_core::StandardLayer::Count)) {
            out.info(DiagCode::OperationUnsupported,
                     "'" + material.name + "' is written as a composite; it keeps the common view",
                     ElementRef(ElementKind::Material, m), profile);
            continue;
        }
        std::vector<u32> imported;
        Material derived = m3_core::ImportMaterial(scratch, entry, profile, context, ignored, &imported);
        if (derived.nativeKind() != NativeKind::M3) {
            continue;
        }
        derived.name = material.name;
        // The source body's ordinal -> the layer the export put it on -> the
        // ordinal the block reads it as.
        const auto ordinalOf = [&](u32 old) -> u32 {
            for (std::size_t layer = 0; layer < exported.size() && layer < imported.size(); ++layer) {
                if (exported[layer] == old) {
                    return imported[layer];
                }
            }
            return kInvalidIndex;
        };
        // The import makes no features; the material's own follow their layers.
        for (const MaterialFeature& old : material.Common().features) {
            const u32 layer = old.layer == kWholeMaterial ? kWholeMaterial : ordinalOf(old.layer);
            if (layer == kInvalidIndex) {
                continue;
            }
            MaterialFeature kept = old;
            kept.layer = layer;
            derived.InitCommon().features.push_back(std::move(kept));
        }
        for (AnimChannel& channel : model.animChannels.channels) {
            TrackTarget& t = channel.target;
            if (t.kind != TrackTarget::Kind::MaterialLayer || !binds(t.material, m) || !NamesOrdinal(t)) {
                continue;
            }
            const u32 to = ordinalOf(t.sub);
            if (to != kInvalidIndex) {
                t.sub = to;
                continue;
            }
            // Invalidated, never dropped: an id is never reused.
            t.material.slot = kInvalidIndex;
            out.warn(DiagCode::AnimChannelInvalidated,
                     "channel " + std::to_string(channel.id) + " animated a layer the block does not hold",
                     ElementRef(ElementKind::Channel, channel.id), profile);
        }
        material = std::move(derived);
        ++adopted;
    }
    for (std::size_t i = document.textures.size(); i < context.texturesByPath.size(); ++i) {
        TextureRef ref;
        ref.path = context.texturesByPath[i].first;
        ref.key = TexturePath{ref.path};
        document.textures.push_back(std::move(ref));
    }
    return adopted;
}

native::M3Material M3Converter::defaultMaterialBlock(const Document& document, u32 model, ProfileId profile,
                                                      u32 colourMap) const {
    native::M3Material block;
    block.kind = native::M3MaterialKind::Standard;
    const ProfileMaterialSet* set = model < document.models.size() ? document.models[model].setFor(profile) : nullptr;
    native::M3Standard standard;
    const native::M3Material* style = nullptr;
    for (std::size_t m = 0; set && m < set->materials.size() && style == nullptr; ++m) {
        const auto* candidate = std::get_if<native::M3Material>(&set->materials[m].Native());
        if (candidate && std::holds_alternative<native::M3Standard>(candidate->body)) {
            style = candidate;
        }
    }
    if (style != nullptr) {
        // The style, not its layers or its keys. The normal-blend bits go with
        // the factors they read: set over an empty array they crash the
        // Galaxy editor (`reference_m3_normal_blend_flag`).
        standard = std::get<native::M3Standard>(style->body);
        standard.name.clear();
        for (std::optional<native::M3TextureLayer>* layer :
             {&standard.diffuseLayer, &standard.decalLayer, &standard.specularLayer, &standard.glossLayer,
              &standard.emissiveLayer1, &standard.emissiveLayer2, &standard.environmentLayer,
              &standard.environmentMaskLayer, &standard.alphaLayer1, &standard.alphaLayer2, &standard.normalLayer,
              &standard.heightLayer, &standard.lightMapLayer, &standard.ambientOcclusionLayer,
              &standard.normalBlend1MaskLayer, &standard.normalBlend2MaskLayer, &standard.normalBlend1Layer,
              &standard.normalBlend2Layer}) {
            layer->reset();
        }
        standard.normalBlendFactors.clear();
        standard.flags = static_cast<native::M3MaterialFlag>(
            static_cast<u32>(standard.flags) &
            ~static_cast<u32>(m3::MaterialFlag::NormalBlend | m3::MaterialFlag::NormalBlend2));
        for (native::M3AnimRef<f32>* ref : {&standard.parallaxHeight, &standard.motionBlurAmount}) {
            ref->animId = 0;
            ref->flags = 0;
            ref->interpType = 0;
        }
        block.sourceVersion = style->sourceVersion;
        block.recordVersions = style->recordVersions;
    } else {
        // The floor a drawn, opaque material states (`m3_core`'s own export).
        standard.flags = static_cast<native::M3MaterialFlag>(static_cast<u32>(m3::MaterialFlag::GeometryVisible));
        standard.specularExponent = 20.0f;
        standard.hdrSpecularMultiplier = 1.0f;
        block.sourceVersion = set ? static_cast<u32>(set->native.value("modelVersion", ExportVersionFor(profile)))
                                  : ExportVersionFor(profile);
    }
    m3_core::Context context;
    for (const TextureRef& ref : document.textures) {
        context.texturesByPath.emplace_back(ref.path, static_cast<u32>(context.texturesByPath.size()));
    }
    native::M3TextureLayer diffuse;
    CopyToNative(m3_core::TexturedLayer(colourMap, context), diffuse);
    standard.diffuseLayer = std::move(diffuse);
    block.body = std::move(standard);
    return block;
}

m3::DataDrivenMaterial M3Converter::dataDrivenRecord(const native::M3DataDriven& body) {
    m3::DataDrivenMaterial record;
    CopyFromNative(body, record);
    return record;
}

native::M3Material M3Converter::standardMaterialBlock(const m3::StandardMaterial& record, u32 sourceVersion) {
    return m3_core::StandardBlock(record, sourceVersion);
}

std::vector<u32> M3Converter::layerOrdinals(const native::M3Material& block) {
    // The block as `toM3` writes it, so every kind reads back as `fromM3` reads it.
    Material material;
    material.InitCommon();
    material.SetNativeInSync(block);
    m3_core::Context context;
    context.modelVersion = block.sourceVersion;
    context.internUnknownPaths = true;
    m3::Model scratch;
    Diagnostics ignored;
    const m3::MaterialMap entry = m3_core::ExportMaterial(material, ProfileId::Sc2, context, scratch, ignored);
    return m3_core::RecordLayerOrdinals(scratch, entry);
}

} // namespace wem
} // namespace models
} // namespace whiteout
