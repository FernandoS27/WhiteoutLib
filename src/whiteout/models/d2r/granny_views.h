// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// D2R's objects read out of a decoded Granny file at the fixed layout.

#include <span>
#include <string>
#include <vector>

#include <whiteout/models/d2r/animation.h>
#include <whiteout/models/d2r/model.h>
#include <whiteout/models/d2r/skeleton.h>

#include "animation_data.h"
#include "granny_file.h"

namespace whiteout::models::d2r::detail {

bool readModel(const GrannyFile& file, ModelFile& out, std::string* error);
/// The skeleton of the Granny model named `root` (a `.skeleton`).
bool readUnitSkeleton(const GrannyFile& file, Skeleton& out, std::string* error);
bool readSkeleton(const GrannyFile& file, u64 skeleton, Skeleton& out);
/// The clip index and each clip's `root` transform tracks.
bool readClips(const GrannyFile& file, std::vector<Clip>& out, std::vector<AnimationData::ClipTracks>& tracks,
               std::string* error);
BoneTransform readTransform(const GrannyFile& file, u64 at);

/// The file's root type tree as `path|offset|kind|name|width` lines, and
/// `path=>target` where a path reaches a type already listed.
std::vector<std::string> layoutLines(const GrannyFile& file);

/// Whether two listings describe the same structure: every path, followed
/// through aliases, has the same members. A file may carry a second copy of a
/// type (some list the material type twice), which this does not count as a
/// difference. On a mismatch `where` names the first path that differs.
bool sameLayout(const std::vector<std::string>& lines, std::span<const char* const> expected, std::string* where);

/// FNV-1a, 32 bits.
u32 fnv1a(std::string_view text);

} // namespace whiteout::models::d2r::detail
