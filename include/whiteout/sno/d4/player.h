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

/// `tIconicLooks`: a whole character the game's artists made, body and outfit.
/// References are SNO ids, -1 for none.
struct IconicLook {
    ItemTier tier;
    bool female = false;
    i32 face = -1, hairStyle = -1, facialHair = -1, jewelry = -1;
    i32 makeup = -1, markingShape = -1, markingColor = -1;
    i32 hairColor = -1, eyeColor = -1;
    i32 skin = 0; ///< An index of Actor::skinColors
};

struct PlayerClass {
    i32 snoId = -1;
    i32 actorMale = -1;
    i32 actorFemale = -1;
    std::vector<ItemTier> tiers;
    std::vector<IconicLook> iconicLooks;
};

std::optional<PlayerClass> readPlayerClass(const Game& game, std::shared_ptr<const SnoFile> file,
                                           std::vector<std::string>* issues = nullptr);

/// Two images by gender, as frame handles (interface.h); 0 for none.
struct GenderIcon {
    u32 male = 0;
    u32 female = 0;
    u32 of(bool isFemale) const {
        return isFemale && female ? female : male;
    }
};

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
    bool transmog = false;             ///< `bIsTransmog`: the item its look is listed under
    std::array<GenderIcon, 8> icons{}; ///< `tInvImages`, by player class
    u32 icon = 0;                      ///< `unk_75d565b`, one image for every class
};

std::optional<Item> readItem(const Game& game, std::shared_ptr<const SnoFile> file,
                             std::vector<std::string>* issues = nullptr);

/// What a store or season product unlocks, and where the game says it is from.
struct StoreProduct {
    i32 snoId = -1;
    i32 item = -1; ///< `snoItemTransmog`
    i32 markingShape = -1;
    i32 jewelry = -1;
    i32 hairStyle = -1;
    i32 facialHair = -1;
    i32 origin = 0; ///< `ePointOfOrigin`
    i32 season = -1;
    i32 catalog = -1;
    i32 expansion = -1;
};

std::optional<StoreProduct> readStoreProduct(const Game& game, std::shared_ptr<const SnoFile> file,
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
    std::array<GenderIcon, 8> icons{}; ///< HairStyle and FacialHair, by player class; Jewelry repeats its one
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

/// HairColorDefinition: `rgbaColors`, `rgbaColors2` (RGBA bytes) and
/// `flHairColorInfluence`.
struct HairColor {
    i32 snoId = -1;
    i32 order = 0; ///< `nSortOrder`
    std::array<bool, 8> usableByClass{};
    std::array<std::array<u8, 4>, 3> colors{}, colors2{};
    f32 influence = 0.f;
};

std::optional<HairColor> readHairColor(const Game& game, std::shared_ptr<const SnoFile> file,
                                       std::vector<std::string>* issues = nullptr);

/// What an EyeColorDefinition draws, each float field under its name.
struct EyeLook {
    std::array<u8, 4> irisInner{}, irisOuter{};
    f32 irisBrightness = 0.f, irisRotation = 0.f, irisRoughness = 0.f, irisShadowIntensity = 0.f;
    f32 irisEmissiveStrength = 0.f, limbusBlur = 0.f, limbusBrightness = 0.f, limbusThickness = 0.f;
    f32 pupilSize = 0.f, scleraRednessAmount = 0.f, scleraRednessRotation = 0.f, scleraBrightness = 0.f;
    f32 scleraRoughness = 0.f, scleraEmissiveStrength = 0.f;
};

struct EyeColor {
    i32 snoId = -1;
    i32 order = 0; ///< `nSortOrder`
    std::array<bool, 8> usableByClass{};
    std::array<u8, 4> display{}; ///< `rgbaUIDisplayColor`: its swatch
    EyeLook look;
    i32 emissiveMask = -1; ///< `snoEmissiveMask`, a Texture; -1 for eyes that do not glow
};

std::optional<EyeColor> readEyeColor(const Game& game, std::shared_ptr<const SnoFile> file,
                                     std::vector<std::string>* issues = nullptr);

/// What a MarkingColorDefinition paints with: `fIsTattoo`, `arPaintColorSamples`
/// (linear RGBA), `flPaintRoughness` and `flPaintMetalness`.
struct MarkingPaint {
    bool tattoo = false;
    std::array<Vector4f, 3> paint{};
    f32 roughness = 0.f, metalness = 0.f;
};

struct MarkingColor {
    i32 snoId = -1;
    i32 order = 0; ///< `nSortOrder`
    MarkingPaint look;
};

std::optional<MarkingColor> readMarkingColor(const Game& game, std::shared_ptr<const SnoFile> file,
                                             std::vector<std::string>* issues = nullptr);

struct MarkingShape {
    i32 snoId = -1;
    i32 classRestriction = -1;
    i32 maskFace = -1;     ///< `snoMaskFace`, a Texture
    i32 maskBody = -1;     ///< `snoMaskBody`, a Texture
    i32 defaultColor = -1; ///< A MarkingColor
    f32 emissiveStrength = 0.f;
    /// `unk_8da03ab` and `unk_2ad0099`: written to CBActor[20].w as a number and
    /// to [24].x as bits (CBActor_WriteActorParams, 0x140C91A70).
    i32 unk8da03ab = 0;
    i32 unk2ad0099 = 0;
    u32 icon = 0;
};

std::optional<MarkingShape> readMarkingShape(const Game& game, std::shared_ptr<const SnoFile> file,
                                             std::vector<std::string>* issues = nullptr);

struct Makeup {
    i32 snoId = -1;
    std::array<bool, 8> usableByClass{};
    i32 texture = -1; ///< `snoMakeup`; -1 for none
    f32 intensity = 0.f, roughness = 0.f, metalness = 0.f;
    u32 icon = 0;
};

std::optional<Makeup> readMakeup(const Game& game, std::shared_ptr<const SnoFile> file,
                                 std::vector<std::string>* issues = nullptr);

/// What a new character may pick, in the game's order: the lists of the Global
/// "customization" file, as SNO ids.
struct CustomizationChoices {
    std::vector<i32> dyes, faces, hairStyles, facialHairs, hairColors;
    std::vector<i32> markingShapes, markingColors, jewelry, eyeColors, makeups;
    i32 fallbackFace = -1, fallbackHairStyle = -1;
    i32 fallbackHairColor = -1, fallbackEyeColor = -1, fallbackMarkingColor = -1;
};

/// nullopt, with an issue, when the customization file is missing.
std::optional<CustomizationChoices> readCustomizationChoices(const Game& game,
                                                             std::vector<std::string>* issues = nullptr);

/// The look of an actor with no persona: the Global "customization" file's
/// fallback hair, eye and marking colours.
struct CustomizationFallbacks {
    /// The fallback HairColor's colours.
    std::array<std::array<u8, 4>, 3> hairColors{}, hairColors2{};
    f32 hairInfluence = 0.f;
    using Eye = EyeLook;
    using Marking = MarkingPaint;
    Eye eye;
    Marking marking;
};

/// nullopt, with an issue, when the customization file or a fallback is missing.
std::optional<CustomizationFallbacks> readCustomizationFallbacks(const Game& game,
                                                                 std::vector<std::string>* issues = nullptr);

} // namespace whiteout::sno::d4
