# SPDX-License-Identifier: BSD-3-Clause
"""The public-name lock: a name a binding exposed may not disappear unasked."""

from __future__ import annotations

import unittest

from tools.codegen import nameslock

PYI = '''
class Bone(Data):
    node: Node
    def __init__(self) -> None: ...
def parse(data: bytes) -> Bone: ...
'''

RUST = '''pub struct Bone {
    pub node: Node,
}

impl Bone {
    pub fn new() -> Self {
        Self::default()
    }
}
'''


class NamesLockTest(unittest.TestCase):
    def files(self, pyi=PYI, rust=RUST):
        return {'packages/python/whiteout-stubs/mdx.pyi': pyi,
                'bindings/rust/whiteout/src/mdx.rs': rust}

    def test_names_per_language(self):
        names = nameslock.names(self.files())
        self.assertIn('python mdx Bone.node', names)
        self.assertIn('python mdx parse', names)
        self.assertIn('rust mdx Bone.node', names)
        self.assertIn('rust mdx Bone.new', names)

    def test_a_csharp_property_whose_brace_is_on_the_next_line(self):
        cs = ('public sealed class Texture : NativeHandle\n{\n'
              '    public uint Width\n    {\n        get => 1;\n    }\n}\n')
        names = nameslock.names({'bindings/csharp/Whiteout/Textures/Texture.cs': cs})
        self.assertIn('csharp textures Texture.Width', names)

    def test_a_removed_name_fails_unless_accepted(self):
        text, errors = nameslock.update('', self.files(), set(), {'python', 'rust'})
        self.assertEqual(errors, [])
        renamed = self.files(rust=RUST.replace('pub fn new', 'pub fn create'))
        _, errors = nameslock.update(text, renamed, set(), {'python', 'rust'})
        self.assertEqual(len(errors), 1)
        self.assertIn('rust mdx Bone.new', errors[0])
        _, errors = nameslock.update(text, renamed, {'rust:Bone.new'}, {'python', 'rust'})
        self.assertEqual(errors, [])

    def test_a_language_not_generated_keeps_its_lines(self):
        text, _ = nameslock.update('', self.files(), set(), {'python', 'rust'})
        only_python = {'packages/python/whiteout-stubs/mdx.pyi': PYI}
        again, errors = nameslock.update(text, only_python, set(), {'python'})
        self.assertEqual(errors, [])
        self.assertIn('rust mdx Bone.new', again)


if __name__ == '__main__':
    unittest.main()
