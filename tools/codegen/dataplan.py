# SPDX-License-Identifier: BSD-3-Clause
"""The field plan: what every data class holds, and the C functions that
read and write each of its fields.

Every by-value converter (the redesign's P5) renders this one plan, so the
languages cover the same fields by construction. It is computed from the IR
with the C emitter's own rules, then checked against the functions the C
header really declares (`cabi.lower`): a symbol the plan names that the
header lacks is a generator bug, and fails here rather than at link time.

Field kinds and the C roles each one uses:

    scalar           get, set              a number or bool (`f16` and the
                                           other wrapped scalars read as float)
    enum             get, set              int32 on the wire
    string           get, set              owned CString out, const char* in
    struct           get, set              a bound data class, by handle
    math             get, set              Vector3f, Quaternion, Matrix44f...
    bulk             count, resize, data, assign
                                           packed scalars: numbers, enums
                                           (int32), math values, std::array rows
    list             count, resize, at     a vector of a data class
    string_list      count, resize, at, set_at
    scalar_list      count, resize, at, set_at
                                           wrapped scalars, one at a time
    optional_struct  has, get, set, reset
    optional_scalar  has, get, set, reset
    array            size, at[, set_at]    std::array of scalars, enums or
                                           data classes
    nested_bulk      count, inner_count, resize, resize_inner, inner_data,
                     assign_inner
    nested_list      count, inner_count, resize, resize_inner, at
    unbound          -                     no C accessor (coverage.allow says why)
"""

from __future__ import annotations

from dataclasses import dataclass, field

from . import cabi, emit_c
from .ir import BindClass, BindField, BindModule, TypeKind, TypeRef


@dataclass
class FieldPlan:
    name: str                  # the C++ member
    kind: str
    type: TypeRef
    # The element: a C scalar ('float', 'uint32_t'), an enum or class key
    # (cpp_qualifier), or a math type name. '' for string kinds.
    elem: str = ''
    # What `elem` is, for the kinds that hold one or more of something:
    # scalar, enum, string, struct or math.
    elem_kind: str = ''
    comps: int = 1             # scalars per element (bulk), or the array size
    doc: str = ''
    fns: dict[str, str] = field(default_factory=dict)   # role -> C symbol


@dataclass
class ClassPlan:
    key: str                   # cpp_qualifier
    handle: str                # C handle short name (`whiteout_<handle>`)
    js_name: str
    kind: str                  # 'data' or 'service'
    new: str
    delete: str
    fields: list[FieldPlan] = field(default_factory=list)
    doc: str = ''


@dataclass
class ModulePlan:
    name: str
    prefix: str                # C symbol prefix, `whiteout_<module>`
    classes: dict[str, ClassPlan] = field(default_factory=dict)   # by key

    def data(self) -> list[ClassPlan]:
        return [c for c in self.classes.values() if c.kind == 'data']


class PlanError(RuntimeError):
    pass


def plan(module: BindModule) -> ModulePlan:
    prefix = emit_c._module_prefix(module)
    known = emit_c._known_class_short_names(module)
    out = ModulePlan(module.name, prefix)
    handles: dict[str, str] = {}
    for c in _bound_classes(module):
        handles[emit_c._c_handle_name(c.js_name)] = c.cpp_qualifier
    for c in _bound_classes(module):
        short = emit_c._c_handle_name(c.js_name)
        cp = ClassPlan(
            key=c.cpp_qualifier, handle=short, js_name=c.js_name,
            kind='data' if c.kind == 'data' else 'service',
            new=f'{prefix}_{short}_new', delete=f'{prefix}_{short}_delete', doc=c.doc)
        for f in c.fields:
            cp.fields.append(_field(f, prefix, short, module, known, handles))
        out.classes[c.cpp_qualifier] = cp
    _services_inside(out)
    _check(out, module)
    return out


def _services_inside(p: ModulePlan) -> None:
    """A data class that holds a service (`textures::ApngFrame` holds a
    `Texture`) cannot cross by value: it is a service too, and so is
    anything that holds it."""
    changed = True
    while changed:
        changed = False
        for c in p.data():
            for f in c.fields:
                held = p.classes.get(f.elem) if f.elem_kind == 'struct' else None
                if held is not None and held.kind == 'service':
                    c.kind, changed = 'service', True
                    break


def _bound_classes(module: BindModule) -> list[BindClass]:
    """Classes with a C handle: not shared math (a value everywhere), not
    `@bind record` (read through its method's snapshot)."""
    return [c for c in module.classes
            if c.cpp_qualifier not in emit_c._SHARED_MATH_TYPES and not c.is_record]


def _field(f: BindField, prefix: str, short: str, module: BindModule,
           known: set[str], handles: dict[str, str]) -> FieldPlan:
    t = f.type
    fp = FieldPlan(name=f.name, kind='unbound', type=t, doc=f.doc)
    if not emit_c._is_field_supported(f, module, known):
        return fp
    s = lambda suffix: f'{prefix}_{short}_{suffix}'  # noqa: E731
    n = f.name

    def elem_of(e: TypeRef) -> tuple[str, str]:
        """(kind word, element) for a single element type."""
        if e.kind == TypeKind.PRIMITIVE:
            if e.wrapper:
                return 'scalar', 'float'   # f16, unorm, snorm, fixed_point cross as float
            return 'scalar', emit_c._C_PRIMITIVE.get(emit_c._short_name(e.cpp_text), 'int32_t')
        if e.kind == TypeKind.ENUM:
            return 'enum', _enum_key(e, module)
        if e.kind == TypeKind.STRING:
            return 'string', ''
        h = emit_c._resolve_handle_short(e.cpp_text, module)
        if h in emit_c._SHARED_MATH_TYPES:
            return 'math', h
        return 'struct', handles.get(h, h)

    if t.kind in (TypeKind.PRIMITIVE, TypeKind.ENUM, TypeKind.STRING, TypeKind.NESTED):
        fp.kind, fp.elem = elem_of(t)
        fp.elem_kind = fp.kind
        fp.fns = {'get': s(f'get_{n}'), 'set': s(f'set_{n}')}
    elif t.kind == TypeKind.OPTIONAL:
        fp.elem_kind, fp.elem = elem_of(t.element)
        fp.kind = 'optional_struct' if fp.elem_kind == 'struct' else 'optional_scalar'
        fp.fns = {r: s(f'{r}_{n}') for r in ('has', 'get', 'set', 'reset')}
    elif emit_c._is_array2(t):
        # Rows of scalars (m2's 2x2 fixed-point UV scrolls): one scalar per
        # (row, column); the row length is `type.element.array_size`.
        e = t.element.element
        fp.kind, fp.comps = 'array2', t.array_size or 0
        fp.elem_kind, fp.elem = elem_of(e)
        fp.fns = {'size': s(f'{n}_size'), 'inner_size': s(f'{n}_inner_size'),
                  'at': s(f'get_{n}_at'), 'set_at': s(f'set_{n}_at')}
    elif t.kind == TypeKind.ARRAY:
        fp.kind, fp.comps = 'array', t.array_size or 0
        fp.elem_kind, fp.elem = elem_of(t.element)
        # A struct or math element is reached by pointer and written in place.
        fp.fns = {'size': s(f'{n}_size'), 'at': s(f'get_{n}_at')}
        if t.element.kind in (TypeKind.PRIMITIVE, TypeKind.ENUM):
            fp.fns['set_at'] = s(f'set_{n}_at')
    elif t.kind == TypeKind.VECTOR:
        e = t.element
        fp.fns = {'count': s(f'get_{n}_count'), 'resize': s(f'resize_{n}')}
        if emit_c._is_bulk_flat_inner(e):
            fp.kind = 'bulk'
            fp.elem_kind = elem_of(e)[0] if e.kind != TypeKind.ARRAY else 'scalar'
            fp.elem = emit_c._bulk_component_c_type(e)
            fp.comps = emit_c._bulk_components(e)
            fp.fns.update(data=s(f'get_{n}_data'), assign=s(f'assign_{n}'))
        elif e.kind == TypeKind.STRING:
            fp.kind, fp.elem_kind = 'string_list', 'string'
            fp.fns.update(at=s(f'get_{n}_at'), set_at=s(f'set_{n}_at'))
        elif e.kind == TypeKind.PRIMITIVE and e.wrapper:
            fp.kind, fp.elem, fp.elem_kind = 'scalar_list', 'float', 'scalar'
            fp.fns.update(at=s(f'get_{n}_at'), set_at=s(f'set_{n}_at'))
        else:
            fp.kind = 'list'
            fp.elem_kind, fp.elem = elem_of(e)
            fp.fns['at'] = s(f'get_{n}_at')
    elif t.kind == TypeKind.NESTED_VEC:
        e = t.element.element
        fp.fns = {'count': s(f'get_{n}_count'), 'inner_count': s(f'get_{n}_inner_count'),
                  'resize': s(f'resize_{n}'), 'resize_inner': s(f'resize_{n}_inner')}
        if emit_c._is_bulk_flat_inner(e):
            fp.kind = 'nested_bulk'
            fp.elem_kind = elem_of(e)[0] if e.kind != TypeKind.ARRAY else 'scalar'
            fp.elem = emit_c._bulk_component_c_type(e)
            fp.comps = emit_c._bulk_components(e)
            fp.fns.update(inner_data=s(f'get_{n}_inner_data'),
                          assign_inner=s(f'assign_{n}_inner'))
        else:
            fp.kind = 'nested_list'
            fp.elem_kind, fp.elem = elem_of(e)
            fp.fns['at'] = s(f'get_{n}_at')
    return fp


def _enum_key(t: TypeRef, module: BindModule) -> str:
    short = t.cpp_text.split('::')[-1]
    for e in module.enums:
        if e.cpp_qualifier == t.cpp_text or e.cpp_qualifier.split('::')[-1] == short:
            return e.cpp_qualifier
    return t.cpp_text


def _check(p: ModulePlan, module: BindModule) -> None:
    """Every symbol the plan names is one the C header declares."""
    declared = cabi.by_symbol(cabi.lower(module))
    missing = []
    for c in p.classes.values():
        for sym in [c.new, c.delete] if c.kind == 'data' else []:
            if sym not in declared:
                missing.append(f'{c.key}: {sym}')
        for f in c.fields:
            for role, sym in f.fns.items():
                if sym not in declared:
                    missing.append(f'{c.key}.{f.name} ({f.kind}, {role}): {sym}')
    if missing:
        raise PlanError('the field plan names C functions the header does not declare:\n  '
                        + '\n  '.join(missing))
