// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file scalar_marshal.h
 * @brief `f16`, `unorm<T>`, `snorm<T>` and `fixed_point<T, N>` cross Embind
 * as numbers.
 *
 * Each is one integer in memory that means a float. A float round-trips all
 * of them exactly, so JavaScript sees `0.5`, not the bits.
 */

#include <emscripten/bind.h>

#include <whiteout/common_types.h>

// TypeID canonicalises cv and references inside LightTypeID, so each form
// gets its own specialisation (see enum_marshal.h).
#define WHITEOUT_EMBIND_SCALAR_TYPEID_(TPL, T)                                              \
    TPL struct TypeID<T> {                                                                  \
        static constexpr TYPEID get() {                                                     \
            return TypeID<float>::get();                                                    \
        }                                                                                   \
    };                                                                                      \
    TPL struct TypeID<const T> : TypeID<T> {};                                              \
    TPL struct TypeID<T&> : TypeID<T> {};                                                   \
    TPL struct TypeID<const T&> : TypeID<T> {};                                             \
    TPL struct TypeID<T&&> : TypeID<T> {};                                                  \
    TPL struct BindingType<T> {                                                             \
        using WireType = float;                                                             \
        static WireType toWireType(const T& v, rvp::default_tag) {                          \
            return v.to_float();                                                            \
        }                                                                                   \
        static T fromWireType(WireType v) {                                                 \
            return T::from_float(v);                                                        \
        }                                                                                   \
    };

#define WHITEOUT_EMBIND_COMMA_ ,

namespace emscripten::internal {
WHITEOUT_EMBIND_SCALAR_TYPEID_(template <>, whiteout::f16)
WHITEOUT_EMBIND_SCALAR_TYPEID_(template <typename U>, whiteout::unorm<U>)
WHITEOUT_EMBIND_SCALAR_TYPEID_(template <typename S>, whiteout::snorm<S>)
WHITEOUT_EMBIND_SCALAR_TYPEID_(template <typename I WHITEOUT_EMBIND_COMMA_ int N>,
                               whiteout::fixed_point<I WHITEOUT_EMBIND_COMMA_ N>)
} // namespace emscripten::internal

#undef WHITEOUT_EMBIND_COMMA_
#undef WHITEOUT_EMBIND_SCALAR_TYPEID_
