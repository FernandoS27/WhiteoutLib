// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file casc_blte_decoder_test.cpp
/// @brief decodeBlte() returns the whole content of a blob, or refuses it.

#include "whiteout/storages/common/md5.h"

#include <whiteout/storages/casc/blte_decoder.h>
#include <whiteout/storages/casc/blte_encoder.h>
#include <whiteout/utils/simple_thread_pool.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <random>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::storages::casc;
using storages::common::md5Hash;

namespace {

using Reason = BlteRefusal::Reason;
using Bytes = std::vector<u8>;

struct Frame {
    Bytes payload; ///< With its mode byte.
    u32 decodedSize;
};

Bytes noise(size_t size) {
    std::mt19937 rng(static_cast<u32>(size) + 1);
    Bytes data(size);
    for (u8& byte : data)
        byte = static_cast<u8>(rng());
    return data;
}

Bytes text(size_t size) {
    Bytes data(size);
    for (size_t i = 0; i < size; ++i)
        data[i] = static_cast<u8>("whiteout "[i % 9] + i / 4096 % 7);
    return data;
}

void putBE32(Bytes& out, size_t value) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push_back(static_cast<u8>(value >> shift));
}

/// A blob with a table that is right about each frame's encoded size and MD5.
Bytes withTable(const std::vector<Frame>& frames) {
    Bytes blob = {'B', 'L', 'T', 'E'};
    putBE32(blob, 12 + 24 * frames.size());
    putBE32(blob, size_t{0x0F} << 24 | frames.size());
    for (const Frame& frame : frames) {
        putBE32(blob, frame.payload.size());
        putBE32(blob, frame.decodedSize);
        auto const digest = md5Hash(std::span<const u8>(frame.payload));
        blob.insert(blob.end(), digest.begin(), digest.end());
    }
    for (const Frame& frame : frames)
        blob.insert(blob.end(), frame.payload.begin(), frame.payload.end());
    return blob;
}

Bytes withoutTable(const Bytes& payload) {
    Bytes blob = {'B', 'L', 'T', 'E', 0, 0, 0, 0};
    blob.insert(blob.end(), payload.begin(), payload.end());
    return blob;
}

Bytes stored(const Bytes& data) {
    Bytes payload = {'N'};
    payload.insert(payload.end(), data.begin(), data.end());
    return payload;
}

Bytes deflated(const Bytes& data) {
    auto blob = encodeBlte(data, "z");
    REQUIRE(blob);
    return Bytes(blob->data.begin() + 8, blob->data.end());
}

/// Refused for the same reason and frame, with and without a pool.
void checkRefused(const Bytes& blob, Reason reason, size_t frame = 0) {
    utils::SimpleThreadPool pool(4);
    for (interfaces::WorkerPool* workers : {static_cast<interfaces::WorkerPool*>(nullptr),
                                            static_cast<interfaces::WorkerPool*>(&pool)}) {
        INFO((workers ? "with a pool" : "without a pool"));
        BlteRefusal refusal{reason == Reason::NotBlte ? Reason::BadFrame : Reason::NotBlte, 99};
        CHECK_FALSE(decodeBlte(blob, &refusal, workers));
        CHECK(refusal.reason == reason);
        CHECK(refusal.frame == frame);
        CHECK_FALSE(decodeBlte(blob, nullptr, workers));
    }
}

} // namespace

TEST_CASE("decodeBlte returns what encodeBlte was given", "[casc][blte]") {
    utils::SimpleThreadPool pool(4);
    Bytes data = noise(300000);
    Bytes const tail = text(300000);
    data.insert(data.end(), tail.begin(), tail.end());
    for (const char* spec : {"n", "z", "b:*=n", "b:*=z", "b:4K*=z", "b:{100=n,1K*50=z,*=z}"}) {
        INFO(spec);
        auto const blob = encodeBlte(data, spec);
        REQUIRE(blob);
        auto const serial = decodeBlte(blob->data);
        REQUIRE(serial);
        CHECK(*serial == data);
        auto const parallel = decodeBlte(blob->data, nullptr, &pool);
        REQUIRE(parallel);
        CHECK(*parallel == data);
    }
}

TEST_CASE("decodeBlte returns empty content as content", "[casc][blte]") {
    for (const Bytes& blob :
         {withoutTable(stored({})), withoutTable(deflated({})), withTable({{stored({}), 0}}),
          withTable({{deflated({}), 0}, {stored({}), 0}})}) {
        auto const content = decodeBlte(blob);
        REQUIRE(content);
        CHECK(content->empty());
    }
    Bytes const data = text(50);
    auto const content = decodeBlte(withTable({{stored({}), 0}, {stored(data), 50}}));
    REQUIRE(content);
    CHECK(*content == data);
}

TEST_CASE("decodeBlte refuses what is not BLTE", "[casc][blte]") {
    checkRefused({}, Reason::NotBlte);
    checkRefused({'B', 'L', 'T', 'E', 0, 0, 0}, Reason::NotBlte);
    checkRefused(text(100), Reason::NotBlte);
}

TEST_CASE("decodeBlte refuses a frame table that does not fit", "[casc][blte]") {
    Bytes const good = withTable({{stored(text(100)), 100}, {deflated(text(900)), 900}});
    REQUIRE(decodeBlte(good));

    // Cut anywhere, or longer than its table says.
    for (size_t size = 8; size < good.size(); ++size)
        checkRefused(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size)),
                     Reason::BadFrameTable);
    Bytes longer = good;
    longer.push_back(0);
    checkRefused(longer, Reason::BadFrameTable);

    checkRefused(withTable({}), Reason::BadFrameTable);
    for (size_t at : {size_t{7}, size_t{8}, size_t{11}, size_t{15}}) {
        INFO("byte " << at); // Header size, format, frame count, a frame's encoded size.
        Bytes bad = good;
        bad[at] ^= 1;
        checkRefused(bad, Reason::BadFrameTable);
    }
    // More than zlib can give for the frame's size.
    checkRefused(withTable({{deflated(text(100)), 0xFFFFFFFF}}), Reason::BadFrameTable);
}

TEST_CASE("decodeBlte checks the MD5 of each frame", "[casc][blte]") {
    Bytes blob =
        withTable({{stored(text(100)), 100}, {stored(text(200)), 200}, {stored(text(50)), 50}});
    size_t const second = 12 + 3 * 24 + 101;
    blob[second + 7] ^= 1;
    checkRefused(blob, Reason::FrameMd5, 1);
    // The first one counts, also when a later frame is wrong in another way.
    blob[second + 201] = 'E';
    checkRefused(blob, Reason::FrameMd5, 1);
}

TEST_CASE("decodeBlte refuses encrypted frames", "[casc][blte]") {
    Bytes const encrypted = {'E', 8, 1, 2, 3, 4, 5, 6, 7, 8, 4, 1, 2, 3, 4, 'S', 9, 9, 9};
    checkRefused(withoutTable(encrypted), Reason::Encrypted);
    checkRefused(withTable({{stored(text(9)), 9}, {encrypted, 2}}), Reason::Encrypted, 1);
}

TEST_CASE("decodeBlte refuses other frame modes", "[casc][blte]") {
    checkRefused(withoutTable({'4', 1, 2, 3}), Reason::Unsupported);
    Bytes nested = withoutTable(stored(text(10)));
    nested.insert(nested.begin(), 'F');
    checkRefused(withoutTable(nested), Reason::Unsupported);
    checkRefused(withTable({{nested, 10}}), Reason::Unsupported);
}

TEST_CASE("decodeBlte refuses frames of another size than the table says", "[casc][blte]") {
    Bytes const first = stored(text(10));
    for (u32 size : {0u, 99u, 101u}) {
        INFO(size);
        checkRefused(withTable({{first, 10}, {stored(text(100)), size}}), Reason::BadFrame, 1);
        checkRefused(withTable({{first, 10}, {deflated(text(100)), size}}), Reason::BadFrame, 1);
    }
}

TEST_CASE("decodeBlte refuses damaged frames", "[casc][blte]") {
    checkRefused(withoutTable({}), Reason::BadFrame);
    checkRefused(withTable({{Bytes{}, 0}}), Reason::BadFrame);
    checkRefused(withoutTable({'Z'}), Reason::BadFrame);

    Bytes const data = text(5000);
    Bytes const good = deflated(data);
    for (size_t at : {size_t{1}, good.size() / 2, good.size() - 1}) {
        INFO("byte " << at); // The zlib header, the stream, the Adler-32.
        Bytes bad = good;
        bad[at] ^= 0x55;
        checkRefused(withoutTable(bad), Reason::BadFrame);
        checkRefused(withTable({{bad, 5000}}), Reason::BadFrame);
    }
    for (size_t size = 1; size < good.size(); ++size)
        checkRefused(
            withoutTable(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size))),
            Reason::BadFrame);
}
