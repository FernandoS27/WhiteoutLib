# SPDX-License-Identifier: BSD-3-Clause
"""The C ABI lock (`tools/codegen/abilock.py`)."""

from __future__ import annotations

import unittest

from tools.codegen import abilock

H = 'bindings/c/whiteout_x.h'
V1 = 'int32_t whiteout_x_Foo_open(whiteout_Foo* self, const char* path);\n'


class AbiLockTest(unittest.TestCase):
    def setUp(self):
        self.lock, errors = abilock.update('', {H: V1}, set())
        self.assertEqual(errors, [])

    def test_a_new_function_is_added_without_asking(self):
        text, errors = abilock.update(
            self.lock, {H: V1 + 'void whiteout_x_Foo_close(whiteout_Foo* self);\n'}, set())
        self.assertEqual(errors, [])
        self.assertIn('whiteout_x_Foo_close(whiteout_Foo*)', text)

    def test_a_removed_function_fails(self):
        _, errors = abilock.update(self.lock, {H: ''}, set())
        self.assertEqual(len(errors), 1)
        self.assertIn('whiteout_x_Foo_open is gone', errors[0])

    def test_a_renamed_overload_fails(self):
        # Adding an overload gave the old symbol a suffix.
        renamed = V1.replace('Foo_open', 'Foo_open_path')
        _, errors = abilock.update(self.lock, {H: renamed}, set())
        self.assertTrue(any('whiteout_x_Foo_open is gone' in e for e in errors))

    def test_a_changed_signature_fails_unless_accepted(self):
        changed = V1.replace('const char* path', 'const char* path, size_t n')
        _, errors = abilock.update(self.lock, {H: changed}, set())
        self.assertIn('changed from', errors[0])
        text, errors = abilock.update(self.lock, {H: changed}, {'whiteout_x_Foo_open'})
        self.assertEqual(errors, [])
        self.assertIn('size_t', text)

    def test_parameter_names_do_not_matter(self):
        _, errors = abilock.update(self.lock, {H: V1.replace('path', 'file')}, set())
        self.assertEqual(errors, [])


if __name__ == '__main__':
    unittest.main()
