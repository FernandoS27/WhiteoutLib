// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// What dresses a Diablo IV player: classes, items and item types, appearance
/// sets, dyes, the customisation groups and NPC component sets. Pieces are
/// picked by NameInfo (appearance.h) against these styles and slots.

#include <whiteout/sno/d4/common.h>

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace whiteout::sno {
struct SnoFile;
}

namespace whiteout::sno::d4 {

class Game;

/// `arItemTiers`: a ready-made outfit.
struct ItemTier {
    i32 head = -1, torso = -1, feet = -1, hands = -1, legs = -1;
    i32 mainHand = -1, offHand = -1;
    i32 twoHandBlunt = -1, twoHandSlash = -1, twoHandRanged = -1, oneHandMain = -1, oneHandOff = -1;
    i32 dye = -1;
    u32 name = 0;
};

struct PlayerClass {
    i32 snoId = -1;
    i32 actorMale = -1;
    i32 actorFemale = -1;
    std::vector<ItemTier> tiers;
};

std::optional<PlayerClass> readPlayerClass(const Game& game, std::shared_ptr<const SnoFile> file,
                                           std::vector<std::string>* issues = nullptr);

struct Item {
    i32 snoId = -1;
    i32 actor = -1; ///< The dropped model; weapons and jewellery draw through it
    i32 itemType = -1;
    i32 magicType = 0;
    u32 flags = 0;
    std::vector<i32> initialDyes;
    i32 componentStyleType = 0;
    u32 componentStyle = 0; ///< The style the item shows in its slot
    i32 baseItem = -1;
    std::array<bool, 8> usableByClass{};
};

std::optional<Item> readItem(const Game& game, std::shared_ptr<const SnoFile> file,
                             std::vector<std::string>* issues = nullptr);

struct ItemType {
    i32 snoId = -1;
    u32 flags = 0;
    i32 packSlot = 0;
    std::vector<i32> bodySlots; ///< ChestArmor = 8, ...
    std::vector<i32> labels;    ///< `arItemLabels`: where a sheathed weapon hangs
    i32 weaponClass = 0;
    std::array<bool, 8> usableByClass{};
    std::array<HardpointOffsets, 8> hardpointOffsets{}; ///< By player class
};

std::optional<ItemType> readItemType(const Game& game, std::shared_ptr<const SnoFile> file,
                                     std::vector<std::string>* issues = nullptr);

struct AppearanceSet {
    i32 snoId = -1;
    std::vector<i32> appearances;
};

std::optional<AppearanceSet> readAppearanceSet(const Game& game, std::shared_ptr<const SnoFile> file,
                                               std::vector<std::string>* issues = nullptr);

struct Dye {
    i32 snoId = -1;
    bool hidden = false;
    std::array<Vector4f, 30> colors{}; ///< Linear RGBA
    std::array<f32, 8> roughness{};
    std::array<std::array<u8, 4>, 4> swatch{};
};

std::optional<Dye> readDye(const Game& game, std::shared_ptr<const SnoFile> file,
                           std::vector<std::string>* issues = nullptr);

/// A Face, HairStyle, FacialHair or Jewelry entry: the sub-object style it picks.
struct Customization {
    i32 snoId = -1;
    /// `dwSubObjectStyle`; a FacialHair's `unk_2ab2122`, which
    /// `ActorGfx_GetCustomizationStyles` (0x140F55050) reads as the beard's.
    u32 style = 0;
    std::array<bool, 8> usableByClass{}; ///< Jewelry: all, unless `classRestriction` says
    i32 classRestriction = -1;           ///< Jewelry
    bool hideable = false;               ///< Jewelry's `unk_59b49ef`: a helm's state may hide it
    i32 shellMaterialMale = -1;          ///< FacialHair
    i32 shellMaterialFemale = -1;
};

std::optional<Customization> readCustomization(const Game& game, std::shared_ptr<const SnoFile> file,
                                               std::vector<std::string>* issues = nullptr);

struct NpcComponentSet {
    i32 snoId = -1;
    std::vector<i32> appearances;
    std::vector<i32> skinColors;
    std::vector<i32> hairColors;
    std::vector<i32> equipmentDyes;
    std::array<std::vector<u32>, 4> componentIdsPerType{};
    std::array<std::vector<i32>, 4> componentStylesPerType{};
};

std::optional<NpcComponentSet> readNpcComponentSet(const Game& game, std::shared_ptr<const SnoFile> file,
                                                   std::vector<std::string>* issues = nullptr);

/// The look of an actor with no persona: the Global "customization" file's
/// fallback hair, eye and marking colours.
struct CustomizationFallbacks {
    /// HairColorDefinition: `rgbaColors`, `rgbaColors2` (RGBA bytes) and
    /// `flHairColorInfluence`.
    std::array<std::array<u8, 4>, 3> hairColors{}, hairColors2{};
    f32 hairInfluence = 0.f;
    /// EyeColorDefinition, each float field under its name.
    struct Eye {
        std::array<u8, 4> irisInner{}, irisOuter{};
        f32 irisBrightness = 0.f, irisRotation = 0.f, irisRoughness = 0.f, irisShadowIntensity = 0.f;
        f32 irisEmissiveStrength = 0.f, limbusBlur = 0.f, limbusBrightness = 0.f, limbusThickness = 0.f;
        f32 pupilSize = 0.f, scleraRednessAmount = 0.f, scleraRednessRotation = 0.f, scleraBrightness = 0.f;
        f32 scleraRoughness = 0.f, scleraEmissiveStrength = 0.f;
    } eye;
    /// MarkingColorDefinition: `fIsTattoo`, `arPaintColorSamples` (linear
    /// RGBA), `flPaintRoughness` and `flPaintMetalness`.
    struct Marking {
        bool tattoo = false;
        std::array<Vector4f, 3> paint{};
        f32 roughness = 0.f, metalness = 0.f;
    } marking;
};

/// nullopt, with an issue, when the customization file or a fallback is missing.
std::optional<CustomizationFallbacks> readCustomizationFallbacks(const Game& game,
                                                                 std::vector<std::string>* issues = nullptr);

} // namespace whiteout::sno::d4
