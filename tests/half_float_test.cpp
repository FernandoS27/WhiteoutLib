// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// f16's conversions: every half survives the round trip through f32, and
// values below the normal range round to the nearest subnormal, ties to even.

#include <catch2/catch_all.hpp>

#include "whiteout/common_types.h"

#include <cmath>

using namespace whiteout;

TEST_CASE("Every half survives the trip through f32", "[core][f16]") {
    u32 failures = 0;
    for (u32 bits = 0; bits <= 0xFFFFu; ++bits) {
        const auto raw = static_cast<u16>(bits);
        const bool nan = (raw & 0x7C00u) == 0x7C00u && (raw & 0x03FFu) != 0;
        if (nan)
            continue;
        failures += f16::from_float(f16::from_raw(raw).to_float()).raw != raw ? 1 : 0;
    }
    CHECK(failures == 0);
}

TEST_CASE("Values below the normal range round to subnormal halves", "[core][f16]") {
    // The least subnormal, the greatest, and one between.
    CHECK(f16::from_float(std::ldexp(1.0f, -24)).raw == 0x0001);
    CHECK(f16::from_float(std::ldexp(1023.0f, -24)).raw == 0x03FF);
    CHECK(f16::from_float(std::ldexp(1.0f, -15)).raw == 0x0200);
    // 922.75 units of 2^-24 round up; 922.25 down; 922.5 to the even 922.
    CHECK(f16::from_float(std::ldexp(922.75f, -24)).raw == 923);
    CHECK(f16::from_float(std::ldexp(922.25f, -24)).raw == 922);
    CHECK(f16::from_float(std::ldexp(922.5f, -24)).raw == 922);
    // The greatest subnormal plus a half unit carries into the least normal.
    CHECK(f16::from_float(std::ldexp(1023.75f, -24)).raw == 0x0400);
    // Between 2^-25 and 2^-24 is nearer the least subnormal; 2^-25 is a tie
    // and rounds to the even zero.
    CHECK(f16::from_float(std::ldexp(1.5f, -25)).raw == 0x0001);
    CHECK(f16::from_float(std::ldexp(1.0f, -25)).raw == 0x0000);
    CHECK(f16::from_float(-std::ldexp(1.0f, -24)).raw == 0x8001);
    CHECK(f16::from_float(std::ldexp(1.0f, -26)).raw == 0x0000);
}
