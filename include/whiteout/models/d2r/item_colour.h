// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file item_colour.h
 * @brief The colours Diablo II Resurrected gives its items
 *        (`data/hd/global/palette/itemtransforms.json`), and what one does.
 *
 * An item's colour is one of twenty-one (`colors.txt`), from its unique's or
 * set item's row; its base's row says which of nine classes of material it is
 * (`Transform`, for the model). Each pair is one @ref ColorTransform, which the
 * model program applies where the material's `MaskTexture` says.
 */

#include <array>
#include <optional>
#include <string_view>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::d2r {

struct ColorTransform {
    Vector4f color{0.0f, 0.0f, 0.0f, 1.0f}; ///< Hue, saturation and value shifts, and a power
    Vector4f hue0{}, hue1{};                ///< Three bands of hue each: a shift of theirs
    Vector4f sat0{}, sat1{};                ///< and of their saturation
    Vector4f tint{};                        ///< A colour and how far to go to it
};

struct ItemTransforms {
    static constexpr size_t kClasses = 9;
    static constexpr size_t kColours = 21;
    std::array<std::array<ColorTransform, kColours>, kClasses> classes{};

    /// The setting for a material class and a colour; null for a pair the game
    /// leaves alone (@ref takesItemColour) or has not.
    const ColorTransform* find(i32 materialClass, i32 colour) const;
};

/// Whether an item of @p materialClass is coloured: 0, 3 and 4 never are
/// (`0x14026DBF0`).
constexpr bool takesItemColour(i32 materialClass) {
    return materialClass > 0 && materialClass < static_cast<i32>(ItemTransforms::kClasses) && materialClass != 3 &&
           materialClass != 4;
}

/// The codes of the twenty-one, in `colors.txt`'s order: `whit`, `lgry`, ...
const std::array<std::string_view, ItemTransforms::kColours>& itemColourCodes();
std::optional<i32> itemColourOf(std::string_view code);

/// @p transform on @p rgb, a linear colour, as `ps_models_p` computes it: what
/// a texel whose mask is full comes out as.
Vector3f applyItemColour(const ColorTransform& transform, const Vector3f& rgb);

} // namespace whiteout::models::d2r
