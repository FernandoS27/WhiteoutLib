# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
"""Members no binding could reach before WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md
P4: Matrix44f, M3 vertices, the AnimBlock slots, the scalar wrappers (f16,
unorm16, fixed_point), vectors of arrays, optional fields."""

from __future__ import annotations

import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'packages' / 'python'))

import numpy as np  # noqa: E402
import whiteout as w  # noqa: E402


def test_matrix_indexes_rows_and_columns():
    m = w.Matrix44f.identity()
    assert m[0, 0] == 1.0 and m[0, 1] == 0.0
    m[0, 3] = 5.0                       # row 0, column 3
    assert m.to_list()[0] == [1.0, 0.0, 0.0, 5.0]
    assert np.asarray(m)[0, 3] == 5.0   # a 4x4 float32 view, row-major
    assert w.Matrix44f([[1, 2, 3, 4]] * 4)[3, 2] == 3.0


def test_matrix_field_round_trips():
    e = w.m3.Event()
    e.transform = w.Matrix44f([[float(r * 4 + c) for c in range(4)] for r in range(4)])
    assert e.transform[2, 1] == 9.0
    assert e.transform == w.Matrix44f([[float(r * 4 + c) for c in range(4)] for r in range(4)])


def test_m3_vertices_decode():
    vb = w.m3.VertexBuffer()
    vb.flags = w.m3.VertexFormatFlag.UV1
    # One vertex: position, then the rest of a 32-byte UV1 vertex.
    vb.data = struct.pack('<3f', 1.0, 2.0, 3.0) + bytes(20)
    vb.initialize()
    assert vb.vertex_count() == 1
    assert vb.get_positions().tolist() == [[1.0, 2.0, 3.0]]
    assert vb.get_bone_indices().tolist() == [[0, 0, 0, 0]]


def test_anim_block_slots_are_bound():
    stc = w.m3.SubTrackContainer()
    block = w.m3.AnimBlockVector3f(timestamps=[33])
    stc.sd3v.append(block)
    assert w._echo(stc).sd3v[0].timestamps[0] == 33


def test_named_deprecated_struct():
    s = w.m3.Sequence()
    s.deprecated.unknown = 7
    assert s.deprecated.unknown == 7


def test_f16_reads_as_float_and_round_trips():
    light = w.m2.DetailedLightData()
    light.scale = 0.5
    assert w._echo(light).scale == 0.5
    light.scale = 1.0 / 3.0             # not a half: rounds once, then stays
    once = w._echo(light).scale
    light.scale = once
    assert w._echo(light).scale == once


def test_vector_of_arrays_holds_each_row():
    shape = w.m3.PhysicsShape()
    shape.mesh_face_indices16 = [[1, 2, 3, 4, 5, 6, 7]]
    assert w._echo(shape).mesh_face_indices16.tolist() == [[1, 2, 3, 4, 5, 6, 7]]
