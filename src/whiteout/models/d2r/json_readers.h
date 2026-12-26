// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// D2R's JSON files: unit files, state machines, the monster alias map and the
/// LOD table. Read with the models module's own JSON reader.

#include <string>

#include <whiteout/models/d2r/item_colour.h>
#include <whiteout/models/d2r/state_machine.h>
#include <whiteout/models/d2r/timeline.h>
#include <whiteout/models/d2r/unit.h>
#include <whiteout/models/gltf/json.h>

namespace whiteout::models::d2r::detail {

namespace json = models::gltf::json;

bool readUnit(const json::Value& doc, UnitDefinition& out, std::string* error);
bool readStateMachine(const json::Value& doc, StateMachine& out, std::string* error);
bool readMonsterAliases(const json::Value& doc, MonsterAliases& out, std::string* error);
bool readLodTable(const json::Value& doc, LodTable& out, std::string* error);
bool readItemTransforms(const json::Value& doc, ItemTransforms& out, std::string* error);
bool readTimelines(const json::Value& doc, AnimationTimelines& out, std::string* error);

std::string lowerPath(std::string_view path);

} // namespace whiteout::models::d2r::detail
