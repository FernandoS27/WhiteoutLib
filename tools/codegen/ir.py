# SPDX-License-Identifier: BSD-3-Clause
"""Backend-neutral IR for binding generation.

The parser produces a Module from C++ headers; emitters consume it to
generate Embind, pybind11, or any other binding code. Nothing in this
file should mention Embind or Python-binding specifics.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from enum import Enum
from typing import Optional


class TypeKind(Enum):
    PRIMITIVE   = 'primitive'    # u32, f32, bool, ...
    STRING      = 'string'       # std::string
    ENUM        = 'enum'         # bound enum
    NESTED      = 'nested'       # bound class/struct (passed by value/copy);
                                 # also: @bind value_template instantiations,
                                 # in which case .element holds the template
                                 # argument
    VECTOR      = 'vector'       # std::vector<T>
    NESTED_VEC  = 'nested_vec'   # std::vector<std::vector<T>>
    ARRAY       = 'array'        # std::array<T, N>  (needs getter/setter helper)
    OPTIONAL    = 'optional'     # std::optional<T>  (Embind has built-in support)
    UNKNOWN     = 'unknown'


@dataclass
class TypeRef:
    """A reference to a C++ type, in a form the emitter can use."""
    cpp_text: str            # raw C++ ("std::vector<Bone>", "Track<Vector3f>", "u32")
    kind: TypeKind = TypeKind.UNKNOWN
    element: Optional['TypeRef'] = None   # for VECTOR / NESTED_VEC / ARRAY / TRACK
    array_size: Optional[int] = None      # for ARRAY
    # How the declaration holds it, from clang's type object: 'value',
    # 'reference', 'pointer', 'span' or 'function' (std::function). Separate
    # from `kind`, which emitters already branch on.
    form: str = 'value'
    # The bound class or enum this names (its `cpp_namespace::cpp_qualifier`),
    # for NESTED and ENUM, or a span/pointer/reference to one. '' otherwise.
    target: str = ''
    # A one-integer scalar type that reads as a float (`f16`, `unorm16`,
    # `fixed_point<i8, 5>`): `cpp_text` is then `f32`, and this is the C++
    # spelling, which has `to_float()` and `from_float()`. A float round-trips
    # all of them exactly.
    wrapper: str = ''
    # A `utils::SharedArray<T>`: `cpp_text` is then the `std::vector<T>` it
    # reads as and is assigned from. A field of one is read and set whole.
    shared: bool = False


@dataclass
class Doc:
    """A doc comment, split once: the prose, `@param`, `@return` and the
    notes (`@note`, `@warning`)."""
    summary: str = ''
    params: dict[str, str] = field(default_factory=dict)
    returns: str = ''
    notes: list[str] = field(default_factory=list)


@dataclass
class BindField:
    name: str                # JS name (after rename)
    cpp_name: str            # raw C++ field name
    type: TypeRef
    array_with_view: bool = False   # vector<u8>: also emit *View() helper
    doc: str = ''            # extracted from C++ /// comment
    doc_info: Doc = field(default_factory=Doc)
    # Byte offset of this field within its containing struct, computed
    # by libclang. `None` when libclang couldn't determine it (templated
    # type, anonymous bitfield, etc.). Backends use this to read/write
    # the field directly from a MemorySegment without going through the
    # C wrapper — only safe for plain-old-data fields (PRIMITIVE/ENUM
    # and bit-compatible nested PODs like Vector*).
    byte_offset: Optional[int] = None
    # `@wem ...` directives from this field's doc comment. Kept separate from
    # the `@bind` dict because a field can be perfectly bindable and still be
    # wrong to mirror into a WEM native block (animation tracks are both).
    wem: dict = field(default_factory=dict)
    # (getter, setter) for a value the class keeps private behind methods
    # (ModuleConfig.properties); empty for a real member.
    accessors: tuple = ()


@dataclass
class BindMethodParam:
    name: str
    type: TypeRef
    has_default: bool = False
    # The default as written in the header ("1", "ProfileId::Count"); '' when
    # there is none.
    default_expr: str = ''
    # Raw C++ argument type spelling (preserves const/ref qualifiers).
    # Used when the emit-side needs the full signature: ctor parameter
    # types (`Storage&`), `py::overload_cast` disambiguation, etc.
    cpp_raw: str = ''
    # When the param is `std::function<void(T)>` (or similar callback
    # shape), this is the short name of T — e.g. "HttpResponse". The
    # JNI emitter uses this to surface the param as `Consumer<T>` /
    # `Runnable` on the Java side and to generate the matching wrapper
    # class that fires the std::function from Java. Empty when the
    # param isn't a callback.
    callback_target: str = ''
    # If the param is `std::span<const X>` for some primitive scalar X,
    # this is the (short_name, canonical_cpp) tuple for X — e.g.
    # ("f32", "float") or ("u8", "unsigned char"). Used by the codegen to
    # marshal numpy arrays / typed-arrays directly into the C++ span.
    # None when the param is not a span-of-primitive.
    span_scalar: Optional[tuple[str, str]] = None
    # What the parameter is for, decided once (P2.2): 'value', 'bytes' (a
    # span or vector of u8), 'span' (of another scalar), 'out_value' (a `T*`
    # the call writes), 'out_error' (a `std::string*` the call fills on
    # failure), 'callback' (std::function), 'interface' (a
    # `whiteout::interfaces::X*`), 'retained' (kept past the call, from
    # `@bind retains=`).
    role: str = 'value'


@dataclass
class BindMethod:
    name: str                  # JS/Python name
    cpp_name: str              # raw C++ method name
    return_type: TypeRef
    params: list[BindMethodParam] = field(default_factory=list)
    is_const: bool = False
    is_static: bool = False
    # When True, the first parameter is `std::span<const u8>` and should
    # be wrapped in backend-specific bytes-to-vector glue.
    bytes_in: bool = False
    # When True, the return type is `std::vector<u8>` and should be wrapped
    # in backend-specific vector-to-bytes glue. Also set when the return
    # is `std::optional<std::vector<u8>>` (→ bytes or None).
    bytes_out: bool = False
    # When True, even without bytes_in/out, the emitter must produce a
    # lambda wrapper rather than `&Class::method`. Set when trailing
    # default-value params were dropped (their C++ defaults stay in effect
    # at call time) and for static methods with non-trivial return types.
    needs_wrapper: bool = False
    # When True, the C++ source has multiple overloads of this method;
    # `&Class::method` is ambiguous and the emitter must disambiguate via
    # `py::overload_cast<...>(&Class::method)` (or a lambda wrapper).
    is_overloaded: bool = False
    # When True, the return type is a move-only class. WASM/Embind needs
    # an explicit `val(std::move(...))` wrap or the binding fails to
    # compile (no copy ctor to call). Filled in by a parser post-pass that
    # cross-references the class registry.
    return_is_move_only: bool = False
    # When True, the return type carries a `&` qualifier — e.g. methods
    # like `Builder& declareX(...)` that return `*this` for chaining.
    # Both backends bind reference returns natively (no `to_heap_ptr`
    # wrapper needed) since the JS/Python wrapper for the class type is
    # already a handle/reference.
    return_is_reference: bool = False
    # True when the C++ declaration is `... noexcept`. Critical for the
    # JNI bridge: overrides must match the base's exception specification
    # exactly or `override` rejects the declaration.
    is_noexcept: bool = False
    # True when the method carried `@bind skip`. Most emitters drop these
    # entirely (their existing behaviour); the JNI emitter needs them in
    # the IR so it can synthesise a stub override that keeps the C++
    # wrapper class non-abstract — library code that calls the stub
    # aborts with a clear error message.
    is_skipped: bool = False
    # Full annotation dict captured by the parser from this method's doc
    # comment. Backends look here for cross-backend directives like
    # `sync_call=HttpResponse` (JNI bridge: drop trailing std::function
    # param, treat the named struct as the synchronous return type).
    annotations: dict = field(default_factory=dict)
    doc: str = ''
    doc_info: Doc = field(default_factory=Doc)
    # The C++ name all overloads share; `name` carries the C-symbol suffix.
    overload_group: str = ''
    # The exported C function, set by the C function model (cabi.py).
    c_symbol: str = ''
    # How it reports failure (`@bind fails=`, P3.3) and which parameter it
    # keeps (`@bind retains=`, P3.4). '' until those land.
    fails: str = ''
    retains: str = ''
    # A failing method with a sibling overload that also fills a
    # `std::string* error`: where that pointer goes in this method's argument
    # list, so a binding can call the sibling and keep the reason. -1: none.
    error_param: int = -1
    # `path:line` of the C++ declaration, for messages.
    location: str = ''


@dataclass
class BindEnumValue:
    js_name: str
    cpp_qualifier: str       # "Layer::ShaderType::HD"
    doc: str = ''
    # Underlying integer value from the C++ literal (e.g. `0x04` for a
    # bitflag enumerator). Without this the codegen falls back to
    # ordinal positions, which silently mangles every bitflag enum.
    value: int = 0


@dataclass
class BindEnum:
    cpp_qualifier: str       # "Layer::ShaderType" or "InterpolationType"
    js_name: str             # "MdxLayerShaderType" or "MdxInterpolationType"
    values: list[BindEnumValue] = field(default_factory=list)
    cpp_namespace: str = ''  # full namespace, e.g. "whiteout::textures::blp"
    doc: str = ''
    doc_info: Doc = field(default_factory=Doc)
    # Optional Java package override (mirrors BindClass.java_package).
    # Set via `@bind java_package=foo.bar` on the enum declaration.
    java_package: str = ''
    # C++ underlying type spelling ('u32', 'u8', 'int', ...). The mirror
    # generator needs it: an `enum class : u32` holds any u32, so a flags
    # word with an undocumented bit survives the mirror; a narrower guess
    # would truncate it.
    underlying: str = 'int'
    wem: dict = field(default_factory=dict)
    # A word of independent bits (`@bind flags`, P3.1) and whether a value
    # it does not name is kept (`@bind closed` makes it False, P3.2).
    is_flags: bool = False
    is_open: bool = True


@dataclass
class BindConstructor:
    """Public constructor signature; all params come through unmodified."""
    params: list[BindMethodParam] = field(default_factory=list)
    # The parameter the object keeps past construction (`@bind retains=`).
    retains: str = ''


@dataclass
class BindClass:
    cpp_qualifier: str       # "Layer", "Layer::SubTexture"
    js_name: str             # "MdxLayer", "MdxLayerSubTexture"
    is_value_object: bool = False
    # `@bind record`: a small POD returned in bulk (CASC FindEntry from
    # listEntries). The C ABI hands out no handle for these — a
    # `vector<record>` return is lowered to a snapshot plus per-field index
    # accessors, so N entries cost one native allocation rather than N
    # handles. Implies is_value_object for the value-binding backends.
    is_record: bool = False
    fields: list[BindField] = field(default_factory=list)
    methods: list[BindMethod] = field(default_factory=list)
    constructors: list[BindConstructor] = field(default_factory=list)
    cpp_namespace: str = ''  # full namespace, e.g. "whiteout::textures::blp"
    doc: str = ''
    doc_info: Doc = field(default_factory=Doc)
    # Optional base class — fully-qualified C++ name. When present, the
    # backends emit the inheritance relationship: `py::class_<C, Base>(...)`
    # in pybind11; `.base<Base>()` in Embind. The Base type must already be
    # registered before this class binds. Set via `@bind extends=Foo::Bar`.
    base_class: str = ''
    # If True, suppress the default `py::init<>()` no-arg constructor. Used
    # for classes that are only constructed via static factory methods
    # (move-only types like `mpq::Storage`). Set via `@bind no_default_ctor`.
    no_default_ctor: bool = False
    # If True, the destructor waits on threads that call back into the host
    # language, so a binding with an interpreter lock releases it there. Set
    # via `@bind release_gil_on_destroy`.
    release_gil_on_destroy: bool = False
    # If True, every method may block on a reply that comes from the host
    # language, so a binding with an interpreter lock releases it around each
    # call. Set via `@bind release_gil`.
    release_gil: bool = False
    # If True, the class has a deleted copy constructor and can only be
    # produced by-value via move. WASM/Embind needs explicit `val(std::move(...))`
    # for these so the binding doesn't try to invoke the absent copy.
    # Auto-detected: any class with an explicit `= delete`d copy ctor.
    is_move_only: bool = False
    # Total byte size of the struct as libclang sees it (sizeof in the
    # current compilation environment). `None` when libclang couldn't
    # determine it (incomplete type, template).
    byte_size: Optional[int] = None
    # True when the C++ type is a Plain Old Data type per libclang
    # (`Type.is_pod()`): trivial copy / trivial destructor / standard
    # layout / no non-POD members. Backends use this to decide whether
    # a bitwise `memcpy` is a safe replacement for the class's
    # copy-assignment operator.
    is_pod: bool = False
    # True when `@bind subclassable` is set on the class. The JNI backend
    # (emit_jni.py) generates a C++ wrapper class deriving from this
    # interface plus a Java interface + factory, letting Java code
    # implement the abstract methods and pass the resulting handle where
    # a `Class*` is expected.
    is_subclassable: bool = False
    # Optional Java package override for the JNI-generated interface and
    # factory. Defaults to `whiteout.interfaces`. Set via
    # `@bind jni_package=foo.bar`. Unused outside the JNI backend.
    jni_package: str = ''
    # Optional Java package override for the Panama-wrapped class. When
    # set, the emitter routes this class's `.java` file to the override
    # package (e.g. `whiteout.utils`) rather than the module default
    # (`whiteout.<module-name>`). Useful when one C++ TU produces
    # classes that belong in different Java packages — concrete
    # `whiteout::utils::*` impls compiled alongside the `interfaces::*`
    # abstract bases want to land under `whiteout.utils` rather than
    # share the host's bridge-infrastructure package. Set via
    # `@bind java_package=foo.bar`. C symbol naming is unaffected
    # (symbols stay under the module's prefix to preserve ABI).
    java_package: str = ''
    wem: dict = field(default_factory=dict)
    # Fields the walk could not classify — `vector<array<T,N>>`, or a member
    # whose type is not itself bound. The binding backends drop these (they
    # have nowhere to point), and dropping them silently is right for a
    # binding and wrong for a *mirror*: a native block that quietly loses a
    # field the parser has is a lossy round trip nothing would report. Kept
    # here as (name, cpp_type, wem_directives, doc, position) so `wem-native`
    # can refuse — or, with `@wem as=`, put the field back in its original slot.
    unbindable_fields: list = field(default_factory=list)
    # Methods the parser could not model, as (name, reason): a pointer
    # parameter or return, a vector of arrays, an unbound parameter type.
    dropped_methods: list = field(default_factory=list)
    # What it is, decided once: 'data' (fields, passed by value in the
    # redesign), 'service' (does work, stays a handle), 'interface' (the host
    # language implements it), 'record' (a small POD returned in bulk).
    kind: str = 'data'


@dataclass
class BindConstant:
    js_name: str             # "MdxNoParent"
    cpp_expr: str            # "Node::NO_PARENT"
    cpp_type: str = 'u32'
    doc: str = ''


@dataclass
class BindTemplateField:
    """A field on a class template, with the template parameter left as a
    text placeholder (typically 'T'). Used by the parser to synthesise
    concrete BindClasses by substituting 'T → X' into each field's
    `cpp_text_template` and re-classifying the result."""
    name: str
    cpp_name: str
    cpp_text_template: str   # raw spelling with 'T' (or whatever) preserved
    doc: str = ''
    wem: dict = field(default_factory=dict)


@dataclass
class BindTemplate:
    """A C++ class template marked `@bind value_template, instantiate=A;B;…`.
    The parser captures its field list with the type parameter as a
    placeholder, then synthesises one regular `BindClass` per requested
    instantiation. Emitters never see the template directly — they see the
    concrete classes and treat them like any other handle type."""
    cpp_short: str                       # 'Track', 'AnimationTrack', 'AnimRef'
    cpp_qualifier: str                   # 'whiteout::mdx::Track' (no <T>)
    cpp_namespace: str                   # 'whiteout::mdx'
    type_param: str = 'T'                # template parameter spelling
    fields: list[BindTemplateField] = field(default_factory=list)
    instantiate: list[str] = field(default_factory=list)  # raw cpp_text per T
    # Fully-qualified base class to inline (e.g. 'whiteout::m2::AnimationTrackBase');
    # the base's fields are flattened into every concrete instantiation. Empty
    # string when no base.
    base_cpp_qualifier: str = ''
    doc: str = ''


@dataclass
class BindModule:
    name: str                            # "mdx"
    js_prefix: str                       # "Mdx"
    cpp_namespace: str                   # "whiteout::mdx"
    embind_block: str                    # EMSCRIPTEN_BINDINGS(<this>)
    headers: list[str]                   # for the #include block
    classes: list[BindClass] = field(default_factory=list)
    enums: list[BindEnum] = field(default_factory=list)
    constants: list[BindConstant] = field(default_factory=list)
    # Auto-discovered from field types:
    vector_types: list[TypeRef] = field(default_factory=list)
    templates: list[BindTemplate] = field(default_factory=list)
    skip_vector_js_names: list[str] = field(default_factory=list)
    skip_class_js_names: list[str] = field(default_factory=list)
    pyi_class_extras: dict = field(default_factory=dict)
    pyi_root_imports: list[str] = field(default_factory=list)
    # libclang errors met while parsing, as (in a header of this repo, text).
    clang_errors: list[tuple[bool, str]] = field(default_factory=list)
    # Members an emitter left out, as (backend, 'field' or 'method',
    # Class.member, reason); see support.py.
    skipped: list[tuple[str, str, str, str]] = field(default_factory=list)


# ── JSON ────────────────────────────────────────────────────────────────────
# The IR round-trips through JSON, so a test can run an emitter without
# libclang and a change to the parser shows as a diff of the IR.

def to_json(module: BindModule) -> str:
    import dataclasses
    import json

    def enc(o):
        if isinstance(o, Enum):
            return o.value
        if dataclasses.is_dataclass(o):
            return {f.name: enc(getattr(o, f.name)) for f in dataclasses.fields(o)}
        if isinstance(o, (list, tuple)):
            return [enc(x) for x in o]
        if isinstance(o, dict):
            return {str(k): enc(v) for k, v in o.items()}
        return o
    return json.dumps(enc(module), indent=1, ensure_ascii=False) + '\n'


def from_json(text: str) -> BindModule:
    import dataclasses
    import json
    import typing

    def dec(tp, v):
        if v is None:
            return None
        origin = typing.get_origin(tp)
        args = typing.get_args(tp)
        if origin is typing.Union:   # Optional[X]
            inner = [a for a in args if a is not type(None)]
            return dec(inner[0], v) if inner else v
        if isinstance(tp, type) and issubclass(tp, Enum):
            return tp(v)
        if dataclasses.is_dataclass(tp):
            hints = typing.get_type_hints(tp)
            return tp(**{f.name: dec(hints[f.name], v[f.name])
                         for f in dataclasses.fields(tp) if f.name in v})
        if origin is list:
            return [dec(args[0], x) if args else x for x in v]
        if origin is tuple:
            return tuple(v)
        if origin is dict:
            return {k: dec(args[1], x) if args else x for k, x in v.items()}
        return v
    return dec(BindModule, json.loads(text))


@dataclass
class ModuleConfig:
    name: str
    cpp_namespace: str
    js_prefix: str
    embind_block: str
    headers: list[str]               # paths relative to repo root
    output_path: str                 # Embind output (path relative to repo root)
    pybind_output_path: str = ''     # pybind11 output (defaults to bindings/python/<name>_bindings.cpp)
    pybind_parts: int = 1            # pybind11 TUs: <out>.cpp + <out>_1.cpp.. (see emit_pybind.PART_BUDGET_GB)
    dts_output_path: str = ''        # TypeScript .d.ts output (defaults to packages/js-ts/types/<name>.d.ts)
    pyi_output_path: str = ''        # Python .pyi stub (defaults to packages/python/whiteout-stubs/<name>.pyi)
    # Stub lines for methods that bindings/python/module.cpp adds by hand,
    # keyed by Python class name and written at the end of that class. The
    # names they take from the package root go in `pyi_root_imports`.
    pyi_class_extras: dict = field(default_factory=dict)
    pyi_root_imports: list[str] = field(default_factory=list)
    c_header_output_path: str = ''   # C ABI header (defaults to bindings/c/whiteout_<name>.h)
    c_source_output_path: str = ''   # C ABI source (defaults to bindings/c/whiteout_<name>.cpp)
    csharp_output_dir: str = ''      # C# output dir (defaults to bindings/csharp/Whiteout/<Module>/)
    include_dirs: list[str] = field(default_factory=list)
    # JS names of vector containers already registered elsewhere (e.g. by a
    # hand-written bindings file). The codegen will discover the same C++
    # type from field walks but skip the register_vector call so we don't
    # double-register at module init.
    skip_vector_js_names: list[str] = field(default_factory=list)
    # When True, every top-level struct/class/enum found in `cpp_namespace`
    # is auto-bound — no explicit `@bind` needed. Override per-type with
    # `@bind skip` (drop) or `@bind value_object` (change kind).
    auto_bind: bool = False
    # Type names (short, like "Format" or "TrackHeader") to exclude from
    # auto_bind. Useful for internal helper types you don't want exposed.
    auto_bind_skip: list[str] = field(default_factory=list)
    # JS class names to exclude from emission (because another module owns
    # them — e.g. shared math types live in mdx_bindings.cpp).
    skip_class_js_names: list[str] = field(default_factory=list)
    # `--backend wem-native` configuration; None on modules that mirror
    # nothing. See WemNative below.
    wem_native: Optional['WemNative'] = None
    # Every enum of the module is closed (only its named values occur), as
    # if each carried `@bind closed`: for an API whose enums are settings
    # and states, not values read from files.
    closed_enums: bool = False
    # Private values a value must carry, read and written through methods:
    # (name, C++ type, getter, setter). Each class that declares both methods
    # gets a field of that name (BindField.accessors); without it a value
    # copied out and back loses them (M3's per-struct format version).
    properties: list = field(default_factory=list)
    # Data class -> a no-argument method a by-value converter calls once it
    # has set the fields (m3::VertexBuffer rebuilds its layout: `initialize`).
    unpack_hooks: dict = field(default_factory=dict)
    # JS and Python take this module's data classes by value
    # (emit_wasm_data.py, emit_py_data.py); off for WEM, whose classes stay
    # handles (redesign plan Q2).
    by_value: bool = True
    # For the per-format round-trip tests: a C++ expression parsing and
    # rewriting the bytes `b` (a `std::span<const whiteout::u8>`) entirely in
    # C++, giving `std::vector<whiteout::u8>`; '' when the module has none.
    native_roundtrip: str = ''


@dataclass
class WemNative:
    """Per-module configuration for the `wem-native` mirror generator.

    The generator closes over every type reachable from `roots` and emits one
    header of WEM-owned mirror structs. Everything that is a *decision* —
    which types are roots, what each mirror is called, which FourCC each takes
    — is stated here or as a `@wem` annotation in the source header, never
    inferred, because a mirror name and a chunk tag are part of the WEM file
    format and must not move when someone refactors a parser struct.
    """
    prefix: str                       # 'Mdx' — mirror names default to prefix + short name
    header_path: str                  # generated header, relative to repo root
    roots: list[str] = field(default_factory=list)         # short names in cpp_namespace
    # Roots that gain a synthetic `u32 sourceVersion` — the format version the
    # record was read from, which no parser struct carries but every native
    # block needs (§7.3).
    versioned_roots: list[str] = field(default_factory=list)
    # FourCC per mirror name. A generated struct with no tag here is inline
    # data inside its parent's chunk, not a chunk of its own.
    tags: dict = field(default_factory=dict)
    # Sidecar `@wem` directives for headers that cannot carry annotations —
    # `sno/d3/native` is machine-written, so an annotation added there is
    # deleted by the next regeneration. Shape: {'TypeShortName': {'_type':
    # {...}, 'fieldName': {...}}}. Merged over whatever the header says.
    overrides: dict = field(default_factory=dict)
    # Types reachable from the roots that the mirror must NOT contain — the
    # generator reports them as dropped rather than silently pulling in half
    # a parser header.
    exclude: list[str] = field(default_factory=list)
    # Enums to mirror although nothing reachable names them. The case for this
    # is a discriminator: `m3::MaterialType` says which body a block holds, and
    # the thing that holds it is the authored wrapper, not a mirrored struct.
    extra_enums: list[str] = field(default_factory=list)
    # Hand-written headers the generated one includes, for what belongs beside
    # the mirror but is not generated from a parser header (native key names).
    includes: list[str] = field(default_factory=list)
