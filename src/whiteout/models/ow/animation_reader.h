// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// The readers of a clip file and of its effect's. Internal header.

#include <span>
#include <string>
#include <vector>

#include <whiteout/models/ow/animation.h>

namespace whiteout::models::ow::detail {

class ChunkFile;

bool readClipInfo(std::span<const u8> bytes, ClipInfo& info, std::string* why);
bool readClip(std::span<const u8> bytes, Clip& clip, std::string* why);
void readChildCommands(const ChunkFile& file, std::vector<ChildCommand>& commands);

} // namespace whiteout::models::ow::detail
