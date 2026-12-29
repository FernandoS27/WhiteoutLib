// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file parser.h
 * @brief Reads Overwatch's model, skeleton, look, material, shader, clip,
 *        cloth, entity, hero, unlock, map, environment and text files.
 *
 * Only what the live game ships is accepted: a chunk of another version fails
 * with an issue that names it. Parsing is non-throwing: issues are collected
 * and the parse methods return `std::nullopt` on failure. A file parses whether
 * or not the files it names can be read.
 */

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/ow/animation.h>
#include <whiteout/models/ow/blend_tree.h>
#include <whiteout/models/ow/cloth.h>
#include <whiteout/models/ow/entity.h>
#include <whiteout/models/ow/environment.h>
#include <whiteout/models/ow/guid.h>
#include <whiteout/models/ow/material.h>
#include <whiteout/models/ow/model.h>
#include <whiteout/models/ow/placement.h>
#include <whiteout/models/ow/shader.h>
#include <whiteout/models/ow/skeleton.h>

namespace whiteout::models::ow {

class Parser {
public:
    Parser();
    ~Parser();
    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;

    /// Types `00C` and `118`. Only submeshes with a level in @p lods, or in the
    /// one kMostDetailed picks, are decoded. One whose vertices are in a file @p fetch cannot give
    /// is left out, with an issue. A kFinestLevel file has no skeleton of its own: without
    /// @p skeleton, that of the model it belongs to, it is read as a rigid one.
    std::optional<Model> parseModel(std::span<const u8> bytes, const FetchFile& fetch = {},
                                    LodMask lods = kAllLods, const Skeleton* skeleton = nullptr);

    /// Type `007`, or the skeleton of a model.
    std::optional<Skeleton> parseSkeleton(std::span<const u8> bytes);

    /// Types `01A` and `119`.
    std::optional<Look> parseLook(std::span<const u8> bytes);
    std::optional<Material> parseMaterial(std::span<const u8> bytes);
    std::optional<MaterialData> parseMaterialData(std::span<const u8> bytes);
    std::optional<ShaderGroup> parseShaderGroup(std::span<const u8> bytes);
    /// Type `040`. With @p shader, the `087` file it goes with, its registers too.
    std::optional<ShaderReflection> parseShaderReflection(std::span<const u8> bytes,
                                                          std::span<const u8> shader = {});
    std::optional<ShaderCode> parseShader(std::span<const u8> bytes);
    /// What a shader reads of the vertices, which for some materials nothing else
    /// says. No more of the shader is read than its list of inputs.
    std::optional<ShaderInputs> parseShaderInputs(std::span<const u8> bytes);
    std::optional<ShaderSignature> parseShaderSignature(std::span<const u8> bytes);

    std::optional<ClipInfo> parseClipInfo(std::span<const u8> bytes);
    std::optional<Clip> parseClip(std::span<const u8> bytes);
    /// The models that an effect draws, each time it does (types `00D`, `08E`, `08F`).
    std::optional<std::vector<Placement>> parseEffectModels(std::span<const u8> bytes);
    /// Type `0BC`: what a map places, of the kinds that are models or entities.
    std::optional<std::vector<Placement>> parsePlacements(std::span<const u8> bytes,
                                                          PlacementKind kind);
    /// The file ClipInfo::effect is.
    std::optional<ClipEffect> parseClipEffect(std::span<const u8> bytes);
    std::optional<ClothSettings> parseClothSettings(std::span<const u8> bytes);

    std::optional<Entity> parseEntity(std::span<const u8> bytes);
    std::optional<BlendTreeSet> parseBlendTreeSet(std::span<const u8> bytes);
    std::optional<BlendTree> parseBlendTree(std::span<const u8> bytes);
    std::optional<Hero> parseHero(std::span<const u8> bytes);
    /// The file Hero::unlocks is: its Unlock files, in stored order, each once.
    std::optional<std::vector<Guid>> parseHeroUnlocks(std::span<const u8> bytes);
    /// The file Unlock::pose is: its clips, each once. A pose has up to three, for where
    /// in the line-up the hero stands.
    std::optional<std::vector<Guid>> parseHeroPose(std::span<const u8> bytes);
    std::optional<Skin> parseSkin(std::span<const u8> bytes);
    std::optional<TeamColors> parseTeamColors(std::span<const u8> bytes);
    std::optional<Unlock> parseUnlock(std::span<const u8> bytes);
    std::optional<MapHeader> parseMapHeader(std::span<const u8> bytes);
    std::optional<Map> parseMap(std::span<const u8> bytes);
    std::optional<Environment> parseEnvironment(std::span<const u8> bytes);
    std::optional<std::string> parseText(std::span<const u8> bytes); ///< UTF-8.

    /// Whether @p bytes are a model with meshes, by content alone.
    static bool isModel(std::span<const u8> bytes);

    bool hasIssues() const;
    const std::vector<std::string>& getIssues() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whiteout::models::ow
