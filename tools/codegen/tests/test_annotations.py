# SPDX-License-Identifier: BSD-3-Clause
"""The `@bind` / `@wem` directive grammar and its schema."""

from __future__ import annotations

import unittest

from tools.codegen.annotations import (
    AnnotationError, check_place, extract_doc, parse, parse_wem,
)


class GrammarTest(unittest.TestCase):
    def test_flags_and_values(self):
        self.assertEqual(parse('/// @bind methods, js_name=Foo'),
                         {'_present': True, 'methods': True, 'js_name': 'Foo'})

    def test_bare_bind(self):
        self.assertEqual(parse('/// @bind'), {'_present': True})

    def test_description_after_separator_is_not_a_directive(self):
        self.assertEqual(parse('/// @bind skip — the reason, with a comma'),
                         {'_present': True, 'skip': True})
        self.assertEqual(parse('/// @bind skip -- the reason'),
                         {'_present': True, 'skip': True})

    def test_a_mention_in_backticks_is_not_a_directive(self):
        self.assertEqual(parse('/// The `@bind skip`ped ones are listed below.'), {})
        self.assertEqual(parse_wem('/// Fields carrying `@wem manual`: mirrored, but'), {})

    def test_a_trailing_comma_continues_on_the_next_line(self):
        ann = parse('/// @bind methods, no_default_ctor,\n/// js_name=Foo — the text')
        self.assertEqual(ann, {'_present': True, 'methods': True,
                               'no_default_ctor': True, 'js_name': 'Foo'})

    def test_without_a_trailing_comma_the_next_line_is_prose(self):
        self.assertEqual(parse('/// @bind methods\n/// js_name=Foo is prose here'),
                         {'_present': True, 'methods': True})

    def test_continuation_is_not_documentation(self):
        doc = extract_doc('/// Summary.\n/// @bind value_template,\n/// instantiate=A;B')
        self.assertEqual(doc, 'Summary.')
        doc = extract_doc('/// @bind methods,\n/// js_name=Foo — what it does.')
        self.assertEqual(doc, 'what it does.')


class SchemaTest(unittest.TestCase):
    def test_unknown_key_names_the_place(self):
        with self.assertRaises(AnnotationError) as e:
            parse('/// @bind methodz', 'x.h:3')
        self.assertIn('x.h:3', str(e.exception))
        self.assertIn("'methodz'", str(e.exception))

    def test_flag_with_a_value(self):
        with self.assertRaises(AnnotationError):
            parse('/// @bind skip=yes', 'x.h:1')

    def test_value_without_one(self):
        with self.assertRaises(AnnotationError):
            parse('/// @bind js_name', 'x.h:1')

    def test_choice(self):
        self.assertEqual(parse('/// @bind methods=buffer_only')['methods'], 'buffer_only')
        with self.assertRaises(AnnotationError):
            parse('/// @bind methods=everything', 'x.h:1')

    def test_place(self):
        check_place(parse('/// @bind rename=foo'), 'method', 'x.h:1')
        with self.assertRaises(AnnotationError):
            check_place(parse('/// @bind value_object'), 'field', 'x.h:1')
        with self.assertRaises(AnnotationError):
            check_place(parse_wem('/// @wem as=u32'), 'class', 'x.h:1', 'wem')


if __name__ == '__main__':
    unittest.main()
