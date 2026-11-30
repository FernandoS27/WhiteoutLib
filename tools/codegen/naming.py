# SPDX-License-Identifier: BSD-3-Clause
"""Identifiers split into words once, then rendered for each language.

    words('create2D')      -> create, 2D          snake('create2D') -> create_2d
    words('PKWare')        -> PKWare              upper_snake('PKWare') -> PKWARE
    words('HTTPResponse')  -> HTTP, Response      camel('HTTPResponse') -> httpResponse
    words('NO_PARENT')     -> NO, PARENT          pascal('NO_PARENT') -> NoParent

The emitters' own converters (`emit_csharp._pascal`, `emit_java._snake_to_camel`,
`emit_pybind.to_snake_case` / `to_upper_snake`, `emit_rust._snake` / `_pascal`)
switch to this module in P6 of the bindings redesign, where names change once.
"""

from __future__ import annotations

import re
from dataclasses import dataclass

# Brand words that are one word whatever their capitals say.
KNOWN_WORDS = {w.lower(): w for w in ('PKWare', 'BZip2', 'GZip', 'ZLib', 'PopcornFX', 'WebP')}

_TOKEN = re.compile(r'''
      0x[0-9A-Fa-f]+                  # 0x4 in Unknown0x4
    | \d+[A-Z](?![a-z])               # 2D, 3D
    | [A-Z]+(?=[A-Z][a-z])            # HTTP in HTTPResponse
    | [A-Z]?[a-z]+(?:\d+(?![A-Z](?![a-z]))[a-z]*)*   # word, mip0, Vector3f, index16, m2, 3fbae7d6
    | [A-Z]+\d+[A-Z]?(?![a-z])        # R16F, RG32F, UV1
    | [A-Z]+\d*[a-z]?(?![a-z])        # RGBA, HD, D2r
    | \d+[a-z]*                       # 8, 16f
''', re.VERBOSE)
_HEX = re.compile(r'(?<=[A-Za-z])(?=0x[0-9A-Fa-f])')


@dataclass(frozen=True)
class Word:
    text: str
    acronym: bool = False   # written in capitals inside a mixed-case name


def words(name: str) -> list[Word]:
    """Split an identifier in any of snake, camel, Pascal or upper snake."""
    # UPPER_SNAKE words are ordinary words in capitals; a lone capitalised
    # name (RGBA8, HD) is an acronym.
    all_caps = name.upper() == name and '_' in name
    raw: list[str] = []
    for chunk in _HEX.sub('_', name).split('_'):
        if chunk:
            raw.extend(_TOKEN.findall(chunk))
    # Merge consecutive tokens that spell a known brand word.
    merged: list[str] = []
    i = 0
    while i < len(raw):
        for j in range(len(raw), i, -1):
            joined = ''.join(raw[i:j])
            if j - i > 1 and joined.lower() in KNOWN_WORDS:
                merged.append(KNOWN_WORDS[joined.lower()])
                i = j
                break
        else:
            merged.append(raw[i])
            i += 1
    out = []
    for t in merged:
        letters = re.sub(r'[^A-Za-z]', '', t)
        acronym = (not all_caps and len(letters) > 1 and letters.isupper()) \
            or t in KNOWN_WORDS.values()
        out.append(Word(t, acronym))
    return out


def snake(name: str) -> str:
    return '_'.join(w.text.lower() for w in words(name))


def upper_snake(name: str) -> str:
    return '_'.join(w.text.upper() for w in words(name))


def _cap(w: Word, keep_acronyms: bool) -> str:
    if (w.acronym and keep_acronyms) or w.text[:1].isdigit():
        return w.text   # RGBA8, 2D
    t = w.text.lower()
    return t[:1].upper() + t[1:]


def pascal(name: str, keep_acronyms: bool = True) -> str:
    """`fileDataId` -> `FileDataId`; `getRGBA` -> `GetRGBA` (or `GetRgba`
    with keep_acronyms=False, the .NET rule)."""
    return ''.join(_cap(w, keep_acronyms) for w in words(name))


def camel(name: str, keep_acronyms: bool = True) -> str:
    ws = words(name)
    if not ws:
        return name
    return ws[0].text.lower() + ''.join(_cap(w, keep_acronyms) for w in ws[1:])
