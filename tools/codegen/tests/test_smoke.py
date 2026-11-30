# SPDX-License-Identifier: BSD-3-Clause
"""The generated smoke tests call what the name lock says each language binds."""

from __future__ import annotations

import copy
import unittest

from tools.codegen.tests.test_generator import HAVE_LIBCLANG, fixture_module


@unittest.skipUnless(HAVE_LIBCLANG, 'libclang is not installed')
class SmokeTest(unittest.TestCase):
    def emit(self, lock: str) -> dict[str, str]:
        from tools.codegen import emit_smoke
        m = copy.deepcopy(fixture_module())
        # Store is made by a factory; let a default constructor make it here.
        next(c for c in m.classes if c.cpp_qualifier == 'Store').no_default_ctor = False
        return emit_smoke.emit({'fixture': m}, lock)

    def test_calls_only_what_the_lock_lists(self):
        from tools.codegen import emit_smoke
        files = self.emit('python fixture Store\npython fixture Store.name\n'
                          'rust fixture Store\nrust fixture Store.new\nrust fixture Store.name\n')
        # `FxStore` is `Store` once the module prefix goes; `list` is not in
        # the lock, so not called.
        self.assertIn("('fixture', 'Store', ('name',)),", files[emit_smoke.PYTHON])
        rust = files[emit_smoke.RUST]
        self.assertIn('let o = whiteout::fixture::Store::new();', rust)
        self.assertIn('let _ = o.name();', rust)
        self.assertNotIn('o.list()', rust)

    def test_a_class_the_lock_lacks_is_left_out(self):
        from tools.codegen import emit_smoke
        files = self.emit('python fixture Item\npython fixture Item.name\n')
        self.assertNotIn("'Store'", files[emit_smoke.PYTHON])
        self.assertNotIn('Item', files[emit_smoke.PYTHON])   # data, and nothing to call


if __name__ == '__main__':
    unittest.main()
