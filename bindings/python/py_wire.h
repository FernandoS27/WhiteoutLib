// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file py_wire.h
 * @brief Data classes cross to Python as Python values.
 *
 * A data class is a plain Python class with `__slots__` (base `Data`, made
 * at import by `define`). The generated `<module>_data.cpp` fills one from
 * the C++ value and reads it back, and a pybind11 type caster per class
 * (`WL_PY_DATA`) does that wherever a binding takes or gives one. Nothing
 * is shared with C++ after a call: a write to a value is never lost and an
 * element held from a list never dangles.
 *
 * Per C++ type:
 * - numbers: int or float; `bool`: bool; enums: their bound enum (an int is
 *   accepted); the one-integer float types (f16, unorm, snorm, fixed_point):
 *   float;
 * - `std::string`: str, ending at its first NUL; bytes that are not UTF-8
 *   cross as surrogate escapes, so they come back unchanged;
 * - Vector2f/3f/4f, Quaternion, Matrix44f: the bound math classes (a
 *   sequence of their floats is accepted);
 * - `std::vector` of bytes: bytes; of numbers, enums, the float types, math
 *   values, arrays of numbers or `row` classes (ColorBGRA): a NumPy array,
 *   (N,) or (N, k), (N, 4, 4) of matrices; of anything else: a list;
 * - `std::array<T, N>`: a list of N; `std::optional<T>`: T or None.
 *
 * A value Python hands in that does not fit raises TypeError (ValueError or
 * OverflowError for a wrong count or range) naming the field:
 * `Model.bones[2].name: expected str, got int`.
 */

#include <pybind11/eval.h>
#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>

#include <structmember.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace wl_py {

namespace py = pybind11;

// ── errors ──────────────────────────────────────────────────────────────

// A value that does not fit. `where` grows as it unwinds to the call.
struct Error : std::exception {
    PyObject* kind;
    std::string where;
    std::string message;

    Error(PyObject* k, std::string m) : kind(k), message(std::move(m)) {}
    const char* what() const noexcept override { return message.c_str(); }

    static Error type(const char* expected, PyObject* got) {
        return Error(PyExc_TypeError,
                     std::string("expected ") + expected + ", got " + Py_TYPE(got)->tp_name);
    }
    // Prepends a class or field (`name`) or an index (`[3]`) to the path.
    void at(const std::string& step) {
        where = step + (!where.empty() && where[0] != '[' ? "." : "") + where;
    }
};

inline py::object steal(PyObject* o) {
    if (!o)
        throw py::error_already_set();
    return py::reinterpret_steal<py::object>(o);
}

// ── data classes ────────────────────────────────────────────────────────

// One data class's Python type, and where its fields sit in an instance:
// slots are read and written at their offsets, not looked up by name.
struct DataClass {
    const char* name = "";
    PyTypeObject* type = nullptr;
    std::vector<Py_ssize_t> offsets;
    std::vector<const char*> fields;
    void (*init)(PyObject*) = nullptr;          // every field to the C++ default
    py::object (*echo)(PyObject*) = nullptr;    // into C++ and back (the tests)

    bool holds(PyObject* o) const { return type && PyObject_TypeCheck(o, type); }

    py::object make() const { return steal(type->tp_alloc(type, 0)); }

    PyObject*& slot(PyObject* o, size_t k) const {
        return *reinterpret_cast<PyObject**>(reinterpret_cast<char*>(o) + offsets[k]);
    }
    void put(PyObject* o, size_t k, py::object v) const {
        PyObject* old = slot(o, k);
        slot(o, k) = v.release().ptr();
        Py_XDECREF(old);
    }
    PyObject* get(PyObject* o, size_t k) const {
        PyObject* v = slot(o, k);
        if (!v)
            throw Error(PyExc_AttributeError, "is not set");
        return v;
    }
};

// Specialised for each data class by the generated `<module>_data.h`.
template <class T>
struct data {
    static constexpr bool enabled = false;
};

inline std::unordered_map<PyTypeObject*, const DataClass*>& registry() {
    static auto* r = new std::unordered_map<PyTypeObject*, const DataClass*>();
    return *r;
}

// The data class `o` is an instance of, or of a subclass of; null if none.
inline const DataClass* class_of(PyObject* o) {
    for (PyTypeObject* t = Py_TYPE(o); t; t = t->tp_base) {
        auto it = registry().find(t);
        if (it != registry().end())
            return it->second;
    }
    return nullptr;
}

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

template <class T>
struct is_vector : std::false_type {};
template <class T, class A>
struct is_vector<std::vector<T, A>> : std::true_type {};
template <class T>
struct is_array : std::false_type {};
template <class T, size_t N>
struct is_array<std::array<T, N>> : std::true_type {};
template <class T>
struct is_optional : std::false_type {};
template <class T>
struct is_optional<std::optional<T>> : std::true_type {};

// A vector of these is one NumPy array: the scalar it is made of, and how
// many of them one element holds.
template <class T, class = void>
struct bulk {
    static constexpr bool value = false;
};
template <class T>
struct bulk<T, std::enable_if_t<is_number<T>>> {
    static constexpr bool value = true;
    using scalar = T;
    static constexpr size_t per = 1;
};
template <class T>
struct bulk<T, std::enable_if_t<std::is_enum_v<T>>> {
    static constexpr bool value = true;
    using scalar = std::underlying_type_t<T>;
    static constexpr size_t per = 1;
};
template <class T>
struct bulk<T, std::enable_if_t<is_wrapped<T>::value>> {
    static constexpr bool value = true;
    using scalar = float;
    static constexpr size_t per = 1;
};
template <class T>
struct bulk<T, std::enable_if_t<is_math<T>::value>> {
    static constexpr bool value = true;
    using scalar = float;
    static constexpr size_t per = sizeof(T) / sizeof(float);
};
template <class T, size_t N>
struct bulk<std::array<T, N>, std::enable_if_t<is_number<T>>> {
    static constexpr bool value = true;
    using scalar = T;
    static constexpr size_t per = N;
};

// A data class whose vector is an array of rows, as a math type's is (M3
// `ColorBGRA`: four bytes). Specialised by the generated headers.
template <class T>
struct row {
    static constexpr bool value = false;
};
template <class T>
struct bulk<T, std::enable_if_t<row<T>::value>> {
    static constexpr bool value = true;
    using scalar = typename row<T>::scalar;
    static constexpr size_t per = row<T>::per;
};

// ── to Python ───────────────────────────────────────────────────────────

template <class T>
py::object to_py(const T& v);

inline py::object to_py(const std::string& s) {
    const size_t n = std::min(s.size(), std::strlen(s.c_str()));   // to the first NUL
    return steal(PyUnicode_DecodeUTF8(s.data(), static_cast<Py_ssize_t>(n), "surrogateescape"));
}

template <class T>
py::object vector_to_py(const std::vector<T>& v) {
    const size_t n = v.size();
    if constexpr (std::is_same_v<T, whiteout::u8>) {
        return steal(PyBytes_FromStringAndSize(reinterpret_cast<const char*>(v.data()),
                                               static_cast<Py_ssize_t>(n)));
    } else if constexpr (bulk<T>::value) {
        using S = typename bulk<T>::scalar;
        constexpr size_t per = bulk<T>::per;
        constexpr bool matrix = std::is_same_v<T, whiteout::Matrix44f>;
        const Py_intptr_t dims[3] = {static_cast<Py_intptr_t>(n), matrix ? 4 : Py_intptr_t(per), 4};
        const int nd = matrix ? 3 : (per > 1 || is_array<T>::value) ? 2 : 1;
        // Straight to NumPy: one of these per vector, so no shape vectors.
        auto& api = py::detail::npy_api::get();
        py::object a = steal(api.PyArray_NewFromDescr_(api.PyArray_Type_,
                                                       py::dtype::of<S>().release().ptr(), nd,
                                                       dims, nullptr, nullptr, 0, nullptr));
        S* out = reinterpret_cast<S*>(py::detail::array_proxy(a.ptr())->data);
        if constexpr (std::is_enum_v<T>) {
            for (size_t i = 0; i < n; ++i)
                out[i] = static_cast<S>(v[i]);
        } else if constexpr (is_wrapped<T>::value) {
            for (size_t i = 0; i < n; ++i)
                out[i] = v[i].to_float();
        } else if (n) {
            std::memcpy(out, v.data(), n * sizeof(T));
        }
        return a;
    } else {
        py::object l = steal(PyList_New(static_cast<Py_ssize_t>(n)));
        for (size_t i = 0; i < n; ++i) {
            if constexpr (std::is_same_v<T, bool>)
                PyList_SET_ITEM(l.ptr(), i, py::bool_(v[i]).release().ptr());
            else
                PyList_SET_ITEM(l.ptr(), i, to_py(v[i]).release().ptr());
        }
        return l;
    }
}

template <class T>
py::object to_py(const T& v) {
    if constexpr (std::is_same_v<T, bool>) {
        return py::bool_(v);
    } else if constexpr (std::is_integral_v<T>) {
        if constexpr (std::is_signed_v<T>)
            return steal(PyLong_FromLongLong(static_cast<long long>(v)));
        else
            return steal(PyLong_FromUnsignedLongLong(static_cast<unsigned long long>(v)));
    } else if constexpr (std::is_floating_point_v<T>) {
        return steal(PyFloat_FromDouble(static_cast<double>(v)));
    } else if constexpr (std::is_enum_v<T>) {
        return py::cast(v);
    } else if constexpr (is_wrapped<T>::value) {
        return steal(PyFloat_FromDouble(static_cast<double>(v.to_float())));
    } else if constexpr (is_math<T>::value) {
        return py::cast(v, py::return_value_policy::copy);
    } else if constexpr (std::is_same_v<T, std::string>) {
        return to_py(static_cast<const std::string&>(v));
    } else if constexpr (is_vector<T>::value) {
        return vector_to_py(v);
    } else if constexpr (is_array<T>::value) {
        py::object l = steal(PyList_New(static_cast<Py_ssize_t>(v.size())));
        for (size_t i = 0; i < v.size(); ++i)
            PyList_SET_ITEM(l.ptr(), i, to_py(v[i]).release().ptr());
        return l;
    } else if constexpr (is_optional<T>::value) {
        return v ? to_py(*v) : py::none();
    } else {
        static_assert(data<T>::enabled, "no Python form for this type");
        py::object o = data<T>::cls.make();
        data<T>::to(o.ptr(), v);
        return o;
    }
}

// ── from Python ─────────────────────────────────────────────────────────

template <class T>
void from_py(PyObject* o, T& out);

template <class T>
void item_from_py(PyObject* o, T& out, size_t i) {
    try {
        from_py(o, out);
    } catch (Error& e) {
        e.at("[" + std::to_string(i) + "]");
        throw;
    }
}

// The field `k` of the data instance `o` into `out`.
template <class T>
void get(const DataClass& c, PyObject* o, size_t k, T& out) {
    try {
        from_py(c.get(o, k), out);
    } catch (Error& e) {
        e.at(c.fields[k]);
        throw;
    }
}

template <class T>
void integer_from_py(PyObject* o, T& out) {
    if (PyFloat_Check(o) || !PyIndex_Check(o))
        throw Error::type("int", o);
    py::object i = steal(PyNumber_Index(o));
    int overflow = 0;
    const long long s = PyLong_AsLongLongAndOverflow(i.ptr(), &overflow);
    if (s == -1 && PyErr_Occurred())
        throw py::error_already_set();
    const auto range = [&] {
        return Error(PyExc_OverflowError,
                     py::repr(i).cast<std::string>() + " is out of range for " +
                         (std::is_signed_v<T> ? "a signed " : "an unsigned ") +
                         std::to_string(sizeof(T) * 8) + "-bit integer");
    };
    if constexpr (std::is_signed_v<T>) {
        if (overflow || s < static_cast<long long>(std::numeric_limits<T>::min()) ||
            s > static_cast<long long>(std::numeric_limits<T>::max()))
            throw range();
        out = static_cast<T>(s);
    } else {
        if (overflow < 0 || (!overflow && s < 0))
            throw range();
        unsigned long long u = static_cast<unsigned long long>(s);
        if (overflow) {
            u = PyLong_AsUnsignedLongLong(i.ptr());
            if (u == static_cast<unsigned long long>(-1) && PyErr_Occurred()) {
                PyErr_Clear();
                throw range();
            }
        }
        if (u > static_cast<unsigned long long>(std::numeric_limits<T>::max()))
            throw range();
        out = static_cast<T>(u);
    }
}

inline void from_py(PyObject* o, std::string& out) {
    Py_ssize_t n = 0;
    const char* s = nullptr;
    py::object encoded;
    if (PyUnicode_Check(o)) {
        s = PyUnicode_AsUTF8AndSize(o, &n);
        if (!s) {   // surrogate escapes: the bytes they stand for
            PyErr_Clear();
            encoded = steal(PyUnicode_AsEncodedString(o, "utf-8", "surrogateescape"));
            s = PyBytes_AS_STRING(encoded.ptr());
            n = PyBytes_GET_SIZE(encoded.ptr());
        }
    } else if (PyBytes_Check(o)) {
        s = PyBytes_AS_STRING(o);
        n = PyBytes_GET_SIZE(o);
    } else {
        throw Error::type("str", o);
    }
    out.assign(s, std::min(static_cast<size_t>(n), std::strlen(s)));   // to the first NUL
}

// A sequence (not a str or bytes) as a list Python owns while we read it.
inline py::object as_list(PyObject* o, const char* expected) {
    PyObject* l = PyUnicode_Check(o) || PyBytes_Check(o) ? nullptr : PySequence_Fast(o, expected);
    if (!l) {
        PyErr_Clear();
        throw Error::type(expected, o);
    }
    return py::reinterpret_steal<py::object>(l);
}

template <class T>
void math_from_py(PyObject* o, T& out) {
    py::detail::make_caster<T> c;
    if (c.load(o, false)) {
        out = py::detail::cast_op<T&>(c);
        return;
    }
    constexpr size_t floats = sizeof(T) / sizeof(float);
    float f[floats] = {};
    if constexpr (std::is_same_v<T, whiteout::Matrix44f>) {
        py::object rows = as_list(o, "Matrix44f or 4 rows of 4 numbers");
        if (PySequence_Fast_GET_SIZE(rows.ptr()) != 4)
            throw Error(PyExc_ValueError, "expected 4 rows");
        for (size_t r = 0; r < 4; ++r) {
            py::object row = as_list(PySequence_Fast_GET_ITEM(rows.ptr(), r), "a row of 4 numbers");
            if (PySequence_Fast_GET_SIZE(row.ptr()) != 4)
                throw Error(PyExc_ValueError, "expected 4 numbers in each row");
            for (size_t k = 0; k < 4; ++k)
                item_from_py(PySequence_Fast_GET_ITEM(row.ptr(), k), f[r * 4 + k], r * 4 + k);
        }
    } else {
        py::object l = as_list(o, "a math value or a sequence of its numbers");
        if (static_cast<size_t>(PySequence_Fast_GET_SIZE(l.ptr())) != floats)
            throw Error(PyExc_ValueError, "expected " + std::to_string(floats) + " numbers");
        for (size_t k = 0; k < floats; ++k)
            item_from_py(PySequence_Fast_GET_ITEM(l.ptr(), k), f[k], k);
    }
    std::memcpy(static_cast<void*>(&out), f, sizeof f);
}

template <class T>
void vector_from_py(PyObject* o, std::vector<T>& out) {
    if constexpr (std::is_same_v<T, whiteout::u8>) {
        if (PyBytes_Check(o)) {
            const auto* p = reinterpret_cast<const whiteout::u8*>(PyBytes_AS_STRING(o));
            out.assign(p, p + PyBytes_GET_SIZE(o));
            return;
        }
        if (PyByteArray_Check(o)) {
            const auto* p = reinterpret_cast<const whiteout::u8*>(PyByteArray_AS_STRING(o));
            out.assign(p, p + PyByteArray_GET_SIZE(o));
            return;
        }
    }
    if constexpr (bulk<T>::value) {
        using S = typename bulk<T>::scalar;
        constexpr size_t per = bulk<T>::per;
        if (!PyUnicode_Check(o)) {
            auto a = py::array_t<S, py::array::c_style | py::array::forcecast>::ensure(o);
            if (a) {
                const size_t size = static_cast<size_t>(a.size());
                const bool fits = per == 1 ? a.ndim() == 1
                                           : (a.ndim() == 1 && size % per == 0) ||
                                                 (a.ndim() == 2 && a.shape(1) == static_cast<py::ssize_t>(per)) ||
                                                 (a.ndim() == 3 && per == 16 && a.shape(1) == 4 && a.shape(2) == 4);
                if (!fits)
                    throw Error(PyExc_ValueError,
                                "expected an array of shape (N,)" +
                                    (per == 1 ? std::string() : " or (N, " + std::to_string(per) + ")"));
                const S* in = a.data();
                out.resize(size / per);
                if constexpr (std::is_enum_v<T>) {
                    for (size_t i = 0; i < out.size(); ++i)
                        out[i] = static_cast<T>(in[i]);
                } else if constexpr (is_wrapped<T>::value) {
                    for (size_t i = 0; i < out.size(); ++i)
                        out[i] = T::from_float(in[i]);
                } else if (size) {
                    std::memcpy(static_cast<void*>(out.data()), in, size * sizeof(S));
                }
                return;
            }
        }
        // A list of math objects, which NumPy cannot read as numbers.
    }
    py::object l = as_list(o, "a list");
    const size_t n = static_cast<size_t>(PySequence_Fast_GET_SIZE(l.ptr()));
    out.clear();
    out.resize(n);
    for (size_t i = 0; i < n; ++i) {
        if constexpr (std::is_same_v<T, bool>) {
            bool b = false;
            item_from_py(PySequence_Fast_GET_ITEM(l.ptr(), i), b, i);
            out[i] = b;
        } else {
            item_from_py(PySequence_Fast_GET_ITEM(l.ptr(), i), out[i], i);
        }
    }
}

template <class T>
void from_py(PyObject* o, T& out) {
    if constexpr (std::is_same_v<T, bool>) {
        if (!PyBool_Check(o) && !PyNumber_Check(o))
            throw Error::type("bool", o);
        const int r = PyObject_IsTrue(o);
        if (r < 0)
            throw py::error_already_set();
        out = r != 0;
    } else if constexpr (std::is_integral_v<T>) {
        integer_from_py(o, out);
    } else if constexpr (std::is_floating_point_v<T>) {
        const double d = PyFloat_AsDouble(o);
        if (d == -1.0 && PyErr_Occurred()) {
            PyErr_Clear();
            throw Error::type("float", o);
        }
        out = static_cast<T>(d);
    } else if constexpr (std::is_enum_v<T>) {
        if (PyLong_Check(o)) {   // an int, or an IntFlag member
            std::underlying_type_t<T> u{};
            integer_from_py(o, u);
            out = static_cast<T>(u);
            return;
        }
        py::detail::make_caster<T> c;
        if (!c.load(o, true))
            throw Error::type("an enum value or int", o);
        out = py::detail::cast_op<T>(c);
    } else if constexpr (is_wrapped<T>::value) {
        float f = 0;
        from_py(o, f);
        out = T::from_float(f);
    } else if constexpr (is_math<T>::value) {
        math_from_py(o, out);
    } else if constexpr (std::is_same_v<T, std::string>) {
        from_py(o, static_cast<std::string&>(out));
    } else if constexpr (is_vector<T>::value) {
        vector_from_py(o, out);
    } else if constexpr (is_array<T>::value) {
        py::object l = as_list(o, "a list");
        const size_t n = static_cast<size_t>(PySequence_Fast_GET_SIZE(l.ptr()));
        if (n != out.size())
            throw Error(PyExc_ValueError, "expected " + std::to_string(out.size()) +
                                              " values, got " + std::to_string(n));
        for (size_t i = 0; i < n; ++i)
            item_from_py(PySequence_Fast_GET_ITEM(l.ptr(), i), out[i], i);
    } else if constexpr (is_optional<T>::value) {
        if (o == Py_None) {
            out.reset();
        } else {
            out.emplace();
            from_py(o, *out);
        }
    } else {
        static_assert(data<T>::enabled, "no Python form for this type");
        if (!data<T>::cls.holds(o))
            throw Error::type(data<T>::cls.name, o);
        data<T>::from(o, out);
    }
}

// ── entry points ────────────────────────────────────────────────────────

// A data value read from Python; the error names the class first.
template <class T>
T load(py::handle h) {
    T out{};
    try {
        from_py(h.ptr(), out);
    } catch (Error& e) {
        e.at(data<T>::cls.name);
        throw;
    }
    return out;
}

// `x` written over the fields of the Python value `h` (a method that
// changes its value).
template <class T>
void store(py::handle h, const T& x) {
    data<T>::to(h.ptr(), x);
}

struct FieldDoc {
    const char* name;
    const char* doc;
};

inline PyObject*& base_class() {
    static PyObject* base = nullptr;   // owned for the life of the process
    return base;
}

// Makes the Python class of `T` in `m`.
template <class T>
void define(py::module_& m, const char* name, const char* doc, std::initializer_list<FieldDoc> fields) {
    DataClass& c = data<T>::cls;
    py::dict slots;
    py::list names;
    for (const FieldDoc& f : fields) {
        slots[f.name] = f.doc ? py::object(py::str(f.doc)) : py::object(py::none());
        names.append(f.name);
    }
    py::dict ns;
    ns["__slots__"] = slots;
    ns["__doc__"] = doc ? py::object(py::str(doc)) : py::object(py::none());
    ns["__module__"] = m.attr("__name__");
    ns["__qualname__"] = name;
    ns["_fields"] = py::tuple(names);
    ns["__match_args__"] = py::tuple(names);
    py::object type = py::reinterpret_borrow<py::object>(reinterpret_cast<PyObject*>(&PyType_Type))(
        name, py::make_tuple(py::handle(base_class())), ns);
    c.name = name;
    c.type = reinterpret_cast<PyTypeObject*>(type.inc_ref().ptr());
    c.offsets.clear();
    c.fields.clear();
    for (const FieldDoc& f : fields) {
        py::object descr = type.attr(f.name);
        if (Py_TYPE(descr.ptr()) != &PyMemberDescr_Type)
            throw py::type_error(std::string(name) + "." + f.name + " is not a slot");
        const PyMemberDef* member = reinterpret_cast<PyMemberDescrObject*>(descr.ptr())->d_member;
        if (member->type != T_OBJECT_EX)
            throw py::type_error(std::string(name) + "." + f.name + " is not an object slot");
        c.offsets.push_back(member->offset);
        c.fields.push_back(f.name);
    }
    c.init = [](PyObject* o) { data<T>::to(o, T{}); };
    c.echo = [](PyObject* o) { return to_py(load<T>(o)); };
    registry()[c.type] = &c;
    m.attr(name) = type;
}

// Methods of a data class: each call reads the value into C++ (and writes it
// back for one that changes it).
struct methods {
    py::object cls;

    template <class F, class... Extra>
    methods& def(const char* name, F&& f, const Extra&... extra) {
        py::cpp_function fn(std::forward<F>(f), py::name(name), py::is_method(cls),
                            py::sibling(py::getattr(cls, name, py::none())), extra...);
        py::setattr(cls, name, fn);
        return *this;
    }
};

// What every data class shares. `_init` fills a new instance with the C++
// defaults; the rest compares, prints and copies by field.
inline constexpr const char* kPrelude = R"py(
import sys as _sys


class Data:
    """A value the library reads or writes: its fields, copied into C++ and
    back on each call, so nothing in it is shared with the library.

    Construct with keywords (`Bone(name="Root")`); a field not named keeps
    the library's default."""

    __slots__ = ()
    __hash__ = None
    _fields = ()

    def __init__(self, **fields):
        _init(self)
        for name, value in fields.items():
            setattr(self, name, value)

    def __eq__(self, other):
        if type(other) is not type(self):
            return NotImplemented
        return all(_same(getattr(self, k), getattr(other, k)) for k in self._fields)

    def __repr__(self):
        inner = ", ".join(f"{k}={getattr(self, k)!r}" for k in self._fields)
        return f"{type(self).__qualname__}({inner})"

    def __copy__(self):
        new = object.__new__(type(self))
        for k in self._fields:
            setattr(new, k, getattr(self, k))
        return new

    def __deepcopy__(self, memo):
        from copy import deepcopy
        new = object.__new__(type(self))
        memo[id(self)] = new
        for k in self._fields:
            setattr(new, k, deepcopy(getattr(self, k), memo))
        return new


def _same(a, b):
    np = _sys.modules.get("numpy")
    if np is not None and (isinstance(a, np.ndarray) or isinstance(b, np.ndarray)):
        return bool(np.array_equal(a, b))
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(_same(x, y) for x, y in zip(a, b))
    return bool(a == b)
)py";

// Why the last failing call on this thread failed, from the `std::string*
// error` its overload filled (`BindMethod.error_param`). The package layer
// takes it when it raises (whiteout/__init__.py).
inline std::string& reason() {
    static thread_local std::string text;
    return text;
}

inline void set_reason(std::string text) {
    reason() = std::move(text);
}

// Before any module defines a data class: `Data`, the error translation,
// `_echo` (into C++ and back, for the round-trip tests) and `_take_reason`.
inline void install(py::module_& root) {
    py::register_exception_translator([](std::exception_ptr p) {
        try {
            if (p)
                std::rethrow_exception(p);
        } catch (const Error& e) {
            const std::string text = e.where.empty() ? e.message : e.where + ": " + e.message;
            PyErr_SetString(e.kind, text.c_str());
        }
    });
    py::dict scope;
    scope["__builtins__"] = py::handle(PyEval_GetBuiltins());
    scope["__name__"] = root.attr("__name__");
    scope["_init"] = py::cpp_function([](py::handle self) {
        const DataClass* c = class_of(self.ptr());
        if (!c)
            throw py::type_error("not a data class");
        c->init(self.ptr());
    });
    py::exec(kPrelude, scope);
    base_class() = py::object(scope["Data"]).release().ptr();
    root.attr("Data") = scope["Data"];
    root.def(
        "_echo",
        [](py::handle value) {
            const DataClass* c = class_of(value.ptr());
            if (!c)
                throw py::type_error("not a data class");
            return c->echo(value.ptr());
        },
        py::arg("value"), "A data value read into C++ and written back: the round-trip tests.");
    root.def(
        "_take_reason", [] { return std::exchange(reason(), std::string()); },
        "The reason the last failing call on this thread gave, cleared.");
}

} // namespace wl_py

// The pybind11 caster of a data class: any binding that takes or gives one
// converts it whole.
#define WL_PY_DATA(NAME, ...)                                                                \
    namespace pybind11::detail {                                                             \
    template <>                                                                              \
    struct type_caster<__VA_ARGS__> {                                                        \
        PYBIND11_TYPE_CASTER(__VA_ARGS__, const_name(NAME));                                 \
        bool load(handle src, bool) {                                                        \
            if (!::wl_py::data<__VA_ARGS__>::cls.holds(src.ptr()))                           \
                return false;                                                                \
            value = ::wl_py::load<__VA_ARGS__>(src);                                         \
            return true;                                                                     \
        }                                                                                    \
        static handle cast(const __VA_ARGS__& v, return_value_policy, handle) {              \
            return ::wl_py::to_py(v).release();                                              \
        }                                                                                    \
    };                                                                                       \
    }
