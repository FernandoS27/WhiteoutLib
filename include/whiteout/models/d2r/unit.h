// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file unit.h
 * @brief A Diablo II Resurrected unit file (`"type": "UnitDefinition"`): what a
 *        character or an item is made of.
 *
 * A unit is a flat list of entities, each a set of components. This keeps the
 * components a character needs to be drawn: its skeleton and state machine, base
 * models, part slots with their variants, attachments, transforms and layer
 * masks. Any other component is kept by type name only. Paths are game paths as
 * the file writes them (`data/hd/...`); they may name files that are not shipped.
 */

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::d2r {

/// An attachment or per-class offset: translation, an XYZ rotation as the file
/// writes it, and scale.
struct AttachTransform {
    Vector3f translation{0.0f, 0.0f, 0.0f};
    Vector3f rotation{0.0f, 0.0f, 0.0f};
    Vector3f scale{1.0f, 1.0f, 1.0f};
};

/// `TransformDefinitionComponent`.
struct EntityTransform {
    Vector3f position{0.0f, 0.0f, 0.0f};
    Quaternion orientation{0.0f, 0.0f, 0.0f, 1.0f};
    Vector3f scale{1.0f, 1.0f, 1.0f};
    bool inheritOnlyPosition = false;
};

/// `ModelDefinitionComponent`. The path has no LOD suffix: `torso.model` means
/// `torso_lod0.model` and its siblings.
struct ModelReference {
    std::string path;
    u32 visibleLayers = 0; ///< A bit mask against each mesh's render layer.
    u32 lightMask = 0;
    u32 shadowMask = 0;
};

/// `UnitAttachmentComponent`: an item's unit file, placed on a bone.
struct Attachment {
    std::string itemPath;
    std::string bone; ///< `overrideBoneName`; empty means the slot's default bone.
    std::string orientTowardBone;
    std::optional<AttachTransform> transform; ///< Absent when the file writes `{}`.
    std::string stateMachinePath;
};

/// An effect (`.particles`) an entity plays: `VfxDefinitionComponent`, on the
/// entity's target bone, or `ObjectEffectDefinitionComponent`, drawn over the
/// entity's own model.
struct EffectReference {
    std::string path;
    bool hardKillOnDestroy = false; ///< Vfx: whether what it emitted dies with it.
    bool warlockWeapon = false;     ///< Object effect: `isWarlockWeaponVfx`.
};

/// `MeshLayerChange`: the layers an attached item hides and shows.
struct LayerChange {
    u32 hide = 0;
    u32 show = 0;
};

struct Entity {
    std::string name;
    u64 id = 0;
    std::string slot;    ///< `UnitPartComponent.part`; empty for a base model.
    std::string variant; ///< `UnitPartComponent.variant`.
    std::optional<ModelReference> model;
    std::optional<Attachment> attachment;
    std::optional<EntityTransform> transform;
    std::string targetBone; ///< `EntityAttachmentDefinitionComponent.targetbone`.
    std::optional<EffectReference> vfx;
    std::optional<EffectReference> objectEffect;
    std::vector<std::string> otherComponents;
};

/// One per-class state machine of an item (`PlayerAttachedItemAnimationComponent`).
struct ClassStateMachine {
    i32 playerClass = 0;
    i32 attachLocation = 0;
    std::string path;
};

struct UnitDefinition {
    std::string name;
    std::string skeletonPath;
    std::string stateMachinePath;
    std::string variantPath;
    Quaternion rotationOverride{0.0f, 0.0f, 0.0f, 1.0f};
    std::vector<Entity> entities; ///< In file order, the root first.

    // Players
    std::map<i32, AttachTransform> defaultAttachTransforms; ///< By attach location.

    // Items
    std::map<i32, AttachTransform> classAttachTransforms; ///< By player class.
    std::optional<LayerChange> layerChange;
    std::map<i32, LayerChange> classLayerChanges; ///< By player class.
    std::vector<ClassStateMachine> classStateMachines;

    /// The states the root's `AimLayersComponent` (yaw and pitch) and
    /// `EquipmentAnimationLayersComponent` name: layers played over another
    /// state, not states of their own. As written; D2R matches them ignoring case.
    std::vector<std::string> layerStates;

    /// The root entity's transform, when it has one.
    const EntityTransform* rootTransform() const;
    /// Entities with a model and no part slot: always drawn.
    std::vector<const Entity*> baseModels() const;
    /// Part slots in first-seen order.
    std::vector<std::string> slots() const;
    /// The entities of one slot, in file order.
    std::vector<const Entity*> slotEntities(std::string_view slot) const;
    /// The layer change for a player class, falling back to the default.
    std::optional<LayerChange> layerChangeFor(i32 playerClass) const;
};

/// Player classes, as unit files number them.
enum class PlayerClass : i32 {
    Amazon = 0,
    Sorceress = 1,
    Necromancer = 2,
    Paladin = 3,
    Barbarian = 4,
    Druid = 5,
    Assassin = 6,
    Warlock = 7,
};

/// Player attach locations, as `DefaultAttachmentTransformComponent` numbers them.
enum class AttachLocation : i32 {
    Head = 0,
    RightHand = 5,
    LeftHand = 6,
    Shield = 7,
};

/// `data/hd/character/monsters.json`: a monster name to the unit that draws it.
struct MonsterAliases {
    std::map<std::string, std::string> units;
    std::optional<std::string> unitFor(std::string_view monster) const;
};

/// `data/hd/model_lod_desc.json`: which LODs of each model exist. Bit N+1 of a
/// model's mask is set when `<name>_lodN.model` exists.
struct LodTable {
    std::map<std::string, u32> masks; ///< By lower-case game path of the unsuffixed `.model`.
    std::optional<u32> mask(std::string_view modelPath) const;
    bool hasLod(std::string_view modelPath, u32 lod) const;
};

/// `torso.model` + 0 -> `torso_lod0.model`.
std::string lodPath(std::string_view modelPath, u32 lod);

// ============================================================================
// D2R's rules for putting a unit together, as D2R.exe applies them
// ============================================================================

/// A part slot's classic component index, which is also its attach location:
/// `head` 0, `torso` 1, `legs` 2, `rarm` 3, `larm` 4, `rhand` 5, `lhand` 6,
/// `shield` 7, `special1`..`special8` 8..15. Absent for any other name.
std::optional<i32> slotLocation(std::string_view slot);

/// The bone an attachment uses when its `overrideBoneName` is empty: 0 `helmet`,
/// 5 `R_weapon_attach`, 6 `L_weapon_attach`, 7 `shield_attach`, none for the
/// other locations. D2R matches bone names exactly, case included.
std::string_view defaultAttachBone(i32 location);

/// Whether a mesh draws: its `meshRenderLayer` (0 reads as 1) against its
/// model's `visibleLayers`.
constexpr bool layerVisible(u32 meshRenderLayer, u32 visibleLayers) {
    return ((meshRenderLayer ? meshRenderLayer : 1u) & visibleLayers) != 0;
}

/// A model's mask after an attached item's layer change.
constexpr u32 applyLayerChange(u32 visibleLayers, LayerChange change) {
    return (visibleLayers & ~change.hide) | change.show;
}

/// An attach transform's rotation: Euler degrees, applied Z, then X, then Y
/// (roll, pitch, yaw). The transform is scale, then this, then translation.
Quaternion attachRotation(const AttachTransform& transform);

} // namespace whiteout::models::d2r
