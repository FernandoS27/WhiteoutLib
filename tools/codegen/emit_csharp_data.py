# SPDX-License-Identifier: BSD-3-Clause
"""Data classes for C#, by value (redesign plan P5.2).

Each data class of the field plan (`dataplan.py`) becomes a plain sealed
class with auto-properties (`List<T>`, arrays for numbers, `T?` for an
optional, `T[,]` for a 2-D array, the `System.Numerics` math types) and
value equality. Its parameterless constructor reads the C++ defaults out of
a fresh native value, so they cannot drift.

It crosses the C ABI through the plan's own C functions, one call per field,
as Rust does: internal `Read` / `Write` / `ToNative` / `FreeNative` /
`FromOwned` / `FromRef`, and a hidden public `RoundTrip()` for the tests.
The P/Invoke declarations they call go in `NativeMethods.<Module>.Data.cs`.
"""

from __future__ import annotations

from io import StringIO

from . import cabi, dataplan, support
from .ir import BindClass, TypeKind

# C scalar -> C#.
C2CS = {
    'float': 'float', 'double': 'double', 'uint8_t': 'byte', 'int8_t': 'sbyte',
    'uint16_t': 'ushort', 'int16_t': 'short', 'uint32_t': 'uint', 'int32_t': 'int',
    'uint64_t': 'ulong', 'int64_t': 'long', 'size_t': 'nuint', 'char': 'sbyte',
}
MATH = {'Vector2f', 'Vector3f', 'Vector4f', 'Quaternion', 'Matrix44f'}


def cs_ffi_type(c: str, param: bool) -> str:
    c = c.replace('struct ', '').strip()
    base = c.replace('const ', '').strip()
    if base.endswith('*'):
        if base[:-1].strip() == 'char' and param:
            return '[MarshalAs(UnmanagedType.LPUTF8Str)] string'
        return 'IntPtr'
    if base == 'void':
        return 'void'
    if base == 'whiteout_CString':
        return 'Whiteout.Common.NativeCString'
    return C2CS.get(base, 'int')


class CsData:
    def __init__(self, module, hooks: dict | None = None):
        from .emit_csharp import _cs_type_name, _module_prefix, _pascal
        self.module = module
        self.hooks = hooks or {}
        self.plan = dataplan.plan(module)
        self.fns = cabi.by_symbol(cabi.lower(module))
        self.classes = {c.cpp_qualifier: c for c in module.classes}
        self.data = [(cp, self.classes[cp.key]) for cp in self.plan.data()]
        self.keys = {cp.key for cp, _ in self.data}
        self.handles = {cp.handle for cp, _ in self.data}
        self.prefix = _module_prefix(module)
        self.native = f'Whiteout.{_pascal(module.name)}.Internal.NativeMethods'
        self._cs_name = lambda js: _cs_type_name(js, module)
        self.used: dict[str, cabi.CFunction] = {}

    def is_data(self, c: BindClass) -> bool:
        return c.cpp_qualifier in self.keys

    def holds(self, t) -> bool:
        if t is None:
            return False
        if t.kind in (TypeKind.NESTED, TypeKind.UNKNOWN):
            from .emit_c import _resolve_handle_short
            return _resolve_handle_short(t.cpp_text, self.module) in self.handles
        return self.holds(t.element)

    def fn(self, sym: str) -> str:
        self.used[sym] = self.fns[sym]
        return f'NativeMethods.{sym}'

    def cs_class(self, key: str) -> str:
        return self._cs_name(self.classes[key].js_name)

    def q(self, f) -> str:
        """The element's type as an expression: a data class fully
        qualified, since a property may share its name."""
        if f.elem_kind == 'struct':
            from .emit_csharp import _pascal
            return f'global::Whiteout.{_pascal(self.module.name)}.{self.cs_class(f.elem)}'
        return self.elem_type(f)

    # -- one element ------------------------------------------------------

    def _scalar_type(self, f):
        t = f.type
        while t.kind in (TypeKind.ARRAY, TypeKind.VECTOR, TypeKind.OPTIONAL,
                         TypeKind.NESTED_VEC) and t.element is not None:
            t = t.element
        return t

    def enum_cs(self, f) -> str:
        from .emit_csharp import _resolve_enum_cs_name
        name = _resolve_enum_cs_name(self._scalar_type(f).cpp_text, self.module)
        if name is None:
            raise support.Unsupported(f'{self.module.name}: no C# enum for {f.elem}')
        return name

    def elem_type(self, f) -> str:
        k = f.elem_kind
        if k == 'scalar':
            return 'bool' if self._scalar_type(f).cpp_text.endswith('bool') else C2CS[f.elem]
        if k == 'enum':
            return self.enum_cs(f)
        if k == 'string':
            return 'string'
        if k == 'math':
            return f.elem
        return self.cs_class(f.elem)

    def bulk_elem(self, f) -> str:
        if f.elem_kind == 'math':
            from .emit_c import _resolve_handle_short
            t = self._bulk_inner(f)
            return _resolve_handle_short(t.cpp_text, self.module)
        if f.elem_kind == 'enum':
            return 'int'
        return C2CS[f.elem]

    def _bulk_inner(self, f):
        return f.type.element if f.kind == 'bulk' else f.type.element.element

    def per_row(self, f) -> int:
        """Scalars a bulk element holds in the flat C# array (a number array
        element: N; anything else: one C# element)."""
        return f.comps if self._bulk_inner(f).kind == TypeKind.ARRAY else 1

    def conv_in(self, f, expr: str) -> str:
        k = f.elem_kind
        if k == 'scalar' and self.elem_type(f) == 'bool':
            return f'{expr} != 0'
        if k == 'enum':
            return f'({self.enum_cs(f)}){expr}'
        if k == 'string':
            return f'DataMarshal.TakeString({expr})'
        return expr

    def conv_out(self, f, expr: str) -> str:
        k = f.elem_kind
        if k == 'scalar' and self.elem_type(f) == 'bool':
            return f'({expr} ? 1 : 0)'
        if k == 'enum':
            return f'(int){expr}'
        if k == 'string':
            return f'DataMarshal.CutNul({expr})'
        return expr

    # -- one field --------------------------------------------------------

    def field_type(self, f) -> str | None:
        k = f.kind
        if k == 'unbound':
            return None
        el = self.elem_type(f)
        if k in ('scalar', 'enum', 'string', 'math', 'struct'):
            return el
        if k == 'bulk':
            return f'{self.bulk_elem(f)}[]'
        if k == 'scalar_list':
            return f'{el}[]'
        if k in ('list', 'string_list'):
            return f'List<{el}>'
        if k == 'optional_struct':
            return f'{el}?'
        if k == 'optional_scalar':
            return f'{el}?'
        if k == 'array':
            return f'{el}[]'
        if k == 'array2':
            return f'{el}[,]'
        if k == 'nested_bulk':
            return f'List<{self.bulk_elem(f)}[]>'
        if k == 'nested_list':
            return f'List<List<{el}>>'
        raise support.Unsupported(f'{self.module.name}: no C# form for the field kind {k}')

    def initial(self, f) -> str:
        """A non-null initial value, so a field is never null before `Read`."""
        rty = self.field_type(f)
        k = f.kind
        if k in ('struct',):
            return f' = new();'
        if k == 'string':
            return ' = string.Empty;'
        if rty.endswith('[,]'):
            return f' = new {rty[:-3]}[{f.comps}, {f.type.element.array_size}];'
        if k == 'array':
            return f' = new {rty[:-2]}[{f.comps}];'
        if rty.endswith('[]'):
            return f' = System.Array.Empty<{rty[:-2]}>();'
        if rty.startswith('List<'):
            return ' = new();'
        return ''

    def read(self, f, h: str) -> list[str]:
        """Statements setting the property `P` (written as `{P}`) from `h`."""
        g = f.fns
        k = f.kind
        el = self.elem_type(f)
        if k in ('scalar', 'enum', 'string'):
            return [f'{{P}} = {self.conv_in(f, self.fn(g["get"]) + "(" + h + ")")};']
        if k == 'math':
            return [f'{{P}} = Unsafe.Read<{el}>((void*){self.fn(g["get"])}({h}));']
        if k == 'struct':
            return [f'{{P}} = {self.q(f)}.Read({self.fn(g["get"])}({h}));']
        if k == 'bulk':
            per = self.per_row(f)
            n = f'{self.fn(g["count"])}({h})' + (f' * {per}' if per > 1 else '')
            return [f'{{P}} = DataMarshal.ReadArray<{self.bulk_elem(f)}>({self.fn(g["data"])}({h}), {n});']
        if k in ('list', 'string_list', 'scalar_list'):
            at = self.fn(g['at'])
            item = (f'{self.q(f)}.Read({at}({h}, __i))' if f.elem_kind == 'struct' else
                    self.conv_in(f, f'{at}({h}, __i)'))
            if k == 'scalar_list':
                return [f'{{ var __n = (int){self.fn(g["count"])}({h}); var __a = new {el}[__n];',
                        f'  for (int __j = 0; __j < __n; __j++) {{ nuint __i = (nuint)__j; __a[__j] = {item}; }}',
                        '  {P} = __a; }']
            return [f'{{ var __n = (int){self.fn(g["count"])}({h}); var __l = new List<{el}>(__n);',
                    f'  for (int __j = 0; __j < __n; __j++) {{ nuint __i = (nuint)__j; __l.Add({item}); }}',
                    '  {P} = __l; }']
        if k == 'optional_struct':
            return [f'{{P}} = {self.fn(g["has"])}({h}) != 0 ? {self.q(f)}.Read({self.fn(g["get"])}({h})) : null;']
        if k == 'optional_scalar':
            return [f'{{P}} = {self.fn(g["has"])}({h}) != 0 ? '
                    f'{self.conv_in(f, self.fn(g["get"]) + "(" + h + ")")} : null;']
        if k == 'array':
            at = self.fn(g['at'])
            item = (f'{self.q(f)}.Read({at}({h}, __i))' if f.elem_kind == 'struct' else
                    f'Unsafe.Read<{el}>((void*){at}({h}, __i))' if f.elem_kind == 'math' else
                    self.conv_in(f, f'{at}({h}, __i)'))
            return [f'{{ var __a = new {el}[{f.comps}];',
                    f'  for (int __j = 0; __j < {f.comps}; __j++) {{ nuint __i = (nuint)__j; __a[__j] = {item}; }}',
                    '  {P} = __a; }']
        if k == 'array2':
            n = f.type.element.array_size
            item = self.conv_in(f, f'{self.fn(g["at"])}({h}, (nuint)__r, (nuint)__c)')
            return [f'{{ var __a = new {el}[{f.comps}, {n}];',
                    f'  for (int __r = 0; __r < {f.comps}; __r++) for (int __c = 0; __c < {n}; __c++) '
                    f'__a[__r, __c] = {item};',
                    '  {P} = __a; }']
        if k == 'nested_bulk':
            per = self.per_row(f)
            n = f'{self.fn(g["inner_count"])}({h}, __i)' + (f' * {per}' if per > 1 else '')
            return [f'{{ var __n = (int){self.fn(g["count"])}({h}); var __l = new List<{self.bulk_elem(f)}[]>(__n);',
                    f'  for (int __j = 0; __j < __n; __j++) {{ nuint __i = (nuint)__j; '
                    f'__l.Add(DataMarshal.ReadArray<{self.bulk_elem(f)}>({self.fn(g["inner_data"])}({h}, __i), {n})); }}',
                    '  {P} = __l; }']
        if k == 'nested_list':
            at = self.fn(g['at'])
            item = (f'{self.q(f)}.Read({at}({h}, __i, __k))' if f.elem_kind == 'struct' else
                    f'Unsafe.Read<{el}>((void*){at}({h}, __i, __k))')
            return [f'{{ var __n = (int){self.fn(g["count"])}({h}); var __l = new List<List<{el}>>(__n);',
                    f'  for (int __j = 0; __j < __n; __j++) {{ nuint __i = (nuint)__j; '
                    f'var __m = (int){self.fn(g["inner_count"])}({h}, __i); var __r = new List<{el}>(__m);',
                    f'    for (int __q = 0; __q < __m; __q++) {{ nuint __k = (nuint)__q; __r.Add({item}); }}',
                    '    __l.Add(__r); }',
                    '  {P} = __l; }']
        raise support.Unsupported(f'{self.module.name}: no C# reader for {k}')

    def write(self, f, v: str, h: str, name: str) -> list[str]:
        """Statements writing the value `v` into `h`."""
        g = f.fns
        k = f.kind
        el = self.elem_type(f)
        if k in ('scalar', 'enum', 'string'):
            return [f'{self.fn(g["set"])}({h}, {self.conv_out(f, v)});']
        if k == 'math':
            return [f'{{ var __t = {v}; {self.fn(g["set"])}({h}, (IntPtr)(&__t)); }}']
        if k == 'struct':
            return [f'({v} ?? new {self.q(f)}()).Write({self.fn(g["get"])}({h}));']
        if k == 'bulk':
            per = self.per_row(f)
            n = f'(nuint)(__a.Length / {per})' if per > 1 else '(nuint)__a.Length'
            return [f'{{ var __a = {v} ?? System.Array.Empty<{self.bulk_elem(f)}>();',
                    f'  fixed ({self.bulk_elem(f)}* __p = __a) {self.fn(g["assign"])}({h}, (IntPtr)__p, {n}); }}']
        if k in ('list', 'string_list', 'scalar_list'):
            at_or_set = (f'__e.Write({self.fn(g["at"])}({h}, (nuint)__i));' if f.elem_kind == 'struct'
                         else f'{self.fn(g["set_at"])}({h}, (nuint)__i, {self.conv_out(f, "__e")});')
            count = '.Length' if k == 'scalar_list' else '.Count'
            empty = f'System.Array.Empty<{el}>()' if k == 'scalar_list' else f'new List<{el}>()'
            return [f'{{ var __l = {v} ?? {empty}; {self.fn(g["resize"])}({h}, (nuint)__l{count});',
                    f'  for (int __i = 0; __i < __l{count}; __i++) {{ var __e = __l[__i]; {at_or_set} }} }}']
        if k == 'optional_struct':
            return [f'if ({v} is null) {self.fn(g["reset"])}({h});',
                    f'else {{ var __t = {v}.ToNative(); try {{ {self.fn(g["set"])}({h}, __t); }} '
                    f'finally {{ {self.q(f)}.FreeNative(__t); }} }}']
        if k == 'optional_scalar':
            return [f'if ({v} is null) {self.fn(g["reset"])}({h});',
                    f'else {self.fn(g["set"])}({h}, {self.conv_out(f, v + ".Value")});']
        if k == 'array':
            at = self.fn(g['at'])
            if f.elem_kind == 'struct':
                put = f'__a[__i].Write({at}({h}, (nuint)__i));'
            elif f.elem_kind == 'math':
                put = f'*({el}*){at}({h}, (nuint)__i) = __a[__i];'
            else:
                put = f'{self.fn(g["set_at"])}({h}, (nuint)__i, {self.conv_out(f, "__a[__i]")});'
            return [f'{{ var __a = {v};',
                    f'  if (__a is null || __a.Length != {f.comps}) '
                    f'throw new ArgumentException("{name} holds exactly {f.comps} values");',
                    f'  for (int __i = 0; __i < {f.comps}; __i++) {put} }}']
        if k == 'array2':
            n = f.type.element.array_size
            return [f'{{ var __a = {v};',
                    f'  if (__a is null || __a.GetLength(0) != {f.comps} || __a.GetLength(1) != {n}) '
                    f'throw new ArgumentException("{name} is {f.comps} x {n}");',
                    f'  for (int __r = 0; __r < {f.comps}; __r++) for (int __c = 0; __c < {n}; __c++) '
                    f'{self.fn(g["set_at"])}({h}, (nuint)__r, (nuint)__c, {self.conv_out(f, "__a[__r, __c]")}); }}']
        if k == 'nested_bulk':
            per = self.per_row(f)
            n = f'(nuint)(__e.Length / {per})' if per > 1 else '(nuint)__e.Length'
            be = self.bulk_elem(f)
            return [f'{{ var __l = {v} ?? new List<{be}[]>(); {self.fn(g["resize"])}({h}, (nuint)__l.Count);',
                    f'  for (int __i = 0; __i < __l.Count; __i++) {{ var __e = __l[__i] ?? System.Array.Empty<{be}>();',
                    f'    fixed ({be}* __p = __e) {self.fn(g["assign_inner"])}({h}, (nuint)__i, (IntPtr)__p, {n}); }} }}']
        if k == 'nested_list':
            at = self.fn(g['at'])
            put = (f'__x[__q].Write({at}({h}, (nuint)__i, (nuint)__q));' if f.elem_kind == 'struct'
                   else f'*({el}*){at}({h}, (nuint)__i, (nuint)__q) = __x[__q];')
            return [f'{{ var __l = {v} ?? new List<List<{el}>>(); {self.fn(g["resize"])}({h}, (nuint)__l.Count);',
                    f'  for (int __i = 0; __i < __l.Count; __i++) {{ var __x = __l[__i] ?? new List<{el}>();',
                    f'    {self.fn(g["resize_inner"])}({h}, (nuint)__i, (nuint)__x.Count);',
                    f'    for (int __q = 0; __q < __x.Count; __q++) {put} }} }}']
        raise support.Unsupported(f'{self.module.name}: no C# writer for {k}')

    def equality(self, f, a: str, b: str) -> str:
        k = f.kind
        rty = self.field_type(f)
        if k in ('bulk', 'scalar_list', 'array', 'array2', 'list', 'string_list',
                 'nested_bulk', 'nested_list'):
            return f'DataEquality.Same({a}, {b})'
        if k in ('struct', 'optional_struct'):
            return f'Equals({a}, {b})'
        return f'EqualityComparer<{rty}>.Default.Equals({a}, {b})'

    # -- one class --------------------------------------------------------

    def emit_class(self, cp, c: BindClass, write_xmldoc, extra_members: str = '') -> str:
        """The whole `<Name>.cs` of a data class."""
        from .emit_csharp import _pascal, _write_header
        name = self.cs_class(cp.key)
        ns = f'Whiteout.{_pascal(self.module.name)}'
        props = []
        for fp, bf in zip(cp.fields, c.fields):
            rty = self.field_type(fp)
            if rty is None:
                support.skip(self.module, 'csharp', 'field', f'{c.cpp_qualifier}.{fp.name}',
                             'the C ABI does not reach it; the value keeps the native default')
                continue
            prop = _pascal(bf.name)
            if prop == name:
                prop += 'Value'   # a member cannot share its class's name
            props.append((fp, bf, prop, rty))
        buf = StringIO()
        _write_header(buf)
        buf.write('using System.ComponentModel;\nusing System.Runtime.CompilerServices;\n'
                  'using System.Runtime.InteropServices;\nusing Whiteout.Common;\n'
                  f'using {ns}.Internal;\n\n')
        buf.write(f'namespace {ns};\n\n')
        write_xmldoc(buf, c.doc or '', '')
        buf.write(f'public sealed class {name} : IEquatable<{name}>\n{{\n')
        for fp, bf, prop, rty in props:
            if fp.doc:
                write_xmldoc(buf, fp.doc, '    ')
            buf.write(f'    public {rty} {prop} {{ get; set; }}{self.initial(fp)}\n\n')
        new, delete = self.fn(cp.new), self.fn(cp.delete)
        buf.write(f'''    /// <summary>The C++ default, read from a new native value.</summary>
    public {name}()
    {{
        var __h = {new}();
        try {{ ReadFrom(__h); }}
        finally {{ {delete}(__h); }}
    }}

    private {name}(bool _) {{ }}

    internal static {name} Read(IntPtr h)
    {{
        var __v = new {name}(false);
        __v.ReadFrom(h);
        return __v;
    }}

    internal unsafe void ReadFrom(IntPtr h)
    {{
''')
        for fp, bf, prop, rty in props:
            for line in self.read(fp, 'h'):
                buf.write(f'        {line.replace("{P}", prop)}\n')
        buf.write('    }\n\n    internal unsafe void Write(IntPtr h)\n    {\n')
        for fp, bf, prop, rty in props:
            for line in self.write(fp, prop, 'h', f'{name}.{prop}'):
                buf.write(f'        {line}\n')
        hook = self.hooks.get(c.cpp_qualifier)
        if hook:
            from .emit_c import _c_handle_name
            buf.write(f'        {self.fn(f"{self.prefix}_{_c_handle_name(c.js_name)}_{hook}")}(h);\n')
        buf.write(f'''    }}

    /// <summary>A new native value holding this one, for one call; free it with
    /// <see cref="FreeNative"/>.</summary>
    internal IntPtr ToNative()
    {{
        var __h = {new}();
        Write(__h);
        return __h;
    }}

    internal static void FreeNative(IntPtr h) => {delete}(h);

    /// <summary>Reads a native value the library handed over, and frees it.</summary>
    internal static {name}? FromOwned(IntPtr h)
    {{
        if (h == IntPtr.Zero) return null;
        try {{ return Read(h); }}
        finally {{ {delete}(h); }}
    }}

    /// <summary>Reads a native value the library still owns.</summary>
    internal static {name}? FromRef(IntPtr h) => h == IntPtr.Zero ? null : Read(h);

    /// <summary>This value written into a native one and read back: the
    /// round-trip tests.</summary>
    [EditorBrowsable(EditorBrowsableState.Never)]
    public {name} RoundTrip()
    {{
        var __h = ToNative();
        try {{ return Read(__h); }}
        finally {{ FreeNative(__h); }}
    }}

''')
        same = ' &&\n            '.join(self.equality(fp, prop, f'other.{prop}')
                                         for fp, _bf, prop, _rty in props) or 'true'
        hashed = [prop for fp, _bf, prop, _rty in props
                  if fp.kind in ('scalar', 'enum', 'string')][:8]
        hash_expr = ('HashCode.Combine(' + ', '.join(hashed) + ')') if hashed else '0'
        buf.write(f'''    public bool Equals({name}? other) =>
        other is not null && (ReferenceEquals(this, other) ||
            {same});

    public override bool Equals(object? obj) => obj is {name} other && Equals(other);

    public override int GetHashCode() => {hash_expr};
''')
        buf.write(extra_members)
        buf.write('}\n')
        return buf.getvalue()

    def emit_service_property(self, buf: StringIO, c: BindClass, f, prop: str, write_xmldoc) -> None:
        """A service's field that holds data: a property whose getter copies
        the value out and whose setter copies one in."""
        fp = next(x for x in self.plan.classes[c.cpp_qualifier].fields if x.name == f.name)
        rty = self.field_type(fp)
        if rty is None:
            support.skip(self.module, 'csharp', 'field', f'{c.cpp_qualifier}.{f.name}',
                         'the C ABI does not reach it')
            return
        if f.doc:
            write_xmldoc(buf, f.doc, '    ')
        reads = ''.join(f'            {line.replace("{P}", "__v")}\n' for line in self.read(fp, 'h'))
        writes = ''.join(f'            {line}\n'
                         for line in self.write(fp, 'value', 'h', f'{c.cpp_qualifier}.{prop}'))
        buf.write(f'''    public unsafe {rty} {prop}
    {{
        get
        {{
            var h = DangerousGet();
            {rty} __v;
{reads}            return __v;
        }}
        set
        {{
            var h = DangerousGet();
{writes}        }}
    }}
''')

    # -- the generated round-trip test ------------------------------------

    def _sample(self, f, seed: str) -> str:
        """One element of `f` from the seed expression (a uint)."""
        k = f.elem_kind
        t = self._scalar_type(f)
        if k == 'struct':
            return None
        if t.kind == TypeKind.PRIMITIVE and t.wrapper:
            w = t.wrapper
            if 'unorm' in w:
                return f'(float)(({seed}) % 2)'
            if 'snorm' in w:
                return f'(float)(({seed}) % 2 * 2) - 1f'
            return f'(float)(({seed}) % 2) * 0.25f + 0.25f'
        el = self.elem_type(f)
        if k == 'math':
            n = {'Vector2f': 2, 'Vector3f': 3, 'Vector4f': 4, 'Quaternion': 4, 'Matrix44f': 16}[el]
            comps = ', '.join(f'(float)(({seed}) % 100) + {i}.5f' for i in range(n))
            return f'new {el}({comps})'
        if k == 'string':
            return f'$"s{{{seed}}}"'
        if k == 'enum':
            return f'({el})(int)(({seed}) % 100 + 1)'
        if el == 'bool':
            return f'({seed}) % 2 == 1'
        if el in ('float', 'double'):
            return f'({el})(({seed}) % 100) + 0.25{"f" if el == "float" else ""}'
        return f'({el})(({seed}) % 100 + 1)'

    def _fill_elem(self, f, seed: str, depth: str) -> str:
        if f.elem_kind == 'struct':
            return f'Fill{self.cs_class(f.elem)}({seed}, {depth} + 1)'
        return self._sample(f, seed)

    def _fill_bulk(self, f, seed: str) -> str:
        el = self.bulk_elem(f)
        per = self.per_row(f)
        if f.elem_kind == 'math':
            from .emit_rust_data import _With
            vals = [self._sample(_With(f, 'math', el), f'{seed} + {i}') for i in range(2)]
        elif f.elem_kind == 'enum':
            vals = [f'(int)(({seed} + {i}) % 100 + 1)' for i in range(2)]
        else:
            vals = [self._sample(f, f'{seed} + {i}') for i in range(2 * per)]
        return f'new {el}[] {{ {", ".join(vals)} }}'

    def fill(self, f, seed: str, depth: str) -> str:
        k = f.kind
        el = self.elem_type(f)
        if k in ('scalar', 'enum', 'string', 'math', 'struct'):
            return self._fill_elem(f, seed, depth)
        if k == 'bulk':
            return self._fill_bulk(f, seed)
        if k == 'scalar_list':
            return f'new {el}[] {{ {self._sample(f, seed)}, {self._sample(f, seed + " + 1")} }}'
        if k in ('list', 'string_list'):
            return (f'{depth} > 2 ? new List<{el}>() : new List<{el}> {{ '
                    f'{self._fill_elem(f, seed + " + 1", depth)}, {self._fill_elem(f, seed + " + 2", depth)} }}')
        if k == 'optional_struct':
            return f'{depth} % 2 == 0 ? {self._fill_elem(f, seed, depth)} : null'
        if k == 'optional_scalar':
            return f'{depth} % 2 == 0 ? ({el}?)({self._sample(f, seed)}) : null'
        if k == 'array':
            vals = ', '.join(self._fill_elem(f, f'{seed} + {i}', depth) for i in range(f.comps))
            return f'new {el}[] {{ {vals} }}'
        if k == 'array2':
            n = f.type.element.array_size
            rows = ', '.join('{ ' + ', '.join(self._sample(f, f'{seed} + {r * n + c}') for c in range(n)) + ' }'
                             for r in range(f.comps))
            return f'new {el}[{f.comps}, {n}] {{ {rows} }}'
        if k == 'nested_bulk':
            be = self.bulk_elem(f)
            return f'{depth} > 2 ? new List<{be}[]>() : new List<{be}[]> {{ {self._fill_bulk(f, seed)} }}'
        if k == 'nested_list':
            return (f'{depth} > 2 ? new List<List<{el}>>() : new List<List<{el}>> {{ '
                    f'new List<{el}> {{ {self._fill_elem(f, seed + " + 1", depth)} }} }}')
        raise support.Unsupported(f'no C# sample for the field kind {k}')

    def emit_test(self) -> str:
        """Whiteout.Tests/Data<Module>Test.cs: every data class, each field
        set to a distinct value, into C++ and back (P5.3, per struct)."""
        from .emit_csharp import _pascal
        mod = _pascal(self.module.name)
        out = [f'''// SPDX-License-Identifier: BSD-3-Clause
// AUTOGENERATED by tools/codegen/emit_csharp_data.py - do not edit.
//
// Every {self.module.name} data class, each field set to a distinct value, into C++
// and back with RoundTrip(): a field the converter misses comes back different.
// Seeds 1 and 2 differ in every field; then each default.

using Whiteout.{mod};
using Xunit;
using Vector2f = System.Numerics.Vector2;
using Vector3f = System.Numerics.Vector3;
using Vector4f = System.Numerics.Vector4;
using Quaternion = System.Numerics.Quaternion;
using Matrix44f = System.Numerics.Matrix4x4;

namespace Whiteout.Tests;

public class Data{mod}Test
{{
''']
        # A class the C# binding writes by hand (`skip_class_js_names`) is not
        # generated, so not tested here.
        classes = [(cp, c) for cp, c in self.data
                   if c.js_name not in self.module.skip_class_js_names]
        for cp, c in classes:
            name = self.cs_class(cp.key)
            props = []
            for fp, bf in zip(cp.fields, c.fields):
                if self.field_type(fp) is None:
                    continue
                prop = _pascal(bf.name)
                if prop == name:
                    prop += 'Value'
                props.append(f'            {prop} = {self.fill(fp, f"s + {len(props)}", "depth")},\n')
            out.append(f'    private static global::Whiteout.{mod}.{name} Fill{name}(uint s, int depth) =>\n'
                       f'        new global::Whiteout.{mod}.{name}\n        {{\n{"".join(props)}        }};\n\n')
        for cp, _c in classes:
            name = self.cs_class(cp.key)
            out.append(f'''    [Fact]
    public void {name}_RoundTrips()
    {{
        foreach (var seed in new uint[] {{ 1, 2 }})
        {{
            var v = Fill{name}(seed, 0);
            Assert.Equal(v, v.RoundTrip());
        }}
        var d = new global::Whiteout.{mod}.{name}();
        Assert.Equal(d, d.RoundTrip());
    }}

''')
        out.append('}\n')
        return ''.join(out)

    def emit_native(self, declared: set[str]) -> str:
        """`NativeMethods.<Module>.Data.cs`: the field functions the classes call."""
        from .emit_csharp import _pascal, _write_header
        buf = StringIO()
        _write_header(buf)
        buf.write('using System.Runtime.InteropServices;\n\n'
                  f'namespace Whiteout.{_pascal(self.module.name)}.Internal;\n\n'
                  'internal static partial class NativeMethods\n{\n')
        first = True
        for sym in sorted(self.used):
            if sym in declared:
                continue
            fn = self.used[sym]
            params = ', '.join(f'{cs_ffi_type(p.c_type, True)} a{i}' for i, p in enumerate(fn.params))
            if not first:
                buf.write('\n')
            first = False
            buf.write('    [LibraryImport(Runtime.LibraryName)]\n'
                      f'    internal static partial {cs_ffi_type(fn.ret, False)} {sym}({params});\n')
        buf.write('}\n')
        return buf.getvalue()
