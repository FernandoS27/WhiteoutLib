// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file parser.h
 * @brief Reads Overwatch's model, skeleton, look, material, clip, cloth,
 *        entity, hero, unlock, map, environment and text files.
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
#include <whiteout/models/ow/cloth.h>
#include <whiteout/models/ow/entity.h>
#include <whiteout/models/ow/environment.h>
#include <whiteout/models/ow/guid.h>
#include <whiteout/models/ow/material.h>
#include <whiteout/models/ow/model.h>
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
    /// is left out, with an issue.
    std::optional<Model> parseModel(std::span<const u8> bytes, const FetchFile& fetch = {},
                                    LodMask lods = kAllLods);

    /// Type `007`, or the skeleton of a model.
    std::optional<Skeleton> parseSkeleton(std::span<const u8> bytes);

    /// Types `01A` and `119`.
    std::optional<Look> parseLook(std::span<const u8> bytes);
    std::optional<Material> parseMaterial(std::span<const u8> bytes);
    std::optional<MaterialData> parseMaterialData(std::span<const u8> bytes);
    std::optional<ShaderGroup> parseShaderGroup(std::span<const u8> bytes);
    /// The UV sets a shader reads, a bit for each: its list of inputs says so, and
    /// for hair nothing else does. No more of the shader is read.
    std::optional<u32> parseShaderUvSets(std::span<const u8> bytes);

    std::optional<ClipInfo> parseClipInfo(std::span<const u8> bytes);
    std::optional<Clip> parseClip(std::span<const u8> bytes);
    /// What ClipInfo::effect commands; its sounds, lights and particles are passed over.
    std::optional<std::vector<ChildCommand>> parseClipEffect(std::span<const u8> bytes);
    std::optional<ClothSettings> parseClothSettings(std::span<const u8> bytes);

    std::optional<Entity> parseEntity(std::span<const u8> bytes);
    std::optional<BlendTreeSet> parseBlendTreeSet(std::span<const u8> bytes);
    std::optional<Hero> parseHero(std::span<const u8> bytes);
    std::optional<Skin> parseSkin(std::span<const u8> bytes);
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
