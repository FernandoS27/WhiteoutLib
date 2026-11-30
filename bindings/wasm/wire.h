// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file wire.h
 * @brief Data classes cross to JavaScript as one packed buffer.
 *
 * Building a JS object property by property through Embind costs one
 * wasm-to-JS crossing per value, which costs more than parsing an M3 file
 * (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P5.0). Instead a value is packed
 * here into bytes, handed over once, and decoded by generated JS
 * (`data/<module>.js`, runtime `wire.js`); the other direction mirrors it.
 *
 * The format is fixed by the C++ types, little-endian:
 * - numbers at their own size, `bool` as one byte, enums as int32, and the
 *   one-integer float types (f16, unorm, snorm, fixed_point) as float32;
 * - a string as a uint32 byte length and UTF-8, ending at its first NUL;
 * - a struct as its fields in order (generated `pack`/`unpack`);
 * - Vector2f/3f/4f, Quaternion, Matrix44f as their floats;
 * - `std::vector` of numbers, enums, the math types or `std::array` of
 *   numbers: a uint32 count, zero padding to the scalar's size (counted from
 *   the buffer start, so JS can view it as a typed array), then the data;
 *   of the float types, the same with float32s; of anything else, a uint32
 *   count and the elements;
 * - `std::array<T, N>` as its N elements; `std::optional<T>` as a byte, then
 *   T when it is 1.
 *
 * A short or malformed buffer leaves the reader failed and its values zero:
 * nothing here throws.
 */

#include <emscripten/val.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace wl {

struct Packer {
    std::vector<uint8_t> b;

    void raw(const void* p, size_t n) {
        const auto* s = static_cast<const uint8_t*>(p);
        b.insert(b.end(), s, s + n);
    }
    template <class T>
    void put(T v) {
        raw(&v, sizeof v);
    }
    void align(size_t a) {
        while (b.size() % a)
            b.push_back(0);
    }
};

struct Unpacker {
    const uint8_t* p = nullptr;
    size_t n = 0;
    size_t i = 0;
    bool failed = false;

    bool raw(void* out, size_t k) {
        if (failed || k > n - i) {
            failed = true;
            std::memset(out, 0, k);
            return false;
        }
        std::memcpy(out, p + i, k);
        i += k;
        return true;
    }
    template <class T>
    T get() {
        T v{};
        raw(&v, sizeof v);
        return v;
    }
    void align(size_t a) {
        while (!failed && i % a)
            ++i;
        if (i > n)
            failed = true;
    }
    // The count of a sequence of `each`-byte elements, or 0 if the buffer
    // cannot hold that many (a corrupt count must not allocate gigabytes).
    uint32_t count(size_t each) {
        uint32_t c = get<uint32_t>();
        if (failed || (each && c > (n - i) / each)) {
            failed = true;
            return 0;
        }
        return c;
    }
};

// ── traits ──────────────────────────────────────────────────────────────

template <class T>
struct is_wrapped : std::false_type {};
template <>
struct is_wrapped<whiteout::f16> : std::true_type {};
template <class U>
struct is_wrapped<whiteout::unorm<U>> : std::true_type {};
template <class S>
struct is_wrapped<whiteout::snorm<S>> : std::true_type {};
template <class I, int N>
struct is_wrapped<whiteout::fixed_point<I, N>> : std::true_type {};

template <class T>
struct is_math : std::false_type {};
template <>
struct is_math<whiteout::Vector2f> : std::true_type {};
template <>
struct is_math<whiteout::Vector3f> : std::true_type {};
template <>
struct is_math<whiteout::Vector4f> : std::true_type {};
template <>
struct is_math<whiteout::Quaternion> : std::true_type {};
template <>
struct is_math<whiteout::Matrix44f> : std::true_type {};

template <class T>
constexpr bool is_number = std::is_arithmetic_v<T> && !std::is_same_v<T, bool>;

// A vector of these is one run of scalars.
template <class T>
struct bulk : std::bool_constant<is_number<T> || std::is_enum_v<T> || is_math<T>::value> {};
template <class T, size_t N>
struct bulk<std::array<T, N>> : std::bool_constant<is_number<T>> {};

// The scalar a bulk element is made of (its alignment in the buffer).
template <class T>
constexpr size_t scalar_size() {
    if constexpr (std::is_enum_v<T>)
        return 4;
    else if constexpr (is_math<T>::value)
        return 4;
    else if constexpr (is_number<T>)
        return sizeof(T);
    else
        return sizeof(typename T::value_type);   // std::array
}

// ── scalars ─────────────────────────────────────────────────────────────

template <class T>
    requires(is_number<T>)
inline void pack(Packer& p, const T& v) {
    p.put(v);
}
template <class T>
    requires(is_number<T>)
inline void unpack(Unpacker& u, T& v) {
    v = u.get<T>();
}

// `long` and `unsigned long` (so `size_t`) are 32 bits in wasm and 64 on the
// host whose libclang wrote the JS: they cross as 64 bits, whatever the
// platform, and the generated JS reads them so.
inline void pack(Packer& p, const unsigned long& v) {
    p.put<uint64_t>(v);
}
inline void unpack(Unpacker& u, unsigned long& v) {
    v = static_cast<unsigned long>(u.get<uint64_t>());
}
inline void pack(Packer& p, const long& v) {
    p.put<int64_t>(v);
}
inline void unpack(Unpacker& u, long& v) {
    v = static_cast<long>(u.get<int64_t>());
}

template <class T>
constexpr bool is_long = std::is_same_v<T, long> || std::is_same_v<T, unsigned long>;

inline void pack(Packer& p, const bool& v) {
    p.put<uint8_t>(v ? 1 : 0);
}
inline void unpack(Unpacker& u, bool& v) {
    v = u.get<uint8_t>() != 0;
}

template <class T>
    requires(std::is_enum_v<T>)
inline void pack(Packer& p, const T& v) {
    p.put<int32_t>(static_cast<int32_t>(v));
}
template <class T>
    requires(std::is_enum_v<T>)
inline void unpack(Unpacker& u, T& v) {
    v = static_cast<T>(u.get<int32_t>());
}

template <class T>
    requires(is_wrapped<T>::value)
inline void pack(Packer& p, const T& v) {
    p.put<float>(v.to_float());
}
template <class T>
    requires(is_wrapped<T>::value)
inline void unpack(Unpacker& u, T& v) {
    v = T::from_float(u.get<float>());
}

template <class T>
    requires(is_math<T>::value)
inline void pack(Packer& p, const T& v) {
    p.raw(&v, sizeof v);
}
template <class T>
    requires(is_math<T>::value)
inline void unpack(Unpacker& u, T& v) {
    u.raw(&v, sizeof v);
}

inline void pack(Packer& p, const std::string& s) {
    const size_t len = std::min(s.size(), std::strlen(s.c_str()));   // to the first NUL
    p.put<uint32_t>(static_cast<uint32_t>(len));
    p.raw(s.data(), len);
}
inline void unpack(Unpacker& u, std::string& s) {
    const uint32_t len = u.count(1);
    s.assign(len, '\0');
    if (len)
        u.raw(s.data(), len);
}

// ── containers ──────────────────────────────────────────────────────────

template <class T>
inline void pack(Packer& p, const std::vector<T>& v);
template <class T>
inline void unpack(Unpacker& u, std::vector<T>& v);
template <class T, size_t N>
inline void pack(Packer& p, const std::array<T, N>& a);
template <class T, size_t N>
inline void unpack(Unpacker& u, std::array<T, N>& a);
template <class T>
inline void pack(Packer& p, const std::optional<T>& o);
template <class T>
inline void unpack(Unpacker& u, std::optional<T>& o);

template <class T>
inline void pack(Packer& p, const std::vector<T>& v) {
    p.put<uint32_t>(static_cast<uint32_t>(v.size()));
    if constexpr (is_long<T>) {
        p.align(8);   // widened, one at a time
        for (const T& e : v)
            pack(p, e);
    } else if constexpr (bulk<T>::value) {
        p.align(scalar_size<T>());
        if constexpr (std::is_enum_v<T>) {
            for (const T& e : v)
                p.put<int32_t>(static_cast<int32_t>(e));
        } else {
            p.raw(v.data(), v.size() * sizeof(T));
        }
    } else if constexpr (is_wrapped<T>::value) {
        p.align(4);
        for (const T& e : v)
            p.put<float>(e.to_float());
    } else if constexpr (std::is_same_v<T, bool>) {
        for (bool e : v)
            p.put<uint8_t>(e ? 1 : 0);
    } else {
        for (const T& e : v)
            pack(p, e);
    }
}

template <class T>
inline void unpack(Unpacker& u, std::vector<T>& v) {
    if constexpr (is_long<T>) {
        const uint32_t c = u.count(0);
        u.align(8);
        if (u.failed || c > (u.n - u.i) / 8) {
            u.failed = true;
            v.clear();
            return;
        }
        v.resize(c);
        for (T& e : v)
            unpack(u, e);
    } else if constexpr (bulk<T>::value) {
        const size_t each = std::is_enum_v<T> ? 4 : sizeof(T);
        const uint32_t c = u.count(0);
        u.align(scalar_size<T>());
        if (u.failed || c > (u.n - u.i) / each) {
            u.failed = true;
            v.clear();
            return;
        }
        v.resize(c);
        if constexpr (std::is_enum_v<T>) {
            for (T& e : v)
                e = static_cast<T>(u.get<int32_t>());
        } else {
            u.raw(v.data(), c * sizeof(T));
        }
    } else if constexpr (is_wrapped<T>::value) {
        const uint32_t c = u.count(0);
        u.align(4);
        if (u.failed || c > (u.n - u.i) / 4) {
            u.failed = true;
            v.clear();
            return;
        }
        v.resize(c);
        for (T& e : v)
            e = T::from_float(u.get<float>());
    } else if constexpr (std::is_same_v<T, bool>) {
        const uint32_t c = u.count(1);
        v.assign(c, false);
        for (uint32_t k = 0; k < c; ++k)
            v[k] = u.get<uint8_t>() != 0;
    } else {
        // At least one byte per element: a bound for a corrupt count.
        const uint32_t c = u.count(1);
        v.clear();
        v.resize(c);
        for (T& e : v)
            unpack(u, e);
    }
}

template <class T, size_t N>
inline void pack(Packer& p, const std::array<T, N>& a) {
    for (const T& e : a)
        pack(p, e);
}
template <class T, size_t N>
inline void unpack(Unpacker& u, std::array<T, N>& a) {
    for (T& e : a)
        unpack(u, e);
}

template <class T>
inline void pack(Packer& p, const std::optional<T>& o) {
    p.put<uint8_t>(o ? 1 : 0);
    if (o)
        pack(p, *o);
}
template <class T>
inline void unpack(Unpacker& u, std::optional<T>& o) {
    if (u.get<uint8_t>()) {
        o.emplace();
        unpack(u, *o);
    } else {
        o.reset();
    }
}

// ── to and from JS ──────────────────────────────────────────────────────

// A vector of numbers, math values or number arrays as a JS-owned typed
// array of its scalars (Float32Array for a Vector3f list, three per value).
template <class T, class = void>
struct scalar_of {
    using type = T;   // a number
};
template <class T>
struct scalar_of<T, std::enable_if_t<is_math<T>::value>> {
    using type = float;
};
template <class T, size_t N>
struct scalar_of<std::array<T, N>> {
    using type = T;
};

template <class T>
    requires(bulk<T>::value && !std::is_enum_v<T>)
inline emscripten::val to_typed(const std::vector<T>& v) {
    using S = typename scalar_of<T>::type;
    const size_t per = sizeof(T) / sizeof(S);
    return emscripten::val(emscripten::typed_memory_view(v.size() * per,
                                                         reinterpret_cast<const S*>(v.data())))
        .call<emscripten::val>("slice");
}

// The packed bytes, decoded by the module's `_wlDecode` (wire.js).
inline emscripten::val to_js(const char* tag, const Packer& p) {
    using emscripten::val;
    val bytes = val(emscripten::typed_memory_view(p.b.size(), p.b.data())).call<val>("slice");
    return val::module_property("_wlDecode")(val(tag), bytes);
}

template <class T>
inline emscripten::val to_js(const char* tag, const T& value) {
    Packer p;
    pack(p, value);
    return to_js(tag, p);
}

// `value` encoded by the module's `_wlEncode`, unpacked into `out`. False
// when the encoding did not fit `out`'s type.
template <class T>
inline bool from_js(const char* tag, const emscripten::val& value, T& out) {
    using emscripten::val;
    val bytes = val::module_property("_wlEncode")(val(tag), value);
    const size_t n = bytes["length"].as<size_t>();
    std::vector<uint8_t> buf(n);
    if (n)
        val(emscripten::typed_memory_view(n, buf.data())).call<void>("set", bytes);
    Unpacker u{buf.data(), buf.size()};
    unpack(u, out);
    return !u.failed && u.i == u.n;
}

template <class T>
inline T from_js(const char* tag, const emscripten::val& value) {
    T out{};
    from_js(tag, value, out);
    return out;
}

} // namespace wl
