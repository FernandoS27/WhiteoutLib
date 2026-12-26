// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// A Diablo IV actor (`.acr`) and anim set (`.ans`): what an actor draws, how
/// it animates, and what its messages start.

#include <whiteout/sno/d4/appearance.h>
#include <whiteout/sno/d4/common.h>
#include <whiteout/sno/d4/trigger.h>

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace whiteout::sno {
struct SnoFile;
}

namespace whiteout::sno::d4 {

class Game;

/// `arActorAppearanceAddOnEntries`: a season or affix shell drawn over the actor.
struct AppearanceAddOn {
    u32 type = 0xFFFFFFFFu; ///< `gbidAddOnType`
    i32 appearance = -1;
    u32 shaderMapOverride = 0xFFFFFFFFu;
};

/// `HairAndBeardState`: how an item shows hair, beard, jewellery, persona, eyes and mouth.
struct HairState {
    i32 hair = 0, beard = 0, jewelry = 0, persona = 0, eye = 0, mouth = 0;
};

/// `ptItemData[0]`: an item actor's part in dressing a player.
struct ActorItemData {
    HairState hairDefault;
    bool useClassHair = false;
    bool useClassGenderHair = false;
    std::array<HairState, 8> classHair{};       ///< By player class
    std::array<HairState, 8> classGenderHair{}; ///< The female overrides, by class
    std::array<HardpointOffsets, 8> hardpointOffsets{};
    /// `tVisualInvData`, indexed class·2 + (gender == 0): drawn and sheathed actors.
    bool visualOverride = false;
    std::array<i32, 16> drawn{};
    std::array<i32, 16> sheathed{};
    u32 icon = 0; ///< `hDefaultImage` (interface.h): what an item with no icon of its own shows
    HardpointLink attachHardpoint; ///< `tAttachmentHardpointLink`: where a mount's trophy hangs
    /// `tHardpointOffsetsForMounts`, by `eMountType`: what a trophy moves that mount's hardpoints by.
    std::array<std::vector<HardpointOffset>, 4> mountOffsets{};
};

/// `ptPlayerData[0].arSkinColorChoices`: what a player's skin is turned by.
struct SkinColor {
    i32 base = 0; ///< `eBase`
    f32 hue = 0.f, saturation = 0.f, value = 0.f, darken = 0.f;
    std::array<u8, 4> display{}; ///< `rgbaUIDisplayColor`: its swatch
    std::string label;           ///< The game's working name ("0-dead"); never shown in the game
};

/// `tGeneratedLooks`: one look an NPC built from components can take.
struct NpcLook {
    u32 name = 0;                    ///< `sName`
    std::array<u32, 4> components{}; ///< Per component slot (hed, trs, leg, hlm): a name hash
    std::array<i32, 4> dyes{-1, -1, -1, -1};
    i32 hairColor = 0;
    i32 skinColor = 0;
};

/// `ptPhysData[0]`.
struct ActorPhysicsData {
    i32 physics = -1;              ///< `snoPhysics`
    i32 partialRagdollPhysics = -1; ///< Replaces `physics` for a rig live from spawn
    i32 material = 0;              ///< `eMaterial`: a shape's density when it names none
    f32 explosionFactor = 0.f;
    f32 windFactor = 0.f;
    f32 partialRagdollResponsiveness = 0.f;
    u32 explosionChannel = 0;
};

/// `ptNPCData[0]`.
struct ActorNpcData {
    i32 componentSet = -1; ///< `snoNPCComponentSet`
    std::vector<NpcLook> looks;
    std::vector<std::array<i32, 2>> loadOuts; ///< Main and off hand items
    i32 sheathPreference = 0;
};

struct Actor {
    i32 snoId = -1;
    i32 type = 0;
    u32 flags = 0;
    u32 flagsEx = 0;
    i32 appearance = -1;
    std::vector<i32> customizationAppearances;
    std::vector<i32> appearanceSets;
    std::vector<i32> animSets;
    std::vector<i32> storeAnimSets;
    i32 animTree = -1;
    std::vector<AppearanceAddOn> addOns;
    i32 visualRemap = -1;
    /// Per set appearance, the distinct name infos of its sub-objects.
    std::vector<std::pair<i32, std::vector<NameInfo>>> nameInfosPerAppearance;
    i32 variantType = 0;        ///< Picks LookMaterial::variantMaterials
    u32 defaultLook = 0;        ///< A look hash; 0 = look 0
    u32 defaultShaderMapOverride = 0xFFFFFFFFu;
    i32 gizmoType = -1; ///< `eActorGizmoType`
    Range scale;
    Range scaleLimit; ///< Clamps a mesh particle's scale draw under dwFlagsEx 0x40
    Aabb bounds;      ///< `aabbBounds`
    Aabb appearanceBounds;
    Sphere sphere;
    std::vector<MsgEvent> events; ///< `ptMsgTriggeredEvents`
    i32 gender = -1;              ///< `ptPlayerData[0].eGender`, -1 when not a player
    i32 playerClass = -1;
    std::vector<SkinColor> skinColors; ///< A player's; a persona names one by its place
    f32 irisSize = 0.f;                ///< `ptPlayerData[0].flIrisSize`, a player's
    std::optional<ActorItemData> item;
    std::optional<ActorNpcData> npc;
    i32 mountType = -1; ///< `ptMountData[0].eMountType`, -1 when not a mount
    std::optional<ActorPhysicsData> physics;
    i32 topology = 0; ///< `eTopology`
    /// `ptMonsterData[0]`'s `snoMainHand` and `snoOffHand` (item types); -1 none.
    std::array<i32, 2> monsterWeapons{-1, -1};
};

std::optional<Actor> readActor(const Game& game, std::shared_ptr<const SnoFile> file,
                               std::vector<std::string>* issues = nullptr);

/// A power (an AnimKey) and the clips that play it.
struct AnimSetEntry {
    i32 power = -1;
    std::string powerName; ///< "AnimKey_Walk", ...
    i32 anim = -1;
    i32 femaleAnim = -1;
};

/// `ptPowersOverrideList`: a blend time between two powers.
struct BlendOverride {
    i32 from = -1;
    i32 to = -1;
    f32 time = 0.f;
};

struct AnimSet {
    i32 snoId = -1;
    i32 type = 0;       ///< `eAnimsetType`
    i32 mountType = -1; ///< `eActorMountType`; -1 unmounted
    std::vector<i32> weaponClasses;
    std::vector<AnimSetEntry> entries;
    std::vector<BlendOverride> blendOverrides;

    const AnimSetEntry* find(std::string_view powerName) const {
        for (const AnimSetEntry& e : entries)
            if (e.powerName == powerName)
                return &e;
        return nullptr;
    }
    std::optional<f32> blendTime(i32 fromPower, i32 toPower) const {
        for (const BlendOverride& b : blendOverrides)
            if (b.from == fromPower && b.to == toPower)
                return b.time;
        return std::nullopt;
    }
};

std::optional<AnimSet> readAnimSet(const Game& game, std::shared_ptr<const SnoFile> file,
                                   std::vector<std::string>* issues = nullptr);

} // namespace whiteout::sno::d4
