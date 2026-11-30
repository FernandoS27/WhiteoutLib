# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
"""The examples in bindings/python/README.md run
(WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P7.2).

Each ```python block runs in a fresh namespace holding `w`, in a folder
holding the files the examples open. A block after
`<!-- readme: compile only, ... -->` needs a game install or the network, so
it is only compiled.
"""

from __future__ import annotations

import re
import zipfile
from pathlib import Path

import pytest
import whiteout as w

README = Path(__file__).resolve().parents[2] / 'bindings' / 'python' / 'README.md'
_BLOCK = re.compile(r'(<!-- readme: compile only[^>]*-->\s*)?```python\n(.*?)```', re.S)


def _blocks():
    text = README.read_text(encoding='utf-8').replace('\r\n', '\n')
    out = []
    for m in _BLOCK.finditer(text):
        line = text.count('\n', 0, m.start(2))
        # Blank lines first, so a traceback names the README's line.
        code = '\n' * line + m.group(2)
        out.append(pytest.param(code, bool(m.group(1)), id=f'line{line + 1}'))
    return out


def _m2(fs, name):
    model = w.m2.Model()
    model.skin_profiles = [w.m2.SkinProfile()]
    model.num_skin_profiles = 1
    w.m2.Writer().write(fs, name, model)


@pytest.fixture
def folder(tmp_path, monkeypatch):
    """The files the examples open."""
    monkeypatch.chdir(tmp_path)
    model = w.mdx.Model()
    model.model_name = 'Footman'
    Path('model.mdx').write_bytes(w.mdx.Writer().write(model, w.mdx.MDLXFormat.MDX))
    Path('model.m3').write_bytes(w.m3.Writer().write(w.m3.Model()))
    texture = w.Texture.create_2d(w.PixelFormat.RGBA8, 4, 4)
    Path('texture.blp').write_bytes(w.BlpWriter().write(texture))
    Path('source.png').write_bytes(w.PngWriter().write(texture))
    Path('models').mkdir()
    _m2(w.OsFileSystem(str(tmp_path / 'models')), 'character.m2')
    Path('zipped').mkdir()
    _m2(w.OsFileSystem(str(tmp_path / 'zipped')), 'a.m2')
    with zipfile.ZipFile('models.zip', 'w') as z:
        for f in Path('zipped').iterdir():
            z.write(f, f.name)
    if hasattr(w, 'mpq'):
        with w.mpq.Storage.create() as mpq:
            mpq.write_file('textures/character/footman.blp', Path('texture.blp').read_bytes())
            mpq.save('war3.mpq')
    return tmp_path


@pytest.mark.parametrize('code,compile_only', _blocks())
def test_example(code, compile_only, folder):
    compiled = compile(code, str(README), 'exec')
    if compile_only:
        return
    if 'w.mpq.' in code and not hasattr(w, 'mpq'):
        pytest.skip('whiteout.mpq is not in this build')
    exec(compiled, {'w': w, '__name__': 'readme'})
