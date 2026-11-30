# SPDX-License-Identifier: BSD-3-Clause
"""Data classes for Java, by value (redesign plan P5.2).

Each data class of the field plan (`dataplan.py`) becomes plain Java: a
record when every field is a scalar, enum, string or math value (Q8: "records
for small values"), otherwise a mutable final class with getters and setters
(`List<T>`, primitive arrays for numbers, `Optional` from the getter of an
optional field). Both have value equality, and their default is read from a
fresh native value, so it cannot drift from C++.

It crosses the C ABI through the plan's own C functions, one call per field,
as Rust and C# do, through `MethodHandle`s added to the module's `Native`
registry: package-private `read` / `write` / `toNative` / `freeNative` /
`fromOwned` / `fromRef`, and a public `roundTrip()` for the tests. Math values
are the `whiteout.common` classes, copied into garbage-collected memory
(`copyOf`), so a value holds nothing to close.
"""

from __future__ import annotations

from io import StringIO

from . import cabi, dataplan, support
from .ir import BindClass, TypeKind

# C scalar -> (Java type, ValueLayout, array layout for bulk copies).
C2J = {
    'float': ('float', 'JAVA_FLOAT'), 'double': ('double', 'JAVA_DOUBLE'),
    'uint8_t': ('byte', 'JAVA_BYTE'), 'int8_t': ('byte', 'JAVA_BYTE'), 'char': ('byte', 'JAVA_BYTE'),
    'uint16_t': ('short', 'JAVA_SHORT'), 'int16_t': ('short', 'JAVA_SHORT'),
    'uint32_t': ('int', 'JAVA_INT'), 'int32_t': ('int', 'JAVA_INT'),
    'uint64_t': ('long', 'JAVA_LONG'), 'int64_t': ('long', 'JAVA_LONG'), 'size_t': ('long', 'JAVA_LONG'),
}
BOXED = {'float': 'Float', 'double': 'Double', 'byte': 'Byte', 'short': 'Short', 'int': 'Integer',
         'long': 'Long', 'boolean': 'Boolean'}
JAVA_KEYWORDS = {
    'abstract', 'assert', 'boolean', 'break', 'byte', 'case', 'catch', 'char', 'class', 'const',
    'continue', 'default', 'do', 'double', 'else', 'enum', 'extends', 'final', 'finally', 'float',
    'for', 'goto', 'if', 'implements', 'import', 'instanceof', 'int', 'interface', 'long', 'native',
    'new', 'package', 'private', 'protected', 'public', 'return', 'short', 'static', 'strictfp',
    'super', 'switch', 'synchronized', 'this', 'throw', 'throws', 'transient', 'try', 'void',
    'volatile', 'while', 'record', 'var', 'yield',
}
MATH_FLOATS = {'Vector2f': 2, 'Vector3f': 3, 'Vector4f': 4, 'Quaternion': 4, 'Matrix44f': 16}


def layout_of(c: str) -> str:
    """A C type as a `FunctionDescriptor` layout."""
    c = c.replace('struct ', '').replace('const ', '').strip()
    if c.endswith('*'):
        return 'ValueLayout.ADDRESS'
    if c == 'whiteout_CString':
        return 'CSTRING_LAYOUT'   # Native's own alias (its holders requalify it)
    if c == 'whiteout_Bytes':
        return 'BYTES_LAYOUT'
    return f'ValueLayout.{C2J.get(c, ("int", "JAVA_INT"))[1]}'


def _cap(name: str) -> str:
    return name[:1].upper() + name[1:]


class JavaData:
    def __init__(self, module, hooks: dict | None = None):
        self.module = module
        self.hooks = hooks or {}
        self.plan = dataplan.plan(module)
        self.fns = cabi.by_symbol(cabi.lower(module))
        self.classes = {c.cpp_qualifier: c for c in module.classes}
        self.data = [(cp, self.classes[cp.key]) for cp in self.plan.data()]
        self.keys = {cp.key for cp, _ in self.data}
        self.handles = {cp.handle for cp, _ in self.data}
        self.used: dict[str, cabi.CFunction] = {}

    # -- names ------------------------------------------------------------

    def java_class(self, key: str) -> str:
        from .emit_java import _c_handle_name_ext, _java_strip_prefix
        return _java_strip_prefix(_c_handle_name_ext(self.classes[key].js_name), self.module)

    def is_data(self, c: BindClass) -> bool:
        return c.cpp_qualifier in self.keys

    def holds(self, t) -> bool:
        if t is None:
            return False
        if t.kind in (TypeKind.NESTED, TypeKind.UNKNOWN):
            from .emit_c import _resolve_handle_short
            return _resolve_handle_short(t.cpp_text, self.module) in self.handles
        return self.holds(t.element)

    def is_record(self, cp) -> bool:
        return all(f.kind in ('scalar', 'enum', 'string', 'math') for f in cp.fields)

    def call(self, sym: str, *args: str) -> str:
        """`Native.sym.invokeExact(args)`: exact-typed, so no boxing (the
        generic `invokeNative` boxes every argument, which cost M3 3x its
        parse). Callers cast the result to its exact type; `_guard` wraps
        the methods that call it, since `invokeExact` throws Throwable."""
        self.used[sym] = self.fns[sym]
        return f'Native.{sym}.invokeExact({", ".join(args)})'

    # -- one element ------------------------------------------------------

    def _scalar_type(self, f):
        t = f.type
        while t.kind in (TypeKind.ARRAY, TypeKind.VECTOR, TypeKind.OPTIONAL,
                         TypeKind.NESTED_VEC) and t.element is not None:
            t = t.element
        return t

    def is_bool(self, f) -> bool:
        return f.elem_kind == 'scalar' and self._scalar_type(f).cpp_text.endswith('bool')

    def enum_java(self, f) -> str:
        from .emit_java import _resolve_java_name
        return _resolve_java_name(self._scalar_type(f).cpp_text, self.module)

    def elem_type(self, f) -> str:
        k = f.elem_kind
        if k == 'scalar':
            return 'boolean' if self.is_bool(f) else C2J[f.elem][0]
        if k == 'enum':
            return self.enum_java(f)
        if k == 'string':
            return 'String'
        if k == 'math':
            return f'whiteout.common.{f.elem}'
        return self.java_class(f.elem)

    def boxed(self, f) -> str:
        el = self.elem_type(f)
        return BOXED.get(el, el)

    def conv_in(self, f, expr: str) -> str:
        """A native call's Object result as the element's Java value."""
        k = f.elem_kind
        if self.is_bool(f):
            return f'((int) {expr} != 0)'
        if k == 'scalar':
            return f'(({self.elem_type(f)}) {expr})'
        if k == 'enum':
            return f'{self.enum_java(f)}.fromInt((int) {expr})'
        if k == 'string':
            return f'whiteout.common.internal.DataSupport.takeString((MemorySegment) {expr})'
        if k == 'math':
            return f'{self.elem_type(f)}.copyOf((MemorySegment) {expr})'
        return f'{self.elem_type(f)}.read((MemorySegment) {expr})'

    def conv_out(self, f, expr: str) -> str:
        """A Java element value as the native argument (`arena` in scope)."""
        k = f.elem_kind
        if self.is_bool(f):
            return f'({expr} ? 1 : 0)'
        if k == 'enum':
            return f'{expr}.value'
        if k == 'string':
            return f'whiteout.common.internal.DataSupport.cString(arena, {expr})'
        if k == 'math':
            return f'{expr}.segment()'
        return expr

    def needs_arena(self, f) -> bool:
        """Writing `f` allocates (strings, bulk copies)."""
        return f.elem_kind == 'string' or f.kind in ('bulk', 'nested_bulk')

    def reads_string(self, f) -> bool:
        return f.elem_kind == 'string'

    # -- one field --------------------------------------------------------

    def bulk_elem(self, f):
        """(Java primitive, layout, scalars per element) of a bulk field."""
        if f.elem_kind == 'math':
            return 'float', 'JAVA_FLOAT', f.comps
        if f.elem_kind == 'enum':
            return 'int', 'JAVA_INT', 1
        java, lay = C2J[f.elem]
        return java, lay, f.comps

    def field_type(self, f) -> str | None:
        k = f.kind
        if k == 'unbound':
            return None
        el = self.elem_type(f)
        if k in ('scalar', 'enum', 'string', 'math', 'struct'):
            return el
        if k == 'bulk':
            return f'{self.bulk_elem(f)[0]}[]'
        if k == 'scalar_list':
            return 'float[]'
        if k in ('list', 'string_list'):
            return f'java.util.List<{self.boxed(f)}>'
        if k in ('optional_struct', 'optional_scalar'):
            return self.boxed(f)       # nullable; the getter wraps it in Optional
        if k == 'array':
            return f'{el}[]'
        if k == 'array2':
            return f'{el}[][]'
        if k == 'nested_bulk':
            return f'java.util.List<{self.bulk_elem(f)[0]}[]>'
        if k == 'nested_list':
            return f'java.util.List<java.util.List<{self.boxed(f)}>>'
        raise support.Unsupported(f'{self.module.name}: no Java form for the field kind {k}')

    def read(self, f, h: str) -> str:
        """An expression for the field `f` of the native `h`."""
        g = f.fns
        k = f.kind
        el = self.elem_type(f)
        if k in ('scalar', 'enum', 'string', 'math', 'struct'):
            return self.conv_in(f, self.call(g['get'], *(['(SegmentAllocator) arena'] if k == 'string' else []), h))
        if k == 'bulk':
            java, lay, per = self.bulk_elem(f)
            return (f'whiteout.common.internal.DataSupport.read{_cap(java)}s((MemorySegment) {self.call(g["data"], h)}, '
                    f'(long) {self.call(g["count"], h)} * {per})')
        if k in ('list', 'string_list', 'scalar_list'):
            args = ['(SegmentAllocator) arena'] if f.elem_kind == 'string' else []
            item = self.conv_in(f, self.call(g['at'], *args, h, '(long) i'))
            if k == 'scalar_list':
                return (f'whiteout.common.internal.DataSupport.floats((int) (long) {self.call(g["count"], h)}, '
                        f'i -> {item})')
            return f'whiteout.common.internal.DataSupport.list((int) (long) {self.call(g["count"], h)}, i -> {item})'
        if k == 'optional_struct':
            return (f'((int) {self.call(g["has"], h)} != 0 ? '
                    f'{self.conv_in(f, self.call(g["get"], h))} : null)')
        if k == 'optional_scalar':
            return (f'((int) {self.call(g["has"], h)} != 0 ? '
                    f'({self.boxed(f)}) {self.conv_in(f, self.call(g["get"], h))} : null)')
        if k == 'array':
            item = self.conv_in(f, self.call(g['at'], h, '(long) i'))
            fn = _array_fn(el)
            if fn == 'objects':
                return f'whiteout.common.internal.DataSupport.objects({f.comps}, {el}[]::new, i -> {item})'
            return f'whiteout.common.internal.DataSupport.{fn}({f.comps}, i -> {item})'
        if k == 'array2':
            n = f.type.element.array_size
            item = self.conv_in(f, self.call(g['at'], h, '(long) r', '(long) c'))
            return (f'whiteout.common.internal.DataSupport.grid({f.comps}, {n}, (r, c) -> {item})')
        if k == 'nested_bulk':
            java, lay, per = self.bulk_elem(f)
            return (f'whiteout.common.internal.DataSupport.list((int) (long) {self.call(g["count"], h)}, i -> '
                    f'whiteout.common.internal.DataSupport.read{_cap(java)}s((MemorySegment) {self.call(g["inner_data"], h, "(long) i")}, '
                    f'(long) {self.call(g["inner_count"], h, "(long) i")} * {per}))')
        if k == 'nested_list':
            item = self.conv_in(f, self.call(g['at'], h, '(long) i', '(long) j'))
            return (f'whiteout.common.internal.DataSupport.list((int) (long) {self.call(g["count"], h)}, i -> '
                    f'whiteout.common.internal.DataSupport.list((int) (long) {self.call(g["inner_count"], h, "(long) i")}, j -> {item}))')
        raise support.Unsupported(f'{self.module.name}: no Java reader for {k}')

    def write(self, f, v: str, h: str, name: str) -> list[str]:
        """Statements writing the value `v` into `h` (`arena` in scope)."""
        g = f.fns
        k = f.kind
        if k in ('scalar', 'enum', 'string', 'math'):
            return [f'{self.call(g["set"], h, self.conv_out(f, v))};']
        if k == 'struct':
            return [f'java.util.Objects.requireNonNull({v}, "{name}")'
                    f'.write((MemorySegment) {self.call(g["get"], h)});']
        if k == 'bulk':
            java, lay, per = self.bulk_elem(f)
            return [f'{{ {java}[] a = {v} == null ? new {java}[0] : {v};',
                    f'  {self.call(g["assign"], h, f"arena.allocateFrom(ValueLayout.{lay}, a)", f"(long) (a.length / {per})")}; }}']
        if k in ('list', 'string_list'):
            put = (f'e.write((MemorySegment) {self.call(g["at"], h, "(long) i")});' if f.elem_kind == 'struct'
                   else f'{self.call(g["set_at"], h, "(long) i", self.conv_out(f, "e"))};')
            return [f'{{ var l = {v} == null ? java.util.List.<{self.boxed(f)}>of() : {v};',
                    f'  {self.call(g["resize"], h, "(long) l.size()")};',
                    f'  for (int i = 0; i < l.size(); i++) {{ var e = l.get(i); {put} }} }}']
        if k == 'scalar_list':
            return [f'{{ float[] a = {v} == null ? new float[0] : {v};',
                    f'  {self.call(g["resize"], h, "(long) a.length")};',
                    f'  for (int i = 0; i < a.length; i++) {self.call(g["set_at"], h, "(long) i", "a[i]")}; }}']
        if k == 'optional_struct':
            el = self.elem_type(f)
            return [f'if ({v} == null) {self.call(g["reset"], h)};',
                    f'else {{ MemorySegment t = {v}.toNative(); try {{ {self.call(g["set"], h, "t")}; }} '
                    f'finally {{ {el}.freeNative(t); }} }}']
        if k == 'optional_scalar':
            # Unboxed: invokeExact takes the primitive itself.
            unboxed = f'(({self.elem_type(f)}) {v})'
            return [f'if ({v} == null) {self.call(g["reset"], h)};',
                    f'else {self.call(g["set"], h, self.conv_out(f, unboxed))};']
        if k == 'array':
            if f.elem_kind == 'struct':
                put = f'a[i].write((MemorySegment) {self.call(g["at"], h, "(long) i")});'
            elif f.elem_kind == 'math':
                put = (f'MemorySegment.copy(a[i].segment(), 0L, ((MemorySegment) '
                       f'{self.call(g["at"], h, "(long) i")}).reinterpret({4 * MATH_FLOATS[f.elem]}L), 0L, '
                       f'{4 * MATH_FLOATS[f.elem]}L);')
            else:
                put = f'{self.call(g["set_at"], h, "(long) i", self.conv_out(f, "a[i]"))};'
            return [f'{{ var a = {v};',
                    f'  if (a == null || a.length != {f.comps}) '
                    f'throw new IllegalArgumentException("{name} holds exactly {f.comps} values");',
                    f'  for (int i = 0; i < {f.comps}; i++) {put} }}']
        if k == 'array2':
            n = f.type.element.array_size
            return [f'{{ var a = {v};',
                    f'  if (a == null || a.length != {f.comps}) throw new IllegalArgumentException("{name} is {f.comps} x {n}");',
                    f'  for (int r = 0; r < {f.comps}; r++) {{',
                    f'    if (a[r] == null || a[r].length != {n}) throw new IllegalArgumentException("{name} is {f.comps} x {n}");',
                    f'    for (int c = 0; c < {n}; c++) '
                    f'{self.call(g["set_at"], h, "(long) r", "(long) c", self.conv_out(f, "a[r][c]"))}; }} }}']
        if k == 'nested_bulk':
            java, lay, per = self.bulk_elem(f)
            return [f'{{ var l = {v} == null ? java.util.List.<{java}[]>of() : {v};',
                    f'  {self.call(g["resize"], h, "(long) l.size()")};',
                    f'  for (int i = 0; i < l.size(); i++) {{ {java}[] a = l.get(i) == null ? new {java}[0] : l.get(i);',
                    f'    {self.call(g["assign_inner"], h, "(long) i", f"arena.allocateFrom(ValueLayout.{lay}, a)", f"(long) (a.length / {per})")}; }} }}']
        if k == 'nested_list':
            put = (f'x.get(j).write((MemorySegment) {self.call(g["at"], h, "(long) i", "(long) j")});'
                   if f.elem_kind == 'struct' else
                   f'MemorySegment.copy(x.get(j).segment(), 0L, ((MemorySegment) '
                   f'{self.call(g["at"], h, "(long) i", "(long) j")}).reinterpret({4 * MATH_FLOATS.get(f.elem, 1)}L), '
                   f'0L, {4 * MATH_FLOATS.get(f.elem, 1)}L);')
            return [f'{{ var l = {v} == null ? java.util.List.<java.util.List<{self.boxed(f)}>>of() : {v};',
                    f'  {self.call(g["resize"], h, "(long) l.size()")};',
                    f'  for (int i = 0; i < l.size(); i++) {{ var x = l.get(i) == null ? java.util.List.<{self.boxed(f)}>of() : l.get(i);',
                    f'    {self.call(g["resize_inner"], h, "(long) i", "(long) x.size()")};',
                    f'    for (int j = 0; j < x.size(); j++) {put} }} }}']
        raise support.Unsupported(f'{self.module.name}: no Java writer for {k}')

    def equality(self, f, a: str, b: str) -> str:
        k = f.kind
        rty = self.field_type(f)
        if rty in ('float', 'double'):
            return f'{_cap(rty)}.compare({a}, {b}) == 0'
        if rty in ('boolean', 'byte', 'short', 'int', 'long'):
            return f'{a} == {b}'
        if k == 'nested_bulk':
            return f'java.util.Arrays.deepEquals({a}.toArray(), {b}.toArray())'
        if k == 'array2':
            return f'java.util.Arrays.deepEquals({a}, {b})'
        if rty.endswith('[]'):
            return f'java.util.Arrays.equals({a}, {b})'
        return f'java.util.Objects.equals({a}, {b})'

    def hashed(self, f, a: str) -> str:
        k = f.kind
        rty = self.field_type(f)
        if k in ('nested_bulk', 'array2'):
            return f'java.util.Arrays.deepHashCode({"(Object[]) " if k == "array2" else ""}'\
                   f'{a}{".toArray()" if k == "nested_bulk" else ""})'
        if rty.endswith('[]'):
            return f'java.util.Arrays.hashCode({a})'
        return f'java.util.Objects.hashCode({a})'


    # -- one class --------------------------------------------------------

    def _fields(self, cp, c):
        out = []
        for fp, bf in zip(cp.fields, c.fields):
            rty = self.field_type(fp)
            if rty is None:
                support.skip(self.module, 'java', 'field', f'{c.cpp_qualifier}.{fp.name}',
                             'the C ABI does not reach it; the value keeps the native default')
                continue
            out.append((fp, bf, bf.name + ('_' if bf.name in JAVA_KEYWORDS else ''), rty))
        return out

    def emit_class(self, cp, c: BindClass, javadoc, extra_members: str = '') -> str:
        """The whole `<Name>.java` of a data class: a record or a class."""
        name = self.java_class(cp.key)
        fields = self._fields(cp, c)
        record = self.is_record(cp)
        new, delete = cp.new, cp.delete
        self.call(new)
        self.call(delete, 'h')
        pkg = c.java_package or f'whiteout.{self.module.name}'
        buf = StringIO()
        buf.write('// SPDX-License-Identifier: BSD-3-Clause\n'
                  '// AUTOGENERATED by tools/codegen/emit_java_data.py - do not edit.\n'
                  f'package {pkg};\n\n'
                  'import java.lang.foreign.*;\n'
                  'import whiteout.common.internal.DataSupport;\n'
                  'import whiteout.common.internal.NativeCommon;\n'
                  f'import whiteout.{self.module.name}.internal.Native;\n\n')
        javadoc(buf, c.doc or f'A {name} value.', '')
        arena_r = any(self.reads_string(fp) for fp, *_ in fields)
        arena_w = any(self.needs_arena(fp) for fp, *_ in fields)

        def reads(indent: str) -> str:
            return ''.join(f'{indent}{self.read(fp, "h")}{"," if i < len(fields) - 1 else ""}\n'
                           for i, (fp, _bf, _n, _t) in enumerate(fields))

        if record:
            comps = ', '.join(f'{rty} {n}' for fp, bf, n, rty in fields)
            buf.write(f'public record {name}({comps}) {{\n\n')
            buf.write(f'    /** The C++ default, read from a new native value. */\n'
                      f'    public static {name} defaults() {{\n'
                      f'        MemorySegment h = (MemorySegment) {self.call(new)};\n'
                      f'        try {{ return read(h); }}\n'
                      f'        finally {{ {self.call(delete, "h")}; }}\n    }}\n\n')
            for i, (fp, bf, n, rty) in enumerate(fields):
                args = ', '.join(('value' if j == i else m) for j, (_f, _b, m, _t) in enumerate(fields))
                buf.write(f'    /** A copy with {n} replaced. */\n'
                          f'    public {name} with{_cap(n)}({rty} value) {{\n'
                          f'        return new {name}({args});\n    }}\n\n')
            body = (f'        try (Arena arena = Arena.ofConfined()) {{\n'
                    f'            return new {name}(\n{reads("                ")}            );\n        }}\n'
                    if arena_r else
                    f'        return new {name}(\n{reads("            ")}        );\n')
            buf.write(f'    public static {name} read(MemorySegment h) {{\n{body}    }}\n\n')
        else:
            buf.write(f'public final class {name} {{\n')
            for fp, bf, n, rty in fields:
                buf.write(f'    private {rty} {n};\n')
            buf.write(f'''
    /** The C++ default, read from a new native value. */
    public {name}() {{
        MemorySegment h = (MemorySegment) {self.call(new)};
        try {{ readFrom(h); }}
        finally {{ {self.call(delete, "h")}; }}
    }}

    private {name}(boolean unused) {{ }}

    public static {name} read(MemorySegment h) {{
        {name} v = new {name}(false);
        v.readFrom(h);
        return v;
    }}

    public void readFrom(MemorySegment h) {{
''')
            sets = ''.join(f'{"    " if arena_r else ""}        this.{n} = {self.read(fp, "h")};\n'
                           for fp, bf, n, rty in fields)
            if arena_r:
                buf.write(f'        try (Arena arena = Arena.ofConfined()) {{\n{sets}        }}\n')
            else:
                buf.write(sets)
            buf.write('    }\n\n')
            for fp, bf, n, rty in fields:
                if fp.doc:
                    javadoc(buf, fp.doc, '    ')
                if fp.kind in ('optional_struct', 'optional_scalar'):
                    buf.write(f'    public java.util.Optional<{rty}> get{_cap(n)}() {{\n'
                              f'        return java.util.Optional.ofNullable({n});\n    }}\n')
                else:
                    buf.write(f'    public {rty} get{_cap(n)}() {{\n        return {n};\n    }}\n')
                buf.write(f'    public void set{_cap(n)}({rty} value) {{\n        this.{n} = value;\n    }}\n\n')
        # write, the temporaries, roundTrip, equality
        vals = [(fp, (n + '()') if record else n, n) for fp, bf, n, rty in fields]
        writes = ''.join(f'{"    " if arena_w else ""}        {line}\n'
                         for fp, v, n in vals for line in self.write(fp, v, 'h', f'{name}.{n}'))
        hook = self.hooks.get(c.cpp_qualifier)
        if hook:
            from .emit_c import _c_handle_name, _module_prefix
            sym = f'{_module_prefix(self.module)}_{_c_handle_name(c.js_name)}_{hook}'
            writes += f'{"    " if arena_w else ""}        {self.call(sym, "h")};\n'
        if arena_w:
            writes = f'        try (Arena arena = Arena.ofConfined()) {{\n{writes}        }}\n'
        buf.write(f'''    public void write(MemorySegment h) {{
{writes}    }}

    /** A new native value holding this one, for one call; free it with {{@link #freeNative}}. */
    public MemorySegment toNative() {{
        MemorySegment h = (MemorySegment) {self.call(new)};
        write(h);
        return h;
    }}

    public static void freeNative(MemorySegment h) {{
        {self.call(delete, "h")};
    }}

    /** Reads a native value the library handed over, and frees it. */
    public static {name} fromOwned(MemorySegment h) {{
        if (h == null || h.equals(MemorySegment.NULL)) return null;
        try {{ return read(h); }}
        finally {{ freeNative(h); }}
    }}

    /** Reads a native value the library still owns. */
    public static {name} fromRef(MemorySegment h) {{
        return h == null || h.equals(MemorySegment.NULL) ? null : read(h);
    }}

    /** This value written into a native one and read back: the round-trip tests. */
    public {name} roundTrip() {{
        MemorySegment h = toNative();
        try {{ return read(h); }}
        finally {{ freeNative(h); }}
    }}
''')
        if not record:
            same = ' &&\n            '.join(self.equality(fp, n, f'o.{n}') for fp, bf, n, rty in fields) or 'true'
            hashes = ', '.join(self.hashed(fp, n) for fp, bf, n, rty in fields) or '0'
            buf.write(f'''
    @Override
    public boolean equals(Object other) {{
        return other instanceof {name} o && (this == o ||
            {same});
    }}

    @Override
    public int hashCode() {{
        return java.util.Arrays.hashCode(new int[] {{ {hashes} }});
    }}

    @Override
    public String toString() {{
        return "{name}(" + {' + ", " + '.join(f'"{n}=" + DataSupport.show({n})' for fp, bf, n, rty in fields) or '""'} + ")";
    }}
''')
        buf.write(extra_members)
        buf.write('}\n')
        return _guard(buf.getvalue(), _GUARDED.format(name=name))

    def emit_service_field(self, buf: StringIO, c: BindClass, f, javadoc) -> None:
        out = StringIO()
        self._emit_service_field(out, c, f, javadoc)
        buf.write(_guard(out.getvalue(), ('public ',)))

    def _emit_service_field(self, buf: StringIO, c: BindClass, f, javadoc) -> None:
        """A service's field that holds data: a getter copying the value out
        and a setter copying one in."""
        fp = next(x for x in self.plan.classes[c.cpp_qualifier].fields if x.name == f.name)
        rty = self.field_type(fp)
        if rty is None:
            support.skip(self.module, 'java', 'field', f'{c.cpp_qualifier}.{f.name}',
                         'the C ABI does not reach it')
            return
        if f.doc:
            javadoc(buf, f.doc, '    ')
        writes = ''.join(f'            {line}\n' for line in self.write(fp, 'value', 'h', f.name))
        buf.write(f'''    @SuppressWarnings("try")
    public {rty} get{_cap(f.name)}() {{
        try (Arena arena = Arena.ofConfined()) {{
            MemorySegment h = handle;
            return {self.read(fp, 'h')};
        }}
    }}

    @SuppressWarnings("try")
    public void set{_cap(f.name)}({rty} value) {{
        try (Arena arena = Arena.ofConfined()) {{
            MemorySegment h = handle;
{writes}        }}
    }}

''')

    # -- the generated round-trip test ------------------------------------

    def _sample(self, f, seed: str) -> str:
        """One element of `f` from the int seed expression."""
        k = f.elem_kind
        t = self._scalar_type(f)
        if t.kind == TypeKind.PRIMITIVE and t.wrapper:
            w = t.wrapper
            if 'unorm' in w:
                return f'(float) (({seed}) % 2)'
            if 'snorm' in w:
                return f'(float) (({seed}) % 2 * 2 - 1)'
            return f'(float) (({seed}) % 2) * 0.25f + 0.25f'
        el = self.elem_type(f)
        if k == 'math':
            n = MATH_FLOATS[f.elem]
            vals = ', '.join(f'(float) (({seed}) % 100) + {i}.5f' for i in range(n))
            return f'{el}.ofFloats({vals})'
        if k == 'string':
            return f'"s" + ({seed})'
        if k == 'enum':
            e = self._enum(f)
            vals = [v.value for v in e.values][:2] or [0]
            a, b = vals[0], vals[-1]
            if e.is_open or e.is_flags:
                return f'{el}.fromInt(({seed}) % 100 + 1)'
            return f'{el}.fromInt(({seed}) % 2 == 0 ? {a} : {b})'
        if k == 'struct':
            return None
        if el == 'boolean':
            return f'({seed}) % 2 == 1'
        if el in ('float', 'double'):
            return f'({el}) (({seed}) % 100) + 0.25{"f" if el == "float" else ""}'
        return f'({el}) (({seed}) % 100 + 1)'

    def _enum(self, f):
        from .emit_c import _c_handle_name
        target = self._scalar_type(f).cpp_text
        for e in self.module.enums:
            if f'{e.cpp_namespace}::{e.cpp_qualifier}' == target or e.cpp_qualifier == target \
                    or target.endswith('::' + e.cpp_qualifier) or _c_handle_name(e.js_name) == _c_handle_name(target):
                return e
        raise support.Unsupported(f'{self.module.name}: no enum for {target}')

    def _fill_elem(self, f, seed: str, depth: str) -> str:
        if f.elem_kind == 'struct':
            return f'fill{self.java_class(f.elem)}({seed}, {depth} + 1)'
        return self._sample(f, seed)

    def _fill_bulk(self, f, seed: str) -> str:
        java, _lay, per = self.bulk_elem(f)
        n = 2 * per
        if f.elem_kind == 'enum':
            vals = [f'(({seed} + {i}) % 100 + 1)' for i in range(2)]
        else:
            vals = [f'({java}) (({seed} + {i}) % 100 + 1)' for i in range(n)]
        return f'new {java}[] {{ {", ".join(vals)} }}'

    def fill(self, f, seed: str, depth: str) -> str:
        k = f.kind
        el = self.elem_type(f)
        if k in ('scalar', 'enum', 'string', 'math', 'struct'):
            return self._fill_elem(f, seed, depth)
        if k == 'bulk':
            return self._fill_bulk(f, seed)
        if k == 'scalar_list':
            return f'new float[] {{ {self._sample(f, seed)}, {self._sample(f, seed + " + 1")} }}'
        if k in ('list', 'string_list'):
            return (f'{depth} > 2 ? java.util.List.<{self.boxed(f)}>of() : java.util.List.of('
                    f'{self._fill_elem(f, seed + " + 1", depth)}, {self._fill_elem(f, seed + " + 2", depth)})')
        if k in ('optional_struct', 'optional_scalar'):
            return f'{depth} % 2 == 0 ? ({self.boxed(f)}) {self._fill_elem(f, seed, depth)} : null'
        if k == 'array':
            vals = ', '.join(self._fill_elem(f, f'{seed} + {i}', depth) for i in range(f.comps))
            return f'new {el}[] {{ {vals} }}'
        if k == 'array2':
            n = f.type.element.array_size
            rows = ', '.join('{ ' + ', '.join(self._sample(f, f'{seed} + {r * n + c}') for c in range(n)) + ' }'
                             for r in range(f.comps))
            return f'new {el}[][] {{ {rows} }}'
        if k == 'nested_bulk':
            java = self.bulk_elem(f)[0]
            return f'{depth} > 2 ? java.util.List.<{java}[]>of() : java.util.List.of({self._fill_bulk(f, seed)})'
        if k == 'nested_list':
            return (f'{depth} > 2 ? java.util.List.<java.util.List<{self.boxed(f)}>>of() : '
                    f'java.util.List.of(java.util.List.of({self._fill_elem(f, seed + " + 1", depth)}))')
        raise support.Unsupported(f'no Java sample for the field kind {k}')

    def emit_test(self) -> str:
        """src/test/java/whiteout/data/Data<Module>Test.java: every data
        class, each field set to a distinct value, into C++ and back."""
        mod = self.module.name
        cap = _cap(mod)
        pkgs = sorted({f'whiteout.{mod}'}
                      | {c.java_package for c in self.module.classes if c.java_package}
                      | {e.java_package for e in self.module.enums if e.java_package})
        imports = ''.join(f'import {p}.*;\n' for p in pkgs)
        out = [f'''// SPDX-License-Identifier: BSD-3-Clause
// AUTOGENERATED by tools/codegen/emit_java_data.py - do not edit.
//
// Every {mod} data class, each field set to a distinct value, into C++ and back
// with roundTrip(): a field the converter misses comes back different. Seeds 1
// and 2 differ in every field; then each default.
package whiteout.data;

import static org.junit.jupiter.api.Assertions.assertEquals;

import org.junit.jupiter.api.Test;
{imports}
@SuppressWarnings({{"unchecked", "rawtypes"}})
class Data{cap}Test {{
''']
        for cp, c in self.data:
            name = self.java_class(cp.key)
            fq = f'{c.java_package or "whiteout." + mod}.{name}'
            fields = self._fields(cp, c)
            if self.is_record(cp):
                args = ',\n            '.join(self.fill(fp, f's + {i}', 'depth')
                                             for i, (fp, _b, _n, _t) in enumerate(fields))
                out.append(f'    static {fq} fill{name}(int s, int depth) {{\n'
                           f'        return new {fq}(\n            {args});\n    }}\n\n')
            else:
                sets = ''.join(f'        v.set{_cap(n)}({self.fill(fp, f"s + {i}", "depth")});\n'
                               for i, (fp, _b, n, _t) in enumerate(fields))
                out.append(f'    static {fq} fill{name}(int s, int depth) {{\n'
                           f'        {fq} v = new {fq}();\n{sets}        return v;\n    }}\n\n')
        for cp, c in self.data:
            name = self.java_class(cp.key)
            fq = f'{c.java_package or "whiteout." + mod}.{name}'
            default = f'{fq}.defaults()' if self.is_record(cp) else f'new {fq}()'
            out.append(f'''    @Test
    void {name[:1].lower() + name[1:]}RoundTrips() {{
        for (int seed : new int[] {{ 1, 2 }}) {{
            {fq} v = fill{name}(seed, 0);
            assertEquals(v, v.roundTrip(), "{name}");
        }}
        {fq} d = {default};
        assertEquals(d, d.roundTrip(), "{name} default");
    }}

''')
        out.append('}\n')
        return ''.join(out)

    def handles_text(self, declared: set[str]) -> str:
        """`MethodHandle` lines for the module's `Native` registry."""
        out = []
        for sym in sorted(self.used):
            if sym in declared:
                continue
            fn = self.used[sym]
            params = [layout_of(p.c_type) for p in fn.params]
            ret = fn.ret.replace('const ', '').strip()
            desc = (f'FunctionDescriptor.ofVoid({", ".join(params)})' if ret == 'void' else
                    f'FunctionDescriptor.of({", ".join([layout_of(fn.ret)] + params)})')
            out.append(f'    public static final MethodHandle {sym} = find("{sym}", {desc});\n')
        return ''.join(out)


# The generated methods that call `invokeExact` (`{name}` is the class).
_GUARDED = ('public static {name} defaults() {{|public {name}() {{|'
            'public static {name} read(MemorySegment h) {{|public void readFrom(MemorySegment h) {{|'
            'public void write(MemorySegment h) {{|public MemorySegment toNative() {{|'
            'public static void freeNative(MemorySegment h) {{')


def _guard(text: str, signatures) -> str:
    """Each method whose (4-space indented) signature line starts with one
    of `signatures` gets its body wrapped in a try that rethrows a
    `Throwable` unchecked (`DataSupport.rethrow`)."""
    if isinstance(signatures, str):
        signatures = tuple(signatures.split('|'))
    out, lines, i = [], text.split('\n'), 0
    while i < len(lines):
        line = lines[i]
        out.append(line)
        i += 1
        if line.startswith('    ') and not line.startswith('     ') and line.rstrip().endswith('{') \
                and line.strip().startswith(tuple(sig.strip() for sig in signatures)):
            body = []
            while i < len(lines) and lines[i] != '    }':
                body.append(lines[i])
                i += 1
            out.append('        try {')
            out.extend('    ' + b if b else b for b in body)
            out.append('        } catch (Throwable __t) {')
            out.append('            throw whiteout.common.internal.DataSupport.rethrow(__t);')
            out.append('        }')
    return '\n'.join(out)


def _array_fn(el: str) -> str:
    """The DataSupport factory of a fixed array of `el`."""
    return {'float': 'floats', 'double': 'doubles', 'byte': 'bytes', 'short': 'shorts', 'int': 'ints',
            'long': 'longs', 'boolean': 'booleans'}.get(el, 'objects')
