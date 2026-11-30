# SPDX-License-Identifier: BSD-3-Clause
"""Doc comments split once and rendered per language (`tools/codegen/docs.py`)."""

from __future__ import annotations

import unittest

from tools.codegen.docs import parse_doc, render

TEXT = ('Opens a store. @param path Where it lives. @param mode How hard to try. '
        '@return The store, or std::nullopt when @p path cannot be read.\n\n'
        'Only meaningful for local paths. @throws std::runtime_error never')


class DocsTest(unittest.TestCase):
    def test_split(self):
        doc = parse_doc(TEXT)
        self.assertEqual(doc.params, {'path': 'Where it lives.', 'mode': 'How hard to try.'})
        self.assertTrue(doc.returns.startswith('The store'))
        # A blank line ends @return; @throws is dropped.
        self.assertIn('Only meaningful for local paths.', doc.summary)
        self.assertNotIn('runtime_error', doc.summary + doc.returns)

    def test_no_line_holds_a_newline(self):
        for lang in ('java', 'cs', 'rust', 'python', 'js'):
            for line in render(TEXT, lang):
                self.assertNotIn('\n', line, lang)

    def test_terms(self):
        self.assertIn('or None when ``path`` cannot', ' '.join(render(TEXT, 'python')))
        self.assertIn('or null when {@code path} cannot', ' '.join(render(TEXT, 'java')))
        self.assertIn('or `None` when `path` cannot', ' '.join(render(TEXT, 'rust')))
        cs = render(TEXT, 'cs')
        self.assertIn('<param name="path">Where it lives.</param>', cs)
        self.assertTrue(any(l.startswith('<returns>') and '<c>path</c>' in l for l in cs))

    def test_code_span_stops_at_punctuation(self):
        self.assertIn('<c>ch</c>.', ' '.join(render('The kind for channel @p ch.', 'cs')))

    def test_markup_is_escaped(self):
        self.assertIn('&lt;', ' '.join(render('A Ref<CHAR> view.', 'java')))


if __name__ == '__main__':
    unittest.main()
