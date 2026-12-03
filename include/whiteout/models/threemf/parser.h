// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file parser.h
 * @brief 3MF package bytes → `threemf::Package`.
 *
 * Exception-free and bounded. The model part is found through the package's
 * own relationships (`_rels/.rels`, the StartPart), the textures through the
 * model's. What the reader does not know — another extension's elements, an
 * attribute in a foreign namespace — is skipped, as the specification asks of
 * a consumer, and counted in a warning. A triangle naming a vertex past the
 * end, or a property index past its group, is dropped with a warning.
 */

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "threemf.h"

namespace whiteout {
namespace models {
namespace threemf {

struct ParseOutcome {
    std::optional<Package> package;
    std::string error;
    std::vector<std::string> warnings;

    bool ok() const {
        return package.has_value();
    }
};

class Parser {
public:
    static ParseOutcome FromBytes(std::span<const u8> bytes);
    /// One model part's XML alone, with no package around it.
    static ParseOutcome ModelFromText(std::string_view text);
};

} // namespace threemf
} // namespace models
} // namespace whiteout
