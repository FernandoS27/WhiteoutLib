// BC4 blocks holding pure black or white beside a few close values.
#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>

#include "../src/whiteout/textures/bcn/bc4.h"

using namespace whiteout;
using namespace whiteout::textures;

namespace {

/// The furthest any value of @p in is off after a trip through a block.
int WorstOff(const std::array<u8, 16>& in) {
    std::array<u8, 8> block{};
    std::array<u8, 16> out{};
    bc4::encode_block(in.data(), block.data());
    bc4::decode_block(block.data(), out.data());
    int worst = 0;
    for (std::size_t i = 0; i < in.size(); ++i)
        worst = std::max(worst, std::abs(int(in[i]) - int(out[i])));
    return worst;
}

} // namespace

TEST_CASE("bc4: a block with 0 or 255 in it keeps the rest close", "[textures][bcn]") {
    // The four-step palette holds 0 and 255 itself, so its two endpoints are
    // free for the values between.
    CHECK(WorstOff({0, 0, 0, 0, 100, 102, 104, 106, 108, 110, 100, 102, 104, 106, 108, 110}) <= 1);
    CHECK(WorstOff({255, 255, 0, 0, 40, 42, 44, 46, 48, 50, 40, 42, 44, 46, 48, 50}) <= 1);
}

TEST_CASE("bc4: a flat block and one of black and white are exact", "[textures][bcn]") {
    for (const u8 value : {u8(0), u8(1), u8(128), u8(254), u8(255)}) {
        std::array<u8, 16> flat{};
        flat.fill(value);
        CHECK(WorstOff(flat) == 0);
    }
    CHECK(WorstOff({0, 255, 0, 255, 255, 0, 255, 0, 0, 0, 0, 0, 255, 255, 255, 255}) == 0);
}
