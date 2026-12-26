// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <whiteout/models/wem/diagnostics.h>
#include <whiteout/models/wem/document.h>

namespace whiteout {
namespace models {
namespace wem {

/**
 * @brief Holds a document just read to the indices later code follows without
 *        asking: a mesh's own (`geom::CheckBounds`), a node's parent, a clip's
 *        model. An error in @p out for each that points outside; such a document
 *        is not to be opened.
 *
 * Not `Validate`, which also reports what files that open and work have. Three
 * of those are settled here, each with a warning: a reference to a node past the
 * tree is cleared as a removed node's is (`RemapNodeReferencers`), rides in a
 * loop lose a link (`BreakRideLoops`), and a node whose payload is another
 * kind's gets its own kind's default.
 */
void CheckIndices(Document& document, Diagnostics& out);

} // namespace wem
} // namespace models
} // namespace whiteout
