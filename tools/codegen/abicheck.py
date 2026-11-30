# SPDX-License-Identifier: BSD-3-Clause
"""Compare every native declaration in the Java, C# and Rust bindings with the
C prototype it calls.

    python -m tools.codegen.abicheck

The C headers in `bindings/c/` are the truth. Java's `FunctionDescriptor`s, C#'s
`LibraryImport` declarations and Rust's `extern "C"` blocks each restate the
signature; one that disagrees passes the wrong arguments at run time, and
nothing else notices (a wrong argument count links and runs). Each argument and
the return reduce to an ABI class: pointer, integer of a width, float, double,
or a struct passed by value. Signedness is not compared: Java has none.
"""

from __future__ import annotations

import re
import sys
from dataclasses import dataclass
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]


@dataclass(frozen=True)
class Sig:
    ret: str
    params: tuple[str, ...]

    def __str__(self) -> str:
        return f'({", ".join(self.params)}) -> {self.ret}'


@dataclass
class Decl:
    lang: str
    symbol: str
    where: str
    sig: Sig


class Tree:
    """The repo's files, with text the generator has not written yet laid
    over them, so `codegen all` can check its output before writing it."""

    def __init__(self, root: Path = REPO_ROOT, overlay: dict[str, str] | None = None):
        self.root = root
        self.overlay = overlay or {}

    def files(self, rel_dir: str, pattern: str, recursive: bool = False) -> list[str]:
        base = self.root / rel_dir
        found = set()
        if base.is_dir():
            it = base.rglob(pattern) if recursive else base.glob(pattern)
            found = {p.relative_to(self.root).as_posix() for p in it if p.is_file()}
        prefix = rel_dir.rstrip('/') + '/'
        for rel in self.overlay:
            if not rel.startswith(prefix):
                continue
            tail = rel[len(prefix):]
            if (recursive or '/' not in tail) and Path(tail).match(pattern):
                found.add(rel)
        return sorted(found)

    def read(self, rel: str) -> str:
        if rel in self.overlay:
            return self.overlay[rel]
        return (self.root / rel).read_text(encoding='utf-8')


# ── C ───────────────────────────────────────────────────────────────────────

_C_INT = {
    'int8_t': 'i8', 'uint8_t': 'i8', 'char': 'i8', 'signed char': 'i8', 'unsigned char': 'i8',
    'bool': 'i8', '_Bool': 'i8',
    'int16_t': 'i16', 'uint16_t': 'i16',
    'int32_t': 'i32', 'uint32_t': 'i32', 'int': 'i32', 'unsigned': 'i32', 'unsigned int': 'i32',
    'int64_t': 'i64', 'uint64_t': 'i64', 'size_t': 'i64', 'ptrdiff_t': 'i64',
    'intptr_t': 'i64', 'uintptr_t': 'i64',
    'float': 'f32', 'double': 'f64', 'void': 'void',
}

# By-value structs, under one name per language.
_C_STRUCTS = {'whiteout_Bytes': 'Bytes', 'whiteout_CString': 'CString'}


def _c_class(spelling: str) -> str:
    t = spelling.strip()
    if '*' in t or '(' in t:
        return 'ptr'
    t = re.sub(r'\b(const|struct|enum|volatile)\b', ' ', t).replace('std::', '')
    t = ' '.join(t.split())
    if t in _C_INT:
        return _C_INT[t]
    if t in _C_STRUCTS:
        return 'S:' + _C_STRUCTS[t]
    m = re.fullmatch(r'whiteout_v_(\w+)', t)
    if m:
        return 'S:' + m.group(1)
    if t.startswith('whiteout_'):
        # An enum typedef or a by-value struct: the header says which.
        return 'T:' + t
    return '?' + t


def _split_params(text: str) -> list[str]:
    out, depth, cur = [], 0, ''
    for ch in text:
        if ch in '(<[':
            depth += 1
        elif ch in ')>]':
            depth -= 1
        if ch == ',' and depth == 0:
            out.append(cur)
            cur = ''
        else:
            cur += ch
    if cur.strip():
        out.append(cur)
    return [p.strip() for p in out]


def _strip_c_name(param: str) -> str:
    """`const uint8_t* data` -> `const uint8_t*`; a function pointer stays."""
    if '(' in param:
        return param
    m = re.match(r'(.*?[\s*&])(\w+)$', param)
    return m.group(1) if m else param


_C_START = re.compile(r'^((?:extern\s+"C"\s+)?[A-Za-z_][^\n;(){}=#]*?)\b(whiteout_\w+)\s*\(',
                      re.MULTILINE)


def _c_functions(text: str):
    """(return spelling, symbol, parameter text) for each function declared or
    defined at the start of a line."""
    for m in _C_START.finditer(text):
        ret = m.group(1).replace('extern "C"', ' ').strip()
        if not ret or ret.startswith(('typedef', 'return', 'static ')):
            continue
        depth, i = 1, m.end()
        while i < len(text) and depth:
            depth += {'(': 1, ')': -1}.get(text[i], 0)
            i += 1
        rest = text[i:i + 40].lstrip()
        if not rest or rest[0] not in ';{':
            continue
        yield ret, m.group(2), text[m.end():i - 1].strip()


def read_c(tree: Tree | None = None) -> tuple[dict[str, Sig], dict[str, str]]:
    """Every prototype in `bindings/c/*.h`, every function the hand-written
    `*_shims.cpp` files define, and the typedefs that name enums (an `int32_t`
    on the wire), structs and function pointers."""
    tree = tree or Tree()
    protos: dict[str, Sig] = {}
    typedef_class: dict[str, str] = {}
    files = tree.files('bindings/c', '*.h') + tree.files('bindings/c', '*_shims.cpp')
    for h in files:
        text = tree.read(h)
        text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.DOTALL)
        text = re.sub(r'//[^\n]*', ' ', text)
        for m in re.finditer(r'typedef\s+(int\w*_t|uint\w*_t)\s+(whiteout_\w+)\s*;', text):
            typedef_class[m.group(2)] = _C_INT[m.group(1)]
        for m in re.finditer(r'typedef\s+enum\s*\w*\s*\{[^}]*\}\s*(whiteout_\w+)\s*;', text):
            typedef_class[m.group(1)] = 'i32'
        for m in re.finditer(r'typedef\s+struct\s*\w*\s*\{[^}]*\}\s*(whiteout_\w+)\s*;', text):
            typedef_class.setdefault(m.group(1), 'S:' + _C_STRUCTS.get(
                m.group(1), m.group(1).removeprefix('whiteout_v_').removeprefix('whiteout_')))
        for m in re.finditer(r'typedef\s+[^;]*?\(\s*\*\s*(whiteout_\w+)\s*\)', text):
            typedef_class[m.group(1)] = 'ptr'
        for ret, sym, params in _c_functions(text):
            plist = [] if params in ('', 'void') else _split_params(params)
            sig = Sig(_c_class(ret), tuple(_c_class(_strip_c_name(p)) for p in plist))
            if h.endswith('.cpp') and sym in protos:
                continue   # the header's prototype wins
            protos[sym] = sig

    def resolve(c: str) -> str:
        if c.startswith('T:'):
            return typedef_class.get(c[2:], 'S:' + c[2:].removeprefix('whiteout_'))
        return c
    resolved = {s: Sig(resolve(sig.ret), tuple(resolve(p) for p in sig.params))
                for s, sig in protos.items()}
    return resolved, typedef_class


# ── Java ────────────────────────────────────────────────────────────────────

_JAVA_LAYOUT = {
    'ADDRESS': 'ptr', 'JAVA_LONG': 'i64', 'JAVA_INT': 'i32', 'JAVA_SHORT': 'i16',
    'JAVA_CHAR': 'i16', 'JAVA_BYTE': 'i8', 'JAVA_BOOLEAN': 'i8', 'JAVA_FLOAT': 'f32',
    'JAVA_DOUBLE': 'f64', 'CSTRING_LAYOUT': 'S:CString', 'BYTES_LAYOUT': 'S:Bytes',
}


def _java_class(token: str) -> str:
    t = token.strip().split('.')[-1]
    if t in _JAVA_LAYOUT:
        return _JAVA_LAYOUT[t]
    m = re.fullmatch(r'(\w+?)_LAYOUT', t)
    if m:
        return 'S:' + {'VECTOR2F': 'Vector2f', 'VECTOR3F': 'Vector3f', 'VECTOR4F': 'Vector4f',
                       'QUATERNION': 'Quaternion', 'MATRIX44F': 'Matrix44f',
                       'MATRIX33F': 'Matrix33f'}.get(m.group(1), m.group(1))
    return '?' + t


_JAVA_FIND = re.compile(r'\b\w+\(\s*"(whiteout_\w+)"\s*,\s*FunctionDescriptor\.(of|ofVoid)\((.*?)\)\s*\)',
                        re.DOTALL)


def read_java(tree: Tree | None = None) -> list[Decl]:
    tree = tree or Tree()
    out = []
    for f in tree.files('bindings/java/src/main/java', '*.java', recursive=True):
        text = tree.read(f)
        if 'FunctionDescriptor' not in text:
            continue
        for m in _JAVA_FIND.finditer(text):
            args = [_java_class(a) for a in _split_params(m.group(3))]
            if m.group(2) == 'of':
                sig = Sig(args[0], tuple(args[1:]))
            else:
                sig = Sig('void', tuple(args))
            line = text.count('\n', 0, m.start()) + 1
            out.append(Decl('java', m.group(1), f'{f}:{line}', sig))
    return out


# ── C# ──────────────────────────────────────────────────────────────────────

_CS_TYPE = {
    'IntPtr': 'ptr', 'nint': 'ptr', 'UIntPtr': 'ptr', 'nuint': 'i64', 'string': 'ptr',
    'byte[]': 'ptr', 'void': 'void',
    'byte': 'i8', 'sbyte': 'i8', 'bool': 'i8',
    'short': 'i16', 'ushort': 'i16', 'char': 'i16',
    'int': 'i32', 'uint': 'i32', 'long': 'i64', 'ulong': 'i64',
    'float': 'f32', 'double': 'f64',
    'NativeBytes': 'S:Bytes', 'NativeCString': 'S:CString',
}


def _cs_class(param: str) -> str:
    m = re.search(r'UnmanagedType\.(Bool|[IU][1248])\b', param)
    if m:   # the marshalled width wins over the managed type (Bool = Win32 BOOL)
        return {'Bool': 'i32', '1': 'i8', '2': 'i16', '4': 'i32', '8': 'i64'}[
            m.group(1) if m.group(1) == 'Bool' else m.group(1)[1]]
    p = re.sub(r'\[[^\]]+\]', ' ', param).strip()   # attributes, not `[]`
    p = ' '.join(p.split())
    if re.match(r'(out|ref|in)\s', p) or '*' in p or 'ReadOnlySpan<' in p or 'Span<' in p \
            or 'delegate' in p or '[]' in p:
        return 'ptr'
    words = p.split(' ')
    t = words[0] if len(words) == 1 else ' '.join(words[:-1])
    t = t.split('.')[-1]
    if t in _CS_TYPE:
        return _CS_TYPE[t]
    if t.endswith('Handle') or t.endswith('SafeHandle'):
        return 'ptr'
    return 'S:' + {'Vector2': 'Vector2f', 'Vector3': 'Vector3f', 'Vector4': 'Vector4f',
                   'Quaternion': 'Quaternion', 'Matrix4x4': 'Matrix44f'}.get(t, t)


_CS_DECL = re.compile(
    r'((?:\[[^\]]*\]\s*)*)internal\s+static\s+(?:unsafe\s+)?(?:partial|extern)\s+'
    r'([\w.<>\[\]?*]+)\s+(\w+)\s*\(([^;]*)\)\s*;', re.DOTALL)


def read_csharp(tree: Tree | None = None) -> list[Decl]:
    tree = tree or Tree()
    out = []
    for f in tree.files('bindings/csharp/Whiteout', '*.cs', recursive=True):
        text = tree.read(f)
        if 'LibraryImport' not in text and 'DllImport' not in text:
            continue
        for m in _CS_DECL.finditer(text):
            attrs, ret, name, params = m.groups()
            if 'LibraryImport' not in attrs and 'DllImport' not in attrs:
                continue
            ep = re.search(r'EntryPoint\s*=\s*"(\w+)"', attrs)
            sym = ep.group(1) if ep else name
            if not sym.startswith('whiteout_'):
                continue
            ret_attr = re.search(r'\[return:[^\]]*\]', attrs)
            ret_cls = _cs_class((ret_attr.group(0) if ret_attr else '') + ' ' + ret + ' r')
            plist = [] if not params.strip() else _split_params(params)
            line = text.count('\n', 0, m.start(2)) + 1
            out.append(Decl('csharp', sym, f'{f}:{line}',
                            Sig(ret_cls, tuple(_cs_class(p) for p in plist))))
    return out


# ── Rust ────────────────────────────────────────────────────────────────────

_RUST_TYPE = {
    'i8': 'i8', 'u8': 'i8', 'bool': 'i8', 'c_char': 'i8', 'c_uchar': 'i8', 'c_schar': 'i8',
    'i16': 'i16', 'u16': 'i16', 'i32': 'i32', 'u32': 'i32', 'c_int': 'i32', 'c_uint': 'i32',
    'i64': 'i64', 'u64': 'i64', 'usize': 'i64', 'isize': 'i64',
    'f32': 'f32', 'f64': 'f64', '()': 'void',
}


def _rust_class(t: str) -> str:
    t = t.strip()
    if t.startswith('*') or t.startswith('Option<') or 'fn(' in t or t.startswith('&'):
        return 'ptr'
    t = t.split('::')[-1]
    if t in _RUST_TYPE:
        return _RUST_TYPE[t]
    if t in ('whiteout_Bytes', 'whiteout_CString'):
        return 'S:' + _C_STRUCTS[t]
    if t in ('RawBytes', 'RawCString'):
        return 'S:' + t[3:]
    m = re.fullmatch(r'whiteout_v_(\w+)', t)
    if m:
        return 'S:' + m.group(1)
    if t.startswith('whiteout_'):
        return 'T:' + t
    return 'S:' + t


_RUST_FN = re.compile(r'(?:pub(?:\([\w:]+\))?\s+)?fn\s+(whiteout_\w+)\s*\(([^;{]*?)\)\s*(?:->\s*([^;{]+?))?\s*;',
                      re.DOTALL)


def _extern_blocks(text: str):
    for m in re.finditer(r'extern\s+"C"\s*\{', text):
        depth, i = 1, m.end()
        while i < len(text) and depth:
            if text[i] == '{':
                depth += 1
            elif text[i] == '}':
                depth -= 1
            i += 1
        yield m.end(), text[m.end():i - 1]


def read_rust(tree: Tree | None = None, typedef_class: dict | None = None) -> list[Decl]:
    tree = tree or Tree()
    out = []
    typedef_class = typedef_class or {}
    for f in tree.files('bindings/rust/whiteout/src', '*.rs'):
        text = tree.read(f)
        for start, block in _extern_blocks(text):
            block_nc = re.sub(r'//[^\n]*', ' ', block)
            for m in _RUST_FN.finditer(block_nc):
                sym, params, ret = m.group(1), m.group(2), m.group(3) or '()'
                plist = []
                for p in _split_params(params):
                    if ':' in p:
                        plist.append(_rust_class(p.split(':', 1)[1]))

                def res(c: str) -> str:
                    if c.startswith('T:'):
                        return typedef_class.get(c[2:], 'S:' + c[2:].removeprefix('whiteout_'))
                    return c
                line = text.count('\n', 0, start + block.find(m.group(0)[:40])) + 1
                out.append(Decl('rust', sym, f'{f}:{line}',
                                Sig(res(_rust_class(ret)), tuple(res(c) for c in plist))))
    return out


# ── comparison ──────────────────────────────────────────────────────────────

def mismatches(tree: Tree | None = None) -> list[str]:
    """One line per declaration that disagrees with its C prototype, or calls
    a symbol no header declares."""
    tree = tree or Tree()
    protos, typedefs = read_c(tree)
    decls = read_java(tree) + read_csharp(tree) + read_rust(tree, typedefs)
    out = []
    for d in decls:
        want = protos.get(d.symbol)
        if want is None:
            out.append(f'{d.where}: {d.lang} declares {d.symbol}, which no header in bindings/c declares')
            continue
        if d.sig == want:
            continue
        if len(d.sig.params) != len(want.params):
            why = f'{len(d.sig.params)} argument(s), C takes {len(want.params)}'
        else:
            why = 'argument or return types differ'
        out.append(f'{d.where}: {d.lang} {d.symbol}: {why}\n'
                   f'    C:    {want}\n    {d.lang + ":":<5} {d.sig}')
    return out


def main() -> int:
    found = mismatches()
    for line in found:
        print(line)
    print(f'{len(found)} mismatch(es)')
    return 1 if found else 0


if __name__ == '__main__':
    raise SystemExit(main())
