# SPDX-License-Identifier: BSD-3-Clause
"""NumPy fields of data classes.

A data class is a Python value (`bindings/python/py_wire.h`): a vector of
numbers, enums, float types, math values or number arrays is a NumPy array
the value owns, (N,) or (N, k); a vector of bytes is `bytes`. Changing the
array changes the value, and the next call into the library takes it.

Pre-requisite: build the extension with `scripts\\build-python.ps1`.
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'packages' / 'python'))

import numpy as np
import pytest
import whiteout as w


# ── Scalar vectors ────────────────────────────────────────────────────────

def test_byte_vector_is_bytes():
    geo = w.mdx.Geoset()
    assert geo.vertex_groups == b''
    geo.vertex_groups = bytes([7, 11, 255])
    assert w._echo(geo).vertex_groups == b'\x07\x0b\xff'
    # Any buffer of bytes, or a list of ints, is accepted.
    geo.vertex_groups = bytearray([1, 2])
    assert w._echo(geo).vertex_groups == b'\x01\x02'
    geo.vertex_groups = np.array([3, 4], dtype=np.uint8)
    assert w._echo(geo).vertex_groups == b'\x03\x04'
    geo.vertex_groups = [5, 6]
    assert w._echo(geo).vertex_groups == b'\x05\x06'


def test_u32_vector_dtype():
    geo = w.mdx.Geoset()
    geo.face_type_groups = [4, 4]
    back = w._echo(geo).face_type_groups
    assert back.dtype == np.uint32
    assert back.shape == (2,)
    np.testing.assert_array_equal(back, [4, 4])


def test_array_changed_in_place_reaches_cpp():
    tr = w.mdx.TrackF32()
    tr.keys = np.array([1.0, 2.0, 3.0], dtype=np.float32)
    tr.keys[1] = 99.0   # the value owns the array
    assert w._echo(tr).keys[1] == 99.0


def test_arrays_are_copies():
    tr = w.mdx.TrackF32(keys=np.array([1.0], dtype=np.float32))
    back = w._echo(tr)
    back.keys[0] = 5.0
    assert tr.keys[0] == 1.0


def test_other_dtypes_convert():
    tr = w.mdx.TrackF32(keys=np.array([0.5, 1.5], dtype=np.float64))
    back = w._echo(tr).keys
    assert back.dtype == np.float32
    np.testing.assert_array_equal(back, [0.5, 1.5])


# ── Math-struct vectors ───────────────────────────────────────────────────

def test_vector3f_vector_shape_and_dtype():
    model = w.mdx.Model(pivot_points=[[1, 2, 3], [4, 5, 6], [7, 8, 9]])
    arr = w._echo(model).pivot_points
    assert arr.dtype == np.float32
    assert arr.shape == (3, 3)
    np.testing.assert_array_equal(arr, [[1, 2, 3], [4, 5, 6], [7, 8, 9]])


def test_a_list_of_math_values_is_accepted():
    model = w.mdx.Model(pivot_points=[w.Vector3f(x=1, y=2, z=3), w.Vector3f(x=4, y=5, z=6)])
    np.testing.assert_array_equal(w._echo(model).pivot_points, [[1, 2, 3], [4, 5, 6]])


def test_vector4f_and_quaternion_shapes():
    geo = w.mdx.Geoset(tangents=np.array([[1, 0, 0, 1], [0, 1, 0, -1]], dtype=np.float32))
    assert w._echo(geo).tangents.shape == (2, 4)
    tr = w.mdx.TrackQuaternion(keys=[[0, 0, 0, 1], [1, 0, 0, 0]])
    keys = w._echo(tr).keys
    assert keys.shape == (2, 4)
    np.testing.assert_array_almost_equal(keys[0], [0, 0, 0, 1])


def test_growing_an_array_is_an_assignment():
    model = w.mdx.Model()
    model.pivot_points = np.vstack([model.pivot_points, [[1, 2, 3]]])
    model.pivot_points = np.vstack([model.pivot_points, [[4, 5, 6]]])
    np.testing.assert_array_equal(w._echo(model).pivot_points, [[1, 2, 3], [4, 5, 6]])


# ── Errors name the field ─────────────────────────────────────────────────

def test_wrong_shape_names_the_field():
    model = w.mdx.Model(pivot_points=np.zeros((2, 4), dtype=np.float32))
    with pytest.raises(ValueError, match=r'Model\.pivot_points: expected an array of shape'):
        w._echo(model)


def test_wrong_type_names_the_path():
    model = w.mdx.Model(bones=[w.mdx.Bone(), w.mdx.Bone()])
    model.bones[1].node.name = 5
    with pytest.raises(TypeError, match=r'Model\.bones\[1\]\.node\.name: expected str, got int'):
        w._echo(model)


def test_out_of_range_integer():
    geo = w.mdx.Geoset(material_id=-1)
    with pytest.raises(OverflowError, match=r'Geoset\.material_id'):
        w._echo(geo)
