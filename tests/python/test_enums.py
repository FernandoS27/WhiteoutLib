# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
"""Flags combine; enums read from files keep values they do not name
(WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P3.1, P3.2)."""

from __future__ import annotations

import enum
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'packages' / 'python'))

import whiteout as w  # noqa: E402


def test_flags_are_int_flags():
    F = w.mdx.NodeFlag
    assert issubclass(F, enum.IntFlag)
    both = F.DONT_INHERIT_TRANSLATION | F.BILLBOARDED
    assert F.BILLBOARDED in both
    assert int(both) == int(F.DONT_INHERIT_TRANSLATION) | int(F.BILLBOARDED)


def test_flags_round_trip_through_a_field():
    F = w.mdx.NodeFlag
    node = w.mdx.Node()
    node.flags = F.DONT_INHERIT_TRANSLATION | F.BILLBOARDED
    assert node.flags == F.DONT_INHERIT_TRANSLATION | F.BILLBOARDED


def test_a_flag_bit_no_member_names_survives():
    F = w.mdx.NodeFlag
    node = w.mdx.Node()
    node.flags = F(1 << 30)
    assert int(node.flags) == 1 << 30


def test_an_open_enum_keeps_an_unnamed_value():
    FilterMode = w.mdx.LayerFilterMode
    layer = w.mdx.Layer()
    layer.filter_mode = FilterMode(99)
    assert int(layer.filter_mode) == 99
