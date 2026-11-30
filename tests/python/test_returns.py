# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
"""Returns pybind11 cannot convert by itself (`std::span`) are copied out.

Before WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P1.7 every one of them raised
"Unable to convert function return value to a Python type".
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'packages' / 'python'))

import whiteout as w  # noqa: E402


def _texture():
    return w.Texture.create_2d(w.PixelFormat.RGBA8, 2, 2, 1)


def test_texture_data_is_bytes():
    data = _texture().data()
    assert isinstance(data, bytes)
    assert len(data) == 2 * 2 * 4


def test_texture_mip_data_matches_data():
    t = _texture()
    assert t.mip_data(0) == t.data()


def test_span_return_is_a_copy():
    t = _texture()
    first = t.data()
    del t
    assert len(first) == 16   # still readable once the texture is gone
