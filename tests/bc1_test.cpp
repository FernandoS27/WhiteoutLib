// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// BC1's colour fit, and the colour half BC2 and BC3 share with it.
#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

#include <whiteout/textures/texture.h>
#include "../src/whiteout/textures/bcn.h"
#include "../src/whiteout/textures/bcn/bc1.h"

using namespace whiteout;
using namespace whiteout::textures;

namespace {

using Block = std::array<u8, 8>;
using Texels = std::array<u8, 64>;

Texels Decode(const Block& block) {
    Texels out{};
    bc1::decode_block(block.data(), out.data());
    return out;
}

Block Encode(const Texels& texels, bool alpha = false) {
    Block out{};
    bc1::encode_block(texels.data(), out.data(), alpha);
    return out;
}

Block MakeBlock(u16 c0, u16 c1, u32 indices) {
    return {static_cast<u8>(c0),      static_cast<u8>(c0 >> 8),      static_cast<u8>(c1),
            static_cast<u8>(c1 >> 8), static_cast<u8>(indices),      static_cast<u8>(indices >> 8),
            static_cast<u8>(indices >> 16), static_cast<u8>(indices >> 24)};
}

/// The squared colour error of @p b against @p a, over the block.
u32 Error(const Texels& a, const Texels& b) {
    u32 sum = 0;
    for (std::size_t i = 0; i < 64; ++i) {
        if (i % 4 == 3)
            continue;
        const int d = static_cast<int>(a[i]) - static_cast<int>(b[i]);
        sum += static_cast<u32>(d * d);
    }
    return sum;
}

/// The same numbers every run.
struct Dice {
    u32 state = 0x2545F491u;
    u32 operator()() {
        state = state * 1664525u + 1013904223u;
        return state >> 8;
    }
};

} // namespace

TEST_CASE("a decoded BC1 block encodes back to the picture it was", "[bc1]") {
    // A game's texture is a first encode. Whatever is made of it and encoded
    // again must not lose the texels it left alone a second time.
    Dice dice;
    u32 blocks = 0;
    u32 exact = 0;
    u32 worst = 0;
    for (u32 i = 0; i < 4000; ++i) {
        u16 c0 = static_cast<u16>(dice());
        u16 c1 = static_cast<u16>(dice());
        if (i % 2 == 1) {
            // Endpoints a few steps apart, as a texture's smooth areas have.
            const u32 r = (c0 >> 11) & 31, g = (c0 >> 5) & 63, b = c0 & 31;
            c1 = static_cast<u16>((std::min(31u, r + dice() % 4) << 11) | (std::min(63u, g + dice() % 6) << 5) |
                                  std::min(31u, b + dice() % 4));
        }
        if (c0 == c1)
            continue;
        if (c0 < c1)
            std::swap(c0, c1);
        // Both endpoints are in the picture, and whatever else falls between.
        const u32 indices = (dice() << 8 | dice() >> 16) & ~0xFu | 0x4u;
        const Texels first = Decode(MakeBlock(c0, c1, indices));
        const u32 error = Error(first, Decode(Encode(first)));
        ++blocks;
        exact += error == 0 ? 1 : 0;
        worst = std::max(worst, error);
    }
    INFO(exact << " of " << blocks << " exact, worst squared error " << worst);
    CHECK(exact == blocks);
}

TEST_CASE("a flat BC1 block lands on its colour", "[bc1]") {
    // Two endpoints a step apart reach, at their two-thirds entry, values no
    // single 5- or 6-bit endpoint holds: a truncated endpoint is up to 7 off.
    int worst5 = 0;
    int worst6 = 0;
    for (u32 v = 0; v < 256; ++v) {
        Texels flat{};
        for (std::size_t i = 0; i < 16; ++i) {
            flat[i * 4 + 0] = static_cast<u8>(v);
            flat[i * 4 + 1] = static_cast<u8>(v);
            flat[i * 4 + 2] = static_cast<u8>(255 - v);
            flat[i * 4 + 3] = 255;
        }
        const Texels got = Decode(Encode(flat));
        for (std::size_t i = 0; i < 16; ++i) {
            worst5 = std::max(worst5, std::abs(static_cast<int>(got[i * 4 + 0]) - static_cast<int>(v)));
            worst6 = std::max(worst6, std::abs(static_cast<int>(got[i * 4 + 1]) - static_cast<int>(v)));
            worst5 = std::max(worst5, std::abs(static_cast<int>(got[i * 4 + 2]) - static_cast<int>(255 - v)));
            CHECK(got[i * 4 + 3] == 255);
        }
    }
    CHECK(worst5 <= 2);
    CHECK(worst6 <= 1);
}

TEST_CASE("a BC1 block that runs between two hues keeps both", "[bc1]") {
    // Red falls as blue rises: the bounding box's diagonal runs from black to
    // magenta and holds neither end. The principal axis is the line itself.
    Texels ramp{};
    for (u32 i = 0; i < 16; ++i) {
        ramp[i * 4 + 0] = static_cast<u8>(255 - i * 17);
        ramp[i * 4 + 1] = 40;
        ramp[i * 4 + 2] = static_cast<u8>(i * 17);
        ramp[i * 4 + 3] = 255;
    }
    const Texels got = Decode(Encode(ramp));
    // Four entries over sixteen steps: the best any pair can do is a little
    // over a step and a half of error at the worst texel.
    for (u32 i = 0; i < 16; ++i) {
        CHECK(std::abs(static_cast<int>(got[i * 4 + 0]) - static_cast<int>(ramp[i * 4 + 0])) <= 36);
        CHECK(std::abs(static_cast<int>(got[i * 4 + 2]) - static_cast<int>(ramp[i * 4 + 2])) <= 36);
    }
    CHECK(Error(ramp, got) < 16u * 2u * 24u * 24u);
}

TEST_CASE("an opaque BC1 block is never the 3-colour mode", "[bc1]") {
    Dice dice;
    for (u32 n = 0; n < 2000; ++n) {
        Texels texels{};
        const u32 spread = 1 + dice() % 64;
        const u32 base = dice();
        for (std::size_t i = 0; i < 16; ++i) {
            for (std::size_t c = 0; c < 3; ++c)
                texels[i * 4 + c] = static_cast<u8>(std::min(255u, ((base >> (8 * c)) & 0xFF) / 2 + dice() % spread));
            texels[i * 4 + 3] = 255;
        }
        const Block block = Encode(texels);
        const u32 c0 = block[0] | block[1] << 8;
        const u32 c1 = block[2] | block[3] << 8;
        // Equal endpoints are the 3-colour mode too: there index 3 is the key.
        const u32 indices = block[4] | block[5] << 8 | block[6] << 16 | static_cast<u32>(block[7]) << 24;
        const bool keyed = (indices & (indices >> 1) & 0x55555555u) != 0;
        CHECK((c0 > c1 || !keyed));
        const Texels got = Decode(block);
        for (std::size_t i = 0; i < 16; ++i)
            CHECK(got[i * 4 + 3] == 255);
    }
}

TEST_CASE("a punch-through BC1 block keeps its hole and its colours", "[bc1]") {
    Texels texels{};
    for (std::size_t i = 0; i < 16; ++i) {
        texels[i * 4 + 0] = static_cast<u8>(200 - i * 4);
        texels[i * 4 + 1] = static_cast<u8>(150 - i * 3);
        texels[i * 4 + 2] = 30;
        texels[i * 4 + 3] = i % 5 == 0 ? 0 : 255;
    }
    const Texels got = Decode(Encode(texels, true));
    // Three entries along the ramp: a quarter of its length off at the worst.
    for (std::size_t i = 0; i < 16; ++i) {
        CHECK(got[i * 4 + 3] == texels[i * 4 + 3]);
        if (texels[i * 4 + 3] == 0)
            continue;
        for (std::size_t c = 0; c < 3; ++c)
            CHECK(std::abs(static_cast<int>(got[i * 4 + c]) - static_cast<int>(texels[i * 4 + c])) <= 20);
    }
}

TEST_CASE("the colour half of BC2 and BC3 is four colours whatever the endpoints' order", "[bc1][bc2][bc3]") {
    // Endpoints in BC1's 3-colour order, and every texel at index 3: BC1 reads
    // the key (transparent black), BC2 and BC3 the entry a third of the way up.
    const u16 low = 0x0000;
    const u16 high = 0xFFFF;
    const Block colour = MakeBlock(low, high, 0xFFFFFFFFu);

    const Texels keyed = Decode(colour);
    CHECK(keyed[0] == 0);
    CHECK(keyed[3] == 0);

    Texels half{};
    bc1::decode_colour_block(colour.data(), half.data());
    CHECK(half[0] == 170);
    CHECK(half[1] == 170);
    CHECK(half[2] == 170);

    for (const PixelFormat format : {PixelFormat::BC2, PixelFormat::BC3}) {
        Texture texture = Texture::create2D(format, 4, 4, 1);
        const auto data = texture.mipData(0);
        REQUIRE(data.size() == 16);
        // Opaque alpha in either format: BC2's sixteen nibbles, BC3's two
        // endpoints at 255 with every index 0.
        std::memset(data.data(), 0, 8);
        if (format == PixelFormat::BC2)
            std::memset(data.data(), 0xFF, 8);
        else
            data[0] = data[1] = 0xFF;
        std::memcpy(data.data() + 8, colour.data(), 8);
        std::string error;
        const auto decoded = bcn::decode(texture, &error);
        REQUIRE(decoded);
        const auto pixels = decoded->mipData(0);
        for (std::size_t i = 0; i < 16; ++i) {
            CHECK(pixels[i * 4 + 0] == 170);
            CHECK(pixels[i * 4 + 1] == 170);
            CHECK(pixels[i * 4 + 2] == 170);
            CHECK(pixels[i * 4 + 3] == 255);
        }
    }
}
