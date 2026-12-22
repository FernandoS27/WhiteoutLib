// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file modelling.h
 * @brief Preparing a mesh for modelling, and the tools' contract
 *        (EDIT_MODE_MODELLING_DESIGN.md §2.2, §3.1).
 *
 * It starts with the two numbers every workspace that joins vertices into
 * points shares, so that a point is one thing wherever it is asked (D13).
 */

#include <cfloat>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

#include "interpolate.h"
#include "mesh.h"
#include "ops.h"
#include "prepare.h"
#include "select.h"

#include "modelling/border_fill.h"
#include "modelling/chamfer.h"
#include "modelling/collapse_remove.h"
#include "modelling/connect.h"
#include "modelling/cut_slice.h"
#include "modelling/delete_flip.h"
#include "modelling/extrude.h"
#include "modelling/inset.h"
#include "modelling/join_dissolve.h"
#include "modelling/parts.h"
#include "modelling/plan.h"
#include "modelling/planar.h"
#include "modelling/retriangulate.h"
#include "modelling/selection.h"
#include "modelling/strip_slide.h"
#include "modelling/symmetry.h"
#include "modelling/weld_tools.h"
