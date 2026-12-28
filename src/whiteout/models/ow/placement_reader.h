// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <vector>

#include <whiteout/models/ow/placement.h>

#include "bytes.h"
#include "chunk_file.h"

namespace whiteout::models::ow::detail {

bool readPlacements(const Bytes& in, PlacementKind kind, std::vector<Placement>& out);
/// The models an effect draws, each time it does.
void readEffectModels(const ChunkFile& file, std::vector<Placement>& out);

} // namespace whiteout::models::ow::detail
