// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/wem/rigging/engine_names.h>

#include <algorithm>
#include <cctype>
#include <iterator>

namespace whiteout {
namespace models {
namespace wem {

namespace {

/// Whether a token of @p name is one of @p tokens: `LookupBoneId`'s tokenizer
/// separators, matched without case as `TknzFindTokenId` does.
template <std::size_t N>
bool HasBoneToken(const std::string& name, const char* const (&tokens)[N]) {
    std::size_t start = 0;
    while (start <= name.size()) {
        std::size_t end = name.find_first_of(" \t\r\n\",;", start);
        if (end == std::string::npos) {
            end = name.size();
        }
        if (end > start) {
            std::string token = name.substr(start, end - start);
            std::transform(token.begin(), token.end(), token.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            for (const char* known : tokens) {
                if (token == known) {
                    return true;
                }
            }
        }
        start = end + 1;
    }
    return false;
}

} // namespace

bool IsWarcraftEngineBoneName(const std::string& name) {
    static constexpr const char* kTokens[] = {"bone_head", "bone_chest", "bone_foot", "bone_hand",
                                              "bone_turret"};
    return HasBoneToken(name, kTokens);
}

bool IsStarCraftEngineBoneName(const std::string& name) {
    static constexpr const char* kTokens[] = {"bone_chest", "bone_face", "bone_leg", "bone_turret"};
    return HasBoneToken(name, kTokens);
}

bool IsWarcraftLookAtBoneName(const std::string& name) {
    static constexpr const char* kTokens[] = {"bone_head", "bone_chest", "bone_turret"};
    return HasBoneToken(name, kTokens);
}

bool IsFaceBoneName(const std::string& name) {
    // In any word, so that `eyelid` and `Lefteyebrow` count.
    static constexpr const char* kWithin[] = {"jaw",   "eye",   "brow",  "mouth",  "nose",     "nostril", "cheek",
                                              "teeth", "tooth", "tongue", "mandible", "upperlip", "lowerlip"};
    // Short enough to be in other words (`clip`, `machine`, `surface`).
    static constexpr const char* kWhole[] = {"lip", "lips", "lid", "lids", "chin", "face"};
    std::string word;
    const auto isFace = [&] {
        return std::any_of(std::begin(kWithin), std::end(kWithin),
                           [&](const char* part) { return word.find(part) != std::string::npos; }) ||
               std::any_of(std::begin(kWhole), std::end(kWhole), [&](const char* whole) { return word == whole; });
    };
    // Words end at anything but a letter, and where a capital follows a small one.
    bool small = false;
    for (const char at : name) {
        const auto c = static_cast<unsigned char>(at);
        if (std::isalpha(c) == 0 || (small && std::isupper(c) != 0)) {
            if (isFace()) {
                return true;
            }
            word.clear();
        }
        if (std::isalpha(c) != 0) {
            word += static_cast<char>(std::tolower(c));
        }
        small = std::islower(c) != 0;
    }
    return isFace();
}

} // namespace wem
} // namespace models
} // namespace whiteout
