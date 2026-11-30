# SPDX-License-Identifier: BSD-3-Clause
"""Doc comments, split once into prose, parameters, returns and notes.

The parser stores the comment text (`extract_doc`) and its split form
(`ir.Doc`); the renderers below turn the split form into each language's doc
format, so no emitter prints raw Doxygen.
"""

from __future__ import annotations

import re

from .ir import Doc

# Doxygen commands that start a new section. `@overload` is a marker with no
# text; `@throws` is dropped (the library has no exceptions).
_TAG_RE = re.compile(r'(?<![`\w])[@\\](param(?:\[[a-z,]+\])?|returns?|note|warning|throws?|'
                     r'overload|brief|code|endcode|see|sa)\b')


def parse_doc(text: str) -> Doc:
    """Split `extract_doc` output into a Doc."""
    doc = Doc()
    if not text:
        return doc
    parts = _TAG_RE.split(text)
    # parts = [prose, tag, body, tag, body, ...]
    summary = [parts[0].strip()]
    in_code = False
    for tag, body in zip(parts[1::2], parts[2::2]):
        tag = tag.split('[')[0]
        body = body.strip()
        if tag == 'code':
            in_code = True
            summary.append('Example:\n' + body)
            continue
        if tag == 'endcode':
            in_code = False
            if body:
                summary.append(body)
            continue
        if in_code:
            summary[-1] += f' @{tag} {body}'
            continue
        # As in Doxygen, a blank line ends the tag: what follows is
        # description again.
        body, _, after = body.partition('\n\n')
        body = ' '.join(body.split())
        if after.strip():
            summary.append(after.strip())
        if tag == 'param':
            name, _, rest = body.partition(' ')
            if name:
                doc.params[name] = rest.strip()
        elif tag in ('return', 'returns'):
            doc.returns = body
        elif tag in ('note', 'warning'):
            doc.notes.append(body)
        elif tag in ('see', 'sa'):
            doc.notes.append(f'See {body}')
        elif tag == 'brief':
            summary.append(body)
        # throws, throw, overload: dropped
    doc.summary = '\n\n'.join(s for s in summary if s).strip()
    return doc


# ── Rendering ───────────────────────────────────────────────────────────────

# C++ words a reader of another language should not meet, per language.
_TERMS = {
    'java':   {'std::nullopt': 'null', 'nullptr': 'null', 'std::string': 'String',
               'std::vector': 'array', 'std::optional': 'optional', 'std::span': 'array'},
    'cs':     {'std::nullopt': 'null', 'nullptr': 'null', 'std::string': 'string',
               'std::vector': 'array', 'std::optional': 'optional', 'std::span': 'span'},
    'rust':   {'std::nullopt': '`None`', 'nullptr': 'null', 'std::string': '`String`',
               'std::vector': '`Vec`', 'std::optional': '`Option`', 'std::span': 'slice'},
    'python': {'std::nullopt': 'None', 'nullptr': 'None', 'std::string': 'str',
               'std::vector': 'list', 'std::optional': 'optional', 'std::span': 'buffer',
               'true': 'True', 'false': 'False'},
    'js':     {'std::nullopt': 'null', 'nullptr': 'null', 'std::string': 'string',
               'std::vector': 'array', 'std::optional': 'optional', 'std::span': 'typed array'},
}

_CODE = {   # how a code span is written
    'java': lambda s: '{@code ' + s + '}',
    'cs': lambda s: '<c>' + s + '</c>',
    'rust': lambda s: '`' + s + '`',
    'python': lambda s: '``' + s + '``',
    'js': lambda s: '`' + s + '`',
}


def _words(text: str, lang: str) -> str:
    """C++ terms and Doxygen inline commands in the language's words."""
    if not text:
        return ''
    code = _CODE[lang]
    # `@p name`, `@c word`, `\p name` -> code spans.
    text = re.sub(r'(?<![\w`])[@\\][pca]\s+(\w+(?:::\w+)*)', lambda m: code(m.group(1)), text)
    for cpp, word in _TERMS[lang].items():
        if cpp in ('true', 'false'):
            text = re.sub(rf'(?<![\w`]){cpp}(?![\w`])', word, text)
        else:
            text = re.sub(rf'(?<![\w`]){re.escape(cpp)}\b', word, text)
    if lang in ('java', 'cs'):
        # Markup languages: a bare `<` would open a tag.
        text = text.replace('&', '&amp;').replace('<', '&lt;').replace('>', '&gt;')
        if lang == 'cs':
            text = text.replace('&lt;c&gt;', '<c>').replace('&lt;/c&gt;', '</c>')
    return text


def render(text: str, lang: str) -> list[str]:
    """Doc text (`extract_doc` output) as the lines of a doc comment in
    `lang` ('java', 'cs', 'rust', 'python', 'js'), without comment markers."""
    if not text:
        return []
    doc = parse_doc(text)
    summary = [_words(p, lang) for p in doc.summary.split('\n\n') if p.strip()]
    params = {n: _words(t, lang) for n, t in doc.params.items()}
    returns = _words(doc.returns, lang)
    notes = [_words(n, lang) for n in doc.notes]
    out: list[str] = []

    def paras(items):
        for i, p in enumerate(items):
            if i:
                out.append('')
            out.extend(p.splitlines())

    if lang == 'cs':
        out.append('<summary>')
        paras(summary or [''])
        out.append('</summary>')
        out.extend(f'<param name="{n}">{t}</param>' for n, t in params.items())
        if returns:
            out.append(f'<returns>{returns}</returns>')
        if notes:
            out.append('<remarks>' + ' '.join(' '.join(n.split()) for n in notes) + '</remarks>')
        return [piece for line in out for piece in line.split('\n')]
    paras(summary + notes)
    if lang in ('java', 'js'):
        if params or returns:
            out.append('')
        out.extend(f'@param {n} {t}'.rstrip() for n, t in params.items())
        if returns:
            out.append(f'@return {returns}' if lang == 'java' else f'@returns {returns}')
    elif lang == 'python':
        if params:
            out += ['', 'Args:'] + [f'    {n}: {t}'.rstrip() for n, t in params.items()]
        if returns:
            out += ['', 'Returns:', f'    {returns}']
    elif lang == 'rust':
        if params:
            out += ['', '# Arguments', ''] + [f'* `{n}` - {t}'.rstrip() for n, t in params.items()]
        if returns:
            out += ['', f'Returns {returns[0].lower() + returns[1:]}' if returns else '']
    while out and not out[-1]:
        out.pop()
    return [piece for line in out for piece in line.split('\n')]
