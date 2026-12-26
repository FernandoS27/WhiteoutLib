// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file parser.h
 * @brief Reads Diablo II Resurrected's model, skeleton, animation, unit and
 *        state-machine files.
 *
 * Only what D2R ships is accepted. Parsing is non-throwing: issues are collected
 * and the parse methods return `std::nullopt` on failure. A file that names
 * other files (a unit, a state machine) parses whether or not they are shipped.
 */

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/d2r/animation.h>
#include <whiteout/models/d2r/item_colour.h>
#include <whiteout/models/d2r/model.h>
#include <whiteout/models/d2r/skeleton.h>
#include <whiteout/models/d2r/state_machine.h>
#include <whiteout/models/d2r/timeline.h>
#include <whiteout/models/d2r/unit.h>

namespace whiteout::models::d2r {

enum class FileKind : u8 {
    Unknown,
    Granny,       ///< `.model`, `.skeleton` or `.animations`
    Unit,         ///< `"type": "UnitDefinition"`
    StateMachine, ///< `"type": "AnimationStateMachine"`
};

class Parser {
public:
    Parser();
    ~Parser();
    Parser(const Parser&) = delete;
    Parser& operator=(const Parser&) = delete;

    std::optional<ModelFile> parseModel(std::span<const u8> bytes);
    /// A `.skeleton`: the skeleton of the Granny model named `root`.
    std::optional<Skeleton> parseSkeleton(std::span<const u8> bytes);
    std::optional<AnimationSet> parseAnimations(std::span<const u8> bytes);
    std::optional<UnitDefinition> parseUnit(std::span<const u8> bytes);
    std::optional<StateMachine> parseStateMachine(std::span<const u8> bytes);
    std::optional<MonsterAliases> parseMonsterAliases(std::span<const u8> bytes);
    std::optional<LodTable> parseLodTable(std::span<const u8> bytes);
    /// `data/hd/global/palette/itemtransforms.json`.
    std::optional<ItemTransforms> parseItemTransforms(std::span<const u8> bytes);
    /// A folder's `combined.timelines`.
    std::optional<AnimationTimelines> parseTimelines(std::span<const u8> bytes);

    /// Checks a Granny file's type tree against the layout the reader assumes;
    /// each difference is an issue.
    bool checkLayout(std::span<const u8> bytes);

    static FileKind detect(std::span<const u8> bytes);

    bool hasIssues() const;
    const std::vector<std::string>& getIssues() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whiteout::models::d2r
