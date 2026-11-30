# SPDX-License-Identifier: BSD-3-Clause
"""The field plan (`tools/codegen/dataplan.py`) for the fixture header."""

from __future__ import annotations

import unittest
from unittest import mock

from tools.codegen.tests.test_generator import HAVE_LIBCLANG, fixture_module


@unittest.skipUnless(HAVE_LIBCLANG, 'libclang is not installed')
class DataPlanTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        from tools.codegen import dataplan
        cls.plan = dataplan.plan(fixture_module())

    def test_data_and_services(self):
        kinds = {k: c.kind for k, c in self.plan.classes.items()}
        self.assertEqual(kinds['Item'], 'data')
        self.assertEqual(kinds['Range'], 'data')
        self.assertEqual(kinds['Store'], 'service')

    def test_each_field_kind(self):
        item = {f.name: f for f in self.plan.classes['Item'].fields}
        expect = {
            'count': ('scalar', 'uint32_t', 1), 'weight': ('scalar', 'float', 1),
            'name': ('string', '', 1), 'mode': ('enum', 'Mode', 1),
            'range': ('struct', 'Range', 1),
            'ids': ('bulk', 'uint32_t', 1), 'blob': ('bulk', 'uint8_t', 1),
            'ranges': ('list', 'Range', 1), 'groups': ('nested_bulk', 'uint16_t', 1),
            'weights': ('array', 'float', 4), 'limit': ('optional_scalar', 'uint32_t', 1),
            'window': ('optional_struct', 'Range', 1), 'pairs': ('bulk', 'float', 2),
        }
        for name, (kind, elem, comps) in expect.items():
            f = item[name]
            self.assertEqual((f.kind, f.elem, f.comps), (kind, elem, comps), name)
        self.assertNotIn('hidden', item)   # @bind skip

    def test_roles_name_the_c_functions(self):
        item = {f.name: f for f in self.plan.classes['Item'].fields}
        self.assertEqual(set(item['window'].fns), {'has', 'get', 'set', 'reset'})
        self.assertEqual(set(item['ids'].fns), {'count', 'resize', 'data', 'assign'})
        self.assertEqual(item['count'].fns['get'], 'whiteout_fixture_FxItem_get_count')

    def test_a_symbol_the_header_lacks_fails(self):
        from tools.codegen import cabi, dataplan
        with mock.patch.object(cabi, 'lower', return_value=[]):
            with self.assertRaises(dataplan.PlanError):
                dataplan.plan(fixture_module())


if __name__ == '__main__':
    unittest.main()
