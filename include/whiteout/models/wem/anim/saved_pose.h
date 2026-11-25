// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file saved_pose.h
 * @brief `SavedPose` — a pose kept by name for the editor's pose library
 *        (EDIT_MODE_ANIMATION_NEXT_PLAN.md P3).
 *
 * Some nodes' local transforms, by node index. Authoring state like
 * `Model::testPoses`: saved in the `.wem` (`MODL` v10) and written to no game's
 * file. A node removed from the tree leaves every pose (`NodeReferencers::poses`).
 */

#include <string>
#include <vector>

#include <whiteout/common_types.h>

#include "../nodes/node.h"

namespace whiteout {
namespace models {
namespace wem {

struct SavedPose {
    std::string name;
    /// Ascending; parallel to `locals`.
    std::vector<u32> nodes;
    std::vector<Transform> locals;

    template <class V>
    void reflect(V& v) {
        v.field("name", name);
        v.field("nodes", nodes);
        v.field("locals", locals);
    }
};

} // namespace wem
} // namespace models
} // namespace whiteout
