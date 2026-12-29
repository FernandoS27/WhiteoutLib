// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/ow/parser.h>

#include <algorithm>
#include <utility>

#include "animation_reader.h"
#include "blend_tree_reader.h"
#include "bytes.h"
#include "chunk_file.h"
#include "model_reader.h"
#include "placement_reader.h"
#include "shader_reader.h"
#include "structured_data.h"

namespace whiteout::models::ow {

namespace {

// The versions build 156318 ships, one of each.
constexpr u16 kModelVersion = 357;
constexpr u16 kMeshVersion = 31;
constexpr u16 kSkeletonVersion = 32;
constexpr u16 kClothVersion = 25;
constexpr u16 kStructuredVersion = 2;

// The game's structured types and fields, by hash.
namespace look {
constexpr u32 kType = 0x5207484B;
constexpr u32 kMaterials = 0xBAFDAFBA;
constexpr u32 kMaterial = 0x33E51FDC;
constexpr u32 kKey = 0xDC05EA3B;
constexpr u32 kShownParts = 0x33DA887B;
} // namespace look
namespace entity {
constexpr u32 kModelComponent = 0x191835F9;
constexpr u32 kModel = 0x2D124BE2;
constexpr u32 kLook = 0x9297ADB4;
constexpr u32 kHeroModel = 0xF5ADE169;
constexpr u32 kHeroLook = 0xEE77FFF9;
constexpr u32 kBlendTreeSet = 0x523339C1;
constexpr u32 kAnimation = 0xFD090EAD;
constexpr u32 kRagdoll = 0x14256239;
constexpr u32 kRagdollMode = 0xFE263D30;
constexpr u32 kInheritedMotion = 0x055B5368;
constexpr u32 kSettleSeconds = 0xF611CC22;
constexpr u32 kChildren = 0xF29E4995;
constexpr u32 kChildEntity = 0x436BEFE6;
constexpr u32 kChildHardpoint = 0x2D3CDFA9;
constexpr u32 kChildIdentifier = 0x49F782CE;
constexpr u32 kChildStartsHidden = 0x2263EA37;
constexpr u32 kClipSkeleton = 0x9C3F817E;
} // namespace entity
namespace hero {
constexpr u32 kName = 0x0EDCE350;
constexpr u32 kGameplayEntity = 0x950BBA06;
constexpr u32 kGalleryEntity = 0x322C521A;
constexpr u32 kEmoteEntity = 0xAC91BECC;
constexpr u32 kOtherEntities[] = {kGalleryEntity, 0x26D71549, 0x8125713E,
                                  kEmoteEntity,   0xC837EB47, 0xD207D258};
constexpr u32 kProgression = 0x485AA39C;
} // namespace hero
namespace hero_unlocks {
constexpr u32 kGroups[] = {0x9135A4B2, 0xBF482AA3};
constexpr u32 kGroupLists[] = {0x7846C401, 0x473494FF}; ///< By level, and by loot box.
constexpr u32 kGroup = 0xDB803F2F;                      ///< Of each in such a list.
constexpr u32 kUnlocks = 0xDB803F2F;                    ///< Of a group.
} // namespace hero_unlocks
namespace hero_pose {
constexpr u32 kPlaces[] = {0x0189332F, 0xBEF008DE, 0xDE70F501};
constexpr u32 kClip = 0x11E0A658;
} // namespace hero_pose
namespace skin {
constexpr u32 kHero = 0x16051DC7;
constexpr u32 kBase = 0x02F889AE;
constexpr u32 kTeam = 0xB8DC6D46;
} // namespace skin
namespace team {
constexpr u32 kConstants = 0x939ABB2C;
} // namespace team
namespace unlock {
constexpr u32 kName = 0xB48F1D22;
constexpr u32 kTheme = 0x4C167404;
constexpr u32 kCharm = 0xF1F888F9;
constexpr u32 kSouvenir = 0xF76EE871;
constexpr u32 kEmote = 0x2B8351DA;
constexpr u32 kIntro = 0x3F5B86A4;
constexpr u32 kPose = 0x2E5FBA99;
} // namespace unlock
namespace map_header {
constexpr u32 kName = 0x5DB91CE2;
constexpr u32 kMap = 0x364ADD04; ///< On the object, and on each of its variants.
constexpr u32 kVariants = 0x78715D57;
} // namespace map_header
namespace environment {
constexpr u32 kSun = 0xDABD6A9B;
constexpr u32 kSunColor = 0xC3E03C7F;
constexpr u32 kSunIntensity = 0xA1C4B45C;
constexpr u32 kToneCurve = 0xBE191792;
constexpr u32 kShoulder = 0x7BB043F1;
constexpr u32 kLinear = 0xF8EEA2EE;
constexpr u32 kLinearAngle = 0x930B1A44;
constexpr u32 kToe = 0xF0E591AA;
constexpr u32 kToeNumerator = 0xCF83D401;
constexpr u32 kToeDenominator = 0x2B467FAD;
constexpr u32 kWhite = 0x15B2A706;
constexpr u32 kExposure = 0x8DF2DB03;
constexpr u32 kExposureScale = 0x42A91A5C;
constexpr u32 kContrast = 0xC82EC3B4;
constexpr u32 kAdaptation = 0xB786B5F3;
constexpr u32 kAdaptationValues = 0x25274294;
constexpr u32 kDarkEv = 0x879DFBC4;
constexpr u32 kBrightEv = 0x160346B0;
constexpr u32 kDark = 0x79E3352C;
constexpr u32 kBright = 0xF986CA67;
constexpr u32 kDarkest = 0x1DEBAB65;
constexpr u32 kBrightest = 0x4042339B;
constexpr u32 kAmbient = 0xA6B0A9FC;
constexpr u32 kAmbientMore = 0x4AE1EDFB;
constexpr u32 kGrading = 0x40181BF1;
constexpr u32 kGradingTable = 0x450286A4;
} // namespace environment

// A map's header: the cube is at a fixed place, and the environment further on,
// a few words apart from one map to another.
constexpr u64 kMapReflections = 0xC0;
constexpr u64 kMapHeaderEnd = 0x800;

void addOnce(std::vector<Guid>& guids, Guid guid) {
    if (guid != 0 && std::find(guids.begin(), guids.end(), guid) == guids.end()) {
        guids.push_back(guid);
    }
}

} // namespace

Guid Look::find(u64 key) const {
    const auto it = std::find_if(entries.begin(), entries.end(),
                                 [&](const LookEntry& e) { return e.key == key; });
    return it == entries.end() ? 0 : it->material;
}

const Constant* MaterialData::constant(u32 id) const {
    const auto found = std::find_if(constants.begin(), constants.end(),
                                    [&](const Constant& c) { return c.id == id; });
    return found == constants.end() ? nullptr : &*found;
}

const ConstantBlock* MaterialData::graph() const {
    const auto it = std::find_if(blocks.begin(), blocks.end(), [](const ConstantBlock& block) {
        return block.kind == ConstantBlock::kGraph;
    });
    return it == blocks.end() ? nullptr : &*it;
}

Guid MaterialData::texture(u32 slot) const {
    const auto it = std::find_if(textures.begin(), textures.end(),
                                 [&](const TextureSlot& t) { return t.slot == slot; });
    return it == textures.end() ? 0 : it->texture;
}

class Parser::Impl {
public:
    std::vector<std::string> issues;

    /// @p value when @p read, else an issue.
    template <typename T>
    std::optional<T> result(bool read, T&& value, const std::string& why) {
        if (!read) {
            issues.push_back(why);
            return std::nullopt;
        }
        return std::move(value);
    }

    /// A file that is one structured object.
    bool readObject(std::span<const u8> bytes, detail::StructuredData& data, std::string* why) {
        if (!data.read(bytes, why)) {
            return false;
        }
        if (data.count() == 0) {
            *why = "structured data: no object";
            return false;
        }
        return true;
    }
};

Parser::Parser() : impl_(std::make_unique<Impl>()) {}
Parser::~Parser() = default;

std::optional<Model> Parser::parseModel(std::span<const u8> bytes, const FetchFile& fetch,
                                        LodMask lods, const Skeleton* skeleton) {
    impl_->issues.clear();
    Model model;
    std::string why;
    std::span<const u8> modelChunk, meshChunk, skeletonChunk, clothChunk, structuredChunk;
    detail::StructuredData structured;
    const auto ofChunk = [](std::span<const u8> chunk) {
        const detail::Bytes in(chunk);
        return in.sub(in.at<u64>(0), in.at<u64>(8));
    };
    const auto file = detail::ChunkFile::read(bytes, &why);
    const bool read =
        file && file->find(detail::kModelChunk, kModelVersion, modelChunk, &why) &&
        file->find(detail::kMeshChunk, kMeshVersion, meshChunk, &why) &&
        file->find(detail::kSkeletonChunk, kSkeletonVersion, skeletonChunk, &why) &&
        file->find(detail::kStructuredChunk, kStructuredVersion, structuredChunk, &why) &&
        detail::readModelLists(modelChunk, model, &why) &&
        (skeletonChunk.empty() ||
         detail::readSkeleton(skeletonChunk, model.skeleton, &why)) &&
        (meshChunk.empty() ||
         detail::readMeshes(meshChunk, skeleton ? *skeleton : model.skeleton, fetch, lods, model,
                            impl_->issues, &why)) &&
        (structuredChunk.empty() || structured.read(ofChunk(structuredChunk), &why));
    if (read) {
        detail::readHardpoints(structured, model);
        detail::readRagdoll(structured, model);
    }
    // A model is of use without its cloth.
    std::string cloth;
    if (read && !(file->find(detail::kClothChunk, kClothVersion, clothChunk, &cloth) &&
                  (clothChunk.empty() || detail::readCloth(clothChunk, model, &cloth)))) {
        impl_->issues.push_back(cloth);
    }
    return impl_->result(read, std::move(model), why);
}

std::optional<Skeleton> Parser::parseSkeleton(std::span<const u8> bytes) {
    impl_->issues.clear();
    Skeleton skeleton;
    std::string why = "no skeleton";
    std::span<const u8> chunk;
    const auto file = detail::ChunkFile::read(bytes, &why);
    const bool read = file && file->find(detail::kSkeletonChunk, kSkeletonVersion, chunk, &why) &&
                      !chunk.empty() && detail::readSkeleton(chunk, skeleton, &why);
    return impl_->result(read, std::move(skeleton), why);
}

std::optional<Look> Parser::parseLook(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    Look result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        for (const detail::Instance& object : data.all(look::kType)) {
            for (const detail::Instance& item : object.inlineArray(look::kMaterials)) {
                result.entries.push_back({item.raw(look::kKey), item.reference(look::kMaterial)});
            }
            // A model keeps only the low half of a part's GUID.
            for (const Guid part : object.references(look::kShownParts)) {
                result.shownParts.push_back(static_cast<u32>(part));
            }
        }
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<Material> Parser::parseMaterial(std::span<const u8> bytes) {
    impl_->issues.clear();
    const detail::Bytes in(bytes);
    return impl_->result(in.has(0, 32),
                         Material{in.at<u64>(0), in.at<u64>(8), in.at<u64>(24), in.at<u32>(112),
                                  in.at<u8>(125)},
                         "material: no header");
}

std::optional<MaterialData> Parser::parseMaterialData(std::span<const u8> bytes) {
    impl_->issues.clear();
    const detail::Bytes in(bytes);
    MaterialData data;
    const u64 at = in.at<u64>(16);
    const u32 count = in.at<u8>(60);
    const bool read = in.has(0, 61) && in.has(at, count, 16);
    for (u32 i = 0; read && i < count; ++i) {
        const u64 row = at + u64(i) * 16;
        data.textures.push_back({in.at<u64>(row), in.at<u32>(row + 8), in.at<u32>(row + 12)});
    }
    const u64 records = in.at<u64>(0);
    const u32 recordCount = in.at<u16>(56);
    for (u32 i = 0; read && in.has(records, recordCount, 8) && i < recordCount; ++i) {
        const u64 record = records + u64(i) * 8;
        const u32 size = in.at<u16>(record + 6) / 4;
        const u64 value = record + in.at<u16>(record + 4); // from the record itself
        if (size == 0 || !in.has(value, size, 4)) {
            continue;
        }
        Constant& constant = data.constants.emplace_back();
        constant.id = in.at<u32>(record);
        for (u32 c = 0; c < size; ++c) {
            constant.value.push_back(in.at<f32>(value + c * 4));
        }
    }
    const u64 blocks = in.at<u64>(24);
    const u32 blockCount = in.at<u8>(61);
    for (u32 i = 0; read && blocks != 0 && in.has(blocks, blockCount, 16) && i < blockCount; ++i) {
        const u64 row = blocks + u64(i) * 16;
        const auto value = in.sub(row + in.at<u32>(row), in.at<u16>(row + 10)); // from the row
        if (!value.empty()) {
            data.blocks.push_back({in.at<u8>(row + 8), in.at<u8>(row + 9), in.at<u32>(row + 12),
                                   {value.begin(), value.end()}});
        }
    }
    const u64 runtime = in.at<u64>(8);
    const u32 runtimeCount = in.at<u16>(58);
    for (u32 i = 0; read && runtime != 0 && in.has(runtime, runtimeCount, 16) && i < runtimeCount;
         ++i) {
        const u64 row = runtime + u64(i) * 16;
        data.runtime.push_back({in.at<u64>(row), in.at<u16>(row + 8)});
    }
    return impl_->result(read, std::move(data), "material data: the textures are outside the file");
}

std::optional<ShaderGroup> Parser::parseShaderGroup(std::span<const u8> bytes) {
    impl_->issues.clear();
    ShaderGroup group;
    const bool read = detail::readShaderGroup(detail::Bytes(bytes), group);
    return impl_->result(read, std::move(group), "shader group: the shaders are outside the file");
}

std::optional<ShaderReflection> Parser::parseShaderReflection(std::span<const u8> bytes,
                                                              std::span<const u8> shader) {
    impl_->issues.clear();
    ShaderReflection reflection;
    const bool read =
        detail::readShaderReflection(detail::Bytes(bytes), detail::Bytes(shader), reflection);
    return impl_->result(read, std::move(reflection),
                         "shader reflection: a list is outside the file");
}

std::optional<ShaderCode> Parser::parseShader(std::span<const u8> bytes) {
    impl_->issues.clear();
    ShaderCode shader;
    const bool read = detail::readShaderCode(detail::Bytes(bytes), shader);
    return impl_->result(read, std::move(shader), "shader: no program that can be unpacked");
}

std::optional<ShaderSignature> Parser::parseShaderSignature(std::span<const u8> bytes) {
    impl_->issues.clear();
    auto signature = detail::shaderSignature(detail::Bytes(bytes));
    const bool read = signature.has_value();
    return impl_->result(read, std::move(signature).value_or(ShaderSignature{}), "shader: no list of inputs");
}

std::optional<ShaderInputs> Parser::parseShaderInputs(std::span<const u8> bytes) {
    impl_->issues.clear();
    const auto inputs = detail::shaderInputs(detail::Bytes(bytes));
    return impl_->result(inputs.has_value(), inputs.value_or(ShaderInputs{}), "shader: no list of inputs");
}

std::optional<std::vector<Placement>> Parser::parseEffectModels(std::span<const u8> bytes) {
    impl_->issues.clear();
    std::vector<Placement> models;
    std::string why;
    const auto file = detail::ChunkFile::read(bytes, &why);
    if (file) {
        detail::readEffectModels(*file, models);
    }
    return impl_->result(file.has_value(), std::move(models), why);
}

std::optional<std::vector<Placement>> Parser::parsePlacements(std::span<const u8> bytes,
                                                              PlacementKind kind) {
    impl_->issues.clear();
    std::vector<Placement> placed;
    const bool read = detail::readPlacements(detail::Bytes(bytes), kind, placed);
    return impl_->result(read, std::move(placed), "placements: a record is not as it should be");
}

std::optional<ClipInfo> Parser::parseClipInfo(std::span<const u8> bytes) {
    impl_->issues.clear();
    ClipInfo info;
    std::string why;
    const bool read = detail::readClipInfo(bytes, info, &why);
    return impl_->result(read, std::move(info), why);
}

std::optional<Clip> Parser::parseClip(std::span<const u8> bytes) {
    impl_->issues.clear();
    Clip clip;
    std::string why;
    const bool read = detail::readClip(bytes, clip, &why);
    return impl_->result(read, std::move(clip), why);
}

std::optional<ClipEffect> Parser::parseClipEffect(std::span<const u8> bytes) {
    impl_->issues.clear();
    ClipEffect effect;
    std::string why;
    const auto file = detail::ChunkFile::read(bytes, &why);
    if (file) {
        detail::readClipEffect(*file, effect);
    }
    return impl_->result(file.has_value(), std::move(effect), why);
}

std::optional<ClothSettings> Parser::parseClothSettings(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    ClothSettings settings;
    std::string why;
    const bool read =
        impl_->readObject(bytes, data, &why) && detail::readClothSettings(data, settings, &why);
    return impl_->result(read, std::move(settings), why);
}

std::optional<Entity> Parser::parseEntity(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    Entity result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        for (const detail::Instance& component : data.all(entity::kModelComponent)) {
            result.model = component.reference(entity::kModel);
            result.look = component.reference(entity::kLook);
            const Guid heroModel = component.reference(entity::kHeroModel);
            const Guid heroLook = component.reference(entity::kHeroLook);
            // The two kinds of look go with their own kind of model, so half a
            // pair gives way to a whole one.
            if (heroModel != 0 && (result.model == 0 || (result.look == 0 && heroLook != 0))) {
                result.model = heroModel;
                result.look = heroLook;
            } else if (result.look == 0) {
                result.look = heroLook;
            }
            result.blendTreeSet = component.reference(entity::kBlendTreeSet);
            result.clipSkeleton = component.reference(entity::kClipSkeleton);
            result.animation = component.reference(entity::kAnimation);
            const detail::Instance ragdoll = component.object(entity::kRagdoll);
            RagdollSettings& settings = result.ragdoll;
            settings.mode =
                static_cast<RagdollMode>(ragdoll.u32At(entity::kRagdollMode).value_or(0));
            settings.inheritedMotion =
                ragdoll.f32At(entity::kInheritedMotion).value_or(settings.inheritedMotion);
            settings.settleSeconds =
                ragdoll.f32At(entity::kSettleSeconds).value_or(settings.settleSeconds);
            if (result.model != 0) {
                break;
            }
        }
        for (const detail::Instance& child : data.root().inlineArray(entity::kChildren)) {
            result.children.push_back({child.reference(entity::kChildEntity),
                                       child.reference(entity::kChildHardpoint),
                                       child.reference(entity::kChildIdentifier),
                                       child.u8At(entity::kChildStartsHidden).value_or(0) != 0});
        }
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<BlendTreeSet> Parser::parseBlendTreeSet(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    BlendTreeSet result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        detail::readBlendTreeSet(data, result);
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<BlendTree> Parser::parseBlendTree(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    BlendTree result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        detail::readBlendTree(data, result);
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<Hero> Parser::parseHero(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    Hero result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        const detail::Instance object = data.root();
        result.name = object.reference(hero::kName);
        result.entity = object.reference(hero::kGameplayEntity);
        result.galleryEntity = object.reference(hero::kGalleryEntity);
        result.emoteEntity = object.reference(hero::kEmoteEntity);
        result.unlocks = object.reference(hero::kProgression);
        result.playable = result.unlocks != 0;
        for (const u32 field : hero::kOtherEntities) {
            if (const Guid other = object.reference(field); other != 0) {
                result.otherEntities.push_back(other);
            }
        }
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<std::vector<Guid>> Parser::parseHeroUnlocks(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    std::vector<Guid> result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        const detail::Instance object = data.root();
        const auto add = [&](const detail::Instance& group) {
            for (const Guid unlock : group.references(hero_unlocks::kUnlocks)) {
                addOnce(result, unlock);
            }
        };
        for (const u32 field : hero_unlocks::kGroups) {
            add(object.object(field));
        }
        for (const u32 field : hero_unlocks::kGroupLists) {
            for (const detail::Instance& entry : object.inlineArray(field)) {
                add(entry.object(hero_unlocks::kGroup));
            }
        }
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<std::vector<Guid>> Parser::parseHeroPose(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    std::vector<Guid> result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        for (const u32 field : hero_pose::kPlaces) {
            addOnce(result, data.root().object(field).reference(hero_pose::kClip));
        }
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<Skin> Parser::parseSkin(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    Skin result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        const detail::Instance object = data.root();
        // The one reference here that the game does not scramble.
        if (const Guid hero = object.raw(skin::kHero); assetType(hero) == AssetType::Hero) {
            result.hero = hero;
        }
        result.base = object.reference(skin::kBase);
        result.team = object.reference(skin::kTeam);
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<TeamColors> Parser::parseTeamColors(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    TeamColors result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        result.constants = data.root().reference(team::kConstants);
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<Unlock> Parser::parseUnlock(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    Unlock result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        const detail::Instance object = data.root();
        result.name = object.reference(unlock::kName);
        result.theme = object.reference(unlock::kTheme);
        result.charm = object.reference(unlock::kCharm);
        result.souvenir = object.reference(unlock::kSouvenir);
        result.emote = object.reference(unlock::kEmote);
        result.intro = object.reference(unlock::kIntro);
        result.pose = object.reference(unlock::kPose);
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<MapHeader> Parser::parseMapHeader(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    MapHeader result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        const detail::Instance object = data.root();
        result.name = object.reference(map_header::kName);
        const auto add = [&](const detail::Instance& in) {
            addOnce(result.maps, in.reference(map_header::kMap));
        };
        add(object);
        for (const detail::Instance& variant : object.inlineArray(map_header::kVariants)) {
            add(variant);
        }
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<Map> Parser::parseMap(std::span<const u8> bytes) {
    impl_->issues.clear();
    const detail::Bytes in(bytes);
    Map map;
    if (const Guid cube = in.at<u64>(kMapReflections); assetType(cube) == AssetType::Texture) {
        map.reflections = cube;
    }
    for (u64 at = kMapReflections + 8; at < kMapHeaderEnd && in.has(at, 8); at += 8) {
        if (const Guid guid = in.at<u64>(at); assetType(guid) == AssetType::Environment) {
            map.environment = guid;
            break;
        }
    }
    return impl_->result(map.reflections != 0 || map.environment != 0, std::move(map),
                         "map: it names no surroundings");
}

std::optional<Environment> Parser::parseEnvironment(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::StructuredData data;
    Environment result;
    std::string why;
    const bool read = impl_->readObject(bytes, data, &why);
    if (read) {
        const auto first = [&](u32 type) {
            const std::vector<detail::Instance> all = data.all(type);
            return all.empty() ? detail::Instance() : all.front();
        };
        if (const detail::Instance sun = first(environment::kSun);
            sun.type() == environment::kSun) {
            const f32 intensity = sun.f32At(environment::kSunIntensity).value_or(1.0f);
            const Vector3f color = sun.has(environment::kSunColor)
                                       ? sun.vector3(environment::kSunColor)
                                       : Vector3f{1.0f, 1.0f, 1.0f};
            result.sun = {color.x * intensity, color.y * intensity, color.z * intensity};
        }
        const detail::Instance curve = first(environment::kToneCurve);
        ToneCurve& tone = result.tone;
        for (const auto& [field, value] :
             {std::pair(environment::kShoulder, &tone.a), std::pair(environment::kLinear, &tone.b),
              std::pair(environment::kLinearAngle, &tone.c), std::pair(environment::kToe, &tone.d),
              std::pair(environment::kToeNumerator, &tone.e),
              std::pair(environment::kToeDenominator, &tone.f),
              std::pair(environment::kWhite, &tone.white)}) {
            *value = curve.f32At(field).value_or(*value);
        }
        const detail::Instance exposure = first(environment::kExposure);
        result.exposure = exposure.f32At(environment::kExposureScale).value_or(1.0f);
        result.contrast = exposure.f32At(environment::kContrast).value_or(result.contrast);
        const detail::Instance adaptation =
            first(environment::kAdaptation).object(environment::kAdaptationValues);
        for (const auto& [field, value] :
             {std::pair(environment::kDarkEv, &result.adaptation.darkEv),
              std::pair(environment::kBrightEv, &result.adaptation.brightEv),
              std::pair(environment::kDark, &result.adaptation.dark),
              std::pair(environment::kBright, &result.adaptation.bright),
              std::pair(environment::kDarkest, &result.adaptation.darkest),
              std::pair(environment::kBrightest, &result.adaptation.brightest)}) {
            *value = adaptation.f32At(field).value_or(*value);
        }
        result.ambient = std::max(
            0.0f, 1.0f + first(environment::kAmbient).f32At(environment::kAmbientMore).value_or(0.0f));
        result.grading = first(environment::kGrading).reference(environment::kGradingTable);
    }
    return impl_->result(read, std::move(result), why);
}

std::optional<std::string> Parser::parseText(std::span<const u8> bytes) {
    impl_->issues.clear();
    const std::span<const u8> text = bytes.size() >= 2 ? bytes.subspan(2) : std::span<const u8>{};
    const auto end = std::find(text.begin(), text.end(), u8{0});
    return impl_->result(bytes.size() >= 2, std::string(text.begin(), end), "text: no header");
}

bool Parser::isModel(std::span<const u8> bytes) {
    std::string why;
    const auto file = detail::ChunkFile::read(bytes, &why);
    return file && file->has(detail::kMeshChunk);
}

bool Parser::hasIssues() const {
    return !impl_->issues.empty();
}

const std::vector<std::string>& Parser::getIssues() const {
    return impl_->issues;
}

} // namespace whiteout::models::ow
