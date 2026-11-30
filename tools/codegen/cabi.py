# SPDX-License-Identifier: BSD-3-Clause
"""The C ABI as data: every function the C emitter declares for a module.

`lower(module)` reads the functions out of the header `emit_c` writes for
that module, so the model cannot disagree with the header: symbol, return
type, each parameter with its C type, the function that frees what it
returns, and the class member it came from.

Generators built after it (the by-value converters of the redesign's P5)
print their native declarations from this list. The older Java, C# and Rust
wrappers still derive theirs from the IR; `codegen all` runs `abicheck` on
its output and refuses to write a wrapper that disagrees with the header.
"""

from __future__ import annotations

import re
from dataclasses import dataclass, field

from . import abicheck
from .ir import BindModule


@dataclass(frozen=True)
class CParam:
    c_type: str   # as the header spells it: 'const char*', 'size_t', ...
    name: str
    abi: str      # ABI class (abicheck): 'ptr', 'i32', 'f32', 'S:Bytes', ...


@dataclass
class CFunction:
    symbol: str
    ret: str                      # C spelling of the return type
    ret_abi: str
    params: list[CParam] = field(default_factory=list)
    # The function that releases what this one returns ('' when the result
    # is borrowed or a plain value).
    frees: str = ''
    # 'Class.member' it lowers, by C++ names; '' for module-level helpers.
    member: str = ''
    # What it is: new, delete, method, get, set, or the suffix of a field
    # accessor family (size, at, resize, data, assign, ...).
    role: str = 'method'


def lower(module: BindModule) -> list[CFunction]:
    """Every C function the C ABI declares for `module`, in header order."""
    from . import emit_c
    header = emit_c.emit_header(module)
    text = re.sub(r'/\*.*?\*/', ' ', header, flags=re.DOTALL)
    prefix = emit_c._module_prefix(module)
    handles = {emit_c._c_handle_name(c.js_name): c for c in module.classes}
    out: list[CFunction] = []
    for ret, sym, params in abicheck._c_functions(text):
        plist = [] if params in ('', 'void') else abicheck._split_params(params)
        cparams = []
        for p in plist:
            m = re.match(r'(.*?[\s*&])(\w+)$', p.strip())
            c_type, name = (m.group(1).strip(), m.group(2)) if m else (p.strip(), '')
            cparams.append(CParam(c_type, name, abicheck._c_class(c_type)))
        fn = CFunction(symbol=sym, ret=ret, ret_abi=abicheck._c_class(ret), params=cparams)
        _classify(fn, prefix, handles, module)
        out.append(fn)
    return out


def by_symbol(functions: list[CFunction]) -> dict[str, CFunction]:
    return {f.symbol: f for f in functions}


def _classify(fn: CFunction, prefix: str, handles: dict, module: BindModule) -> None:
    rest = fn.symbol[len(prefix) + 1:] if fn.symbol.startswith(prefix + '_') else ''
    owner = None
    for h in sorted(handles, key=len, reverse=True):
        if rest.startswith(h + '_'):
            owner, rest = handles[h], rest[len(h) + 1:]
            break
    borrowed = False
    if owner is not None:
        cls = owner.cpp_qualifier
        if rest == 'new' or rest.startswith('new_'):
            fn.role, fn.member = 'new', f'{cls}.{rest}'
        elif rest == 'delete':
            fn.role, fn.member = 'delete', f'{cls}.delete'
        elif rest.startswith(('get_', 'set_')):
            fn.role, fn.member = rest[:3], f'{cls}.{rest[4:]}'
        else:
            names = {m.name: m for m in owner.methods}
            if rest in names:
                fn.role, fn.member = 'method', f'{cls}.{names[rest].cpp_name}'
                # A reference return points into an object the callee keeps.
                borrowed = names[rest].return_is_reference
            else:
                fields = sorted((f.name for f in owner.fields), key=len, reverse=True)
                hit = next((f for f in fields if rest.startswith(f + '_')), None)
                if hit:
                    fn.role, fn.member = rest[len(hit) + 1:], f'{cls}.{hit}'
                else:
                    fn.member = f'{cls}.{rest}'
    # Who frees the result.
    if fn.ret_abi == 'S:Bytes':
        fn.frees = 'whiteout_Bytes_free'
    elif fn.ret_abi == 'S:CString':
        fn.frees = 'whiteout_CString_free'
    elif fn.ret_abi == 'ptr' and fn.role in ('new', 'method') and not borrowed:
        m = re.search(r'whiteout_(\w+)\s*\*', fn.ret)
        if m and m.group(1) in handles:
            fn.frees = f'{prefix}_{m.group(1)}_delete'
