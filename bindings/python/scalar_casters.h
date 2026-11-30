// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file scalar_casters.h
 * @brief `f16`, `unorm<T>`, `snorm<T>` and `fixed_point<T, N>` read and write
 * as Python floats.
 *
 * Each is one integer in memory that means a float. A float round-trips all
 * of them exactly, so Python sees `0.5`, not the bits.
 */

#include <pybind11/pybind11.h>

#include <whiteout/common_types.h>

namespace pybind11::detail {

template <class W>
struct whiteout_float_scalar_caster {
    PYBIND11_TYPE_CASTER(W, const_name("float"));

    bool load(handle src, bool convert) {
        make_caster<float> f;
        if (!f.load(src, convert))
            return false;
        value = W::from_float(cast_op<float>(f));
        return true;
    }

    static handle cast(const W& v, return_value_policy, handle) {
        return PyFloat_FromDouble(static_cast<double>(v.to_float()));
    }
};

template <>
struct type_caster<whiteout::f16> : whiteout_float_scalar_caster<whiteout::f16> {};
template <class U>
struct type_caster<whiteout::unorm<U>> : whiteout_float_scalar_caster<whiteout::unorm<U>> {};
template <class S>
struct type_caster<whiteout::snorm<S>> : whiteout_float_scalar_caster<whiteout::snorm<S>> {};
template <class I, int N>
struct type_caster<whiteout::fixed_point<I, N>>
    : whiteout_float_scalar_caster<whiteout::fixed_point<I, N>> {};

} // namespace pybind11::detail
