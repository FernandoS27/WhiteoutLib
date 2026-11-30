// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file enum_marshal.h
 * @brief Enums cross Embind as plain numbers.
 *
 * Embind's `enum_<E>` hands JavaScript one object per named value and
 * `undefined` for any other value, so a flags word with two bits set, or a
 * value a newer file uses, reads back as `undefined`. Instead every bound
 * enum is marshalled as its underlying integer, and the generated bindings
 * register a constants object (`{ None: 0, Blend: 2, ... }`) under the
 * enum's name. Use the macro once per enum, at global scope.
 */

#include <emscripten/bind.h>

#include <type_traits>

// TypeID's primary template canonicalises cv and references inside
// LightTypeID, so `E&&` (a constructor argument) and `const E&` would miss a
// specialisation of `E` alone: each form gets one.
#define WHITEOUT_EMBIND_ENUM_TYPEID_(T, E)                                                 \
    template <>                                                                            \
    struct TypeID<T> {                                                                     \
        static constexpr TYPEID get() {                                                    \
            return TypeID<std::underlying_type_t<E>>::get();                               \
        }                                                                                  \
    };

#define WHITEOUT_EMBIND_ENUM_AS_NUMBER(E)                                                   \
    namespace emscripten::internal {                                                       \
    WHITEOUT_EMBIND_ENUM_TYPEID_(E, E)                                                     \
    WHITEOUT_EMBIND_ENUM_TYPEID_(const E, E)                                               \
    WHITEOUT_EMBIND_ENUM_TYPEID_(E&, E)                                                    \
    WHITEOUT_EMBIND_ENUM_TYPEID_(const E&, E)                                              \
    WHITEOUT_EMBIND_ENUM_TYPEID_(E&&, E)                                                   \
    template <>                                                                            \
    struct BindingType<E> {                                                                \
        using Underlying = std::underlying_type_t<E>;                                      \
        using WireType = typename BindingType<Underlying>::WireType;                       \
        static WireType toWireType(E v, rvp::default_tag tag) {                            \
            return BindingType<Underlying>::toWireType(static_cast<Underlying>(v), tag);   \
        }                                                                                  \
        static E fromWireType(WireType v) {                                                \
            return static_cast<E>(BindingType<Underlying>::fromWireType(v));               \
        }                                                                                  \
    };                                                                                     \
    }
