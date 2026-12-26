// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/d2r/parser.h>

#include <cstring>
#include <memory>
#include <string_view>

#include "animation_data.h"
#include "granny_file.h"
#include "granny_layout.h"
#include "granny_views.h"
#include "json_readers.h"

namespace whiteout::models::d2r {

class Parser::Impl {
public:
    std::vector<std::string> issues;

    bool fail(std::string why) {
        issues.push_back(std::move(why));
        return false;
    }

    bool readGranny(std::span<const u8> bytes, detail::GrannyFile& file) {
        std::string why;
        return file.read(bytes, &why) || fail(why);
    }

    std::optional<detail::json::Value> readJson(std::span<const u8> bytes) {
        std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (text.size() >= 3 && std::memcmp(text.data(), "\xEF\xBB\xBF", 3) == 0) {
            text.remove_prefix(3);
        }
        detail::json::ParseResult parsed = detail::json::Parse(text);
        if (!parsed.ok()) {
            fail("not JSON: " + parsed.error + " at byte " + std::to_string(parsed.offset));
            return std::nullopt;
        }
        return std::move(parsed.value);
    }
};

Parser::Parser() : impl_(std::make_unique<Impl>()) {}
Parser::~Parser() = default;

std::optional<ModelFile> Parser::parseModel(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::GrannyFile file;
    if (!impl_->readGranny(bytes, file)) {
        return std::nullopt;
    }
    ModelFile model;
    std::string why;
    if (!detail::readModel(file, model, &why)) {
        impl_->fail(why);
        return std::nullopt;
    }
    return model;
}

std::optional<Skeleton> Parser::parseSkeleton(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::GrannyFile file;
    if (!impl_->readGranny(bytes, file)) {
        return std::nullopt;
    }
    Skeleton skeleton;
    std::string why;
    if (!detail::readUnitSkeleton(file, skeleton, &why)) {
        impl_->fail(why);
        return std::nullopt;
    }
    return skeleton;
}

std::optional<AnimationSet> Parser::parseAnimations(std::span<const u8> bytes) {
    impl_->issues.clear();
    auto data = std::make_shared<AnimationData>();
    if (!impl_->readGranny(bytes, data->file)) {
        return std::nullopt;
    }
    std::string why;
    if (!detail::readClips(data->file, data->clips, data->tracks, &why)) {
        impl_->fail(why);
        return std::nullopt;
    }
    data->unpacked = std::make_unique<AnimationData::Unpacked[]>(data->clips.size());
    return AnimationSet(std::move(data));
}

std::optional<UnitDefinition> Parser::parseUnit(std::span<const u8> bytes) {
    impl_->issues.clear();
    auto doc = impl_->readJson(bytes);
    if (!doc) {
        return std::nullopt;
    }
    UnitDefinition unit;
    std::string why;
    if (!detail::readUnit(*doc, unit, &why)) {
        impl_->fail(why);
        return std::nullopt;
    }
    return unit;
}

std::optional<StateMachine> Parser::parseStateMachine(std::span<const u8> bytes) {
    impl_->issues.clear();
    auto doc = impl_->readJson(bytes);
    if (!doc) {
        return std::nullopt;
    }
    StateMachine machine;
    std::string why;
    if (!detail::readStateMachine(*doc, machine, &why)) {
        impl_->fail(why);
        return std::nullopt;
    }
    return machine;
}

std::optional<MonsterAliases> Parser::parseMonsterAliases(std::span<const u8> bytes) {
    impl_->issues.clear();
    auto doc = impl_->readJson(bytes);
    MonsterAliases aliases;
    std::string why;
    if (!doc || !detail::readMonsterAliases(*doc, aliases, &why)) {
        if (!why.empty()) {
            impl_->fail(why);
        }
        return std::nullopt;
    }
    return aliases;
}

std::optional<ItemTransforms> Parser::parseItemTransforms(std::span<const u8> bytes) {
    impl_->issues.clear();
    auto doc = impl_->readJson(bytes);
    ItemTransforms transforms;
    std::string why;
    if (!doc || !detail::readItemTransforms(*doc, transforms, &why)) {
        if (!why.empty()) {
            impl_->fail(why);
        }
        return std::nullopt;
    }
    return transforms;
}

std::optional<AnimationTimelines> Parser::parseTimelines(std::span<const u8> bytes) {
    impl_->issues.clear();
    auto doc = impl_->readJson(bytes);
    if (!doc) {
        return std::nullopt;
    }
    AnimationTimelines timelines;
    std::string why;
    if (!detail::readTimelines(*doc, timelines, &why)) {
        impl_->fail(why);
        return std::nullopt;
    }
    return timelines;
}

std::optional<LodTable> Parser::parseLodTable(std::span<const u8> bytes) {
    impl_->issues.clear();
    auto doc = impl_->readJson(bytes);
    LodTable table;
    std::string why;
    if (!doc || !detail::readLodTable(*doc, table, &why)) {
        if (!why.empty()) {
            impl_->fail(why);
        }
        return std::nullopt;
    }
    return table;
}

bool Parser::checkLayout(std::span<const u8> bytes) {
    impl_->issues.clear();
    detail::GrannyFile file;
    if (!impl_->readGranny(bytes, file)) {
        return false;
    }
    std::string where;
    if (!detail::sameLayout(detail::layoutLines(file), detail::layout::kExpected, &where)) {
        return impl_->fail("the layout differs from D2R's at " + where);
    }
    return true;
}

FileKind Parser::detect(std::span<const u8> bytes) {
    static constexpr u8 kGranny[4] = {0xe5, 0x9b, 0x49, 0x5e};
    if (bytes.size() >= 4 && std::memcmp(bytes.data(), kGranny, 4) == 0) {
        return FileKind::Granny;
    }
    // A JSON file: its top-level "type" names it, after the dependency lists,
    // which can be long. No other D2R file spells either type.
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (text.find("\"type\": \"UnitDefinition\"") != std::string_view::npos ||
        text.find("\"type\":\"UnitDefinition\"") != std::string_view::npos) {
        return FileKind::Unit;
    }
    if (text.find("\"type\": \"AnimationStateMachine\"") != std::string_view::npos ||
        text.find("\"type\":\"AnimationStateMachine\"") != std::string_view::npos) {
        return FileKind::StateMachine;
    }
    return FileKind::Unknown;
}

bool Parser::hasIssues() const {
    return !impl_->issues.empty();
}

const std::vector<std::string>& Parser::getIssues() const {
    return impl_->issues;
}

} // namespace whiteout::models::d2r
