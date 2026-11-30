# SPDX-License-Identifier: BSD-3-Clause
"""Language-surface rules the emitters share (P6): which error a failing
method raises, where its reason comes from, which parameters are file
paths, and which services close. One rule each, so every language agrees."""

from __future__ import annotations

from .ir import BindClass, BindMethod, TypeKind
from . import support


def check_failure_overloads(c: BindClass, name: str, ms: list) -> None:
    """One public name, one way to read failure: an overload that does not
    fail must not return what a failing one fails with."""
    kinds = sorted({m.fails for m in ms if m.fails})
    rest = [m for m in ms if not m.fails]
    clash = (('false' in kinds and any(m.return_type.cpp_text == 'bool' for m in rest))
             or ('empty' in kinds and any(m.return_type.kind == TypeKind.OPTIONAL for m in rest))
             or (('message' in kinds or 'parse_failed' in kinds) and (rest or len(kinds) > 1)))
    if clash:
        raise support.Unsupported(
            f'{c.cpp_qualifier}.{name}: overloads that fail ({", ".join(kinds)}) and '
            f'overloads that do not share a public name and a return shape')


# ── JavaScript: one function per C++ name ────────────────────────────────
# Embind cannot overload, and wants every argument. A group the package
# wraps (overloaded, with defaults, or failing) is registered under hidden
# names, `__` + each overload's C name; the package's JS installs the public
# name, which picks the overload by its arguments, passes `undefined` for
# the ones left out (the binding then uses the C++ default) and raises.

def js_groups(c: BindClass) -> list[tuple[str, list[BindMethod]]]:
    """Each overload group's public JS name and its methods, in order."""
    groups: dict[str, list[BindMethod]] = {}
    for m in c.methods:
        groups.setdefault(m.overload_group or m.cpp_name, []).append(m)
    return [(ms[0].name, ms) for ms in groups.values()]


def js_wrapped(ms: list[BindMethod]) -> bool:
    return (len(ms) > 1 or any(m.fails for m in ms)
            or any(p.has_default for m in ms for p in m.params))


def js_binding_name(c: BindClass, m: BindMethod) -> str:
    """The name Embind registers `m` under."""
    for _, ms in js_groups(c):
        if m in ms:
            return f'__{m.name}' if js_wrapped(ms) else m.name
    return m.name


def js_arg_tag(p) -> str:
    """What a JS argument must be to reach this parameter, for picking an
    overload: 'bytes', 'array' (a span), 'string', 'boolean', 'number',
    'function', 'object' or 'any' (a vector: a JS array of values or an
    Embind container); '?' after it when null is allowed."""
    t = p.type
    if p.role == 'bytes':
        return 'bytes'
    if p.role == 'span':
        return 'array'
    if p.role == 'callback':
        return 'function'
    if t.kind == TypeKind.STRING:
        return 'string'
    if t.kind == TypeKind.ENUM:
        return 'number'
    if t.kind == TypeKind.PRIMITIVE:
        return 'boolean' if t.cpp_text == 'bool' else 'number'
    if t.kind in (TypeKind.VECTOR, TypeKind.NESTED_VEC, TypeKind.ARRAY):
        return 'any'
    if t.form == 'pointer' or t.kind == TypeKind.OPTIONAL:
        return 'object?'
    return 'object'


def error_kind(m: BindMethod) -> str:
    """The family of a failing method's error: 'parse', 'write', 'open' or ''
    (the base error)."""
    name = m.cpp_name
    if name.startswith('parse'):
        return 'parse'
    if name.startswith(('write', 'save')):
        return 'write'
    if name.startswith('open'):
        return 'open'
    return ''


def reasons(c: BindClass, m: BindMethod) -> list[str]:
    """Where a failure's reason is read, in order: 'message' (the return
    itself), 'error_param' (the sibling overload's error string, see
    `BindMethod.error_param`), 'issues' (the object's getIssues()) and
    'last_error' (its lastError() string)."""
    out = []
    if m.fails == 'message':
        out.append('message')
    if m.error_param >= 0:
        out.append('error_param')
    if not m.is_static:
        if any(x.cpp_name == 'getIssues' and not x.is_static and not x.params
               for x in c.methods):
            out.append('issues')
        if any(x.cpp_name == 'lastError' and not x.is_static and not x.params
               and x.return_type.kind == TypeKind.STRING for x in c.methods):
            out.append('last_error')
    return out


def is_path(p) -> bool:
    """A string parameter that names a file: it also takes the language's
    path type (`os.PathLike`, `AsRef<Path>`, `java.nio.file.Path`)."""
    return p.type.kind == TypeKind.STRING and 'path' in p.name.lower()


def closes(c: BindClass) -> bool:
    """A service with `close()`: a context manager, `IDisposable`, ..."""
    return any(m.cpp_name == 'close' and not m.is_static and not m.params
               for m in c.methods)
