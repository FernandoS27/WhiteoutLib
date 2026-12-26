// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// What Diablo IV's interface writes and draws: its string lists, one file per
/// language, and the frames of its `2D*` atlases, which every icon field names
/// by handle.

#include <whiteout/common_types.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace whiteout::sno {
struct SnoFile;
}

namespace whiteout::sno::d4 {

struct StringEntry {
    std::string label;
    std::string text;
};

/// A StringList's entries, in the file's order; empty for any other file.
std::vector<StringEntry> readStringList(const SnoFile& file);

/// @p text as it is read: `[ms]`-like grammar marks and `{c_gold}`-like
/// formatting left out, and of a `|5 one : other;` choice its @p form 'th, or
/// its last. A FacialHair's name is one: the beard, then a woman's brows.
std::string plainText(std::string_view text, size_t form = 0);

/// One `ptFrame` entry of a Texture: a picture inside it, in texture
/// coordinates of its largest level.
struct TextureFrame {
    u32 handle = 0; ///< `hImageHandle`
    f32 u0 = 0.f, v0 = 0.f, u1 = 1.f, v1 = 1.f;
    /// `flTrim*`: the frame before its empty border was cut off.
    f32 trimU0 = 0.f, trimV0 = 0.f, trimU1 = 1.f, trimV1 = 1.f;
};

/// A Texture meta file's frames; empty for one that is a single picture.
std::vector<TextureFrame> readTextureFrames(const SnoFile& file);

} // namespace whiteout::sno::d4
