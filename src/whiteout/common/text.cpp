// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "text.h"

#include <cerrno>
#include <charconv>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace whiteout {
namespace text {

namespace {

/// The locale's radix put back to `.`.
void FixRadix(char* buffer) {
    const char* const radix = std::localeconv()->decimal_point;
    if (radix == nullptr || std::strcmp(radix, ".") == 0) {
        return;
    }
    const std::size_t width = std::strlen(radix);
    char* found = std::strstr(buffer, radix);
    if (found == nullptr) {
        return;
    }
    *found = '.';
    if (width > 1) {
        std::memmove(found + 1, found + width, std::strlen(found + width) + 1);
    }
}

void AppendFormatted(std::string& out, f64 value, const char* format) {
    if (!std::isfinite(value)) {
        out += '0';
        return;
    }
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), format, value);
    FixRadix(buffer);
    out += buffer;
}

} // namespace

bool ParseF64(std::string_view token, f64& out) {
    if (!token.empty() && token.front() == '+') {
        token.remove_prefix(1);
    }
    if (token.empty()) {
        return false;
    }
#if defined(__cpp_lib_to_chars)
    const std::from_chars_result result =
        std::from_chars(token.data(), token.data() + token.size(), out);
    return result.ec == std::errc() && result.ptr == token.data() + token.size();
#else
    // libc++ before LLVM 20 has no floating from_chars; strtod honours
    // LC_NUMERIC, so the radix is substituted first.
    std::string scratch(token);
    const char* const radix = std::localeconv()->decimal_point;
    if (radix != nullptr && std::strcmp(radix, ".") != 0) {
        const std::size_t dot = scratch.find('.');
        if (dot != std::string::npos) {
            scratch.replace(dot, 1, radix);
        }
    }
    char* end = nullptr;
    errno = 0;
    out = std::strtod(scratch.c_str(), &end);
    return end == scratch.c_str() + scratch.size() &&
           !(errno == ERANGE && (out == 0.0 || std::isinf(out)));
#endif
}

bool ParseF32(std::string_view token, f32& out) {
    f64 wide = 0.0;
    if (!ParseF64(token, wide)) {
        return false;
    }
    out = static_cast<f32>(wide);
    return true;
}

bool ParseI64(std::string_view token, i64& out) {
    if (!token.empty() && token.front() == '+') {
        token.remove_prefix(1);
    }
    if (token.empty()) {
        return false;
    }
    const std::from_chars_result result =
        std::from_chars(token.data(), token.data() + token.size(), out);
    return result.ec == std::errc() && result.ptr == token.data() + token.size();
}

void AppendF32(std::string& out, f32 value) {
    AppendFormatted(out, static_cast<f64>(value), "%.9g");
}

void AppendF64(std::string& out, f64 value) {
    AppendFormatted(out, value, "%.17g");
}

// Apple's libc++ exports the floating-point std::to_chars from macOS 13.3 on;
// built for an older macOS, the binary dies on the first call there.
#if defined(__APPLE__) && defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__) && \
    __ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__ < 130300
#define WHITEOUT_HAS_FLOAT_TO_CHARS 0
#else
#define WHITEOUT_HAS_FLOAT_TO_CHARS 1
#endif

void AppendShortestF32(std::string& out, f32 value) {
#if WHITEOUT_HAS_FLOAT_TO_CHARS
    char buffer[32];
    const std::to_chars_result result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, result.ptr);
#else
    AppendShortestF32Printf(out, value);
#endif
}

void AppendShortestF32Printf(std::string& out, f32 value) {
    if (!std::isfinite(value)) { // outside the contract, but no %e to parse below
        out += std::isnan(value) ? "nan" : (value < 0.0f ? "-inf" : "inf");
        return;
    }
    if (std::signbit(value)) {
        out += '-';
        value = -value;
    }
    if (value == 0.0f) {
        out += '0';
        return;
    }
    // The fewest significant digits that read back as value, as std::to_chars
    // picks them (checked over every f32). %e rounds correctly, so the nearest
    // decimal of a length is tried first; nine digits always read back. The
    // locale's radix is skipped below, and strtof reads what snprintf wrote
    // in the same locale.
    char buffer[32];
    for (int precision = 0;; ++precision) {
        std::snprintf(buffer, sizeof(buffer), "%.*e", precision, static_cast<f64>(value));
        if (precision == 8 || std::strtof(buffer, nullptr) == value) {
            break;
        }
        // Below a power of two the floats are twice as dense, so the nearest
        // decimal can fall under value and miss while the next one up reads
        // back: one digit up in the last place, carried over the digits.
        // All nines carry past the first digit; that number had fewer digits.
        if (std::strtod(buffer, nullptr) < static_cast<f64>(value)) {
            bool bumped = false;
            for (std::size_t at = static_cast<std::size_t>(std::strchr(buffer, 'e') - buffer);
                 at-- > 0;) {
                if (buffer[at] < '0' || buffer[at] > '9') {
                    continue; // the radix
                }
                if (buffer[at] == '9') {
                    buffer[at] = '0';
                    continue;
                }
                ++buffer[at];
                bumped = true;
                break;
            }
            if (bumped && std::strtof(buffer, nullptr) == value) {
                break;
            }
        }
    }
    char digits[9];
    std::size_t count = 0;
    const char* cursor = buffer;
    for (; *cursor != 'e'; ++cursor) {
        if (*cursor >= '0' && *cursor <= '9') {
            digits[count++] = *cursor;
        }
    }
    const int exponent = std::atoi(cursor + 1); // value = d.ddd x 10^exponent
    const int n = static_cast<int>(count);
    const int shift = exponent - (n - 1);       // value = digits x 10^shift

    // Fixed or scientific ("d.ddde+dd"), whichever is shorter; a tie is fixed.
    const int fixedLength = shift >= 0 ? n + shift : (n + shift > 0 ? n + 1 : 2 - shift);
    const int scientificLength = n + (n > 1 ? 1 : 0) + 4;
    if (fixedLength <= scientificLength) {
        if (shift >= 0) {
            // A whole number takes its exact digits over the shortest's padding
            // zeros: as long, and closer, which is what std::to_chars prints.
            std::snprintf(buffer, sizeof(buffer), "%.0f", static_cast<f64>(value));
            out += buffer;
        } else if (n + shift > 0) {
            const std::size_t whole = static_cast<std::size_t>(n + shift);
            out.append(digits, whole);
            out += '.';
            out.append(digits + whole, count - whole);
        } else {
            out += "0.";
            out.append(static_cast<std::size_t>(-shift - n), '0');
            out.append(digits, count);
        }
        return;
    }
    out += digits[0];
    if (count > 1) {
        out += '.';
        out.append(digits + 1, count - 1);
    }
    const int magnitude = exponent < 0 ? -exponent : exponent;
    out += exponent < 0 ? "e-" : "e+";
    out += static_cast<char>('0' + magnitude / 10);
    out += static_cast<char>('0' + magnitude % 10);
}

} // namespace text
} // namespace whiteout
