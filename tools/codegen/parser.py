# SPDX-License-Identifier: BSD-3-Clause
"""libclang-based parser that builds a BindModule from annotated headers."""

from __future__ import annotations

import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Optional

from clang import cindex
from clang.cindex import CursorKind, TypeKind as CXTypeKind

# Point cindex at the pip-installed libclang shared library up front.
#
# - On Windows 3.14, cindex.get_filename() calls platform.system() which can
#   hit a WMI query (Win32_OperatingSystem) that hangs for tens of seconds.
# - On Windows generally, even when WMI is fast, cindex's default search via
#   `cdll.LoadLibrary("libclang.dll")` only walks PATH — and the pip
#   `libclang` package installs the DLL into `<clang-pkg>/native/`, which is
#   not on PATH. The default fails with "Could not find module 'libclang.dll'".
#
# In both cases the fix is the same: locate the DLL inside the pip package
# ourselves and feed cindex an absolute path. cindex.Config.library_path is
# empty by default so we can't rely on it.
if cindex.Config.library_file is None:
    _ext = {'win32': 'libclang.dll', 'darwin': 'libclang.dylib'}.get(sys.platform, 'libclang.so')
    # The libclang pip package's layout is `<clang-pkg>/native/<libname>`.
    _clang_pkg = os.path.dirname(cindex.__file__)
    _candidates = [
        os.path.join(_clang_pkg, 'native', _ext),
        os.path.join(cindex.Config.library_path or '', _ext),
    ]
    for _path in _candidates:
        if _path and os.path.isfile(_path):
            cindex.Config.set_library_file(_path)
            break

from .annotations import (parse as parse_annotations, parse_wem, is_bound,
                          extract_doc, check_place, AnnotationError)
from .docs import parse_doc


def _where(cursor) -> str:
    """`path:line` of a declaration, for annotation errors."""
    loc = cursor.location
    return f'{loc.file.name if loc.file else "?"}:{loc.line}'


def _form_of(clang_type) -> str:
    """How a declaration holds its type: 'value', 'reference', 'pointer',
    'span' or 'function'."""
    spelling = clang_type.spelling
    canonical = clang_type.get_canonical()
    if 'std::span<' in spelling or 'std::span<' in canonical.spelling:
        return 'span'
    if 'std::function<' in spelling:
        return 'function'
    kind = canonical.kind.name
    if kind == 'POINTER':
        return 'pointer'
    if kind in ('LVALUEREFERENCE', 'RVALUEREFERENCE'):
        return 'reference'
    return 'value'


def _param_role(p) -> str:
    """What a parameter is for (see BindMethodParam.role)."""
    raw = p.cpp_raw or ''
    if p.callback_target or 'std::function' in raw:
        return 'callback'
    if 'interfaces::' in raw and ('*' in raw or '&' in raw):
        return 'interface'
    if p.span_scalar is not None:
        return 'bytes' if p.span_scalar[0] == 'u8' else 'span'
    t = p.type
    if t.kind == TypeKind.VECTOR and t.element is not None \
            and _short_name(t.element.cpp_text) in ('u8', 'unsigned char'):
        return 'bytes'
    if t.form == 'pointer' and 'const' not in raw.split('*')[0]:
        return 'out_error' if 'string' in raw else 'out_value'
    return 'value'


def _fails_fits(fails: str, ret) -> bool:
    """Whether a method returning `ret` can report `@bind fails=<fails>`."""
    if fails == 'false':
        return ret.cpp_text == 'bool'
    if fails == 'empty':
        return ret.kind == TypeKind.OPTIONAL
    if fails == 'message':
        return ret.kind == TypeKind.OPTIONAL and ret.element is not None \
            and ret.element.kind == TypeKind.STRING
    return True


def _error_param_index(args) -> int:
    """The position of an overload's one `std::string*` (its error out-param)
    when every other pointer it takes is an interface; -1 otherwise."""
    found = -1
    for i, a in enumerate(args):
        spelling = a.type.spelling
        if '*' not in spelling or 'span' in spelling or 'interfaces::' in spelling:
            continue
        if found >= 0 or 'string' not in spelling or spelling.lstrip().startswith('const'):
            return -1
        found = i
    return found


def _arg_has_default(a) -> bool:
    return any('_EXPR' in c.kind.name or '_LITERAL' in c.kind.name for c in a.get_children())


def _pair_error_variant(variant, emitted) -> bool:
    """Point the failing overload that `variant` extends by an error string at
    it: `open(path, pool)` and `open(path, &error, pool)`. A call with the
    sibling's arguments and the error inserted must reach `variant`, so the
    sibling's bound parameters, minus the error, are a prefix of the
    variant's, and the variant's rest have defaults."""
    args = list(variant.get_arguments())
    k = _error_param_index(args)
    rest = args[:k] + args[k + 1:]
    rest_types = [a.type.get_canonical().spelling for a in rest]
    for cursor, method in emitted:
        if not method.fails or method.error_param >= 0:
            continue
        n = len(method.params)
        own = [a.type.get_canonical().spelling for a in list(cursor.get_arguments())[:n]]
        if k > n or own != rest_types[:n] or len(rest) < n:
            continue
        if not all(_arg_has_default(a) for a in rest[n:]):
            continue
        method.error_param = k
        return True
    return False
from .ir import (
    BindClass, BindConstant, BindConstructor, BindEnum, BindEnumValue,
    BindField, BindMethod, BindMethodParam, BindModule, BindTemplate,
    BindTemplateField, ModuleConfig, TypeKind, TypeRef,
)


# ── Type-string → TypeRef classification ───────────────────────────────────

# C++ scalar names that map to Embind primitives. Anything in u/i/f integer or
# float family qualifies; bool too.
PRIMITIVES = {
    'bool',
    'char', 'signed char', 'unsigned char',
    'short', 'unsigned short',
    'int', 'unsigned int',
    'long', 'unsigned long', 'long long', 'unsigned long long',
    'float', 'double',
    'std::int8_t', 'std::int16_t', 'std::int32_t', 'std::int64_t',
    'std::uint8_t', 'std::uint16_t', 'std::uint32_t', 'std::uint64_t',
    'int8_t', 'int16_t', 'int32_t', 'int64_t',
    'uint8_t', 'uint16_t', 'uint32_t', 'uint64_t',
    'size_t', 'std::size_t',
    'u8', 'u16', 'u32', 'u64', 'i8', 'i16', 'i32', 'i64', 'f32', 'f64',
}

# When the canonical type comes back from libclang as a built-in, normalise
# it back to the whiteout alias so the emitter and JS naming stay consistent
# with bindings.cpp's hand-written register_vector calls.
_CANONICAL_TO_ALIAS = {
    'unsigned char': 'whiteout::u8',
    'unsigned short': 'whiteout::u16',
    'unsigned int': 'whiteout::u32',
    'unsigned long long': 'whiteout::u64',
    # LP64 platforms (Linux/macOS) report `uint64_t` canonical as
    # `unsigned long` (not `unsigned long long`), so libclang on Linux
    # gives different cpp_text than on Windows for the same C++ source.
    # Map both forms; the whiteout headers never use bare `long`/`unsigned
    # long`, so this only ever catches the LP64-canonical form of u64/i64.
    'unsigned long': 'whiteout::u64',
    'long': 'whiteout::i64',
    'signed char': 'whiteout::i8',
    'short': 'whiteout::i16',
    'int': 'whiteout::i32',
    'long long': 'whiteout::i64',
    'float': 'whiteout::f32',
    'double': 'whiteout::f64',
}

# Class templates with well-known typedef aliases. libclang reports field
# types using the canonical template instantiation (Vector3<float>); map
# back to the alias (Vector3f) so naming and lookup stay stable.
_CANONICAL_CLASS_ALIASES = {
    'whiteout::Vector2<float>': 'whiteout::Vector2f',
    'whiteout::Vector3<float>': 'whiteout::Vector3f',
    'whiteout::Vector4<float>': 'whiteout::Vector4f',
}

STRING_TYPES = {'std::string', 'std::__cxx11::basic_string<char>'}


# Underlying integer type of an enum, as the whiteout alias when there is
# one. libclang always reports a fixed underlying type here (C++ gives an
# unscoped enum without one an implementation-defined type, and every enum
# in this tree is scoped with an explicit `: u32` / `: u8`).
def _enum_underlying(cursor) -> str:
    try:
        spelling = cursor.enum_type.spelling
    except Exception:
        return 'int'
    return _CANONICAL_TO_ALIAS.get(spelling, spelling).replace('whiteout::', '')


def _strip_qualifiers(t: str) -> str:
    """Drop leading const/volatile and trailing &/*."""
    t = t.strip()
    for prefix in ('const ', 'volatile '):
        if t.startswith(prefix):
            t = t[len(prefix):].strip()
    while t.endswith(('&', '*')):
        t = t[:-1].strip()
    return t


# Typedefs whose source spelling MUST be preserved over libclang's canonical
# spelling. The canonical form of `size_t` is platform-dependent —
# `unsigned long` on LP64 (Linux/macOS) and `unsigned long long` on LLP64
# (Windows x86_64). Our `_CANONICAL_TO_ALIAS` map collapses both onto
# `whiteout::u64` so the binding API stays stable across platforms, but
# this loses the `size_t` typedef. That breaks the JNI bridge: a generated
# override of `virtual size_t threadCount()` declared with return type
# `u64` is a *different* C++ type from the parent on macOS even though
# the underlying integer width matches, and the compiler rejects the
# override. Preserve `size_t` so virtual-override emitters get an
# exact-spelling match against the interface.
_PRESERVE_TYPEDEFS = {'size_t', 'std::size_t'}


def _preferred_type_text(canonical: str, raw: str) -> str:
    """Return `raw` when it's a typedef worth preserving, else `canonical`.

    See `_PRESERVE_TYPEDEFS` for the rationale. The caller passes both
    spellings from libclang (`type.spelling` and `type.get_canonical().spelling`).
    """
    raw_stripped = _strip_qualifiers(raw)
    if raw_stripped in _PRESERVE_TYPEDEFS:
        return raw_stripped
    return canonical


def _short_name(qualified: str) -> str:
    """'whiteout::mdx::Sequence::Flag' -> 'Sequence::Flag'.

    Strips LEADING namespace components that start with a lowercase
    letter — they're conventionally namespaces (whiteout, mdx, m2, m3,
    std, models) while user-defined types use PascalCase. We always keep
    at least one component so `whiteout::u8` -> `u8` (not empty), which
    matters for primitive detection.
    """
    parts = qualified.split('::')
    while len(parts) > 1 and parts[0] and parts[0][0].islower():
        parts = parts[1:]
    return '::'.join(parts)


# Match templates: foo<bar, baz<qux>>
TEMPLATE_RE = re.compile(r'^(?P<base>[\w:]+)<(?P<args>.+)>$')


def _split_template_args(args: str) -> list[str]:
    """Split a template argument list, respecting nested <>."""
    out, depth, current = [], 0, []
    for ch in args:
        if ch == '<':
            depth += 1
            current.append(ch)
        elif ch == '>':
            depth -= 1
            current.append(ch)
        elif ch == ',' and depth == 0:
            out.append(''.join(current).strip())
            current = []
        else:
            current.append(ch)
    if current:
        out.append(''.join(current).strip())
    return out


def _anonymous(cursor) -> bool:
    """An anonymous struct or union member (`union { ... };`), whose members
    are the record's own. libclang 18 spells it "(anonymous union at ...)",
    where older ones gave "", and an unnamed type with a declarator
    (`struct { ... } deprecated;`) "(unnamed struct at ...)": not this."""
    s = cursor.spelling
    return not s or s.startswith('(anonymous ')


def scalar_wrapper(cpp_text: str) -> str | None:
    """`f16`, `unorm16`/`snorm<i16>` and `fixed_point<T, N>`, spelled any way,
    as `whiteout::...`; None for anything else. See TypeRef.wrapper."""
    s = cpp_text.strip()
    if s.startswith('whiteout::'):
        s = s[len('whiteout::'):]
    if s == 'f16':
        return 'whiteout::f16'

    def scalar(x: str) -> str:   # `unsigned short` -> `whiteout::u16`
        js = _PRIMITIVE_JS_NAME.get(_short_name(x.strip()))
        return f'whiteout::{js.lower()}' if js else x.strip()

    # One spelling per type, or two spellings of one vector would be two
    # PYBIND11_MAKE_OPAQUE specialisations of it.
    m = re.fullmatch(r'(unorm|snorm)(8|16|32)', s)
    if m:
        return f'whiteout::{m.group(1)}<whiteout::{m.group(1)[0]}{m.group(2)}>'
    m = re.fullmatch(r'(unorm|snorm)<(.+)>', s)
    if m:
        return f'whiteout::{m.group(1)}<{scalar(m.group(2))}>'
    m = re.fullmatch(r'fixed_point<(.+?),\s*(\d+)\s*>', s)
    if m:
        return f'whiteout::fixed_point<{scalar(m.group(1))}, {m.group(2)}>'
    return None


def _wrapper_js_name(wrapper: str) -> str:
    """`F16`, `Unorm16` (however spelled), `FixedI8x5`: names containers."""
    s = wrapper[len('whiteout::'):]
    if s == 'f16':
        return 'F16'
    m = re.fullmatch(r'(unorm|snorm)<(.+)>', s)
    if m:
        bits = re.sub(r'\D', '', _PRIMITIVE_JS_NAME.get(_short_name(m.group(2)), '0'))
        return m.group(1).title() + bits
    m = re.fullmatch(r'fixed_point<(.+?),\s*(\d+)\s*>', s)
    if m:
        return f'Fixed{_PRIMITIVE_JS_NAME.get(_short_name(m.group(1)), "X")}x{m.group(2)}'
    return 'Scalar'


def classify_type(cpp_text: str, known_classes: set[str], known_enums: set[str],
                  known_templates: dict[str, str] | None = None) -> TypeRef:
    """Classify a raw C++ type spelling into a TypeRef.

    `known_templates` maps every spelling under which a `@bind value_template`
    template might appear (`'Track'`, `'mdx::Track'`, `'whiteout::mdx::Track'`)
    to its canonical fully-qualified name (`'whiteout::mdx::Track'`). When a
    type matches one of these templates, we treat the instantiation as a
    NESTED reference to a synthetic concrete class — the codegen later
    materialises that class by substituting the template parameter."""
    if known_templates is None:
        known_templates = {}
    t = _strip_qualifiers(cpp_text)
    # Map canonical built-ins / template instantiations back to their
    # whiteout aliases so the emitter and JS naming stay stable.
    t = _CANONICAL_TO_ALIAS.get(t, _CANONICAL_CLASS_ALIASES.get(t, t))
    short = _short_name(t)

    wrapper = scalar_wrapper(t)
    if wrapper:
        return TypeRef(cpp_text='f32', kind=TypeKind.PRIMITIVE, wrapper=wrapper)
    if t in PRIMITIVES or short in PRIMITIVES:
        return TypeRef(cpp_text=t, kind=TypeKind.PRIMITIVE)
    if t in STRING_TYPES or short == 'string' or short == 'basic_string<char>':
        return TypeRef(cpp_text='std::string', kind=TypeKind.STRING)
    if t in known_enums or short in known_enums:
        return TypeRef(cpp_text=t, kind=TypeKind.ENUM)

    m = TEMPLATE_RE.match(t)
    if m:
        base = m.group('base').replace('std::__1::', 'std::').replace('std::__cxx11::', 'std::')
        args = _split_template_args(m.group('args'))
        # std::vector<X>
        if base in ('std::vector', 'vector'):
            inner = classify_type(args[0], known_classes, known_enums, known_templates)
            kind = TypeKind.NESTED_VEC if inner.kind == TypeKind.VECTOR else TypeKind.VECTOR
            return TypeRef(cpp_text=t, kind=kind, element=inner)
        # utils::SharedArray<X>: the vector it holds
        if _short_name(base) == 'SharedArray':
            vector = classify_type(f'std::vector<{args[0]}>', known_classes, known_enums, known_templates)
            vector.shared = True
            return vector
        # std::array<X, N>
        if base in ('std::array', 'array'):
            inner = classify_type(args[0], known_classes, known_enums, known_templates)
            try:
                n = int(args[1].strip())
            except (ValueError, IndexError):
                n = None
            return TypeRef(cpp_text=t, kind=TypeKind.ARRAY, element=inner, array_size=n)
        # std::optional<X> — Embind has built-in JS<->std::optional conversion.
        if base in ('std::optional', 'optional'):
            inner = classify_type(args[0], known_classes, known_enums, known_templates)
            return TypeRef(cpp_text=t, kind=TypeKind.OPTIONAL, element=inner)
        # `@bind value_template` instantiation — synthesise a NESTED ref to a
        # concrete class the parser will materialise later. The element TypeRef
        # carries the template argument so naming helpers (js_name_for_type)
        # can reach it.
        if base in known_templates:
            template_qual = known_templates[base]
            inner = classify_type(args[0], known_classes, known_enums, known_templates)
            instantiation = f'{template_qual}<{inner.wrapper or inner.cpp_text}>'
            return TypeRef(cpp_text=instantiation, kind=TypeKind.NESTED,
                           element=inner)

    if t in known_classes or short in known_classes:
        return TypeRef(cpp_text=t, kind=TypeKind.NESTED)

    return TypeRef(cpp_text=t, kind=TypeKind.UNKNOWN)


def _template_for_instantiation(cpp_text: str,
                                templates: dict[str, BindTemplate]
                                ) -> Optional[BindTemplate]:
    """Map an instantiation cpp_text like 'whiteout::mdx::Track<float>' back
    to the BindTemplate that produced it. Returns None for plain
    (non-template) NESTED types."""
    m = TEMPLATE_RE.match(cpp_text)
    if not m:
        return None
    base = m.group('base')
    # Match by short name (last `::` component) since that's how templates
    # are keyed.
    short = base.split('::')[-1]
    return templates.get(short)


# ── AST walking helpers ────────────────────────────────────────────────────

def _is_under_paths(cursor: cindex.Cursor, paths: list[Path]) -> bool:
    """True if cursor's location is under any of the given file paths."""
    loc = cursor.location.file
    if loc is None:
        return False
    cf = Path(loc.name).resolve()
    return any(cf == p for p in paths)


def _enum_values(cursor: cindex.Cursor) -> list[BindEnumValue]:
    out = []
    parent_qual = _short_name(cursor.type.spelling)
    for child in cursor.get_children():
        if child.kind == CursorKind.ENUM_CONSTANT_DECL:
            out.append(BindEnumValue(
                js_name=child.spelling,
                cpp_qualifier=f'{parent_qual}::{child.spelling}',
                value=int(child.enum_value),
            ))
    return out


# ── Naming ─────────────────────────────────────────────────────────────────

_SHARED_MATH = {'Vector2f', 'Vector3f', 'Vector4f', 'Quaternion', 'Matrix44f'}


def _apply_prefix(name: str, prefix: str) -> str:
    """Prepend `prefix` to `name` unless `name` already begins with it.

    Avoids "M2M2Box" (where the C++ class is `whiteout::m2::M2Box` and
    the module's prefix is `M2`). Without this guard the codegen would
    emit `prefix + name = "M2" + "M2Box" = "M2M2Box"`.
    """
    if not prefix or name.startswith(prefix):
        return name
    return prefix + name


def js_name_for_class(cpp_qual: str, prefix: str) -> str:
    """Sequence -> MdxSequence;  Layer::SubTexture -> MdxLayerSubTexture.

    Shared math types (Vector*, Quaternion) keep their short C++ name with
    no prefix so different modules can share the registration.
    """
    if cpp_qual in _SHARED_MATH:
        return cpp_qual
    return _apply_prefix(cpp_qual.replace('::', ''), prefix)


def js_name_for_enum(cpp_qual: str, prefix: str) -> str:
    """Layer::FilterMode -> MdxLayerFilterMode;
    Node::NodeType -> MdxNodeType (drop redundant outer-name overlap).
    """
    parts = cpp_qual.split('::')
    if len(parts) > 1 and parts[-1].startswith(parts[-2]):
        # e.g. Node::NodeType -> NodeType   (then prefix with module)
        joined = ''.join(parts[:-2] + [parts[-1]])
    else:
        joined = ''.join(parts)
    return _apply_prefix(joined, prefix)


_PRIMITIVE_JS_NAME = {
    # Whiteout aliases
    'u8': 'U8', 'u16': 'U16', 'u32': 'U32', 'u64': 'U64',
    'i8': 'I8', 'i16': 'I16', 'i32': 'I32', 'i64': 'I64',
    'f32': 'F32', 'f64': 'F64', 'bool': 'Bool',
    # Canonical names (libclang's get_canonical().spelling produces these)
    'unsigned char': 'U8', 'unsigned short': 'U16',
    'unsigned int': 'U32', 'unsigned long': 'U32', 'unsigned long long': 'U64',
    'signed char': 'I8', 'short': 'I16', 'int': 'I32',
    'long': 'I32', 'long long': 'I64',
    'float': 'F32', 'double': 'F64', 'char': 'I8',
}


def js_name_for_type(t: TypeRef, prefix: str) -> str:
    """Stable JS-side name used to derive container names (e.g. VectorMdxBone)."""
    if t.kind == TypeKind.PRIMITIVE:
        if t.wrapper:
            return _wrapper_js_name(t.wrapper)
        short = _short_name(t.cpp_text)
        return _PRIMITIVE_JS_NAME.get(short, short.title())
    if t.kind == TypeKind.STRING:
        return 'String'
    if t.kind in (TypeKind.NESTED, TypeKind.ENUM):
        # `value_template` instantiation: classify_type produced a NESTED
        # with .element set to the template argument. Name it as
        # `<prefix><TemplateShort><T-as-js-name>` so e.g. `AnimRef<f32>`
        # becomes `M3AnimRefF32`, matching the synthetic BindClass.
        if t.kind == TypeKind.NESTED and t.element is not None and '<' in t.cpp_text:
            m = TEMPLATE_RE.match(t.cpp_text)
            if m:
                template_short = m.group('base').split('::')[-1]
                return prefix + template_short + js_name_for_type(t.element, prefix)
        # Shared math types stay un-prefixed; everything else gets js_prefix.
        short = _short_name(t.cpp_text)
        if short in _SHARED_MATH:
            return short
        return prefix + short.replace('::', '')
    if t.kind == TypeKind.VECTOR:
        return 'Vector' + js_name_for_type(t.element, prefix)
    if t.kind == TypeKind.NESTED_VEC:
        return 'Vector' + js_name_for_type(t.element, prefix)
    if is_scalar_array(t):
        return f'Array{js_name_for_type(t.element, prefix)}x{t.array_size}'
    # UNKNOWN / fallback: scrub `::` and lower-cased namespace parts so the
    # output is a valid C++/JS identifier (e.g. `whiteout::interfaces::Foo`
    # collapses to `Foo`).
    short = _short_name(t.cpp_text).replace('::', '')
    return short or 'Unknown'


# ── Parser entrypoint ──────────────────────────────────────────────────────

def is_scalar_array(t: TypeRef) -> bool:
    """`std::array<scalar, N>`, wrapped scalars (`f16`, ...) included."""
    return (t.kind == TypeKind.ARRAY and t.array_size is not None
            and t.element is not None and t.element.kind == TypeKind.PRIMITIVE)


def is_flat_array(t: TypeRef) -> bool:
    """`std::array<scalar, N>`: the element of a vector that crosses as one
    flat run of N-scalar strides."""
    return (t.kind == TypeKind.ARRAY and t.array_size is not None
            and t.element is not None and t.element.kind == TypeKind.PRIMITIVE
            and not t.element.wrapper
            and _short_name(t.element.cpp_text) in _PRIMITIVE_JS_NAME
            and _short_name(t.element.cpp_text) not in ('bool', 'char'))


def _has_unbindable_inner(t: TypeRef) -> bool:
    """Return True for type shapes the codegen can't cleanly name across
    backends: vector<array<...>>, vector<unbound>, etc. Used to skip
    fields rather than emit broken `Vectorstd::array<...>` names.
    """
    if t.kind == TypeKind.UNKNOWN:
        return True
    if t.kind in (TypeKind.VECTOR, TypeKind.NESTED_VEC):
        if t.element.kind == TypeKind.ARRAY:
            # vector<array<scalar, N>> crosses as one flat run, stride N.
            return not is_flat_array(t.element)
        return _has_unbindable_inner(t.element)
    # A value_template instantiation (NESTED with .element set) whose T
    # is itself unbindable — `Track<UnboundType>` — has nowhere to point.
    if t.kind == TypeKind.NESTED and t.element is not None:
        return _has_unbindable_inner(t.element)
    return False


def _is_span_const_u8(t: TypeRef) -> bool:
    """Matches `std::span<const u8>` specifically — the bytes-in idiom.
    Kept for the bytes-marshalling path which uses py::bytes / val."""
    if t.kind != TypeKind.UNKNOWN:
        return False
    s = t.cpp_text
    return s.startswith('std::span<') and ('uint8_t' in s or ' u8' in s
                                            or 'whiteout::u8' in s
                                            or 'unsigned char' in s)


# Map C++ scalar spellings (as they appear inside `std::span<const X>`) to a
# (short_name, fundamental) tuple used by the codegen for buffer marshalling.
# Short name matches `_short_name(...)` output for the type so the rest of
# the pipeline can re-resolve it.
_SPAN_SCALAR_TABLE = {
    'unsigned char':      ('u8',  'unsigned char'),
    'uint8_t':            ('u8',  'unsigned char'),
    'u8':                 ('u8',  'unsigned char'),
    'unsigned short':     ('u16', 'unsigned short'),
    'uint16_t':           ('u16', 'unsigned short'),
    'u16':                ('u16', 'unsigned short'),
    'unsigned int':       ('u32', 'unsigned int'),
    'uint32_t':           ('u32', 'unsigned int'),
    'u32':                ('u32', 'unsigned int'),
    'unsigned long long': ('u64', 'unsigned long long'),
    'uint64_t':           ('u64', 'unsigned long long'),
    'u64':                ('u64', 'unsigned long long'),
    'signed char':        ('i8',  'signed char'),
    'int8_t':             ('i8',  'signed char'),
    'i8':                 ('i8',  'signed char'),
    'short':              ('i16', 'short'),
    'int16_t':            ('i16', 'short'),
    'i16':                ('i16', 'short'),
    'int':                ('i32', 'int'),
    'int32_t':            ('i32', 'int'),
    'i32':                ('i32', 'int'),
    'long long':          ('i64', 'long long'),
    'int64_t':            ('i64', 'long long'),
    'i64':                ('i64', 'long long'),
    'float':              ('f32', 'float'),
    'f32':                ('f32', 'float'),
    'double':             ('f64', 'double'),
    'f64':                ('f64', 'double'),
}


def _span_scalar(t: TypeRef) -> Optional[tuple[str, str]]:
    """If `t` is `std::span<const X>` for a recognised scalar X, return
    `(short_name, canonical_cpp)`. Otherwise None.

    Generalises `_is_span_const_u8` — used by the codegen to marshal a
    span of any primitive directly from a numpy array / typed array,
    skipping an opaque-vector round trip.
    """
    if t.kind != TypeKind.UNKNOWN:
        return None
    s = t.cpp_text
    if not s.startswith('std::span<'):
        return None
    # Strip `std::span<` ... `>` and any leading `const`.
    inner = s[len('std::span<'):]
    if inner.endswith('>'):
        inner = inner[:-1]
    inner = inner.strip()
    if inner.startswith('const '):
        inner = inner[len('const '):].strip()
    # Drop any trailing template arg (e.g. extent), keep just the element.
    if ',' in inner:
        inner = inner.split(',', 1)[0].strip()
    # Normalise leading `whiteout::` typedef so the lookup table hits.
    inner_short = inner.removeprefix('whiteout::')
    return _SPAN_SCALAR_TABLE.get(inner_short) or _SPAN_SCALAR_TABLE.get(inner)


def _is_vector_u8(t: TypeRef) -> bool:
    if t.kind != TypeKind.VECTOR:
        return False
    return t.element.kind == TypeKind.PRIMITIVE and \
           _short_name(t.element.cpp_text) in ('u8', 'unsigned char')


def _is_string_param(t: TypeRef) -> bool:
    return t.kind == TypeKind.STRING


# Capture `T` from canonical spellings like
#   `std::function<void(whiteout::interfaces::HttpResponse)>`
#   `std::function<void()>`
# Returns the short name of T (e.g. "HttpResponse"), or "void" for the
# no-arg form, or '' when the spelling isn't a function callback.
_FUNCTION_CALLBACK_RE = re.compile(r'std::function\s*<\s*void\s*\((?P<args>[^)]*)\)\s*>')


def _extract_callback_target(cpp_text: str) -> str:
    m = _FUNCTION_CALLBACK_RE.search(cpp_text)
    if m is None:
        return ''
    args = m.group('args').strip()
    if not args:
        return 'void'  # std::function<void()> — Runnable in Java
    # Strip the parameter name if present (`HttpResponse r` → `HttpResponse`).
    # The canonical form is just the type — but be defensive.
    args = args.split()[0]
    return _short_name(args)


def collect_methods(cursor, bind_class, known_classes, known_enums,
                    remember_containers, mode: str | bool,
                    known_templates: dict[str, str] | None = None,
                    class_ann: dict | None = None):
    """Walk public CXX_METHOD / CONSTRUCTOR cursors on a class and add them
    to bind_class.methods / .constructors.

    `mode` controls overload selection:
        'buffer_only' — when multiple overloads exist, prefer ones taking
                        std::span<const u8> over std::string (path-based).
        True (or any) — bind everything not marked @bind skip.
    """
    from clang import cindex
    from clang.cindex import CursorKind

    # Group method cursors by name to detect overloads.
    methods_by_name: dict[str, list] = {}
    constructors: list = []

    for child in cursor.get_children():
        if child.access_specifier != cindex.AccessSpecifier.PUBLIC:
            continue
        if child.kind == CursorKind.CXX_METHOD:
            # Skip C++ operators (operator=, operator==, ...) — they need
            # special handling per backend and are rarely useful in JS/Py.
            if child.spelling.startswith('operator'):
                continue
            methods_by_name.setdefault(child.spelling, []).append(child)
        elif child.kind == CursorKind.CONSTRUCTOR:
            constructors.append(child)

    def make_param(arg_cursor) -> BindMethodParam:
        cpp = arg_cursor.type.get_canonical().spelling
        # Preserve std::span<...> and std::string& signatures literally —
        # canonical strips the const-ref but the basic shape is fine.
        cpp_raw = arg_cursor.type.spelling
        if 'span' in cpp_raw:
            cpp = cpp_raw  # don't canonicalise span (it'd lose template args)
        else:
            cpp = _preferred_type_text(cpp, cpp_raw)
        tref = classify_type(cpp, known_classes, known_enums, known_templates)
        remember_containers(tref)
        # Detect std::function<...> callback shapes. The JNI backend
        # turns these into Java functional-interface params (Consumer<T>,
        # Runnable, etc.) and generates the matching wrapper class.
        callback_target = _extract_callback_target(cpp)
        # A default value shows up as an expression child of the param
        # cursor. Different default forms produce different cursor kinds
        # (UNEXPOSED_EXPR for `pool = nullptr`, INIT_LIST_EXPR for `opts =
        # {}`, CALL_EXPR for `opts = CreateOptions()`, INTEGER_LITERAL for
        # `n = 0`, …); accept any cursor whose kind name carries `_EXPR`
        # or `_LITERAL` so we don't have to enumerate them all.
        def _is_default_expr(c):
            kn = c.kind.name
            return '_EXPR' in kn or '_LITERAL' in kn
        has_default = any(_is_default_expr(c) for c in arg_cursor.get_children())
        tokens = [t.spelling for t in arg_cursor.get_tokens()]
        default_expr = (''.join(tokens[tokens.index('=') + 1:])
                        if has_default and '=' in tokens else '')
        tref.form = _form_of(arg_cursor.type)
        param = BindMethodParam(
            name=arg_cursor.spelling or 'arg',
            type=tref,
            has_default=has_default,
            default_expr=default_expr,
            cpp_raw=cpp_raw,
            span_scalar=_span_scalar(tref),
            callback_target=callback_target,
        )
        param.role = _param_role(param)
        return param

    def _has_pointer_param(o) -> bool:
        """True if the overload has any pointer parameter (`Foo*`).
        Pointers are typically used for diagnostic outputs (`std::string*`)
        or unbindable resources (`WorkerPool*`); skip them."""
        for a in o.get_arguments():
            spelling = a.type.spelling
            if '*' in spelling and 'span' not in spelling:
                return True
        return False

    def _is_interface_pointer(p):
        return 'interfaces::' in p.cpp_raw

    def _bindable(p):
        if p.span_scalar is not None:
            return True
        if '*' in p.cpp_raw:
            return _is_interface_pointer(p)
        return True

    def _try_emit_overload(name, chosen, method_ann, total_overloads,
                            name_suffix=''):
        """Render one overload into a BindMethod and append it to
        bind_class.methods. Returns True if emitted, False if filtered
        (unbindable return, pointer-return, vector<array>, etc.)."""
        ret_cpp = chosen.result_type.get_canonical().spelling
        ret_raw = chosen.result_type.spelling
        dropped_as = (name if total_overloads == 1 else
                      name + '_' + '_'.join(a.spelling or 'arg' for a in chosen.get_arguments()))
        if ('*' in ret_cpp and 'span' not in ret_cpp) \
                or ('*' in ret_raw and 'span' not in ret_raw):
            bind_class.dropped_methods.append((dropped_as, f'returns a pointer ({ret_raw})'))
            return False
        ret_cpp = _preferred_type_text(ret_cpp, ret_raw)
        ret = classify_type(ret_cpp, known_classes, known_enums, known_templates)
        return_is_reference = ret_cpp.rstrip().endswith('&')

        def _vector_of_array(t):
            if t.kind in (TypeKind.VECTOR, TypeKind.NESTED_VEC):
                if t.element.kind == TypeKind.ARRAY:
                    return t.kind == TypeKind.NESTED_VEC or not is_flat_array(t.element)
                return _vector_of_array(t.element)
            return False
        if _vector_of_array(ret):
            bind_class.dropped_methods.append((dropped_as, f'returns a vector of arrays ({ret_raw})'))
            return False
        remember_containers(ret)

        all_params = [make_param(a) for a in chosen.get_arguments()]
        params = list(all_params)
        while params and params[-1].has_default and '*' in params[-1].cpp_raw \
                and not _is_interface_pointer(params[-1]):
            params.pop()
        trimmed = len(params) < len(all_params)

        if not all(_bindable(p) for p in params):
            bad = next(p for p in params if not _bindable(p))
            bind_class.dropped_methods.append(
                (dropped_as, f'pointer parameter {bad.name} ({bad.cpp_raw})'))
            return False

        bytes_in = any(p.span_scalar is not None for p in params)
        bytes_out = _is_vector_u8(ret) or (
            ret.kind == TypeKind.OPTIONAL and _is_vector_u8(ret.element))
        optional_class_return = (
            ret.kind == TypeKind.OPTIONAL
            and ret.element is not None
            and ret.element.kind in (TypeKind.NESTED, TypeKind.UNKNOWN)
        )

        try:
            from clang.cindex import ExceptionSpecificationKind as _ESK
            _spec = chosen.exception_specification_kind
            is_noexcept = _spec in (
                _ESK.BASIC_NOEXCEPT,
                _ESK.COMPUTED_NOEXCEPT,
                _ESK.DYNAMIC_NONE,
                _ESK.UNEVALUATED,
            )
        except Exception:
            is_noexcept = False

        ret.form = _form_of(chosen.result_type)
        doc_text = extract_doc(chosen.raw_comment)
        fails = method_ann.get('fails', '')
        if fails and not _fails_fits(fails, ret):
            # An overload with no `@bind` of its own inherits the first's;
            # `write(path) -> bool` marks `false`, which a `write() -> bytes`
            # beside it cannot report. Written on the overload itself, the
            # mismatch is an error.
            if parse_annotations(chosen.raw_comment, _where(chosen)).get('fails'):
                raise AnnotationError(f'{_where(chosen)}: @bind fails={fails} does not '
                                      f'fit a method returning {ret_raw}')
            fails = ''
        bind_class.methods.append(BindMethod(
            name=method_ann.get('rename', name) + name_suffix,
            cpp_name=name,
            overload_group=name,
            location=_where(chosen),
            fails=fails,
            retains=method_ann.get('retains', ''),
            doc_info=parse_doc(doc_text),
            return_type=ret,
            params=params,
            is_const=chosen.is_const_method(),
            is_static=chosen.is_static_method(),
            bytes_in=bytes_in,
            bytes_out=bytes_out,
            needs_wrapper=trimmed or optional_class_return,
            is_overloaded=(total_overloads > 1),
            return_is_reference=return_is_reference,
            is_noexcept=is_noexcept,
            annotations=dict(method_ann),
            doc=doc_text,
        ))
        return True

    def overload_ann(o, first: dict) -> dict:
        """An overload's own directives; one with no `@bind` of its own takes
        the first overload's, except `skip`, which only skips its own."""
        own = parse_annotations(o.raw_comment, _where(o))
        check_place(own, 'method', _where(o))
        if own:
            return own
        return {k: v for k, v in first.items() if k != 'skip'}

    for name, overloads in methods_by_name.items():
        method_ann = parse_annotations(overloads[0].raw_comment, _where(overloads[0]))
        check_place(method_ann, 'method', _where(overloads[0]))
        if all(overload_ann(o, method_ann).get('skip') for o in overloads):
            continue

        # `buffer_only` mode (BLP/JPEG/PNG writers): pick exactly ONE
        # buffer-returning overload to expose. Everywhere else we emit
        # every bindable overload, disambiguated by the first non-default
        # param name(s) — Java natively supports overloading by signature,
        # so the C symbol is the only thing that needs uniqueness.
        if mode == 'buffer_only' and len(overloads) > 1:
            chosen = None
            for o in overloads:
                ps = list(o.get_arguments())
                if not ps:
                    continue
                first_cpp = ps[0].type.spelling
                if 'span' in first_cpp and ('u8' in first_cpp
                                             or 'uint8_t' in first_cpp):
                    chosen = o
                    break
            if chosen is None:
                for o in overloads:
                    ps = list(o.get_arguments())
                    if ps and 'string' not in ps[0].type.spelling:
                        chosen = o
                        break
            if chosen is None:
                chosen = overloads[0]
            chosen_ann = overload_ann(chosen, method_ann)
            if not chosen_ann.get('skip'):
                _try_emit_overload(name, chosen, chosen_ann, len(overloads))
            continue

        # Collapse const/non-const overload pairs with identical param
        # type signatures: Java has no const-overloading, so a single
        # entry suffices. Prefer the const variant — it's the read-only
        # face, matches reasonable callers' default expectation.
        by_sig: dict[str, list] = {}
        for o in overloads:
            type_sig = '|'.join(
                a.type.get_canonical().spelling for a in o.get_arguments())
            by_sig.setdefault(type_sig, []).append(o)
        deduped: list = []
        for _sig, group in by_sig.items():
            if len(group) > 1:
                const_first = sorted(
                    group, key=lambda o: not o.is_const_method())
                deduped.append(const_first[0])
            else:
                deduped.append(group[0])
        overloads_to_emit = deduped

        # Standard path: walk every (deduped) overload, skipping ones
        # with raw pointer params (diagnostic outputs / unbindable
        # resources).
        emitted = 0
        seen_param_sigs: set = set()
        error_variants: list = []   # (cursor, dropped name, reason)
        emitted_cursors: list = []  # (cursor, BindMethod)
        for o in overloads_to_emit:
            o_ann = overload_ann(o, method_ann)
            if o_ann.get('skip'):
                continue
            if _has_pointer_param(o):
                # Allow whiteout::interfaces::X* pointers — those route
                # through the NativeHandled / *Bridge dispatch layer.
                params_iter = list(o.get_arguments())
                if not all(('interfaces::' in p.type.spelling)
                           or '*' not in p.type.spelling
                           or 'span' in p.type.spelling
                           for p in params_iter):
                    bad = next(p for p in params_iter
                               if '*' in p.type.spelling and 'span' not in p.type.spelling
                               and 'interfaces::' not in p.type.spelling)
                    dropped = (name if len(overloads) == 1 else
                               name + '_' + '_'.join(a.spelling or 'arg' for a in params_iter))
                    why = f'pointer parameter {bad.spelling} ({bad.type.spelling})'
                    if _error_param_index(params_iter) >= 0:
                        error_variants.append((o, dropped, why))
                    else:
                        bind_class.dropped_methods.append((dropped, why))
                    continue

            # Build a coarse signature key (param-name list) so two
            # overloads producing the same C symbol collide cleanly. The
            # _N suffix is only added once we hit a real collision.
            sig_key = '_'.join(
                (a.spelling or 'arg') for a in o.get_arguments())
            suffix = ''
            if sig_key in seen_param_sigs:
                # Tiebreaker if param names collide too — shouldn't
                # happen in our codebase but keep the symbol unique.
                suffix = f'_dup{emitted + 1}'
            elif emitted > 0:
                # First overload: no suffix (keeps the common name).
                # Subsequent ones: use the param-name list as a suffix
                # (mirrors the ctor pattern, e.g. `write_frames_opts`).
                suffix = f'_{sig_key}' if sig_key else f'_overload{emitted + 1}'
            seen_param_sigs.add(sig_key)

            if _try_emit_overload(name, o, o_ann, len(overloads), suffix):
                emitted += 1
                emitted_cursors.append((o, bind_class.methods[-1]))
        # An overload that only adds a `std::string* error` is how its failing
        # sibling tells why; the sibling's bindings call it (P3.3 / P6).
        for o, dropped, why in error_variants:
            if not _pair_error_variant(o, emitted_cursors):
                bind_class.dropped_methods.append((dropped, why))
        continue

    # Non-default constructors. Skip:
    #   - the implicit default ctor (already emitted separately)
    #   - copy / move constructors (PImpl classes have these deleted, and
    #     binding them would fail to compile)
    #   - any ctor taking std::string& (path-based)  — unless the class is
    #     `@bind ctors=string`, used for openers like `OsFileSystem(root)`.
    #   - any ctor taking an UNKNOWN type (e.g. WorkerPool* — not bound)
    ctors_modes = (class_ann or {}).get('ctors', '')
    if not isinstance(ctors_modes, str):
        ctors_modes = ''
    allow_string_ctors = 'string' in ctors_modes
    for ctor in constructors:
        if ctor.is_copy_constructor() or ctor.is_move_constructor():
            continue
        params = list(ctor.get_arguments())
        if not params:
            continue
        param_objs = [make_param(p) for p in params]
        if any(_is_string_param(p.type) for p in param_objs) and not allow_string_ctors:
            continue
        # UNKNOWN params are typically un-bindable (raw pointers to types
        # the codegen doesn't model). EXCEPTION: `whiteout::interfaces::X*`
        # is routed through the host bindings' NativeHandled/*Bridge
        # dispatch layer — those are bindable.
        if any(p.type.kind == TypeKind.UNKNOWN and not _is_interface_pointer(p)
               for p in param_objs):
            continue
        ctor_ann = parse_annotations(ctor.raw_comment, _where(ctor))
        check_place(ctor_ann, 'method', _where(ctor))
        retains = ctor_ann.get('retains', '')
        if retains and retains not in {p.name for p in param_objs}:
            raise AnnotationError(f'{_where(ctor)}: @bind retains={retains} names no parameter')
        bind_class.constructors.append(BindConstructor(params=param_objs, retains=retains))


def parse_module(config: ModuleConfig, repo_root: Path) -> BindModule:
    repo_root = repo_root.resolve()
    headers = [(repo_root / h).resolve() for h in config.headers]

    idx = cindex.Index.create()

    # Compose a tiny umbrella TU that includes every header. Faster than parsing
    # each header in isolation and avoids "header doesn't include what it uses"
    # follow-on issues.
    umbrella = '\n'.join(f'#include "{h.as_posix()}"' for h in headers) + '\n'
    args = [
        '-std=c++20', '-x', 'c++',
        '-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH',
        # Storage backends have #error guards that require their feature
        # macro. Define them here so the codegen can parse the headers
        # regardless of how the cmake build is configured.
        '-DWHITEOUT_HAS_MPQ=1',
        '-DWHITEOUT_HAS_CASC=1',
    ]
    for inc in config.include_dirs:
        args.append(f'-I{(repo_root / inc).as_posix()}')

    # The pip-installed `libclang` package ships the .dylib/.so but NOT the
    # clang builtin headers (stdarg.h, stddef.h, …). Without those, libclang
    # fails to expand <wchar.h>/<stdlib.h> reached transitively from <string>
    # and the AST degrades — std::string parameters get parsed as int, and
    # qualified names like `whiteout::T` come back as `std::whiteout::T`.
    # Point libclang at a real clang's resource dir so its builtin headers
    # resolve. macOS additionally needs `-isysroot` for the SDK path.
    if sys.platform != 'win32':
        # WHITEOUT_CLANG names one that is not plain `clang` (CI: `clang-14`).
        clang_probe = (['xcrun', 'clang'] if sys.platform == 'darwin'
                       else [os.environ.get('WHITEOUT_CLANG') or 'clang'])
        try:
            resource_dir = subprocess.check_output(
                clang_probe + ['-print-resource-dir'],
                stderr=subprocess.DEVNULL,
            ).decode().strip()
            if resource_dir and os.path.isdir(resource_dir):
                args.append(f'-resource-dir={resource_dir}')
        except (OSError, subprocess.CalledProcessError):
            pass  # No clang on PATH — libclang will fall back to its search.
        if sys.platform == 'darwin':
            try:
                sdk_path = subprocess.check_output(
                    ['xcrun', '--show-sdk-path'],
                    stderr=subprocess.DEVNULL,
                ).decode().strip()
                if sdk_path:
                    args.extend(['-isysroot', sdk_path])
            except (OSError, subprocess.CalledProcessError):
                pass

    tu = idx.parse('umbrella.cpp', args=args,
                   unsaved_files=[('umbrella.cpp', umbrella)],
                   options=cindex.TranslationUnit.PARSE_DETAILED_PROCESSING_RECORD)

    # Hard errors (warnings are fine). One in a header of this repo means the
    # IR may be wrong, so the driver fails on it. libclang 18 against the MSVC
    # STL reports about ten per module that leave our declarations intact:
    # those print as one line and fail only under `--strict`.
    clang_errors: list[tuple[bool, str]] = []
    for d in tu.diagnostics:
        if d.severity < 3:
            continue
        where = d.location.file.name if d.location.file else ''
        try:
            in_repo = bool(where) and Path(where).resolve().is_relative_to(repo_root)
        except (OSError, ValueError):
            in_repo = False
        clang_errors.append((in_repo, f'{d.spelling} @ {d.location}'))
    for in_repo, text in clang_errors:
        if in_repo:
            print(f'  clang error: {text}')
    outside = sum(1 for in_repo, _ in clang_errors if not in_repo)
    if outside:
        print(f'  {config.name}: {outside} clang error(s) in system headers '
              f'(first: {next(t for r, t in clang_errors if not r)})')

    module = BindModule(
        name=config.name,
        js_prefix=config.js_prefix,
        cpp_namespace=config.cpp_namespace,
        embind_block=config.embind_block,
        headers=config.headers,
        skip_vector_js_names=list(config.skip_vector_js_names),
        skip_class_js_names=list(config.skip_class_js_names),
        pyi_class_extras=dict(config.pyi_class_extras),
        pyi_root_imports=list(config.pyi_root_imports),
        clang_errors=clang_errors,
    )

    # First pass: collect every @bind-annotated class and enum so we know
    # which names are "known" when classifying field types.
    # Each tuple: (cursor, annotations, cpp_qualifier, cpp_namespace).
    raw_classes:   list[tuple[cindex.Cursor, dict, str, str]] = []
    raw_enums:     list[tuple[cindex.Cursor, dict, str, str]] = []
    raw_constants: list[tuple[cindex.Cursor, dict, str, str]] = []
    # @bind value_template — class templates whose instantiations the parser
    # later materialises as concrete classes. Stored separately so they
    # don't accidentally get bound as if they were complete classes.
    raw_templates: list[tuple[cindex.Cursor, dict, str, str]] = []

    auto_skip = set(config.auto_bind_skip)

    def _should_bind(ann: dict, child_qual: str, scope_qual: str, cpp_ns: str) -> bool:
        """Decide whether a type at `scope_qual::child_qual` is bound.

        `cpp_ns` is the FULL C++ namespace the type lives in, e.g.
        'whiteout::m2'. Auto-bind only fires when this matches the module's
        configured cpp_namespace.
        """
        if ann.get('skip'):
            return False
        if is_bound(ann):
            return True
        if not config.auto_bind:
            return False
        if cpp_ns != config.cpp_namespace:
            return False
        if scope_qual:
            return False  # nested types must opt in explicitly
        if child_qual.split('::')[-1] in auto_skip:
            return False
        return True

    def visit(cursor: cindex.Cursor, scope_qual: str = '', cpp_ns: str = ''):
        for child in cursor.get_children():
            if not _is_under_paths(child, headers):
                if child.kind == CursorKind.NAMESPACE:
                    new_ns = (cpp_ns + '::' if cpp_ns else '') + child.spelling
                    visit(child, scope_qual, new_ns)
                continue
            ann = parse_annotations(child.raw_comment, _where(child))

            if child.kind == CursorKind.NAMESPACE:
                new_ns = (cpp_ns + '::' if cpp_ns else '') + child.spelling
                visit(child, scope_qual, new_ns)

            elif child.kind in (CursorKind.STRUCT_DECL, CursorKind.CLASS_DECL,
                                CursorKind.CLASS_TEMPLATE):
                if not child.spelling:
                    continue
                qual = (scope_qual + '::' if scope_qual else '') + child.spelling
                is_def = child.is_definition() or child.kind == CursorKind.CLASS_TEMPLATE
                if is_def:
                    if (child.kind == CursorKind.CLASS_TEMPLATE
                            and ann.get('value_template')):
                        raw_templates.append((child, ann, qual, cpp_ns))
                    elif (_should_bind(ann, qual, scope_qual, cpp_ns)
                            and child.kind != CursorKind.CLASS_TEMPLATE):
                        raw_classes.append((child, ann, qual, cpp_ns))
                    # Recurse INTO the struct/class for nested types — keep
                    # cpp_ns the same (we're inside a class, not a namespace).
                    visit(child, qual, cpp_ns)

            elif child.kind == CursorKind.ENUM_DECL:
                if not child.spelling:
                    continue
                qual = (scope_qual + '::' if scope_qual else '') + child.spelling
                if child.is_definition() and _should_bind(ann, qual, scope_qual, cpp_ns):
                    raw_enums.append((child, ann, qual, cpp_ns))

            elif child.kind == CursorKind.TYPE_ALIAS_DECL:
                if is_bound(ann):
                    raw_classes.append((child, ann, child.spelling, cpp_ns))

            elif child.kind == CursorKind.VAR_DECL:
                if is_bound(ann):
                    qual = (scope_qual + '::' if scope_qual else '') + child.spelling
                    raw_constants.append((child, ann, qual, cpp_ns))

    visit(tu.cursor)

    known_classes = {q for (_, _, q, _) in raw_classes}
    known_enums   = {q for (_, _, q, _) in raw_enums}

    # Build BindTemplate IR for every `@bind value_template` class template.
    # We record the field list with the type-parameter spelling preserved so
    # we can substitute it later when synthesising concrete instantiations.
    templates: dict[str, BindTemplate] = {}             # cpp_short -> BindTemplate
    known_templates: dict[str, str] = {}                # spelling -> fully-qualified
    for cursor, ann, qual, ns in raw_templates:
        # The template parameter spelling (almost always 'T').
        type_param = 'T'
        for c in cursor.get_children():
            if c.kind == CursorKind.TEMPLATE_TYPE_PARAMETER:
                type_param = c.spelling or 'T'
                break
        # Detect a single public base class — its fields are flattened into
        # every instantiation so AnimationTrack<T> picks up
        # AnimationTrackBase's interpolationType/globalSequenceId/timestamps.
        base_qual = ''
        for c in cursor.get_children():
            if c.kind == CursorKind.CXX_BASE_SPECIFIER:
                base_qual = c.type.get_canonical().spelling
                break
        # Walk fields, preserving the raw template-parameter spelling in
        # cpp_text_template (libclang gives us 'std::vector<T>' literally for
        # template members).
        tpl_fields: list[BindTemplateField] = []
        def collect_template_fields(c):
            for member in c.get_children():
                if member.kind == CursorKind.FIELD_DECL:
                    if member.access_specifier in (
                            cindex.AccessSpecifier.PRIVATE,
                            cindex.AccessSpecifier.PROTECTED):
                        continue
                    f_ann = parse_annotations(member.raw_comment, _where(member))
                    f_wem = parse_wem(member.raw_comment, _where(member))
                    check_place(f_ann, 'field', _where(member))
                    check_place(f_wem, 'field', _where(member), 'wem')
                    if f_ann.get('skip'):
                        continue
                    tpl_fields.append(BindTemplateField(
                        name=f_ann.get('rename', member.spelling),
                        cpp_name=member.spelling,
                        cpp_text_template=member.type.spelling,
                        doc=extract_doc(member.raw_comment),
                        wem=f_wem,
                    ))
                elif member.kind in (CursorKind.UNION_DECL,
                                     CursorKind.STRUCT_DECL) \
                        and _anonymous(member):
                    collect_template_fields(member)
        collect_template_fields(cursor)
        # Parse the explicit instantiate=A;B;C list (canonicalising the
        # tokens lightly — we just trim whitespace; classify_type will do
        # the rest).
        inst_raw = ann.get('instantiate', '')
        instantiate = [s.strip() for s in inst_raw.split(';') if s.strip()]
        tpl = BindTemplate(
            cpp_short=cursor.spelling,
            cpp_qualifier=qual,
            cpp_namespace=ns,
            type_param=type_param,
            fields=tpl_fields,
            instantiate=instantiate,
            base_cpp_qualifier=base_qual,
            doc=extract_doc(cursor.raw_comment),
        )
        templates[cursor.spelling] = tpl
        # Spelling variants classify_type may see for this template — by the
        # short name, namespace-prefixed, or fully-qualified.
        full_qual = (ns + '::' + qual) if ns else qual
        known_templates[cursor.spelling] = full_qual
        known_templates[qual] = full_qual
        known_templates[full_qual] = full_qual

    # Second pass: build the IR objects and discover container types.
    vector_types: dict[str, TypeRef] = {}    # cpp_text -> TypeRef
    # Collected during field walking; consumed by the third pass that
    # materialises a concrete BindClass per (template, T) tuple.
    instantiations: dict[str, tuple[BindTemplate, TypeRef]] = {}  # cpp_text -> (template, T-TypeRef)

    def remember_containers(t: TypeRef):
        """Walk a type and remember every container we'll need to register."""
        if t.kind in (TypeKind.VECTOR, TypeKind.NESTED_VEC):
            vector_types.setdefault(t.cpp_text, t)
            remember_containers(t.element)
        elif t.kind == TypeKind.ARRAY:
            # Embind reads a std::array field as a vector of its element, so
            # that vector must be registered. Others already are; the wrapped
            # scalars (`f16`, ...) and arrays of them are not.
            e = t.element
            if e is not None and (e.wrapper or (is_scalar_array(e) and e.element.wrapper)):
                vec = TypeRef(cpp_text=f'std::vector<{e.wrapper or e.cpp_text}>',
                              kind=TypeKind.VECTOR, element=e)
                vector_types.setdefault(vec.cpp_text, vec)
            remember_containers(t.element)
        elif t.kind == TypeKind.NESTED and t.element is not None:
            # A NESTED with .element set is a value_template instantiation
            # produced by classify_type. Record it for later synthesis,
            # but only when the template argument is itself bindable —
            # `Track<UnboundType>` would generate a class name like
            # `MdxTrack<UnboundType>` (containing `<>` chars) which breaks
            # downstream identifier generation and filenames.
            tpl = _template_for_instantiation(t.cpp_text, templates)
            if tpl is not None and t.element.kind != TypeKind.UNKNOWN:
                instantiations.setdefault(t.cpp_text, (tpl, t.element))
            remember_containers(t.element)

    # Build enums.
    for cursor, ann, qual, ns in raw_enums:
        check_place(ann, 'enum', _where(cursor))
        check_place(parse_wem(cursor.raw_comment, _where(cursor)), 'enum', _where(cursor), 'wem')
        bind_enum = BindEnum(
            cpp_qualifier=qual,
            cpp_namespace=ns,
            js_name=ann.get('js_name') or js_name_for_enum(qual, config.js_prefix),
            doc=extract_doc(cursor.raw_comment),
            doc_info=parse_doc(extract_doc(cursor.raw_comment)),
            java_package=ann.get('java_package', '') or '',
            is_flags='flags' in ann,
            is_open='closed' not in ann and not config.closed_enums,
            underlying=_enum_underlying(cursor),
            wem=parse_wem(cursor.raw_comment),
            values=[
                BindEnumValue(
                    js_name=v.spelling,
                    cpp_qualifier=f'{qual}::{v.spelling}',
                    doc=extract_doc(v.raw_comment),
                    value=int(v.enum_value),
                )
                for v in cursor.get_children()
                if v.kind == CursorKind.ENUM_CONSTANT_DECL
            ],
        )
        module.enums.append(bind_enum)

    # Build classes.
    for cursor, ann, qual, ns in raw_classes:
        check_place(ann, 'class', _where(cursor))
        check_place(parse_wem(cursor.raw_comment, _where(cursor)), 'class', _where(cursor), 'wem')
        # Auto-detect missing public default constructor: when the class
        # declares any ctor and none of them are no-arg public, py::init<>()
        # would fail to compile. Annotating @bind no_default_ctor overrides
        # (forces suppression even if the class technically has one).
        declared_ctors = [c for c in cursor.get_children()
                          if c.kind == CursorKind.CONSTRUCTOR]
        has_public_default = any(
            c.is_default_constructor()
            and c.access_specifier == cindex.AccessSpecifier.PUBLIC
            for c in declared_ctors
        ) or not declared_ctors   # implicit-default when no ctors declared
        auto_no_default = not has_public_default

        # Move-only detection: a class is move-only if its copy constructor
        # is explicitly deleted. libclang exposes this via
        # `is_deleted_method()` on the cursor (where available).
        def _ctor_is_deleted(c):
            return getattr(c, 'is_deleted_method', lambda: False)()
        auto_move_only = any(
            c.is_copy_constructor() and _ctor_is_deleted(c)
            for c in declared_ctors
        )

        bind_class = BindClass(
            cpp_qualifier=qual,
            cpp_namespace=ns,
            js_name=ann.get('js_name') or js_name_for_class(qual, config.js_prefix),
            is_value_object='value_object' in ann or 'record' in ann,
            is_record='record' in ann,
            doc=extract_doc(cursor.raw_comment),
            base_class=ann.get('extends', ''),
            no_default_ctor=auto_no_default or 'no_default_ctor' in ann,
            release_gil_on_destroy='release_gil_on_destroy' in ann,
            release_gil='release_gil' in ann,
            is_move_only=auto_move_only or 'move_only' in ann,
            is_subclassable='subclassable' in ann,
            jni_package=ann.get('jni_package', '') or '',
            java_package=ann.get('java_package', '') or '',
            wem=parse_wem(cursor.raw_comment),
            doc_info=parse_doc(extract_doc(cursor.raw_comment)),
            kind=('record' if 'record' in ann
                  else 'interface' if 'subclassable' in ann
                  else 'data' if 'data' in ann
                  else 'service' if ann.get('methods')
                  else 'data'),
        )

        # `fields=x;y;z` on the class annotation overrides AST inspection.
        # Required for types whose members live in anonymous unions/structs
        # (Vector3f, Quaternion) — libclang doesn't expose them as direct
        # FIELD_DECLs of the parent struct.
        explicit_fields = ann.get('fields')
        if explicit_fields:
            for fname in explicit_fields.split(';'):
                fname = fname.strip()
                if not fname:
                    continue
                bind_class.fields.append(BindField(
                    name=fname,
                    cpp_name=fname,
                    type=TypeRef(cpp_text='f32', kind=TypeKind.PRIMITIVE),
                ))
            module.classes.append(bind_class)
            continue

        # type_alias decls have no children; require explicit fields=.
        if cursor.kind == CursorKind.TYPE_ALIAS_DECL:
            module.classes.append(bind_class)
            continue

        # Walk struct fields. Recurse into anonymous unions/structs so we pick
        # up named members hidden inside them. Skip private/protected fields
        # (Embind can't take the address of them anyway).
        def alternatives(c):
            """Members of `c`; of an anonymous union, only its first
            alternative: the others name the same storage again
            (`m2::CompatQuaternion`: x, y, z, w or `data`), and a value
            carrying both would write it twice."""
            members = [m for m in c.get_children()
                       if m.kind in (CursorKind.FIELD_DECL, CursorKind.UNION_DECL,
                                     CursorKind.STRUCT_DECL)]
            if c.kind == CursorKind.UNION_DECL and _anonymous(c):
                return members[:1]
            return list(c.get_children())

        def collect_fields(c):
            for member in alternatives(c):
                if member.kind == CursorKind.FIELD_DECL:
                    if member.access_specifier in (
                            cindex.AccessSpecifier.PRIVATE,
                            cindex.AccessSpecifier.PROTECTED):
                        continue
                    field_ann = parse_annotations(member.raw_comment, _where(member))
                    field_wem = parse_wem(member.raw_comment, _where(member))
                    check_place(field_ann, 'field', _where(member))
                    check_place(field_wem, 'field', _where(member), 'wem')
                    if field_ann.get('skip'):
                        continue
                    cpp = member.type.get_canonical().spelling
                    tref = classify_type(cpp, known_classes, known_enums,
                                         known_templates)
                    # Skip fields whose type can't be cleanly bound across
                    # backends — e.g. vector<array<T,N>> needs a specially-
                    # named container plus per-element conversions. Raw
                    # pointers too: classify_type strips the `*`, so
                    # `const char*` would otherwise bind as a `char` scalar.
                    is_pointer = member.type.get_canonical().kind == CXTypeKind.POINTER
                    if is_pointer or _has_unbindable_inner(tref):
                        bind_class.unbindable_fields.append(
                            (member.spelling, cpp, field_wem,
                             extract_doc(member.raw_comment),
                             len(bind_class.fields)))
                        continue
                    remember_containers(tref)
                    tref.form = _form_of(member.type)
                    # libclang reports the offset in BITS; we want bytes.
                    # Negative values mean libclang couldn't determine the
                    # offset (templated, bitfield in a packed struct, …).
                    try:
                        bit_off = member.get_field_offsetof()
                    except Exception:
                        bit_off = -1
                    byte_off = bit_off // 8 if bit_off is not None and bit_off >= 0 \
                                            else None
                    bind_class.fields.append(BindField(
                        name=field_ann.get('rename', member.spelling),
                        cpp_name=member.spelling,
                        type=tref,
                        array_with_view=bool(field_ann.get('array_with_view')),
                        doc=extract_doc(member.raw_comment),
                        doc_info=parse_doc(extract_doc(member.raw_comment)),
                        byte_offset=byte_off,
                        wem=field_wem,
                    ))
                elif member.kind in (CursorKind.UNION_DECL, CursorKind.STRUCT_DECL) \
                        and _anonymous(member):
                    collect_fields(member)
        collect_fields(cursor)

        # ModuleConfig.properties: a private value behind a getter/setter pair.
        public_methods = {m.spelling for m in cursor.get_children()
                          if m.kind == CursorKind.CXX_METHOD
                          and m.access_specifier == cindex.AccessSpecifier.PUBLIC}
        have = {f.cpp_name for f in bind_class.fields}
        # The field stands for these methods, which would collide with its
        # accessors in a language that names them alike (Rust's `version()`).
        covered_methods: set[str] = set()
        for pname, ptype, getter, setter in config.properties:
            if getter in public_methods and setter in public_methods and pname not in have:
                covered_methods |= {getter, setter, 'set' + pname[:1].upper() + pname[1:]}
                bind_class.fields.append(BindField(
                    name=pname, cpp_name=pname,
                    type=classify_type(ptype, known_classes, known_enums, known_templates),
                    doc=f'The value `{getter}()` reads and `{setter}()` sets.',
                    accessors=(getter, setter)))

        # Whole-struct sizeof. libclang returns negative numbers for
        # incomplete / template-instantiated types where it can't compute.
        try:
            type_size = cursor.type.get_size()
        except Exception:
            type_size = -1
        if type_size is not None and type_size > 0:
            bind_class.byte_size = type_size

        # POD-ness drives whether downstream backends can safely use
        # bitwise copy (memcpy) instead of the C++ copy-assignment
        # operator. libclang's `is_pod()` inspects *every* member
        # (including private/protected) so a class with a private
        # `std::string` correctly reports False even when we didn't
        # bind that member.
        try:
            bind_class.is_pod = bool(cursor.type.is_pod())
        except Exception:
            bind_class.is_pod = False

        # Walk methods + non-default constructors when the class has been
        # explicitly @bind'd with `methods` (we don't auto-bind methods on
        # auto_bind'd classes — too easy to expose internal implementation
        # details).
        if ann.get('methods'):
            collect_methods(cursor, bind_class, known_classes, known_enums,
                            remember_containers, ann.get('methods'),
                            known_templates=known_templates,
                            class_ann=ann)
            if covered_methods:
                bind_class.methods = [m for m in bind_class.methods
                                      if m.cpp_name not in covered_methods]

        module.classes.append(bind_class)

    # Build constants.
    for cursor, ann, qual, ns in raw_constants:
        check_place(ann, 'constant', _where(cursor))
        module.constants.append(BindConstant(
            js_name=ann.get('js_name') or (config.js_prefix + cursor.spelling),
            cpp_expr=ann.get('cpp_expr', qual),
            cpp_type='u32',
            doc=extract_doc(cursor.raw_comment),
        ))

    # Synthesise concrete classes for every (template, T) instantiation
    # discovered during field walking. Each concrete class is a regular
    # BindClass — emitters treat it identically to a hand-bound struct.
    # We also flatten any base-class fields into the synthesised class so
    # AnimationTrack<f32> picks up AnimationTrackBase's members.
    def _resolve_base_fields(base_qual: str) -> list[BindField]:
        if not base_qual:
            return []
        # Strip qualifiers so 'whiteout::m2::AnimationTrackBase' and
        # 'AnimationTrackBase' both match.
        candidates = {base_qual, _short_name(base_qual)}
        for cls in module.classes:
            if cls.cpp_qualifier in candidates:
                return list(cls.fields)
        return []

    def _substitute(cpp_template: str, type_param: str, value: str) -> str:
        # Whole-word substitution of the template parameter — avoid replacing
        # 'T' inside identifiers like 'TangentKey' or 'std::vector<TKey>'.
        return re.sub(rf'\b{re.escape(type_param)}\b', value, cpp_template)

    for inst_cpp_text, (tpl, t_ref) in instantiations.items():
        # Store cpp_qualifier in the relative-to-namespace form
        # ('Track<whiteout::Vector3f>') so emitters can splice in
        # cpp_namespace the same way they do for regular classes. The
        # full instantiation text (`whiteout::mdx::Track<...>`) is what
        # libclang gives us in field cpp_text — keep that around to
        # build map entries below.
        ns_prefix = tpl.cpp_namespace + '::' if tpl.cpp_namespace else ''
        synthetic_qual = (inst_cpp_text[len(ns_prefix):]
                          if inst_cpp_text.startswith(ns_prefix)
                          else inst_cpp_text)
        synthetic_js   = (config.js_prefix + tpl.cpp_short
                          + js_name_for_type(t_ref, config.js_prefix))
        bind_class = BindClass(
            cpp_qualifier=synthetic_qual,
            cpp_namespace=tpl.cpp_namespace,
            js_name=synthetic_js,
            is_value_object=False,
            doc=tpl.doc,
        )
        # Inherited base-class fields first (so the layout reads top-down
        # the way the C++ struct does).
        bind_class.fields.extend(_resolve_base_fields(tpl.base_cpp_qualifier))
        # Template-defined fields with `T` substituted.
        for tf in tpl.fields:
            substituted = _substitute(tf.cpp_text_template, tpl.type_param,
                                      t_ref.wrapper or t_ref.cpp_text)
            tref = classify_type(substituted, known_classes, known_enums,
                                 known_templates)
            if '*' in substituted or _has_unbindable_inner(tref):
                # Counted like any other dropped field, so coverage shows it.
                bind_class.unbindable_fields.append(
                    (tf.cpp_name, substituted, tf.wem, tf.doc, len(bind_class.fields)))
                continue
            remember_containers(tref)
            bind_class.fields.append(BindField(
                name=tf.name,
                cpp_name=tf.cpp_name,
                type=tref,
                doc=tf.doc,
            ))
        module.classes.append(bind_class)

    module.vector_types = list(vector_types.values())
    module.templates    = list(templates.values())

    # Post-pass: cross-reference each method's return type against the
    # class registry to flag move-only returns. Used by emit_embind to
    # decide whether the binding needs an explicit `val(std::move(...))`
    # wrap. Match by both bare qualifier ("Storage") and fully-qualified
    # ("whiteout::storages::mpq::Storage") since classify_type's cpp_text
    # form depends on whether the type lived in `known_classes`.
    move_only_keys: set[str] = set()
    for c in module.classes:
        if not c.is_move_only:
            continue
        full = (f'{c.cpp_namespace}::{c.cpp_qualifier}'
                if c.cpp_namespace else c.cpp_qualifier)
        move_only_keys.add(c.cpp_qualifier)
        move_only_keys.add(full)
    for c in module.classes:
        for m in c.methods:
            # Reference returns (e.g. `Builder& declareX(...)`) are bound
            # natively by both backends — no move-only wrapping. Skip.
            if m.return_is_reference:
                continue
            ret = m.return_type
            # Both `T` and `std::optional<T>` returns benefit — for plain T,
            # the lambda wraps with `val(std::move(...))`; for optional<T>,
            # to_optional_val<T> already moves.
            target = ret.element if ret.kind == TypeKind.OPTIONAL and ret.element else ret
            if target.cpp_text in move_only_keys:
                m.return_is_move_only = True

    _link_targets(module)
    return module


def _link_targets(module: BindModule) -> None:
    """Set `TypeRef.target` on every type that names a bound class or enum
    of this module, by its full name."""
    names: dict[str, str] = {}
    for d in list(module.classes) + list(module.enums):
        full = f'{d.cpp_namespace}::{d.cpp_qualifier}' if d.cpp_namespace else d.cpp_qualifier
        names[full] = full
        names.setdefault(d.cpp_qualifier, full)

    def link(t):
        if t is None:
            return
        if t.kind in (TypeKind.NESTED, TypeKind.ENUM, TypeKind.UNKNOWN):
            core = re.sub(r'\b(const|volatile)\b|[&*]', '', t.cpp_text).strip()
            span = re.fullmatch(r'std::span<\s*(.+?)\s*>', core)
            if span:
                core = re.sub(r'\bconst\b', '', span.group(1)).strip()
            t.target = names.get(core, '')
        link(t.element)

    for c in module.classes:
        for f in c.fields:
            link(f.type)
        for m in c.methods:
            link(m.return_type)
            for p in m.params:
                link(p.type)
        for ctor in c.constructors:
            for p in ctor.params:
                link(p.type)
