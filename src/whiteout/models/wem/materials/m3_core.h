// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file m3_core.h
 * @brief SC2 / Heroes material conversion, both directions (design §7.2.1, §7.2.6).
 *
 * ### An M3 material is reached through a map, not by index
 *
 * `MODL` holds one array per material *type* plus a `MaterialMap` of
 * `{type, index}` pairs, and it is the map a region names. So the unit of
 * conversion here is a `MaterialMap` entry, not a `StandardMaterial` — a
 * converter that indexed the standard array directly would silently work on
 * every model until it met a volume material.
 *
 * ### MADD is the load-time truth, and it is kept twice
 *
 * On a v30+ file the loader converts every standard, displacement and reflection
 * material into a `DataDrivenMaterial` and consumes only that. `MADD` therefore
 * *is* the material, and it carries things the standard form has nowhere to put
 * (`blendMode` in `unknown124`, the environment op in `EnvioControl`). But the
 * runtime also restores a standard material from it, and that restoration is what
 * the common model can be derived from. So import restores first, maps the
 * restoration, and keeps the authored blob beside it in the native block.
 *
 * ### The nine non-standard kinds have no faithful generic projection
 *
 * A volume material is not a layer stack; neither is a lens flare. Their common
 * material is a best-effort composite over whatever texture layers they hold,
 * plus a `LossyKindConversion`, and their truth stays native. Pretending
 * otherwise would make a generic consumer draw something the game never drew.
 */

#include <string>
#include <vector>

#include <whiteout/models/m3/structures.h>
#include <whiteout/models/wem/diagnostics.h>
#include <whiteout/models/wem/materials/material.h>

namespace whiteout {
namespace models {
namespace wem {
namespace m3_core {

/// What a texture's alpha channel holds, when the caller decoded it. The
/// Warcraft III fold reads it to tell a keyed base that covers its geoset from
/// one that does not, and to drop a team plate no texel ever reveals
/// (WC3_SD_MATERIAL_TO_SC2_DESIGN.md §5.0). `Unknown` is the conservative
/// reading: a keyed or blended base is taken not to cover.
enum class TextureAlphaClass : u8 {
    Unknown = 0,
    Opaque,   ///< every texel at or near 255
    Keyed,    ///< texels at 0 or 255, nothing between
    Gradient, ///< a soft mask
};

/// What the converter must supply that an `m3` material does not carry.
struct Context {
    /// `MODL` version, 23..30+. Decides which material arrays exist at all, and
    /// therefore lands on every native block as `sourceVersion`.
    u32 modelVersion = 23;

    /// `.m3` layers name textures by **path**, not by index, so the document's
    /// texture table is keyed the same way here. A path that is not in it
    /// resolves to "no texture" plus a `TextureUnresolved`, unless
    /// `internUnknownPaths` is set.
    ///
    /// Mutable because interning happens inside `toDocument`, during an import
    /// that takes the context by const reference. See the flag below.
    mutable std::vector<std::pair<std::string, u32>> texturesByPath;

    /// Adds an unseen path to `texturesByPath` and returns its new index rather
    /// than reporting it unresolved.
    ///
    /// An importer wants this: it *is* the thing building the document's
    /// texture table, and there is no earlier pass that could have pre-filled
    /// it — the layers a material reads are the material's own business, and
    /// enumerating them from outside would mean a second copy of the per-kind
    /// slot lists. A fixture wants it off, where an unknown path is a mistake.
    bool internUnknownPaths = false;

    /// When true, a `MADD` whose exact restoration is refused falls back to
    /// `approximateStandardMaterial()` — a likeness inferred from node types and
    /// texture filenames, never a conversion. Off by default: an approximation
    /// that arrives unasked-for is indistinguishable from data.
    bool approximateShaderGraphs = false;

    /// The document's texture table, when the caller has one. The export
    /// fold reads `replaceableId` off it — a Warcraft III team layer is a
    /// replaceable texture, and nothing else says so.
    const std::vector<TextureRef>* textureRefs = nullptr;

    // ---- the Warcraft III pass fold (WC3_SD_MATERIAL_TO_SC2_DESIGN.md §5) ----

    /// The passes came from Warcraft III. Its engine draws Additive and
    /// AddAlpha alike (SrcAlpha, One -- `bls_mat_params.cpp`), so the header's
    /// `Additive` is `AlphaAdd` here; and a collapsed opaque-plus-additive
    /// chain is one of its layer stacks, not a World of Warcraft combiner
    /// chain, so it goes through the pass fold too.
    bool warcraftPasses = false;

    /// Open a composite section for every pass the one material can only
    /// approximate, instead of folding it with a diagnostic (§5.4).
    bool exactPasses = false;

    /// Per `Document::textures` entry, a `TextureAlphaClass`; null when nobody
    /// decoded them.
    const std::vector<u8>* textureAlphaClasses = nullptr;

    /// Whether the fold may answer a stack with N > 1 materials at all. A
    /// composite's sections name `MaterialMap` entries, which the fold cannot
    /// push itself without displacing the caller's slot-aligned ones: it
    /// appends them to `trailingMaps`, numbered from `materialMapBase`, and the
    /// caller pushes those after its own. Off, an unplaceable pass is dropped
    /// with a `LayerDropped`.
    bool compositeSections = false;
    u32 materialMapBase = 0;
    mutable std::vector<m3::MaterialMap> trailingMaps;

    /// The document index for @p path. Trailing NULs are dropped first: a
    /// shipped `.m3` string carries its terminator inside the `std::string`,
    /// because the `Reference` count includes it, so two spellings of one path
    /// would otherwise intern twice.
    u32 toDocument(const std::string& path) const;
    std::string toPath(u32 documentTextureId) const;
};

/**
 * @brief The `StandardMaterial` layers that become `Composite` layers, in the
 *        order `ImportMaterial` appends them.
 *
 * An ordinal is a position in the assembled stack, and the stack skips every
 * inactive layer — so "the diffuse layer is ordinal 0" is true only when the
 * material has one. Animation needs the real answer (§10.8), and recomputing it
 * outside would mean a second copy of the append order.
 */
enum class StandardLayer : u8 {
    Diffuse,
    Decal,
    Specular,
    Emissive1,
    Emissive2,
    Environment,
    EnvironmentMask,
    Normal,
    AmbientOcclusion,
    // Appended after the original nine so every ordinal recorded before the
    // alpha masks became a channel keeps its meaning.
    Alpha1,
    Alpha2,
    Gloss, ///< Appended for the same reason, when gloss became a channel.
    Count
};

/// The `TextureLayer` @p slot names on @p material, or null.
const std::optional<m3::TextureLayer>& LayerOf(const m3::StandardMaterial& material,
                                               StandardLayer slot);

/// The same, for a material being written. Animation export needs to put an
/// `AnimRef` back on the layer it came from.
std::optional<m3::TextureLayer>& MutableLayerOf(m3::StandardMaterial& material, StandardLayer slot);

/// The plain affine (`uv' = M * (u, v, 1)`) an `.m3` layer's UV fields mean.
///
/// StarCraft II composes them as a TRS about the texture centre with the offset
/// applied in SOURCE space, ahead of the rotation and NEGATED (`sub_102ABBDE0`,
/// `reference_sc2_uv_transform_compose`):
///
///     uv' = tiling * R(uvAngle.z) * (uv - 0.5 - uvOffset) + 0.5
///
/// `TextureInput::uvTransform` is the flat matrix that means, so the pivot and
/// the sign are resolved here and nowhere else. Writing the raw fields into the
/// matrix's diagonal and translation column -- which is what this replaced --
/// made every crossed layer scroll backwards and dropped the rotation entirely.
/// Only `uvAngle.z` reaches a 2D result; the other two euler angles touch the
/// third coordinate the layer transform does not keep.
Matrix3x2f UvTransformOf(const m3::TextureLayer& layer);

/// The inverse, onto @p layer's `uvOffset` / `uvAngle` / `uvTiling`.
///
/// The linear block is `tiling * rotation`, so each ROW carries one axis'
/// tiling and both name the same angle. A matrix whose rows disagree -- a
/// shear, or Warcraft III's own `rotation * tiling` under a non-uniform scale
/// -- has no `.m3` spelling; it is fitted to the angle row 0 names, which is
/// exact for every matrix this converter produces from a rotation with a
/// uniform tiling.
void SetUvTransform(const Matrix3x2f& matrix, m3::TextureLayer& layer);

/// @p record as a native block, its record versions with it, read at
/// @p sourceVersion: what `ImportMaterial` keeps for a `MAT_`.
native::M3Material StandardBlock(const m3::StandardMaterial& record, u32 sourceVersion);

/// A layer over document texture @p texture as the export writes a fresh one:
/// the rests every shipped textured layer states, wrapping both ways.
m3::TextureLayer TexturedLayer(u32 texture, const Context& context);

/// A Standard material as the Art Tools start one: drawn, opaque and lit, with
/// no layer and no name.
m3::StandardMaterial NewStandardMaterial();

/// What a section that wears no material draws with, `toMdx`'s blank as
/// StarCraft says it: a `NewStandardMaterial`, its diffuse a white colour
/// layer. Written into @p model; the entry naming it is returned.
m3::MaterialMap ExportBlankMaterial(m3::Model& model, ProfileId profile, Diagnostics& out);

/// One `MaterialMap` entry -> one `wem::Material`.
///
/// Yields a `Composite` (§7.2.6) with the native block attached `InSync`. A map
/// entry naming a type the model has no array for, or an index past its end,
/// produces a material with an empty body and an `IndexOutOfRange`.
///
/// @p layerOrdinals, when given, is resized to `StandardLayer::Count` and filled
/// with the ordinal each slot became, or `kInvalidIndex` for one the material
/// does not carry or the stack does not read.
Material ImportMaterial(const m3::Model& model, const m3::MaterialMap& entry, ProfileId profile,
                        const Context& context, Diagnostics& out,
                        std::vector<u32>* layerOrdinals = nullptr);

/// The layers of a material that is not a standard one, in the order its
/// import appends them; empty for a standard material, a composite and a `MADD`.
std::vector<std::optional<m3::TextureLayer>*> BodyLayers(m3::Model& model, const m3::MaterialMap& entry);
std::vector<const std::optional<m3::TextureLayer>*> BodyLayers(const m3::Model& model,
                                                               const m3::MaterialMap& entry);

/// The ordinal each layer slot of the material @p entry names takes: a
/// standard material's eighteen `MAT_` slots in the record's order, another
/// kind's layers in the order `ImportMaterial` lists them; `kInvalidIndex` for
/// one the stack does not read. Empty for a composite and a `MADD`.
std::vector<u32> RecordLayerOrdinals(const m3::Model& model, const m3::MaterialMap& entry);

/// Convenience: every `materialMaps` entry, in order. The result is index-aligned
/// with `model.materialMaps`, which is the index space a region refers through.
std::vector<Material> ImportMaterials(const m3::Model& model, ProfileId profile,
                                      const Context& context, Diagnostics& out);

/// What the fold needs from the document's animation table about one material:
/// the ordinals whose alpha or texture-id is keyed. Bit *i* is ordinal *i*.
struct ExportHints {
    u64 alphaTrackedOrdinals = 0;
    u64 textureIndexTrackedOrdinals = 0;
};

/// What the fold decided that the animation export has to know.
struct ExportReport {
    /// `model.standardMaterials` indices written, in section order -- one for
    /// a plain material, N for a composite.
    std::vector<u32> standardIndices;
    /// The live/dead coverage switch (§5.3 R6b): the ordinal whose alpha track
    /// drives the first section's `alphaLayer1.rgbAdd`, or `kInvalidIndex`.
    u32 coverageSwitchOrdinal = kInvalidIndex;
};

/// The inverse. With a native block present and not `CommonEdited` (§7.1) this
/// writes the block's own body back into @p model and returns the map entry that
/// names it; otherwise it projects the common material onto a `StandardMaterial`,
/// which is the only M3 kind a generic body can become. A `Combiners` body gets
/// its own crossing (WOW_TO_SC2_DESIGN.md §3): the chain's seed is the diffuse,
/// env-mapped stages take the environment slot, and the later stages take the
/// two emissive slots -- whose Mod family the SC2 shader folds multiplicatively
/// into the LIT colour, which is exactly what a mid-chain modulate stage is.
///
/// @p layerOrdinals mirrors `ImportMaterial`'s: when given it is resized to
/// `StandardLayer::Count` and filled with the source-body ordinal each slot
/// took, `kInvalidIndex` elsewhere. The native fast paths leave it all-invalid
/// -- their AnimRefs cross inside the block and need no rewiring. A stack the
/// fold answers with a composite fills `StandardLayer::Count` entries PER
/// SECTION, section-major, and the returned entry is the composite's.
m3::MaterialMap ExportMaterial(const Material& material, ProfileId profile, const Context& context,
                               m3::Model& model, Diagnostics& out,
                               std::vector<u32>* layerOrdinals = nullptr,
                               const ExportHints* hints = nullptr,
                               ExportReport* report = nullptr);

} // namespace m3_core
} // namespace wem
} // namespace models
} // namespace whiteout
