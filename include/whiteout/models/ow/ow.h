// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file ow.h
 * @brief Overwatch's models: meshes, skeletons, materials, clips, and the
 *        entities and heroes that tie them together.
 *
 * @code
 * #include <whiteout/models/ow/ow.h>
 *
 * whiteout::ow::Parser parser;
 * auto hero = parser.parseHero(read(heroGuid));
 * auto entity = parser.parseEntity(read(hero->entity));
 * auto model = parser.parseModel(read(entity->model), read, whiteout::ow::kMostDetailed);
 * auto look = parser.parseLook(read(entity->look)); // which material each key means
 * @endcode
 */

#include <whiteout/models/ow/animation.h>
#include <whiteout/models/ow/blend_tree.h>
#include <whiteout/models/ow/cloth.h>
#include <whiteout/models/ow/entity.h>
#include <whiteout/models/ow/environment.h>
#include <whiteout/models/ow/guid.h>
#include <whiteout/models/ow/material.h>
#include <whiteout/models/ow/model.h>
#include <whiteout/models/ow/parser.h>
#include <whiteout/models/ow/placement.h>
#include <whiteout/models/ow/ragdoll.h>
#include <whiteout/models/ow/shader.h>
#include <whiteout/models/ow/skeleton.h>

namespace whiteout {
namespace ow = models::ow;
}
