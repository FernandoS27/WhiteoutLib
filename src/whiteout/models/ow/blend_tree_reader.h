// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <whiteout/models/ow/blend_tree.h>

#include "structured_data.h"

namespace whiteout::models::ow::detail {

void readBlendTree(const StructuredData& data, BlendTree& out);
void readBlendTreeSet(const StructuredData& data, BlendTreeSet& out);

} // namespace whiteout::models::ow::detail
