// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "bitknit.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

// Ported from D2R.exe 3.3.93847: framing sub_140E26710 / sub_140E266A0, main loop
// sub_140E25DF0, model setup sub_140E25CF0 and the three model rebuilds. Two rANS
// states alternate; each step finds a symbol, consumes it and refills that state,
// all at once. Every coded 64 KB block carries fresh states and must end with both
// at 0x10000.

namespace whiteout::models::d2r::detail {
namespace {

constexpr u32 kStreamMagic = 0x75B1;
constexpr u32 kStateFloor = 0x10000;
constexpr u32 kProbBits = 15;
constexpr u32 kProbMask = (1u << kProbBits) - 1;
constexpr u32 kProbTotal = 1u << kProbBits;
constexpr u16 kHit = 31;
constexpr u32 kRebuildInterval = 1024;
constexpr u32 kMruIdentity = 0xFAC688; // recent-offset slots 0..7, three bits each

/// An adaptive model of N symbols. `cdf` is searched for the symbol; `lookup`
/// gives the search a start per 2^Shift-wide slot of the 15-bit probability.
template <u32 N, u32 Shift, u16 Bump>
struct Model {
    static constexpr u32 kSlots = kProbTotal >> Shift;

    std::array<u16, kSlots + 4> lookup{}; // +4: the build writes four at a time
    std::array<u16, N + 1> cdf{};
    std::array<u16, N> freq{};
    u32 countdown = kRebuildInterval;

    void resetEven() {
        for (u32 i = 0; i <= N; ++i) {
            cdf[i] = static_cast<u16>((i * kProbTotal) / N);
        }
        finishReset();
    }

    void finishReset() {
        freq.fill(1);
        countdown = kRebuildInterval;
        buildLookup();
    }

    void buildLookup() {
        u32 pos = 0;
        for (u32 s = 0; s < N; ++s) {
            const u32 end = (static_cast<u32>(cdf[s + 1]) - 1) >> Shift;
            do {
                for (u32 k = 0; k < 4; ++k) {
                    lookup[pos + k] = static_cast<u16>(s);
                }
                pos += 4;
            } while (pos <= end);
            pos = end + 1;
        }
    }

    u32 find(u32 x) const {
        u32 s = lookup[x >> Shift];
        while (x >= cdf[s + 1]) {
            ++s;
        }
        return s;
    }

    void hit(u32 s) {
        freq[s] = static_cast<u16>(freq[s] + kHit);
        if (--countdown == 0) {
            rebuild(s);
        }
    }

    // Halves the way from the old cumulative table to the counts seen since.
    void rebuild(u32 s) {
        countdown = kRebuildInterval;
        freq[s] = static_cast<u16>(freq[s] + Bump);
        i32 sum = 0;
        for (u32 i = 0; i < N; ++i) {
            sum += freq[i];
            freq[i] = 1;
            const i32 old = cdf[i + 1];
            cdf[i + 1] = static_cast<u16>(old + ((sum - old) >> 1));
        }
        buildLookup();
    }
};

// 256 literals, then match lengths; 40 offset symbols (8 recent, 32 new);
// 21 distance bit counts.
using CommandModel = Model<300, 6, 725>;
using OffsetModel = Model<40, 9, 985>;
using DistanceModel = Model<21, 9, 1004>;

class Decoder {
public:
    Decoder(std::span<const u8> in, std::span<u8> out) : in_(in), out_(out) {
        for (CommandModel& m : commands_) {
            // The first 264 symbols share the range evenly, the rest get 1 each.
            for (u32 i = 0; i < 264; ++i) {
                m.cdf[i] = static_cast<u16>((i * 32732u) / 264u);
            }
            for (u32 i = 264; i <= 300; ++i) {
                m.cdf[i] = static_cast<u16>(i + 32468u);
            }
            m.finishReset();
        }
        for (OffsetModel& m : offsets_) {
            m.resetEven();
        }
        distance_.resetEven();
        cache_.fill(1);
    }

    bool run(std::string* error) {
        if (word() != kStreamMagic) {
            return fail(error, "not a BitKnit stream");
        }
        for (;;) {
            if (s1_ != kStateFloor || s2_ != kStateFloor) {
                return fail(error, "a block ends with its states unbalanced");
            }
            if (blockEnd_ == out_.size() || dst_ == out_.size()) {
                break;
            }
            blockEnd_ = std::min(out_.size(), (dst_ | 0xFFFF) + 1);
            const char* why = peekWord() == 0 ? storedBlock() : codedBlock();
            if (why) {
                return fail(error, why);
            }
            if (overrun_) {
                break;
            }
        }
        if (overrun_ || pos_ > in_.size()) {
            return fail(error, "the stream reads past its input");
        }
        return true;
    }

private:
    static bool fail(std::string* error, const char* why) {
        if (error) {
            *error = why;
        }
        return false;
    }

    u32 peekWord() const {
        return pos_ + 2 <= in_.size() ? (in_[pos_] | (in_[pos_ + 1] << 8)) : 0;
    }

    u32 word() {
        if (pos_ + 2 > in_.size()) {
            overrun_ = true;
            pos_ += 2;
            return 0;
        }
        const u32 w = in_[pos_] | (in_[pos_ + 1] << 8);
        pos_ += 2;
        return w;
    }

    u32 refill(u32 state) {
        return state < kStateFloor ? (state << 16) | word() : state;
    }

    /// Decodes from the current state, then hands over to the other one.
    template <class M>
    u32 step(M& model) {
        const u32 x = s1_ & kProbMask;
        const u32 s = model.find(x);
        const u32 lo = model.cdf[s];
        const u32 next = (s1_ >> kProbBits) * (model.cdf[s + 1] - lo) + x - lo;
        s1_ = s2_;
        s2_ = refill(next);
        model.hit(s);
        return s;
    }

    const char* storedBlock() {
        pos_ += 2; // the zero word
        const std::size_t n = blockEnd_ - dst_;
        if (pos_ + n > in_.size()) {
            return "a stored block runs past the input";
        }
        std::memcpy(out_.data() + dst_, in_.data() + pos_, n);
        dst_ += n;
        pos_ += n + (n & 1); // the input stays word-aligned
        return nullptr;
    }

    const char* codedBlock() {
        const u32 w0 = word();
        const u32 w1 = word();
        const u32 bits = (w1 & 15) + 16;
        const u32 head = (w1 | (w0 << 16)) >> 4;
        const u32 mid = refill(head);
        s1_ = refill(mid >> (w1 & 15));
        const u32 w = word();
        s2_ = ((w | (mid << 16)) & ((1u << bits) - 1)) | (1u << bits);

        if (dst_ == 0) { // the stream's first byte comes straight out of the state
            out_[0] = static_cast<u8>(s1_);
            const u32 rest = s1_ >> 8;
            s1_ = s2_;
            s2_ = refill(rest);
            dst_ = 1;
        }

        while (dst_ < blockEnd_ && !overrun_) {
            const std::size_t lane = dst_ & 3;
            u32 sym = step(commands_[lane]);
            if (sym < 256) { // a literal adds to the byte at the last match offset
                out_[dst_] = static_cast<u8>(out_[dst_ - lastOffset_] + sym);
                ++dst_;
                continue;
            }
            if (sym >= 288) { // long lengths take extra bits out of the state
                const u32 nb = (sym - 31) & 31;
                const u32 low = s1_ & ((1u << nb) - 1);
                const u32 rest = s1_ >> nb;
                s1_ = s2_;
                s2_ = refill(rest);
                sym = low + (1u << nb) + 286;
            }
            const std::size_t length = sym - 254;

            const u32 osym = step(offsets_[lane]);
            u64 offset = 0;
            if (osym >= 8) {
                const u32 x = s1_ & kProbMask;
                const u32 nbits = distance_.find(x);
                const u32 lo = distance_.cdf[nbits];
                s1_ = refill(x + (s1_ >> kProbBits) * (distance_.cdf[nbits + 1] - lo) - lo);
                distance_.hit(nbits);
                u32 raw = s2_;
                s2_ = refill(s2_ >> (nbits & 15));
                if (nbits >= 16) {
                    raw = (raw << 16) | word();
                }
                offset = (u64{32} << nbits) - 39 + osym + 32 * u64{((1u << nbits) - 1) & raw};
                // A new offset enters the recent cache at slot 6, pushing 6 to 7.
                const u32 at6 = (mru_ >> 18) & 7;
                const u32 at7 = (mru_ >> 21) & 7;
                cache_[at7] = cache_[at6];
                cache_[at6] = static_cast<u32>(offset);
            } else { // a recent offset moves to the front
                const u32 shift = 3 * osym;
                const u32 slot = (mru_ >> shift) & 7;
                offset = cache_[slot];
                const u32 keep = 0xFFFFFFF8u << shift;
                mru_ = (mru_ & keep) | (~keep & (slot + 8 * mru_));
            }

            // D2R.exe copies in 8-byte steps and so refuses a match whose length,
            // rounded up to 8, passes the output's end. Kept: it decides failure.
            if (offset > dst_ || out_.size() - dst_ < ((length + 7) & ~std::size_t{7})) {
                return "a match reaches outside the output";
            }
            for (std::size_t i = 0; i < length; ++i) {
                out_[dst_ + i] = out_[dst_ + i - offset];
            }
            dst_ += length;
            lastOffset_ = static_cast<u32>(offset);
        }
        return nullptr;
    }

    std::span<const u8> in_;
    std::span<u8> out_;
    std::size_t pos_ = 0;
    std::size_t dst_ = 0;
    std::size_t blockEnd_ = 0;
    u32 s1_ = kStateFloor;
    u32 s2_ = kStateFloor;
    u32 lastOffset_ = 1;
    u32 mru_ = kMruIdentity;
    bool overrun_ = false;
    std::array<u32, 8> cache_{};
    std::array<CommandModel, 4> commands_{};
    std::array<OffsetModel, 4> offsets_{};
    DistanceModel distance_{};
};

} // namespace

bool bitknitDecode(std::span<const u8> in, std::span<u8> out, std::string* error) {
    auto decoder = std::make_unique<Decoder>(in, out);
    return decoder->run(error);
}

} // namespace whiteout::models::d2r::detail
