# SPDX-License-Identifier: BSD-3-Clause
"""coverage.allow: a skip needs a line, and a line needs a skip."""

from __future__ import annotations

import tempfile
import unittest
from pathlib import Path
from unittest import mock

from tools.codegen import coverage, support

ALLOW = """# header comment
c m3 Foo.bar -- a pointer (int *)
pybind11 wem Tree.matrix -- returns Matrix44f
"""


class CoverageAllowTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.path = Path(self.dir.name) / 'coverage.allow'
        self.path.write_text(ALLOW, encoding='utf-8')
        patcher = mock.patch.object(support, 'ALLOW', self.path)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.addCleanup(self.dir.cleanup)
        support.allowed.cache_clear()
        self.addCleanup(support.allowed.cache_clear)

    def test_an_unlisted_skip_is_reported(self):
        skips = [('c', 'field', 'Foo.baz', 'a pointer (char *)')]
        self.assertEqual(support.unaccepted('m3', skips),
                         ['c m3 Foo.baz -- a pointer (char *)'])

    def test_a_line_nothing_skips_is_stale(self):
        skipped = {'m3': [('c', 'field', 'Foo.bar', 'a pointer (int *)')], 'wem': []}
        self.assertEqual(support.stale(skipped), [('pybind11', 'wem', 'Tree.matrix')])

    def test_prune_keeps_comments_and_live_lines(self):
        coverage.prune([('pybind11', 'wem', 'Tree.matrix')])
        self.assertEqual(self.path.read_text(encoding='utf-8'),
                         '# header comment\nc m3 Foo.bar -- a pointer (int *)\n')
        self.assertEqual(set(support.allowed()), {('c', 'm3', 'Foo.bar')})


if __name__ == '__main__':
    unittest.main()
