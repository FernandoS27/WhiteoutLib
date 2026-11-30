// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file bytes_marshal.h
 * @brief Byte buffers cross Embind as `Uint8Array`, both ways.
 *
 * A `std::vector<u8>` (argument, return or property) is a `Uint8Array` the
 * caller owns, copied out of the WASM heap so it survives memory growth; so
 * is a returned `std::span<const u8>`, which would dangle with its owner.
 * Going in, it takes a `Uint8Array`, an `ArrayBuffer`, any other typed array
 * or `DataView` (its bytes), or an array of numbers. Include before any
 * binding that names the type, in every translation unit: the TypeID below
 * must be the one all of them see.
 */

#include <emscripten/bind.h>
#include <emscripten/val.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace whiteout::wasm {

/// The bytes of a JS buffer, array or view; empty for null or undefined.
inline std::vector<std::uint8_t> bytes_from_js(const emscripten::val& v) {
    using emscripten::val;
    if (v.isNull() || v.isUndefined())
        return {};
    val u8 = v;
    const val shared = val::global("SharedArrayBuffer");   // undefined without isolation
    if (v.instanceof(val::global("ArrayBuffer")) ||
        (!shared.isUndefined() && v.instanceof(shared))) {
        u8 = val::global("Uint8Array").new_(v);
    } else if (val::global("ArrayBuffer").call<bool>("isView", v) &&
               !v.instanceof(val::global("Uint8Array"))) {
        u8 = val::global("Uint8Array").new_(v["buffer"], v["byteOffset"], v["byteLength"]);
    }
    return emscripten::convertJSArrayToNumberVector<std::uint8_t>(u8);
}

/// A new `Uint8Array` holding a copy of `size` bytes.
inline emscripten::val bytes_to_js(const std::uint8_t* data, std::size_t size) {
    return emscripten::val::global("Uint8Array").new_(emscripten::typed_memory_view(size, data));
}

/// Why the last failing call failed, from the `std::string* error` its
/// overload filled (`BindMethod.error_param`); the package's JS takes it
/// with `_wlTakeReason()` when it throws.
inline std::string& reason() {
    static thread_local std::string text;
    return text;
}

inline void set_reason(std::string text) {
    reason() = std::move(text);
}

} // namespace whiteout::wasm

namespace emscripten::internal {

// TypeID canonicalises cv and references inside LightTypeID, so each form
// gets one (as enum_marshal.h does).
#define WHITEOUT_EMBIND_BYTES_TYPEID_(T)                                                    \
    template <>                                                                            \
    struct TypeID<T> {                                                                     \
        static constexpr TYPEID get() {                                                    \
            return TypeID<val>::get();                                                     \
        }                                                                                  \
    };
WHITEOUT_EMBIND_BYTES_TYPEID_(std::vector<std::uint8_t>)
WHITEOUT_EMBIND_BYTES_TYPEID_(const std::vector<std::uint8_t>)
WHITEOUT_EMBIND_BYTES_TYPEID_(std::vector<std::uint8_t>&)
WHITEOUT_EMBIND_BYTES_TYPEID_(const std::vector<std::uint8_t>&)
WHITEOUT_EMBIND_BYTES_TYPEID_(std::vector<std::uint8_t>&&)
WHITEOUT_EMBIND_BYTES_TYPEID_(std::span<const std::uint8_t>)
WHITEOUT_EMBIND_BYTES_TYPEID_(const std::span<const std::uint8_t>)
WHITEOUT_EMBIND_BYTES_TYPEID_(std::span<std::uint8_t>)
WHITEOUT_EMBIND_BYTES_TYPEID_(const std::span<std::uint8_t>)
#undef WHITEOUT_EMBIND_BYTES_TYPEID_

template <>
struct BindingType<std::vector<std::uint8_t>> {
    using WireType = typename BindingType<val>::WireType;

    template <typename ReturnPolicy = void>
    static WireType toWireType(const std::vector<std::uint8_t>& v, rvp::default_tag tag) {
        return BindingType<val>::toWireType(whiteout::wasm::bytes_to_js(v.data(), v.size()), tag);
    }

    static std::vector<std::uint8_t> fromWireType(WireType wt) {
        return whiteout::wasm::bytes_from_js(BindingType<val>::fromWireType(wt));
    }
};

// Returns only: a span argument goes through a lambda that owns its bytes
// (emit_embind.py). A mutable span is a copy too; JS cannot write through it.
template <>
struct BindingType<std::span<const std::uint8_t>> {
    using WireType = typename BindingType<val>::WireType;

    template <typename ReturnPolicy = void>
    static WireType toWireType(std::span<const std::uint8_t> v, rvp::default_tag tag) {
        return BindingType<val>::toWireType(whiteout::wasm::bytes_to_js(v.data(), v.size()), tag);
    }
};

template <>
struct BindingType<std::span<std::uint8_t>> : BindingType<std::span<const std::uint8_t>> {};

} // namespace emscripten::internal
