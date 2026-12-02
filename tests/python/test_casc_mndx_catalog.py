# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
"""MndxCatalog / MndxRecord / MndxInfo against the committed synthetic MNDX root.

tests/data/mndx/synthetic_mndx.mndx has no Blizzard data (generator:
sc2-arcade-watcher/sc2-file-format-docs@90728945aeb89f76413a93c4001bef4acf8d2c1b
scripts/mndx_fixture_gen.py). It has no ENCODING table, so every eKey stays zero.
"""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'packages' / 'python'))

import whiteout as w  # noqa: E402

if not hasattr(w, 'casc'):
    pytest.skip('casc is not in this build', allow_module_level=True)

FIXTURE = Path(__file__).resolve().parents[1] / 'data' / 'mndx' / 'synthetic_mndx.mndx'


def key_for(k: int) -> bytes:
    return bytes((k * 17 + i) & 0xFF for i in range(16))


@pytest.fixture(scope='module')
def root() -> bytes:
    data = FIXTURE.read_bytes()
    assert len(data) == 11832
    return data


@pytest.fixture()
def catalog(root: bytes):
    cat = w.casc.MndxCatalog.open(root, b'')
    assert cat is not None
    return cat


def test_info(catalog) -> None:
    info = catalog.info()
    assert info.header_version == 2
    assert info.build_id == 1
    assert info.build_id2 == 1
    assert info.package_count == 2
    assert info.record_count == 2


def test_packages_and_no_encoding(catalog) -> None:
    assert list(catalog.packages()) == ['pkg/core.mod', 'pkg/core.mod/base.data']
    assert catalog.has_encoding() is False


def test_records(catalog) -> None:
    records = catalog.records()
    assert len(records) == 2
    a, readme = records[0], records[1]

    assert a.path == 'pkg/core.mod/base.data/gamedata/a.xml'
    assert a.path[a.name_offset:] == 'gamedata/a.xml'
    assert a.package_index == 1
    assert a.tier == 3
    assert a.size == 100
    assert a.group == 0
    assert bytes(a.get_c_key()) == key_for(1)
    assert bytes(a.get_e_key()) == bytes(16)

    assert readme.path == 'pkg/core.mod/readme.txt'
    assert readme.path[readme.name_offset:] == 'readme.txt'
    assert readme.package_index == 0
    assert readme.tier == 0
    assert readme.size == 7
    assert readme.group == 1
    assert bytes(readme.get_c_key()) == key_for(2)
    assert bytes(readme.get_e_key()) == bytes(16)


def test_original_names(catalog) -> None:
    assert list(catalog.original_names()) == [
        'pkg/core.mod/base.data/GameData/A.xml',
        'pkg/core.mod/ReadMe.TXT',
    ]


def test_find_package(catalog) -> None:
    assert catalog.find_package('pkg/core.mod') == 0
    assert catalog.find_package('PKG\\Core.Mod\\Base.Data') == 1
    assert catalog.find_package('pkg/missing.mod') is None


def test_find_in_package_is_scoped(catalog) -> None:
    assert catalog.find_in_package(1, 'gamedata/a.xml') == 0
    assert catalog.find_in_package(0, 'readme.txt') == 1
    # No fallback to other or enclosing packages.
    assert catalog.find_in_package(0, 'gamedata/a.xml') is None
    assert catalog.find_in_package(1, 'readme.txt') is None
    assert catalog.find_in_package(0, 'missing.txt') is None


def test_garbage_is_rejected(root: bytes) -> None:
    assert w.casc.MndxCatalog.open(b'\xab' * 64, b'') is None
    assert w.casc.MndxCatalog.open(b'', b'') is None
    assert w.casc.MndxCatalog.open(root[:200], b'') is None
    # A bad encoding table is rejected even with a valid root.
    assert w.casc.MndxCatalog.open(root, b'\xab' * 64) is None
