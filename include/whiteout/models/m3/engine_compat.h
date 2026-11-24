// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file engine_compat.h
 * @brief Which engine will load a model, and how to retarget one that won't
 *
 * MD34 is one container, but StarCraft II and Heroes of the Storm do not
 * implement the same chunk set and neither is a superset of the other. Heroes
 * added the data-driven material (MADD) plus the two version bumps that carry
 * it; StarCraft II went one version further on the standard material. Version
 * support is enforced per file rather than per chunk, so a single out-of-range
 * chunk makes the whole model unloadable on the other engine. That is also why
 * `CurrentChunkVersion()` lives here: a chunk a conversion invented states no
 * version of its own, and the one it is given has to be one the target client
 * actually reads.
 *
 * @see M3_FILE_FORMAT_SPECIFICATION.md §18 Engine Support Divergence
 *
 * @example Retarget a Heroes model for StarCraft II
 * @code
 * m3::Model model = m3::Parser().parse("hots_model.m3");
 * if (m3::isHeroesOnly(model)) {
 *     m3::EngineConversion result = m3::toStarCraft2(model);
 *     if (result.converted)
 *         m3::Writer().write("sc2_model.m3", result.model);
 *     else
 *         std::cerr << result.blocker << '\n';
 * }
 * @endcode
 */

#include <string>
#include <vector>
#include "structures.h"

namespace whiteout {
namespace m3 {

/// Highest MODL version StarCraft II accepts; Heroes accepts 30.
constexpr i32 SC2_MAX_MODEL_VERSION = 29;
/// Highest MODL version Heroes of the Storm accepts; StarCraft II accepts 29.
constexpr i32 HOTS_MAX_MODEL_VERSION = 30;
/// Highest MAT_ version Heroes accepts; StarCraft II accepts 20.
constexpr i32 HOTS_MAX_STANDARD_MATERIAL_VERSION = 19;
/// Highest MAT_ version StarCraft II accepts; Heroes caps at 19.
constexpr i32 SC2_MAX_STANDARD_MATERIAL_VERSION = 20;
/// Highest REF_ version StarCraft II accepts; Heroes accepts 3.
constexpr i32 SC2_MAX_REFLECTION_MATERIAL_VERSION = 2;
/// Highest REF_ version Heroes of the Storm accepts; StarCraft II caps at 2.
constexpr i32 HOTS_MAX_REFLECTION_MATERIAL_VERSION = 3;

/// Version the root index entry (`MD34` / `MD33`) carries: 11 in every one of
/// the 56,139 shipped models of both games, and the ceiling both validators
/// enforce.
constexpr u32 ROOT_CHUNK_VERSION = 11;

/**
 * @brief Which client a written chunk has to satisfy
 *
 * Only four of the ~111 chunk descriptors differ between the two engines, so
 * this narrows the answer for `MODL`, `MAT_`, `REF_` and `MADD` and changes
 * nothing else.
 */
enum class Engine : u32 {
    StarCraft2,       ///< MODL <= 29, MAT_ <= 20, REF_ <= 2, no MADD at all
    HeroesOfTheStorm, ///< MODL <= 30, MAT_ <= 19, REF_ <= 3, MADD v3
    Both,             ///< The version neither client rejects — what an unclaimed chunk gets
};

/**
 * @brief The version to write a chunk this library invented at
 *
 * A chunk a parser stamped keeps what it was read with; this answers for the
 * ones a conversion made up, which reach the writer stating nothing.
 *
 * The answer is the newest version @p engine reads, because that is the only
 * one whose layout holds every field the writer emits — and because both
 * clients reject the **whole file**, not the chunk, on a version above the one
 * their descriptor table names (`sub_102C64A80` in StarCraft II). It is also
 * their fast path: a file already at the current version skips the upgrade
 * pass entirely.
 *
 * @param tag              the chunk's FourCC
 * @param librarySupported the newest layout this writer can spell —
 *                         `ChunkTagTraits<T>::max_version`
 * @param engine           which client has to load the result
 *
 * MADD is not a version question: StarCraft II has no `MADD` descriptor at
 * all, so a model carrying one is Heroes-only whatever version it states.
 * `checkEngineSupport()` is what reports that.
 */
u32 CurrentChunkVersion(u32 tag, u32 librarySupported, Engine engine);

/**
 * @brief Which engines will load a model, and what stops the other one
 *
 * A model that uses no divergent feature loads on both, so `starcraft2` and
 * `heroesOfTheStorm` are independent rather than exclusive. The reason lists
 * are empty exactly when the corresponding flag is true.
 */
struct EngineSupport {
    bool starcraft2 = false;                        ///< StarCraft II will load this model
    bool heroesOfTheStorm = false;                  ///< Heroes of the Storm will load this model
    std::vector<std::string> heroesOnlyReasons;     ///< Why StarCraft II rejects it
    std::vector<std::string> starcraft2OnlyReasons; ///< Why Heroes of the Storm rejects it
};

/**
 * @brief Determine which engines will load a model
 *
 * Checks the four divergent chunks of §18: MODL version, MADD presence,
 * MaterialMap entries of type DataDriven, REF_ version and MAT_ version.
 * A MODL v30 with no MADD records is still Heroes-only — StarCraft II caps
 * the root version regardless of what the file actually contains.
 */
EngineSupport checkEngineSupport(const Model& model);

/// @brief True when StarCraft II will not load this model but Heroes will
bool isHeroesOnly(const Model& model);

/// @brief What restoreDataDrivenMaterials() made of a model's MADD records
struct DataDrivenRestore {
    u32 restored = 0;                  ///< Rebuilt exactly from a fixed-function record
    u32 approximated = 0;              ///< Inferred from a shader graph
    u32 displacements = 0;             ///< Rebuilt as the DIS_ they were converted from
    std::vector<std::string> refused;  ///< "<material> (<why>)" for each record with no form
    std::vector<std::string> lossy;    ///< "<material>: <what>" its rebuilt form cannot hold
};

/**
 * @brief Rebuild every MADD record a MaterialMap entry names as a MAT_ (or, for
 * a converted DIS_, a DIS_), and repoint the entries at it
 *
 * MADD is what the engine converts every MAT_, DIS_ and REF_ into at load, and
 * Heroes of the Storm ships models already in that form. This is the inverse:
 * DataDrivenMaterial::toStandardMaterial() for the property blob, then what the
 * record keeps beside it -- blend, priority, flags, HDR multipliers, motion
 * blur, the reflection's op, wrap -- and the tracks the engine binds by name,
 * marked bound where @p model holds them. With @p approximate a shader graph
 * gets DataDrivenMaterial::approximateStandardMaterial(). A record no entry
 * names is left alone, and so is the MADD array itself.
 */
DataDrivenRestore restoreDataDrivenMaterials(Model& model, bool approximate = true);

/// @brief How hard toStarCraft2() should try when a MADD has no exact standard form
struct StarCraft2ConversionOptions {
    /**
     * @brief Fall back to DataDrivenMaterial::approximateStandardMaterial()
     *
     * A shader-graph material never had a StandardMaterial form, so reversing
     * it exactly is impossible. With this set the converter infers a likeness
     * and records it in `lossy`; with it clear, one such material blocks the
     * whole model. Materials the engine converted from a Displacement or
     * Reflection material, and those using unrecovered fragments, block either
     * way — approximation does not reach them.
     */
    bool approximate = true;
};

/**
 * @brief Outcome of retargeting a model for a different engine
 *
 * `model` is only meaningful when `converted` is true. `lossy` is populated
 * even on success: reversing a data-driven material cannot recover animation
 * links, collapsed layer variants, or team-colour fragments.
 */
struct EngineConversion {
    bool converted = false;         ///< Whether `model` was produced
    std::string blocker;            ///< Why not, when `converted` is false
    std::vector<std::string> lossy; ///< What the converted model cannot represent
    Model model;                    ///< Only meaningful when `converted`
};

/**
 * @brief Rewrite a Heroes-only model into one StarCraft II will load
 *
 * Reverses every MADD record a MaterialMap entry names
 * (restoreDataDrivenMaterials()), drops the MADD array, drops the REF_ v3
 * back-reference field, and lowers MODL to v29. A model that already loads on
 * StarCraft II is returned unchanged.
 *
 * The conversion is lossy in the ways DataDrivenMaterial::toStandardMaterial()
 * documents, and `lossy` names them per material.
 */
EngineConversion toStarCraft2(const Model& model, const StarCraft2ConversionOptions& options = {});

/// @brief One rule of the Galaxy editor's a model breaks, and what to do
struct EditorRuleFailure {
    std::string rule;    ///< Short id: "version", "string", "msec", "stc-sorted", "sts", ...
    std::string message; ///< What is wrong, where, and what fixes it
};

/**
 * @brief The rules a model must keep for the game and its editor to load it
 *
 * Every one was paid for once (EDIT_MODE_SC2_PROFILE_DESIGN.md §8): a model
 * that breaks one loads as nothing, or loads and resets the editor's device
 * every frame, with no message naming the model. They are checked on the model
 * as the writer will spell it -- an unset chunk version is the one the writer
 * picks for @p engine -- and the shared-id rule on its written bytes.
 *
 * - **version**: the chunk versions and MADD @p engine reads (`checkEngineSupport`).
 * - **string**: a name with a NUL before its end, which the client cuts there.
 * - **msec**: a `DIV_` with no MSEC, or one whose bounds are not `0x001F9BD2`.
 * - **stc-sorted**: a container whose lookup is not sorted by id.
 * - **sts**: a container whose state is missing or lists other ids.
 * - **events**: an event stream under an id neither game ships.
 * - **region-bones**: a region naming more than 63 bones.
 * - **normal-blend**: a normal-blend flag without its factors.
 * - **addons**: MODL's attachment or camera addons out of step with their owners.
 * - **shared-id**: two AnimRefs naming one id a container drives.
 *
 * Empty when the model keeps them all.
 */
std::vector<EditorRuleFailure> CheckEditorRules(const Model& model, Engine engine);

} // namespace m3
} // namespace whiteout
