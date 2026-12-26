// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file d2r.h
 * @brief Diablo II Resurrected's characters: models, skeletons, animations,
 *        unit files and state machines.
 *
 * This reads what D2R ships and nothing wider; it is not a general Granny reader.
 *
 * @code
 * #include <whiteout/models/d2r/d2r.h>
 *
 * whiteout::d2r::Parser parser;
 * auto unit = parser.parseUnit(unitJsonBytes);         // what fallen1 is made of
 * auto skeleton = parser.parseSkeleton(skeletonBytes); // its bones
 * auto torso = parser.parseModel(torsoLod0Bytes);      // one part
 * @endcode
 */

#include <whiteout/models/d2r/animation.h>
#include <whiteout/models/d2r/item_colour.h>
#include <whiteout/models/d2r/model.h>
#include <whiteout/models/d2r/parser.h>
#include <whiteout/models/d2r/skeleton.h>
#include <whiteout/models/d2r/state_machine.h>
#include <whiteout/models/d2r/timeline.h>
#include <whiteout/models/d2r/unit.h>

namespace whiteout {
namespace d2r = models::d2r;
}
