// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file attributes.h
 * @brief Attribute domains and layers (WEM v3, design §5.4).
 *
 * Five domains, the same five OpenMesh's property system uses, which makes the
 * bridge a name-for-name mapping (C9). The load-bearing choice:
 *
 * > Normals, tangents and UVs are **Halfedge** properties, not Vertex. That is
 * > the whole seam fix — two halfedges into one vertex may hold different
 * > normals (a hard edge) or different UVs (a seam) without the vertex
 * > splitting. The render view (§5.8) puts the splits back when it builds GPU
 * > vertices, and only there.
 *
 * Anything not in the reserved-name table is user data and survives a round trip
 * untouched — the extension point that keeps the struct count from growing every
 * time a format has one more field.
 */

#include <string>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/compatibility.h>
#include <whiteout/utils/shared_array.h>
#include <whiteout/utils/vertex_buffer.h>
#include <whiteout/vector_types.h>

#include "ids.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

// ============================================================================
// Domain and type
// ============================================================================

enum class Domain : u8 {
    Vertex,   ///< Geometric identity: position, mergeGroup, skin binding.
    Halfedge, ///< Shading identity: normal, tangent, UV sets, colour. Seams live here.
    Edge,     ///< sharp / seam / crease.
    Face,     ///< section, smoothing group, face flags.
    Mesh,     ///< bounds, LOD level, source hints.
    Count
};

enum class AttrType : u8 {
    F32,
    F32x2,
    F32x3,
    F32x4,
    U8x4,
    U16,
    U32,
    I32,
    Quat, ///< F32x4 with quaternion semantics; distinguished so tools interpolate it right.
    Bool,
    U32x4, ///< Four u32: a cloth binding's cage vertex ids (WEM_PHYSICS_DESIGN.md §3.7).
    Extent, ///< Seven f32: a box's corners and its sphere's radius -- an `.m3` bounds key.
    Count
};

const char* ToString(Domain domain);
const char* ToString(AttrType type);

/// Bytes one element of @p type occupies in an `AttrLayer::data` block.
u32 AttrTypeSize(AttrType type);

/// Scalar components in @p type — 3 for `F32x3`, 4 for `U8x4`, 1 for `Bool`.
u32 AttrTypeComponents(AttrType type);

// ============================================================================
// AttrLayer
// ============================================================================

struct AttrLayer;

/// Whether @p layer's VALUES are vertex ids of its own mesh -- a layer every
/// vertex renumbering rewrites through the same table as the layer itself
/// (`AttributeSet::remapDomain`), and a merge offsets. `cloth.bind.vertex` is
/// the one.
bool IsVertexReferenceLayer(const AttrLayer& layer);

/**
 * @brief One named attribute over one domain.
 *
 * `data` is always the *unpacked* form — `AttrTypeSize(type) * count` bytes.
 * `storage` says how the layer is packed on disk (§11) and how the render view
 * should encode it; it never changes what `get<T>()` returns.
 */
struct AttrLayer {
    std::string name;
    Domain domain = Domain::Vertex;
    AttrType type = AttrType::F32;
    utils::AttributeEncoding storage = utils::AttributeEncoding::Float32;
    utils::SharedArray<u8> data;

    std::size_t count() const {
        const u32 stride = AttrTypeSize(type);
        return stride == 0 ? 0 : data.size() / stride;
    }

    template <class V>
    void reflect(V& v) {
        // `data` is the unpacked form on both sides; `storage` says how the
        // render view should encode it, and does not change these bytes.
        v.field("name", name);
        v.field("domain", domain);
        v.field("type", type);
        v.field("storage", storage);
        v.field("data", data);
    }
};

// ============================================================================
// Reserved names
// ============================================================================

/**
 * @brief The layer names converters and the render view know about (§5.4).
 *
 * `uv0`…`uvN` and `color0`…`colorN` are families: `ReservedLayer` resolves any
 * member of them. Everything else is user data.
 */
namespace names {
inline constexpr const char* kPosition = "position";       ///< Vertex / F32x3, required.
inline constexpr const char* kMergeGroup = "mergeGroup";   ///< Vertex / U32, §5.3.
inline constexpr const char* kNormal = "normal";           ///< Halfedge / F32x3.
/// Halfedge / F32x4. `w` is the side the files store, whatever the format: +1
/// where `cross(normal, tangent)` runs toward decreasing v, so the bitangent is
/// `w * cross(normal, tangent)` and points up the texture.
inline constexpr const char* kTangent = "tangent";
inline constexpr const char* kBinormal = "binormal";       ///< Halfedge / F32x3, D3 authors it.
inline constexpr const char* kCrease = "crease";           ///< Edge / F32.
inline constexpr const char* kSharp = "sharp";             ///< Edge / Bool.
inline constexpr const char* kSeam = "seam";               ///< Edge / Bool.
inline constexpr const char* kSection = "section";         ///< Face / U32, authoritative (§5.5).
inline constexpr const char* kSmoothGroup = "smoothGroup"; ///< Face / U32.
/// Halfedge / Bool: this corner's normal was set by hand, and no recompute
/// writes it until it is reset (EDIT_MODE_NORMALS_DESIGN.md §5.3).
inline constexpr const char* kNormalCustom = "normalCustom";
/// Mesh / U16: how a fan's faces are weighted into its normal
/// (`shading::Weighting`). Present once the Normals workspace has written the
/// mesh, absent before.
inline constexpr const char* kShading = "shading";

// The Skin workspace's per-vertex setup (EDIT_MODE_SKIN_DESIGN.md §13.4). They
// are layers rather than side tables because a layer is what a merge carries
// and a split copies -- and because no exporter writes a layer it did not ask
// for by name, so none of this reaches a file.
inline constexpr const char* kSkinLocked = "skinLocked";     ///< Vertex / Bool, §6.2.
/// Mesh / Bool: prepared for modelling, and never welded again
/// (EDIT_MODE_MODELLING_DESIGN.md §2.2).
inline constexpr const char* kModelled = "modelled";
inline constexpr const char* kClassicBones = "classicBones"; ///< Vertex / U16, §12.6.
/// Vertex / U32: 0, or the stamp a tool gave the copies it made apart from
/// their source (Duplicate, Detach to Element, a wall at amount 0). Coincident
/// vertices are one point only when their stamps agree (Q8), so such a copy
/// moves alone, while a crack's twins, which no tool made, stay one (Q5).
inline constexpr const char* kApart = "apart";

// Cloth (WEM_PHYSICS_DESIGN.md §3.7). Exported by the formats that carry cloth.
/// Vertex / Bool: a cage vertex the cloth may move; a pinned one follows its skin.
inline constexpr const char* kClothMovable = "cloth.movable";
/// Vertex / U32x4: up to four cage vertex ids that move a bound vertex, or
/// `kInvalidId`. A reference layer (`IsVertexReferenceLayer`).
inline constexpr const char* kClothBindVertex = "cloth.bind.vertex";
/// Vertex / F32x4: the four lanes' weights.
inline constexpr const char* kClothBindWeight = "cloth.bind.weight";
/// The prefix of a saved selection's layer, `selection.<name>` (§3.7).
inline constexpr const char* kSelectionPrefix = "selection.";

// The Fracture's way back to the whole mesh (EDIT_MODE_FRACTURE_DESIGN.md
// §6.4). Authoring state, like the Skin workspace's. Indices are stored + 1,
// because a layer grows zero-filled and a face or point added later must read
// as none.
/// Face / U32: the source face a piece's face was cut from, + 1.
inline constexpr const char* kFractureSource = "fracture.source";
/// Face / Bool: an inside face, or a face *Thicken* added.
inline constexpr const char* kFractureMade = "fracture.made";
/// Vertex / Bool: a point a cut made.
inline constexpr const char* kFractureCut = "fracture.cut";
/// Vertex / U32: the point's merge group in the source, + 1.
inline constexpr const char* kFractureWeld = "fracture.weld";
/// Vertex / U32x4: the source skin's nodes, as indices + 1 into the recipe's
/// `skinNodes`.
inline constexpr const char* kFractureSkinNode = "fracture.skin.node";
/// Vertex / F32x4: those nodes' weights.
inline constexpr const char* kFractureSkinWeight = "fracture.skin.weight";
/// Face / U32: the section the face was in, + 1, before its own was made for
/// a file's 16-bit indices (`FractureSpec::mostVertices`).
inline constexpr const char* kFractureSection = "fracture.section";

// The Workshop's soft bodies (EDIT_MODE_SOFTBODY_DESIGN.md §13). Authoring
// state, like the Fracture's, and stored + 1 for the same reason: a point a
// later edit adds is in no body and names no lump.
/// Vertex / U32: the soft body the point is in (`SoftBody::id`); 0 is none.
inline constexpr const char* kSoftBody = "soft.body";
/// Vertex / F32: the softness asked for, 0 to 1, before a crowded skin lowers it.
inline constexpr const char* kSoftSoftness = "soft.softness";
/// Vertex / Bool: the softness was painted, and a remake keeps it.
inline constexpr const char* kSoftPainted = "soft.painted";
/// Vertex / Bool: the point joined its body with a part that rides, and leaves
/// with it. A point the region held, painted stiff by hand, is not one.
inline constexpr const char* kSoftJoined = "soft.joined";
/// Vertex / U32x4: the solved lanes' surface lumps, as indices + 1 into
/// `SoftBody::lumps`. Lump numbers, not vertex ids: never a reference layer.
inline constexpr const char* kSoftBindLump = "soft.bind.lump";
/// Vertex / F32x4: the influence each of those lumps takes.
inline constexpr const char* kSoftBindWeight = "soft.bind.weight";

/// "uv0", "uv1", … Valid for @p index < 8; the string is built, not interned.
std::string uv(u32 index);
/// "color0", "color1", …
std::string color(u32 index);

// The UV workspace's three layers beside each `uvN` (EDIT_MODE_UV_DESIGN.md
// §3). Families like `uvN` is, one per set, and like the Skin workspace's they
// are authoring state: no exporter asks for them by name, so none of this
// reaches a file.
/// "uvSeam0", … Edge / Bool: the cuts of set @p index, whether or not the
/// corners round them already disagree.
std::string uvSeam(u32 index);
/// "uvPin0", … Halfedge / Bool: the corners a solve holds where they are.
std::string uvPin(u32 index);
/// "uvFree0", … Face / Bool: the faces the automatic passes may move. What the
/// file placed is locked (§4).
std::string uvFree(u32 index);
/// "uvFileSeam0", … Edge / Bool: the marks the first visit read off the file's
/// own splits (EDIT_MODE_UV_AUDIT.md §4.3), until a gesture or a command marks
/// or clears the edge and so makes it the user's. Absent, every mark is.
std::string uvFileSeam(u32 index);

/// True for any `uvPinN`. The one predicate the prepare's two corner tests skip
/// a layer through, so a pin can never split a weld or mark a seam (§3).
bool IsUvPin(const std::string& name);

/// True for a layer that is authoring state on one corner and not a value the
/// surface holds there: a `uvPinN`, or `normalCustom`. Every place that reads
/// "do these two corners hold the same thing" skips a layer through this, so
/// a mark never makes a seam, splits a weld, parts a vertex or stops a merge.
bool IsCornerMark(const std::string& name);

/// True for what the UV workspace writes beside the UVs: a `uvSeamN`, `uvPinN`,
/// `uvFreeN` or `uvFileSeamN`, and `seam`, which follows the cuts. No file holds
/// one, so a mesh drawn from another's file is drawn the same whatever they say.
bool IsUvMark(const std::string& name);
} // namespace names

/// What a reserved name requires. `domain`/`type` are `Count` for a free name.
struct ReservedLayer {
    Domain domain = Domain::Count;
    AttrType type = AttrType::Count;

    bool reserved() const {
        return domain != Domain::Count;
    }
};

/// The reserved-name table (§5.4), including the `uvN` / `colorN` families and
/// the `selection.<name>` one.
ReservedLayer LookupReserved(const std::string& name);

/// The name of the saved selection @p set: `selection.<set>`.
std::string selectionLayer(const std::string& set);

/// The set a `selection.<name>` layer holds, or an empty string for any other
/// name.
std::string selectionSetOf(const std::string& layer);

// ============================================================================
// AttributeSet
// ============================================================================

/// The elements of one layer, to write them: a `utils::ArrayWriter` of the
/// layer's type. Empty when the layer is absent or of another type.
template <class T>
class LayerWriter {
public:
    LayerWriter() = default;
    explicit LayerWriter(utils::ArrayWriter<u8> bytes) : bytes_(std::move(bytes)) {}

    std::size_t size() const {
        return bytes_.size() / sizeof(T);
    }
    bool empty() const {
        return size() == 0;
    }
    T* data() const {
        return reinterpret_cast<T*>(bytes_.data());
    }
    T* begin() const {
        return data();
    }
    T* end() const {
        return data() + size();
    }
    T& operator[](std::size_t i) const {
        return data()[i];
    }

private:
    utils::ArrayWriter<u8> bytes_;
};

/**
 * @brief The layers of one mesh, addressed by `(domain, name)` — C9.
 *
 * The set owns the per-domain element counts as well as the layers, because
 * "every attribute layer's element count matches its domain" is a §5.7
 * structural invariant and keeping the count somewhere else makes it a rule to
 * remember rather than one that holds by construction. `SetDomainCount` resizes
 * every layer of that domain; growth zero-fills.
 */
class AttributeSet {
public:
    // --- domain sizing ---

    u32 domainCount(Domain domain) const {
        return domainCounts_[static_cast<std::size_t>(domain)];
    }
    void setDomainCount(Domain domain, u32 count);

    // --- layer access ---

    std::span<const AttrLayer> layers() const {
        return std::span<const AttrLayer>(layers_.data(), layers_.size());
    }

    template <class V>
    void reflect(V& v) {
        // Public and reaching the private members, for the reason `Material`
        // does: the domain counts are an invariant the set maintains, and a
        // reader that recomputed them from the layers would be guessing at
        // the count of a domain with no layers at all.
        for (u32& domainCount : domainCounts_) {
            v.field("domainCount", domainCount);
        }
        // Insertion order is the layer order and is part of the contract.
        v.field("layers", layers_);
    }

    std::size_t layerCount() const {
        return layers_.size();
    }

    /// Index of the layer, or `kInvalidId`. Layer order is insertion order and
    /// is stable — the writer and the reflection dump both depend on it.
    u32 find(const std::string& name, Domain domain) const;
    bool has(const std::string& name, Domain domain) const {
        return find(name, domain) != kInvalidId;
    }

    const AttrLayer* layer(const std::string& name, Domain domain) const;
    AttrLayer* layer(const std::string& name, Domain domain);

    /**
     * @brief Create a layer, or return the existing one.
     *
     * A name in the reserved table keeps its documented domain and type: passing
     * a different @p type for a reserved name is a caller bug, and the existing
     * layer is returned unchanged rather than silently reinterpreted.
     */
    AttrLayer& create(const std::string& name, Domain domain, AttrType type,
                      utils::AttributeEncoding storage = utils::AttributeEncoding::Float32);

    /// Drops the layer if present. Reserved names may be removed like any other:
    /// a mesh with no `normal` layer is a mesh with no normals.
    bool remove(const std::string& name, Domain domain);

    // --- typed views ---

    /// A layer's values, or an empty span when the layer is absent or
    /// `sizeof(T)` disagrees with its type. Copies of a mesh share them, so they
    /// are written through `edit`; a view taken before that may show them as
    /// they were.
    template <class T>
    std::span<const T> get(const std::string& name, Domain domain) const {
        const AttrLayer* found = layer(name, domain);
        if (found == nullptr || AttrTypeSize(found->type) != sizeof(T)) {
            return std::span<const T>();
        }
        return std::span<const T>(reinterpret_cast<const T*>(found->data.data()), found->count());
    }

    /// The same values, to write them. Keep the writer while its elements are used.
    template <class T>
    LayerWriter<T> edit(const std::string& name, Domain domain) {
        AttrLayer* found = layer(name, domain);
        if (found == nullptr || AttrTypeSize(found->type) != sizeof(T)) {
            return {};
        }
        return LayerWriter<T>(found->data.write());
    }

    /// `create` then `edit`. The layer is sized to its domain's current count.
    template <class T>
    LayerWriter<T> getOrCreate(const std::string& name, Domain domain, AttrType type) {
        create(name, domain, type);
        return edit<T>(name, domain);
    }

    // --- bulk operations, used by GarbageCollection and the repair ---

    /// Appends one zero-filled element to every layer of @p domain and bumps the
    /// domain count. Returns the new element's index.
    u32 appendElement(Domain domain);

    /// Copies element @p from onto element @p to across every layer of @p domain.
    void copyElement(Domain domain, u32 from, u32 to);

    /**
     * @brief Compacts every layer of @p domain through @p remap.
     *
     * `remap[old] == kInvalidId` drops the element. @p newCount is the number of
     * surviving elements; the caller owns building the table so one pass can
     * remap the topology and the attributes together.
     */
    void remapDomain(Domain domain, std::span<const u32> remap, u32 newCount);

    void clear();

private:
    std::vector<AttrLayer> layers_;
    u32 domainCounts_[static_cast<std::size_t>(Domain::Count)] = {0, 0, 0, 0, 1};
};

/// How many UV sets @p attributes holds: `uv0`, `uv1`, … counted from zero and
/// stopping at the first one missing, so the answer is always a contiguous run
/// (EDIT_MODE_UV_DESIGN.md §9.1). Eight is the most any profile writes and the
/// most this counts.
u32 UvSetCount(const AttributeSet& attributes);

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout
