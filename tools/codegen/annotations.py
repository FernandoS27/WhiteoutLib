# SPDX-License-Identifier: BSD-3-Clause
"""Parser for `@bind` / `@wem` annotations in C++ doc comments.

Annotation grammar:

    @bind                      -> include this declaration
    @bind value_object         -> include + bind as value_object
    @bind record               -> value_object with no C-ABI handle; a
                                  vector<record> return becomes a snapshot
                                  + per-field index accessors
    @bind rename=isHd          -> include + rename in JS
    @bind skip                 -> exclude this field
    @bind value_object, expose -> multiple modifiers per line

Annotations may appear in any of these comment forms:

    /// @bind                                           (leading `///`)
    /**
     * @bind
     */                                                 (leading doxygen)
    int x; ///< @bind rename=foo — descriptive text     (trailing `///<`)

The annotation runs from `@bind` up to either end-of-line, the next `@`
directive, or one of the punctuation markers ` — ` / ` -- ` (commonly used
to start the human-readable description that follows the annotation).

`@wem` is a second, independent tag family with the same grammar, read by
the `wem-native` backend (`@wem rename=`, `@wem skip`, `@wem manual`). It is
separate from `@bind` on purpose: a field can be perfectly bindable and still
be wrong to mirror into a WEM native block, and the reverse. The two never
share a directive dict.
"""

from __future__ import annotations

import re
from typing import Any, Optional


# Capture everything from the tag up to (but not including) the next
# newline, the next @-tag, an em-dash, or a `--` separator. The latter
# two are conventional separators between the annotation and a human
# description on the same line.
_ANNOTATION_RES = {
    tag: re.compile(r'@' + tag + r'\b\s*:?\s*(?P<rest>[^\n@—]*?)(?=\n|@|—|--|\Z)',
                    re.MULTILINE)
    for tag in ('bind', 'wem')
}

# ── Schema ──────────────────────────────────────────────────────────────────
# key -> (places it may appear, value). Places: class (struct, class, alias or
# template), method, field, enum, constant. Value: 'flag' takes none, 'value'
# requires one, a set lists the accepted values (a bare key is allowed too).

_CLASS, _METHOD, _FIELD, _ENUM, _CONST = 'class', 'method', 'field', 'enum', 'constant'

SCHEMA: dict[str, dict[str, tuple[frozenset, object]]] = {
    'bind': {
        'skip':                   (frozenset({_CLASS, _METHOD, _FIELD, _ENUM}), 'flag'),
        'methods':                (frozenset({_CLASS}), {'buffer_only'}),
        'value_object':           (frozenset({_CLASS}), 'flag'),
        'record':                 (frozenset({_CLASS}), 'flag'),
        # With `methods`: still a value (crosses by value), its methods
        # functions that take it. Without it, fields and methods mean a service.
        'data':                   (frozenset({_CLASS}), 'flag'),
        'value_template':         (frozenset({_CLASS}), 'flag'),
        'instantiate':            (frozenset({_CLASS}), 'value'),
        'fields':                 (frozenset({_CLASS}), 'value'),
        'no_default_ctor':        (frozenset({_CLASS}), 'flag'),
        'move_only':              (frozenset({_CLASS}), 'flag'),
        'ctors':                  (frozenset({_CLASS}), {'string'}),
        'subclassable':           (frozenset({_CLASS}), 'flag'),
        'extends':                (frozenset({_CLASS}), 'value'),
        'release_gil_on_destroy': (frozenset({_CLASS}), 'flag'),
        'release_gil':            (frozenset({_CLASS, _METHOD}), 'flag'),
        'jni_package':            (frozenset({_CLASS}), 'value'),
        'java_package':           (frozenset({_CLASS, _ENUM}), 'value'),
        'js_name':                (frozenset({_CLASS, _ENUM, _CONST}), 'value'),
        'cpp_expr':               (frozenset({_CONST}), 'value'),
        'rename':                 (frozenset({_METHOD, _FIELD}), 'value'),
        # The Rust name of one overload (Rust has no overloading); the name it
        # had before is kept as a deprecated alias.
        'rust_name':              (frozenset({_METHOD}), 'value'),
        'array_with_view':        (frozenset({_FIELD}), 'flag'),
        'submit_workertask':      (frozenset({_METHOD}), 'flag'),
        'sync_call':              (frozenset({_METHOD}), 'value'),
        # How a fallible method reports failure: `false`, an `empty`
        # optional, `parse_failed` (the parser's lastParseFailed()), or a
        # `message` (an optional string set only on failure).
        # Written per method, never inferred: a miss is not a failure.
        'fails':                  (frozenset({_METHOD}),
                                   {'false', 'empty', 'parse_failed', 'message'}),
        # The parameter whose object the callee keeps past the call; every
        # language keeps it alive as long as the receiver.
        'retains':                (frozenset({_METHOD, _CLASS}), 'value'),
        # A word of independent bits, combined with `|` in every language.
        'flags':                  (frozenset({_ENUM}), 'flag'),
        # Only the named values occur (an argument enum, never read from a
        # file); every other enum keeps a value it does not name.
        'closed':                 (frozenset({_ENUM}), 'flag'),
    },
    'wem': {
        'rename': (frozenset({_CLASS, _FIELD, _ENUM}), 'value'),
        'skip':   (frozenset({_CLASS, _FIELD}), 'flag'),
        'as':     (frozenset({_FIELD}), 'value'),
        'member': (frozenset({_FIELD}), 'value'),
        'manual': (frozenset({_FIELD}), 'flag'),
        'since':  (frozenset({_FIELD}), 'value'),
    },
}


class AnnotationError(Exception):
    """A directive the schema does not know, or one in the wrong place."""


def check_place(ann: dict[str, Any], place: str, where: str, tag: str = 'bind') -> None:
    """Raise if a key of `ann` may not appear on a declaration of `place`."""
    for key in ann:
        if key.startswith('_'):
            continue
        places, _ = SCHEMA[tag][key]
        if place not in places:
            raise AnnotationError(
                f'{where}: @{tag} {key} does not apply to a {place} '
                f'(it applies to: {", ".join(sorted(places))})')


def _check_key(tag: str, key: str, value: Any, where: str) -> None:
    spec = SCHEMA[tag].get(key)
    if spec is None:
        raise AnnotationError(
            f'{where}: unknown @{tag} key {key!r} (known: '
            f'{", ".join(sorted(SCHEMA[tag]))}). A mention in prose goes in backticks.')
    _, kind = spec
    if kind == 'flag' and value is not True:
        raise AnnotationError(f'{where}: @{tag} {key} takes no value')
    if kind == 'value' and (value is True or not str(value).strip()):
        raise AnnotationError(f'{where}: @{tag} {key} needs a value ({key}=...)')
    if isinstance(kind, set) and value is not True and value not in kind:
        raise AnnotationError(f'{where}: @{tag} {key}={value} is not one of '
                              f'{", ".join(sorted(kind))}')


def _strip_glyphs(line: str) -> str:
    """Drop leading + trailing comment glyphs and surrounding whitespace.

    Handles both line-style (`///`, `//`) and single-line block-style
    (`/** ... */`, `/* ... */`) comments without leaving a stray `*/`
    that would close a generated JSDoc/docstring prematurely.
    """
    s = line.strip()
    for glyph in ('///<', '///', '/**', '/*', '*/', '*', '//'):
        if s.startswith(glyph):
            s = s[len(glyph):].lstrip()
            break
    if s.endswith('*/'):
        s = s[:-2].rstrip()
    return s.rstrip()


def _directives(lines: list[str], tag: str):
    """(rest, first line, last line) for each `@<tag>` directive in the
    glyph-stripped comment lines. One written in backticks is a mention in
    prose, not a directive. A directive whose line ends with a comma goes on
    to the next line, up to that line's separator."""
    for i, line in enumerate(lines):
        for m in _ANNOTATION_RES[tag].finditer(line):
            if m.start() > 0 and line[m.start() - 1] == '`':
                continue
            rest = m.group('rest').strip()
            last = i
            open_end = line[m.end():].strip() == ''   # ran to the end of its line
            while open_end and rest.endswith(',') and last + 1 < len(lines):
                last += 1
                nxt = lines[last]
                cut = _separator_index(nxt)
                rest += ' ' + (nxt[:cut] if cut >= 0 else nxt).strip()
                open_end = cut < 0
            yield rest, i, last


def _separator_index(s: str) -> int:
    """Where the human text starts after a directive (` — ` or ` -- `)."""
    return min((s.find(sep) for sep in ('—', '--') if sep in s), default=-1)


def parse_tag(raw_comment: Optional[str], tag: str, where: str = '') -> dict[str, Any]:
    """Return a dict of `@<tag>` directives. {} means "no `@<tag>` found".
    Every key is checked against SCHEMA; `where` (file:line) goes in the
    error."""
    if not raw_comment:
        return {}
    out: dict[str, Any] = {}
    lines = [_strip_glyphs(line) for line in raw_comment.splitlines()]
    for rest, _first, _last in _directives(lines, tag):
        out['_present'] = True
        for item in rest.split(','):
            item = item.strip()
            if not item:
                continue
            if '=' in item:
                k, v = item.split('=', 1)
                k, v = k.strip(), v.strip()
            else:
                k, v = item, True
            _check_key(tag, k, v, where or '<comment>')
            out[k] = v
    return out


def parse(raw_comment: Optional[str], where: str = '') -> dict[str, Any]:
    """Return a dict of @bind directives. {} means "no @bind found"."""
    return parse_tag(raw_comment, 'bind', where)


def parse_wem(raw_comment: Optional[str], where: str = '') -> dict[str, Any]:
    """Return a dict of @wem directives. {} means "no @wem found"."""
    return parse_tag(raw_comment, 'wem', where)


def is_bound(annotations: dict[str, Any]) -> bool:
    return bool(annotations.get('_present'))


# Leading doxygen tags to scrub. `@brief` we drop entirely (the description
# IS the brief); `@note` / `@warning` we keep so the prose flows naturally.
_DOXY_DROP_RE = re.compile(r'^\s*@brief\s+', re.IGNORECASE)


def extract_doc(raw_comment: Optional[str]) -> str:
    """Return the human-readable description from a doc comment.

    - Strips C++ comment glyphs (`///`, `///<`, `/**`, `* `, etc.).
    - Removes any `@bind ...` / `@wem ...` annotation on the same line
      (everything before the `—` / `--` separator, or the whole clause
      if no separator).
    - Drops a leading `@brief ` tag.
    - Joins consecutive non-empty lines with spaces; preserves blank
      lines between paragraphs.

    Returns '' for empty / annotation-only comments.
    """
    if not raw_comment:
        return ''
    lines = [_strip_glyphs(line) for line in raw_comment.splitlines()]
    # Lines a directive continued onto: only the text after the separator
    # (if any) is prose.
    continued: set[int] = set()
    for tag in ('bind', 'wem'):
        for _rest, first, last in _directives(lines, tag):
            continued.update(range(first + 1, last + 1))
    paragraphs: list[list[str]] = [[]]
    for idx, s in enumerate(lines):
        if idx in continued:
            cut = _separator_index(s)
            s = s[cut:].lstrip('—-').strip() if cut >= 0 else ''
            if s:
                paragraphs[-1].append(s)
            continue
        tag_idx = min((s.find(t) for t in ('@bind', '@wem') if t in s), default=-1)
        if tag_idx >= 0:
            sep_idx = -1
            sep_len = 0
            for sep in ('—', '--'):
                idx = s.find(sep)
                if idx > tag_idx:
                    sep_idx = idx
                    sep_len = len(sep)
                    break
            if sep_idx >= 0:
                s = s[sep_idx + sep_len:].strip()
            else:
                s = s[:tag_idx].strip()
        if not s:
            if paragraphs[-1]:
                paragraphs.append([])
            continue
        paragraphs[-1].append(s)

    out_paras = [' '.join(p).strip() for p in paragraphs if p]
    out_paras = [_DOXY_DROP_RE.sub('', p) for p in out_paras]
    return '\n\n'.join(p for p in out_paras if p)
