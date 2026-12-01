// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// BitKnit decoding as Diablo II Resurrected ships it: Granny's compression 4,
/// one stream per section or table. Decoder only.

#include <span>
#include <string>

#include <whiteout/common_types.h>

namespace whiteout::models::d2r::detail {

/// Decodes one stream into exactly `out.size()` bytes. A stream that is
/// malformed, short, or reads past `in` fails with the reason in `error`.
bool bitknitDecode(std::span<const u8> in, std::span<u8> out, std::string* error);

} // namespace whiteout::models::d2r::detail
