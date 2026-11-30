# SPDX-License-Identifier: BSD-3-Clause
"""Golden output of every backend for the fixture header.

    python -m pytest tools/codegen/tests
    python -m unittest discover -s tools/codegen/tests -t .

A change to an emitter changes a file in `golden/`, so it shows as a diff of a
small file instead of a few thousand generated ones. After a deliberate change,
rewrite them with `CODEGEN_UPDATE_GOLDENS=1` and review the diff.
"""

from __future__ import annotations

import copy
import difflib
import os
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
GOLDEN = Path(__file__).resolve().parent / 'golden'
BACKENDS = ('c-header', 'c-source', 'java', 'jni', 'csharp', 'rust',
            'pybind11', 'py-data', 'pyi', 'embind', 'dts', 'wasm-data', 'js-surface')

try:
    import clang.cindex  # noqa: F401
    HAVE_LIBCLANG = True
except ImportError:
    HAVE_LIBCLANG = False

_parsed = None


def fixture_module():
    global _parsed
    if _parsed is None:
        from tools.codegen.parser import parse_module
        from tools.codegen.tests.fixture_module import CONFIG
        _parsed = parse_module(CONFIG, REPO_ROOT)
    return _parsed


def render(backend: str) -> str:
    """Every file the backend writes for the fixture, in one text."""
    from tools.codegen import codegen
    from tools.codegen.tests.fixture_module import CONFIG
    files = codegen._generate_module(backend, CONFIG, copy.deepcopy(fixture_module()),
                                     REPO_ROOT, set(), [])
    return ''.join(f'// ==== {rel}\n{files[rel]}' for rel in sorted(files))


@unittest.skipUnless(HAVE_LIBCLANG, 'libclang is not installed')
class GoldenTest(unittest.TestCase):
    maxDiff = None

    def test_fixture_parses_cleanly(self):
        in_repo = [t for r, t in fixture_module().clang_errors if r]
        self.assertEqual(in_repo, [], 'clang errors in the fixture header')

    def _check(self, backend: str):
        got = render(backend)
        path = GOLDEN / f'{backend}.txt'
        if os.environ.get('CODEGEN_UPDATE_GOLDENS') == '1':
            path.parent.mkdir(parents=True, exist_ok=True)
            with open(path, 'w', encoding='utf-8', newline='\n') as fp:
                fp.write(got)
            return
        self.assertTrue(path.is_file(), f'{path.name} is missing; run with CODEGEN_UPDATE_GOLDENS=1')
        want = path.read_text(encoding='utf-8').replace('\r\n', '\n')
        if got != want:
            diff = list(difflib.unified_diff(want.splitlines(), got.splitlines(),
                                             f'golden/{backend}.txt', 'generated', lineterm=''))
            self.fail(f'{backend} output changed ({len(diff)} diff lines); review it and '
                      f'rerun with CODEGEN_UPDATE_GOLDENS=1 if it is intended:\n'
                      + '\n'.join(diff[:80]))


@unittest.skipUnless(HAVE_LIBCLANG, 'libclang is not installed')
class IrTest(unittest.TestCase):
    """What the parser decides once, for every emitter (plan P2.2)."""

    def setUp(self):
        self.m = fixture_module()
        self.cls = {c.cpp_qualifier: c for c in self.m.classes}

    def method(self, cls: str, name: str):
        return next(m for m in self.cls[cls].methods if m.name == name)

    def test_class_kinds(self):
        self.assertEqual(self.cls['Item'].kind, 'data')
        self.assertEqual(self.cls['Range'].kind, 'data')
        self.assertEqual(self.cls['Entry'].kind, 'record')
        self.assertEqual(self.cls['Store'].kind, 'service')
        self.assertEqual(self.cls['Source'].kind, 'interface')

    def test_param_roles(self):
        write = self.method('Store', 'write')
        self.assertEqual([p.role for p in write.params], ['value', 'bytes'])
        self.assertEqual(self.method('Store', 'setWeights').params[1].role, 'span')
        self.assertEqual(self.method('Store', 'lookup').params[1].role, 'callback')
        self.assertEqual(self.method('Store', 'attach').params[0].role, 'interface')

    def test_forms_and_targets(self):
        write = self.method('Store', 'write')
        self.assertEqual(write.params[0].type.form, 'reference')
        self.assertEqual(write.params[1].type.form, 'span')
        fields = {f.name: f for f in self.cls['Item'].fields}
        self.assertEqual(fields['range'].type.target, 'whiteout::fixture::Range')
        self.assertEqual(fields['mode'].type.target, 'whiteout::fixture::Mode')
        self.assertEqual(fields['ranges'].type.element.target, 'whiteout::fixture::Range')

    def test_failure_is_declared_per_method(self):
        self.assertEqual(self.method('Store', 'open').fails, 'empty')
        self.assertEqual(self.method('Store', 'write').fails, 'false')
        # The second overload has no @bind of its own and takes the first's.
        self.assertEqual(self.method('Store', 'write_id_data_flags').fails, 'false')
        # A lookup whose miss is normal declares nothing.
        self.assertEqual(self.method('Store', 'read').fails, '')
        # A message is returned only on failure.
        self.assertEqual(self.method('Store', 'compact').fails, 'message')

    def test_an_error_overload_gives_its_sibling_the_reason(self):
        # `open(path, &error, mode)` is how `open(path, mode)` says why.
        self.assertEqual(self.method('Store', 'open').error_param, 1)
        self.assertNotIn('open_path_error_mode',
                         [n for n, _ in self.cls['Store'].dropped_methods])
        # `read` does not fail, so its error overload stays unbound.
        self.assertIn('read_name_error', [n for n, _ in self.cls['Store'].dropped_methods])
        self.assertEqual(self.method('Store', 'read').error_param, -1)

    def test_a_failure_kind_must_fit_the_return(self):
        from tools.codegen.ir import TypeKind, TypeRef
        from tools.codegen.parser import _fails_fits
        boolean = TypeRef('bool', TypeKind.PRIMITIVE)
        text = TypeRef('std::string', TypeKind.STRING)
        maybe_text = TypeRef('std::optional<std::string>', TypeKind.OPTIONAL, element=text)
        blob = TypeRef('std::vector<u8>', TypeKind.VECTOR)
        self.assertTrue(_fails_fits('false', boolean))
        self.assertFalse(_fails_fits('false', blob))
        self.assertTrue(_fails_fits('empty', maybe_text))
        self.assertFalse(_fails_fits('empty', boolean))
        self.assertTrue(_fails_fits('message', maybe_text))
        self.assertTrue(_fails_fits('parse_failed', blob))

    def test_overload_group(self):
        self.assertEqual(self.method('Store', 'write_id_data_flags').overload_group, 'write')

    def test_doc_is_split(self):
        doc = self.method('Store', 'open').doc_info
        self.assertTrue(doc.summary.startswith('Opens a store'))
        self.assertEqual(set(doc.params), {'path', 'mode'})

    def test_ir_round_trips_through_json(self):
        from tools.codegen.ir import from_json, to_json
        text = to_json(self.m)
        self.assertEqual(to_json(from_json(text)), text)
        back = from_json(text)
        self.assertEqual(render_module('c-header', back), render('c-header'))


@unittest.skipUnless(HAVE_LIBCLANG, 'libclang is not installed')
class CabiTest(unittest.TestCase):
    """The C function model agrees with the header it is read from."""

    def test_model(self):
        from tools.codegen import cabi
        fns = cabi.by_symbol(cabi.lower(copy.deepcopy(fixture_module())))
        write = fns['whiteout_fixture_FxStore_write']
        self.assertEqual([p.c_type for p in write.params],
                         ['whiteout_FxStore*', 'const char*', 'const uint8_t*', 'size_t'])
        self.assertEqual((write.role, write.member), ('method', 'Store.write'))
        self.assertEqual(fns['whiteout_fixture_FxStore_read'].frees, 'whiteout_Bytes_free')
        new = fns['whiteout_fixture_FxCounter_new_start']
        self.assertEqual((new.role, new.frees), ('new', 'whiteout_fixture_FxCounter_delete'))
        get = fns['whiteout_fixture_FxItem_get_range']
        self.assertEqual((get.role, get.member, get.frees), ('get', 'Item.range', ''))


def render_module(backend: str, module) -> str:
    from tools.codegen import codegen
    from tools.codegen.tests.fixture_module import CONFIG
    files = codegen._generate_module(backend, CONFIG, copy.deepcopy(module), REPO_ROOT, set(), [])
    return ''.join(f'// ==== {rel}\n{files[rel]}' for rel in sorted(files))


def _add(backend: str):
    def test(self):
        self._check(backend)
    test.__name__ = f'test_golden_{backend.replace("-", "_")}'
    setattr(GoldenTest, test.__name__, test)


for _b in BACKENDS:
    _add(_b)


if __name__ == '__main__':
    unittest.main()
