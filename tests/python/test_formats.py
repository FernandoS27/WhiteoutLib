# SPDX-License-Identifier: BSD-3-Clause
"""Bytes parsed to a value and written again must be the bytes C++ writes
with no value in between (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P5.3, per
format): a field the value drops, or a conversion that rounds, shows here.

The corpus files run when they are on disk (WHITEOUT_CORPUS, default the
checkout's `Corpus`) and are skipped otherwise.
"""

from __future__ import annotations

import os
import sys
from pathlib import Path

import numpy as np
import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'packages' / 'python'))

import whiteout as w  # noqa: E402

CORPUS = Path(os.environ.get('WHITEOUT_CORPUS', REPO / 'Corpus'))
FILES = [
    ('mdx', 'MDL/WoWTest/lorthemar.mdx'),
    ('m3', 'Conversions/Arthas/arthas/Assets/arthas.m3'),
    ('m3', 'Conversions/footman_other/footman/Assets/footman.m3'),
]


def through_value(fmt: str, data: bytes) -> bytes:
    module = getattr(w, fmt)
    return module.Writer().write(module.Parser().parse(data))


def test_built_mdx_model():
    mdx = w.mdx
    model = mdx.Model(model_name='Built')
    model.sequences.append(mdx.Sequence(name='Stand', interval_end=1000))
    bone = mdx.Bone()
    bone.node.name = 'Root'
    bone.node.parent_id = mdx.NO_PARENT
    bone.node.flags = mdx.NodeFlag.BONE
    model.bones.append(bone)
    model.pivot_points = np.zeros((1, 3), dtype=np.float32)

    data = mdx.Writer().write(model)
    assert through_value('mdx', data) == mdx._native_roundtrip(data)


def test_built_m3_model():
    m3 = w.m3
    model = m3.Model(name='Built', bones=[m3.Bone()])
    data = m3.Writer().write(model)
    assert through_value('m3', data) == m3._native_roundtrip(data)


@pytest.mark.parametrize('fmt, rel', FILES, ids=[rel.rsplit('/', 1)[1] for _, rel in FILES])
def test_corpus_file(fmt: str, rel: str):
    path = CORPUS / rel
    if not path.is_file():
        pytest.skip('corpus not on disk')
    data = path.read_bytes()
    native = getattr(w, fmt)._native_roundtrip(data)
    assert len(native) > 0
    assert through_value(fmt, data) == native
