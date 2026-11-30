# SPDX-License-Identifier: BSD-3-Clause
"""Every Java, C# and Rust native declaration matches the C prototype it
calls (`tools/codegen/abicheck.py`). Reads the committed files; no libclang."""

from __future__ import annotations

import re
import unittest

from tools.codegen import abicheck

# Mismatches accepted for now, as '<lang> <symbol>'. The 14 found when the
# check was written (2026-11-30) were fixed by P1 of
# WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md; keep this empty.
KNOWN: set[str] = set()


class AbiTest(unittest.TestCase):
    maxDiff = None

    def test_declarations_match_the_c_headers(self):
        found = abicheck.mismatches()
        keys = set()
        for line in found:
            m = re.match(r'\S+: (\w+) (whiteout_\w+)', line)
            keys.add(f'{m.group(1)} {m.group(2)}' if m else line)
        new = sorted(keys - KNOWN)
        fixed = sorted(KNOWN - keys)
        self.assertEqual(new, [], 'declarations that disagree with bindings/c:\n' +
                         '\n'.join(l for l in found if any(k.split()[1] in l for k in new)))
        self.assertEqual(fixed, [], 'fixed: remove these from KNOWN in test_abi.py')

    def test_check_sees_every_language(self):
        protos, typedefs = abicheck.read_c()
        self.assertGreater(len(protos), 4000)
        self.assertGreater(len(abicheck.read_java()), 3000)
        self.assertGreater(len(abicheck.read_csharp()), 2000)
        self.assertGreater(len(abicheck.read_rust(typedef_class=typedefs)), 3000)


if __name__ == '__main__':
    unittest.main()
