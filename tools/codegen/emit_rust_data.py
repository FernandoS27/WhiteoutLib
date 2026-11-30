# SPDX-License-Identifier: BSD-3-Clause
"""Data classes for Rust, by value (redesign plan P5.2).

Each data class of the field plan (`dataplan.py`) becomes a plain Rust
struct: `Clone`, `Debug`, `PartialEq`, owned fields (`Vec<T>`, `String`,
`Option<T>`, the `crate::math` types), and `Default` read from a freshly
constructed native value, so the defaults cannot drift from C++.

It crosses the C ABI through the plan's own C functions, one call per
field (P5.0 measured that as fast enough for Rust):

- `read(h)` builds the struct from a native value it does not own;
- `write(&self, h)` writes every field into one;
- `to_native()` / `free_native(h)` make and free a temporary for a call;
- `from_owned(h)` reads a value the library handed over, and frees it.

Whatever the plan cannot reach (`unbound`) is left at its native default
and recorded in `coverage.allow`.
"""

from __future__ import annotations

from io import StringIO

from . import cabi, dataplan, support
from .emit_c import _SHARED_MATH_TYPES
from .ir import BindClass, TypeKind

# C scalar -> Rust.
C2R = {
    'float': 'f32', 'double': 'f64', 'uint8_t': 'u8', 'int8_t': 'i8',
    'uint16_t': 'u16', 'int16_t': 'i16', 'uint32_t': 'u32', 'int32_t': 'i32',
    'uint64_t': 'u64', 'int64_t': 'i64', 'size_t': 'usize', 'char': 'i8',
    'bool': 'bool',
}


def rust_ffi_type(c: str) -> str:
    """A C parameter or return type, as the extern block spells it."""
    c = c.replace('struct ', '').strip()
    const = c.startswith('const ')
    base = c.replace('const ', '').strip()
    if base.endswith('*'):
        inner = base[:-1].strip()
        if inner == 'char':
            return '*const core::ffi::c_char'
        ptr = '*const' if const else '*mut'
        if inner in C2R:
            return f'{ptr} {C2R[inner]}'
        if inner.startswith('whiteout_') and inner[len('whiteout_'):] in _SHARED_MATH_TYPES:
            return f'{ptr} crate::math::{inner[len("whiteout_"):]}'
        if inner.startswith('whiteout_'):
            return f'*mut {inner}'
        return f'{ptr} core::ffi::c_void'
    if base == 'void':
        return '()'
    if base == 'whiteout_CString':
        return 'RawCString'
    if base == 'whiteout_Bytes':
        return 'RawBytes'
    return C2R.get(base, 'i32')


class RustData:
    """One module's data classes, as the Rust emitter needs them."""

    def __init__(self, ctx, hooks: dict | None = None):
        """`hooks`: ModuleConfig.unpack_hooks, a method `write` calls last."""
        self.ctx = ctx
        self.module = ctx.module
        self.hooks = hooks or {}
        self.plan = dataplan.plan(ctx.module)
        self.fns = cabi.by_symbol(cabi.lower(ctx.module))
        self.classes = {c.cpp_qualifier: c for c in ctx.module.classes}
        self.data = [(cp, self.classes[cp.key]) for cp in self.plan.data()]
        self.handles = {cp.handle for cp, _ in self.data}
        self.used: dict[str, cabi.CFunction] = {}

    def is_data(self, c: BindClass) -> bool:
        return c.cpp_qualifier in {cp.key for cp, _ in self.data}

    def holds(self, t) -> bool:
        """Whether a value of the C++ type `t` holds a data class."""
        if t is None:
            return False
        if t.kind in (TypeKind.NESTED, TypeKind.UNKNOWN):
            from .emit_c import _resolve_handle_short
            return _resolve_handle_short(t.cpp_text, self.module) in self.handles
        return self.holds(t.element)

    def emit_service_field(self, buf: StringIO, c: BindClass, f, name: str) -> None:
        """A service's field that holds data: a getter that copies the value
        out and a setter that copies one in."""
        fp = next(x for x in self.plan.classes[c.cpp_qualifier].fields if x.name == f.name)
        rty = self.field_type(fp)
        if rty is None:
            support.skip(self.module, 'rust', 'field', f'{c.cpp_qualifier}.{f.name}',
                         'the C ABI does not reach it')
            return
        writes = ''.join(f'            {line}\n' for line in self.write(fp, 'value', 'h'))
        from .emit_rust import _doc
        _doc(buf, f.doc, '    ')
        buf.write(f'''    pub fn {name}(&self) -> {rty} {{
        // SAFETY: the handle is live; the value is copied out of it.
        unsafe {{
            let h = self.raw.as_ptr();
            {self.read(fp, 'h')}
        }}
    }}

    pub fn set_{name.rstrip('_')}(&mut self, value: {rty}) {{
        // SAFETY: the handle is live; the value is copied into it.
        unsafe {{
            let h = self.raw.as_ptr();
{writes}        }}
    }}

''')

    def fn(self, sym: str) -> str:
        self.used[sym] = self.fns[sym]
        return f'ffi::{sym}'

    def rust_class(self, key: str) -> str:
        return self.ctx.rust_class(self.classes[key])

    def enum_rust(self, key: str):
        """(Rust type, newtype?) of the enum `key`."""
        from .emit_rust import _enum_rust_name, _is_newtype_enum
        e = self.ctx.enum_for(key)
        if e is None:
            raise support.Unsupported(f'{self.module.name}: no Rust enum for {key}')
        return _enum_rust_name(e, self.module), _is_newtype_enum(e)

    # -- one element ------------------------------------------------------

    def elem_type(self, f) -> str:
        """The Rust type of one element of the field `f`."""
        k, e = f.elem_kind, f.elem
        if k == 'scalar':
            short = f.type.element.cpp_text if f.type.element is not None else f.type.cpp_text
            return 'bool' if short.endswith('bool') else C2R[e]
        if k == 'enum':
            return self.enum_rust(e)[0]
        if k == 'string':
            return 'String'
        if k == 'math':
            return f'crate::math::{e}'
        return self.rust_class(e)

    def scalar_in(self, f, expr: str) -> str:
        """A C value of one element, as the Rust value."""
        k = f.elem_kind
        if k == 'scalar' and self.elem_type(f) == 'bool':
            return f'{expr} != 0'
        if k == 'enum':
            rust, newtype = self.enum_rust(f.elem)
            return (f'{rust}({expr})' if newtype else
                    f'{rust}::try_from({expr}).expect("unknown enum discriminant from the '
                    f'native library")')
        if k == 'string':
            return f'crate::support::take_string({expr})'
        return expr

    def scalar_out(self, f, expr: str) -> str:
        """A Rust element value as the C argument."""
        k = f.elem_kind
        if k == 'scalar' and self.elem_type(f) == 'bool':
            return f'i32::from({expr})'
        if k == 'enum':
            _rust, newtype = self.enum_rust(f.elem)
            return f'{expr}.0' if newtype else f'{expr} as i32'
        return expr

    # -- one field --------------------------------------------------------

    def field_type(self, f) -> str | None:
        k = f.kind
        if k == 'unbound':
            return None
        el = self.elem_type(f)
        if k in ('scalar', 'enum', 'string', 'struct', 'math'):
            return el
        if k == 'bulk':
            return f'Vec<{self.bulk_elem(f)}>'
        if k in ('list', 'string_list', 'scalar_list'):
            return f'Vec<{el}>'
        if k in ('optional_struct', 'optional_scalar'):
            return f'Option<{el}>'
        if k == 'array':
            return f'[{el}; {f.comps}]'
        if k == 'array2':
            return f'[[{el}; {f.type.element.array_size}]; {f.comps}]'
        if k == 'nested_bulk':
            return f'Vec<Vec<{self.bulk_elem(f)}>>'
        if k == 'nested_list':
            return f'Vec<Vec<{el}>>'
        raise support.Unsupported(f'{self.module.name}: no Rust form for the field kind {k}')

    def bulk_elem(self, f) -> str:
        """One element of a bulk vector: a number, a math value or `[T; N]`."""
        t = f.type.element if f.kind == 'bulk' else f.type.element.element
        if f.elem_kind == 'math':
            return f'crate::math::{_math_name(t, self.module)}'
        if f.elem_kind == 'enum':
            return 'i32'
        if t.kind == TypeKind.ARRAY:
            return f'[{C2R[f.elem]}; {f.comps}]'
        return C2R[f.elem]

    def cast(self, f) -> str:
        """The pointer cast from a bulk run's C scalars to its Rust elements;
        none when they are the same type."""
        el = self.bulk_elem(f)
        return '' if el == C2R.get(f.elem) else f' as *const {el}'

    def read(self, f, h: str) -> str:
        """An expression reading the field `f` of the native value `h`."""
        g = f.fns
        k = f.kind
        el = self.elem_type(f)
        if k in ('scalar', 'enum', 'string'):
            return self.scalar_in(f, f'{self.fn(g["get"])}({h})')
        if k == 'math':
            return f'*{self.fn(g["get"])}({h})'
        if k == 'struct':
            return f'{el}::read({self.fn(g["get"])}({h}))'
        if k == 'bulk':
            return (f'crate::support::read_slice({self.fn(g["data"])}({h}){self.cast(f)}, '
                    f'{self.fn(g["count"])}({h}))')
        if k in ('list', 'string_list', 'scalar_list'):
            at = self.fn(g['at'])
            item = (f'{el}::read({at}({h}, i))' if f.elem_kind == 'struct' else
                    f'*{at}({h}, i)' if f.elem_kind == 'math' else
                    self.scalar_in(f, f'{at}({h}, i)'))
            return f'(0..{self.fn(g["count"])}({h})).map(|i| {item}).collect()'
        if k == 'optional_struct':
            return (f'({self.fn(g["has"])}({h}) != 0)'
                    f'.then(|| {el}::read({self.fn(g["get"])}({h})))')
        if k == 'optional_scalar':
            return (f'({self.fn(g["has"])}({h}) != 0)'
                    f'.then(|| {self.scalar_in(f, self.fn(g["get"]) + "(" + h + ")")})')
        if k == 'array':
            at = self.fn(g['at'])
            item = (f'{el}::read({at}({h}, i))' if f.elem_kind == 'struct' else
                    f'*{at}({h}, i)' if f.elem_kind == 'math' else
                    self.scalar_in(f, f'{at}({h}, i)'))
            return f'core::array::from_fn(|i| {item})'
        if k == 'array2':
            item = self.scalar_in(f, f'{self.fn(g["at"])}({h}, i, j)')
            return f'core::array::from_fn(|i| core::array::from_fn(|j| {item}))'
        if k == 'nested_bulk':
            return (f'(0..{self.fn(g["count"])}({h})).map(|i| crate::support::read_slice('
                    f'{self.fn(g["inner_data"])}({h}, i){self.cast(f)}, '
                    f'{self.fn(g["inner_count"])}({h}, i))).collect()')
        if k == 'nested_list':
            at = self.fn(g['at'])
            item = (f'{el}::read({at}({h}, i, j))' if f.elem_kind == 'struct' else
                    f'*{at}({h}, i, j)')
            return (f'(0..{self.fn(g["count"])}({h})).map(|i| (0..{self.fn(g["inner_count"])}'
                    f'({h}, i)).map(|j| {item}).collect()).collect()')
        raise support.Unsupported(f'{self.module.name}: no Rust reader for {k}')

    def write(self, f, v: str, h: str) -> list[str]:
        """Statements writing the Rust value `v` (a place) into `h`."""
        g = f.fns
        k = f.kind
        el = self.elem_type(f)
        if k in ('scalar', 'enum'):
            return [f'{self.fn(g["set"])}({h}, {self.scalar_out(f, v)});']
        if k == 'string':
            return [f'{self.fn(g["set"])}({h}, crate::support::c_string(&{v}).as_ptr());']
        if k == 'math':
            return [f'{self.fn(g["set"])}({h}, &{v});']
        if k == 'struct':
            return [f'{v}.write({self.fn(g["get"])}({h}));']
        if k == 'bulk':
            return [f'{self.fn(g["assign"])}({h}, {v}.as_ptr() as *const _, {v}.len());']
        if k == 'list':
            at = self.fn(g['at'])
            put = (f'e.write({at}({h}, i))' if f.elem_kind == 'struct' else
                   f'*{at}({h}, i) = *e')
            return [f'{self.fn(g["resize"])}({h}, {v}.len());',
                    f'for (i, e) in {v}.iter().enumerate() {{ {put}; }}']
        if k in ('string_list', 'scalar_list'):
            val = ('crate::support::c_string(e).as_ptr()' if k == 'string_list'
                   else self.scalar_out(f, '*e'))
            return [f'{self.fn(g["resize"])}({h}, {v}.len());',
                    f'for (i, e) in {v}.iter().enumerate() {{ '
                    f'{self.fn(g["set_at"])}({h}, i, {val}); }}']
        if k == 'optional_struct':
            return [f'match &{v} {{',
                    f'    Some(x) => {{ let t = x.to_native(); {self.fn(g["set"])}({h}, t); '
                    f'{el}::free_native(t); }}',
                    f'    None => {self.fn(g["reset"])}({h}),',
                    '}']
        if k == 'optional_scalar':
            return [f'match {v} {{',
                    f'    Some(x) => {self.fn(g["set"])}({h}, {self.scalar_out(f, "x")}),',
                    f'    None => {self.fn(g["reset"])}({h}),',
                    '}']
        if k == 'array':
            at = self.fn(g['at'])
            if f.elem_kind == 'struct':
                put = f'e.write({at}({h}, i))'
            elif f.elem_kind == 'math':
                put = f'*{at}({h}, i) = *e'
            else:
                put = f'{self.fn(g["set_at"])}({h}, i, {self.scalar_out(f, "*e")})'
            return [f'for (i, e) in {v}.iter().enumerate() {{ {put}; }}']
        if k == 'array2':
            return [f'for (i, row) in {v}.iter().enumerate() {{',
                    f'    for (j, e) in row.iter().enumerate() {{ '
                    f'{self.fn(g["set_at"])}({h}, i, j, {self.scalar_out(f, "*e")}); }}',
                    '}']
        if k == 'nested_bulk':
            return [f'{self.fn(g["resize"])}({h}, {v}.len());',
                    f'for (i, e) in {v}.iter().enumerate() {{ '
                    f'{self.fn(g["assign_inner"])}({h}, i, e.as_ptr() as *const _, e.len()); }}']
        if k == 'nested_list':
            at = self.fn(g['at'])
            put = (f'x.write({at}({h}, i, j))' if f.elem_kind == 'struct' else
                   f'*{at}({h}, i, j) = *x')
            return [f'{self.fn(g["resize"])}({h}, {v}.len());',
                    f'for (i, e) in {v}.iter().enumerate() {{',
                    f'    {self.fn(g["resize_inner"])}({h}, i, e.len());',
                    f'    for (j, x) in e.iter().enumerate() {{ {put}; }}',
                    '}']
        raise support.Unsupported(f'{self.module.name}: no Rust writer for {k}')

    # -- one class --------------------------------------------------------

    def emit_struct(self, buf: StringIO, cp, c: BindClass, doc) -> None:
        """The struct, `Default`, and its conversions. `doc` writes rustdoc."""
        from .emit_rust import _field_name
        ctx = self.ctx
        rust = ctx.rust_class(c)
        handle = f'ffi::{ctx.handle(c)}'
        fields = []
        for fp, bf in zip(cp.fields, c.fields):
            rty = self.field_type(fp)
            if rty is None:
                support.skip(self.module, 'rust', 'field', f'{c.cpp_qualifier}.{fp.name}',
                             'the C ABI does not reach it (a nested fixed-point array); '
                             'the value keeps the native default')
                continue
            fields.append((fp, _field_name(bf), rty))
        doc(buf, c.doc)
        buf.write('#[derive(Clone, Debug, PartialEq)]\n')
        # A format's struct gains fields as more of it is understood: built
        # with `Default` and assignments, never a struct literal.
        buf.write('#[non_exhaustive]\n')
        buf.write(f'pub struct {rust} {{\n')
        for fp, name, rty in fields:
            doc(buf, fp.doc, '    ')
            buf.write(f'    pub {name}: {rty},\n')
        buf.write('}\n\n')

        new = self.fn(cp.new)
        delete = self.fn(cp.delete)
        buf.write(f'impl Default for {rust} {{\n'
                  '    /// The C++ default, read from a new native value.\n'
                  '    fn default() -> Self {\n'
                  '        // SAFETY: `_new` returns a live handle, freed by `from_owned`.\n'
                  f'        unsafe {{ Self::from_owned({new}()) }}.expect("native {rust} '
                  'allocation failed")\n'
                  '    }\n}\n\n')

        reads = ''.join(f'            {name}: {self.read(fp, "h")},\n' for fp, name, _ in fields)
        writes = ''.join(f'        {line}\n' for fp, name, _ in fields
                         for line in self.write(fp, f'self.{name}', 'h'))
        hook = ''
        if c.cpp_qualifier in self.hooks:
            hook = f'            {self.fn(ctx.sym(c, self.hooks[c.cpp_qualifier]))}(h);\n'
        buf.write(f'''impl {rust} {{
    /// The C++ default; the same as [`Default::default`].
    pub fn new() -> Self {{
        Self::default()
    }}

    /// `self` written into a native value and read back: the round-trip
    /// tests.
    #[doc(hidden)]
    pub fn round_trip(&self) -> Self {{
        // SAFETY: a temporary made, read and freed here.
        unsafe {{
            let h = self.to_native();
            let v = Self::read(h);
            Self::free_native(h);
            v
        }}
    }}
}}

#[allow(dead_code, unused_unsafe, clippy::needless_borrow)]
impl {rust} {{
    /// The value of the native `h`, which stays the caller's.
    ///
    /// # Safety
    /// `h` must be a live `{ctx.handle(c)}`.
    pub(crate) unsafe fn read(h: *mut {handle}) -> Self {{
        unsafe {{
            {rust} {{
{reads}            }}
        }}
    }}

    /// Writes every field into the native `h`.
    ///
    /// # Safety
    /// `h` must be a live `{ctx.handle(c)}`.
    pub(crate) unsafe fn write(&self, h: *mut {handle}) {{
        unsafe {{
{writes or '            let _ = h;' + chr(10)}{hook}        }}
    }}

    /// A new native value holding `self`, for one call; free it with
    /// [`Self::free_native`].
    pub(crate) unsafe fn to_native(&self) -> *mut {handle} {{
        unsafe {{
            let h = {new}();
            self.write(h);
            h
        }}
    }}

    /// Frees a value made by [`Self::to_native`].
    ///
    /// # Safety
    /// `h` must have come from `to_native` and not been freed.
    pub(crate) unsafe fn free_native(h: *mut {handle}) {{
        unsafe {{ {delete}(h) }}
    }}

    /// Reads a native value the library handed over, and frees it; `None`
    /// for a null one.
    ///
    /// # Safety
    /// `h` must be null or an owned, live `{ctx.handle(c)}`.
    pub(crate) unsafe fn from_owned(h: *mut {handle}) -> Option<Self> {{
        if h.is_null() {{
            return None;
        }}
        unsafe {{
            let v = Self::read(h);
            {delete}(h);
            Some(v)
        }}
    }}

    /// Reads a native value the library still owns; `None` for a null one.
    ///
    /// # Safety
    /// `h` must be null or a live `{ctx.handle(c)}`.
    pub(crate) unsafe fn from_ref(h: *mut {handle}) -> Option<Self> {{
        if h.is_null() {{
            None
        }} else {{
            unsafe {{ Some(Self::read(h)) }}
        }}
    }}
}}

''')

    def emit_ffi(self, buf: StringIO, declared: set[str]) -> None:
        """Extern declarations of the field functions the structs call."""
        for sym in sorted(self.used):
            if sym in declared:
                continue
            fn = self.used[sym]
            params = ', '.join(f'a{i}: {rust_ffi_type(p.c_type)}' for i, p in enumerate(fn.params))
            ret = rust_ffi_type(fn.ret)
            buf.write(f'    pub fn {sym}({params}){"" if ret == "()" else " -> " + ret};\n')


# ── the generated round-trip test ──────────────────────────────────────────

_MATH_FIELDS = {'Vector2f': 'xy', 'Vector3f': 'xyz', 'Vector4f': 'xyzw', 'Quaternion': 'xyzw'}


class _Fill:
    """Rust expressions making each field of a data class from a seed `s`
    (u32) and a depth, distinct per field and exact once converted."""

    def __init__(self, d: RustData):
        self.d = d
        self.m = d.module.name

    def scalar(self, f, seed: str) -> str:
        el = self.d.elem_type(f)
        t = f.type.element if f.type.element is not None and f.kind != 'scalar' else f.type
        while t.kind in (TypeKind.ARRAY, TypeKind.VECTOR, TypeKind.OPTIONAL) and t.element is not None:
            t = t.element
        if t.kind == TypeKind.PRIMITIVE and t.wrapper:
            w = t.wrapper
            if 'unorm' in w:
                return f'(({seed}) % 2) as f32'
            if 'snorm' in w:
                return f'(({seed}) % 2 * 2) as f32 - 1.0'
            return f'(({seed}) % 2) as f32 * 0.25 + 0.25'
        if el == 'bool':
            return f'({seed}) % 2 == 1'
        if el in ('f32', 'f64'):
            return f'(({seed}) % 100) as {el} + 0.25'
        if f.elem_kind == 'enum':
            rust, newtype = self.d.enum_rust(f.elem)
            if not newtype:
                # A closed enum takes named values only: one of its first two.
                from .emit_rust import _variant_name
                e = self.d.ctx.enum_for(f.elem)
                names = [_variant_name(v.js_name) for v in e.values]
                a, b = names[0], names[1] if len(names) > 1 else names[0]
                return (f'if ({seed}) % 2 == 0 {{ {self.m}::{rust}::{a} }} '
                        f'else {{ {self.m}::{rust}::{b} }}')
            return f'{self.m}::{rust}((({seed}) % 100 + 1) as i32)'
        if f.elem_kind == 'string':
            return f'format!("s{{}}", {seed})'
        return f'(({seed}) % 100 + 1) as {el}'

    def elem(self, f, seed: str, depth: str) -> str:
        """One element of the field `f`."""
        k = f.elem_kind
        if k == 'struct':
            return f'fill_{_snake_id(self.d.rust_class(f.elem))}({seed}, {depth} + 1)'
        if k == 'math':
            name = f.elem
            if name == 'Matrix44f':
                return (f'math::Matrix44f {{ data: core::array::from_fn(|r| core::array::from_fn('
                        f'|c| (({seed}) % 100) as f32 + (r * 4 + c) as f32 + 0.5)) }}')
            comps = ', '.join(f'{c}: (({seed}) % 100) as f32 + {i}.5'
                              for i, c in enumerate(_MATH_FIELDS[name]))
            return f'math::{name} {{ {comps} }}'
        return self.scalar(f, seed)

    def bulk_elem(self, f, seed: str) -> str:
        el = self.d.bulk_elem(f)
        if el.startswith('crate::math::'):
            name = el[len('crate::math::'):]
            return self.elem(_With(f, 'math', name), seed, '0')
        if el.startswith('['):
            inner = el[1:].split(';')[0].strip()
            n = el.rsplit(';', 1)[1].strip(' ]')
            return (f'core::array::from_fn::<{inner}, {n}, _>(|k| (({seed}) + k as u32) '
                    f'as {inner} % 100 + 1)')
        if f.elem_kind == 'enum':
            return f'(({seed}) % 100 + 1) as i32'
        return self.scalar(f, seed)

    def field(self, f, seed: str, depth: str) -> str:
        k = f.kind
        if k in ('scalar', 'enum', 'string', 'struct', 'math'):
            return self.elem(f, seed, depth)
        if k == 'bulk':
            return f'vec![{self.bulk_elem(f, seed + " + 1")}, {self.bulk_elem(f, seed + " + 2")}]'
        if k == 'nested_bulk':
            return (f'if {depth} > 2 {{ vec![] }} else {{ vec![vec!['
                    f'{self.bulk_elem(f, seed + " + 1")}, {self.bulk_elem(f, seed + " + 2")}]] }}')
        if k in ('list', 'string_list', 'scalar_list'):
            return (f'if {depth} > 2 {{ vec![] }} else {{ vec![{self.elem(f, seed + " + 1", depth)}, '
                    f'{self.elem(f, seed + " + 2", depth)}] }}')
        if k == 'nested_list':
            return f'if {depth} > 2 {{ vec![] }} else {{ vec![vec![{self.elem(f, seed + " + 1", depth)}]] }}'
        if k in ('optional_struct', 'optional_scalar'):
            return f'if {depth} % 2 == 0 {{ Some({self.elem(f, seed, depth)}) }} else {{ None }}'
        if k == 'array':
            return f'core::array::from_fn(|k| {self.elem(f, seed + " + k as u32", depth)})'
        if k == 'array2':
            return (f'core::array::from_fn(|r| core::array::from_fn(|c| '
                    f'{self.elem(f, seed + " + (r * 2 + c) as u32", depth)}))')
        raise support.Unsupported(f'no Rust sample for the field kind {k}')


class _With:
    """A field plan seen as one element of another kind (a bulk math run)."""

    def __init__(self, f, elem_kind: str, elem: str):
        self.__dict__.update(f.__dict__)
        self.elem_kind, self.elem = elem_kind, elem


def _snake_id(name: str) -> str:
    from .emit_rust import _snake
    return _snake(name)


def emit_test(d: RustData) -> str:
    """bindings/rust/whiteout/tests/data_<module>.rs: every data class, each
    field set to a distinct value, into C++ and back (P5.3, per struct)."""
    from .emit_rust import _field_name
    name = d.module.name
    fill = _Fill(d)
    gate = {'mpq': 'mpq', 'casc': 'casc'}.get(name)
    out = ['// SPDX-License-Identifier: BSD-3-Clause\n'
           '// AUTOGENERATED by tools/codegen/emit_rust_data.py - do not edit.\n//\n'
           f'// Every {name} data class, each field set to a distinct value, into C++\n'
           '// and back with `round_trip`: a field the converter misses comes back\n'
           '// different. Seeds 1 and 2 differ in every field; then each default.\n\n']
    if gate:
        out.append(f'#![cfg(feature = "{gate}")]\n')
    out.append('#![allow(clippy::all, unused_imports, unused_parens)]\n\n'
               f'use whiteout::{{math, {name}}};\n\n')
    for cp, c in d.data:
        rust = d.rust_class(cp.key)
        fields = []
        for fp, bf in zip(cp.fields, c.fields):
            if d.field_type(fp) is None:
                continue
            fields.append(f'    v.{_field_name(bf)} = {fill.field(fp, f"s + {len(fields)}", "depth")};\n')
        # `#[non_exhaustive]`: built from its default, a field at a time.
        out.append(f'fn fill_{_snake_id(rust)}(s: u32, depth: u32) -> {name}::{rust} {{\n'
                   f'    let _ = (s, depth);\n'
                   f'    let mut v = {name}::{rust}::new();\n{"".join(fields)}    v\n}}\n\n')
    for cp, _c in d.data:
        rust = d.rust_class(cp.key)
        snake = _snake_id(rust)
        out.append(f'#[test]\nfn {snake}_round_trips() {{\n'
                   f'    for seed in [1, 2] {{\n'
                   f'        let v = fill_{snake}(seed, 0);\n'
                   f'        assert_eq!(v.round_trip(), v);\n    }}\n'
                   f'    let v = {name}::{rust}::default();\n'
                   f'    assert_eq!(v.round_trip(), v);\n}}\n\n')
    return ''.join(out)


def _math_name(t, module) -> str:
    from .emit_c import _resolve_handle_short
    return _resolve_handle_short(t.cpp_text, module)
