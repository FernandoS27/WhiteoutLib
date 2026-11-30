# SPDX-License-Identifier: BSD-3-Clause
"""The generated smoke test, one per language (redesign plan P7.1).

Each makes every bound class a default constructor makes and calls each of
its const, argument-free methods once: a call that always fails, as
`Texture.data()` did in Python before P1.7, fails here. Python and JS also
look up every name their typings promise (Python: all of them; JS: the
service classes'), since a stub can promise what the module does not bind.

Which members a language binds, and under what name, comes from the name
lock (`nameslock.py`) the same run writes: a member is called only where
the lock lists it, so this follows each emitter's filters without restating
them. A refusal (the binding's own error) is an answer; anything else, a
conversion error or a crash, fails the test.
"""

from __future__ import annotations

from tools.codegen.ir import BindClass, BindMethod, BindModule
from tools.codegen.naming import pascal, snake

PYTHON = 'tests/python/test_smoke_generated.py'
JS = 'tests/wasm/smoke_generated.test.js'
RUST = 'bindings/rust/whiteout/tests/smoke_generated.rs'
CSHARP = 'bindings/csharp/Whiteout.Tests/SmokeGeneratedTest.cs'
JAVA = 'bindings/java/src/test/java/whiteout/SmokeGeneratedTest.java'

# Rust modules behind a cargo feature.
_RUST_FEATURE = {'casc': 'casc', 'mpq': 'mpq'}


class _Lock:
    """`names.lock` as {(language, module): {type: {member}}}."""

    def __init__(self, text: str):
        self.types: dict[tuple[str, str], dict[str, set[str]]] = {}
        for line in text.splitlines():
            if not line.strip() or line.startswith('#'):
                continue
            lang, mod, name = line.split(' ', 2)
            owner, _, member = name.partition('.')
            members = self.types.setdefault((lang, mod), {}).setdefault(owner, set())
            if member:
                members.add(member)

    def locate(self, lang: str, module: BindModule, c: BindClass) -> tuple[str, str] | None:
        """(module, name) the language files `c` under: in its own module its
        name without the module's prefix (`MdxParser` is `Parser`) or with
        it, else its full name in another module (Java keeps `JobGroup` in
        `whiteout.utils`)."""
        mod, name, prefix = module.name, c.js_name, module.js_prefix
        names = self.types.get((lang, mod), {})
        if prefix and name.startswith(prefix) and name[len(prefix):] in names:
            return mod, name[len(prefix):]
        if name in names:
            return mod, name
        for (lg, other), names in sorted(self.types.items()):
            if lg == lang and name in names:
                return other, name
        return None

    def has(self, lang: str, mod: str, owner: str, member: str) -> bool:
        return member in self.types.get((lang, mod), {}).get(owner, ())


def _calls(c: BindClass) -> list[BindMethod]:
    """Const, argument-free instance methods: safe on a default object."""
    return [m for m in c.methods
            if m.is_const and not m.is_static and not m.is_skipped and not m.params]


def _candidates(c: BindClass) -> bool:
    return c.kind in ('service', 'data') and not c.no_default_ctor


def _void(m: BindMethod) -> bool:
    return m.return_type.cpp_text.strip() == 'void' and not m.fails


# ── Rows per language ────────────────────────────────────────────────────

def _rows(modules: dict[str, BindModule], lock: _Lock, lang: str, name_of) -> list:
    """[(module the language files it under, class, its name there,
    [(method, its name there)])] for every
    constructible service the language binds, and every data class with a
    method to call (a bare data value is the data tests' job);
    `name_of(c, m, owner, module)` lists the names a method may have in the
    language, the first the lock lists wins."""
    out = []
    for mod in sorted(modules):
        for c in modules[mod].classes:
            if not _candidates(c):
                continue
            found = lock.locate(lang, modules[mod], c)
            if found is None:
                continue
            at, owner = found
            calls = []
            for m in _calls(c):
                n = next((n for n in name_of(c, m, owner, modules[mod])
                          if lock.has(lang, at, owner, n.split('(')[0])), None)
                if n:
                    calls.append((m, n))
            if c.kind == 'service' or calls:
                out.append((at, c, owner, calls))
    return out


def _py_name(c, m, owner, module):
    from tools.codegen.emit_pybind import py_method_name
    return [py_method_name(m)]


def _rust_name(c, m, owner, module):
    from tools.codegen.emit_rust import _method_name
    return [_method_name(owner, m)]


def _java_name(c, m, owner, module):
    # The getter of a C++ overload pair keeps the C++ name.
    return [m.name, m.cpp_name]


_js_name = _java_name


def _cs_name(c, m, owner, module):
    """A service's getter is a property (`emit_csharp`): named after the C++
    method when it pairs with a setter overload, and `getIssues` is
    `Issues`. Everything else is a call."""
    from tools.codegen import emit_csharp as cs
    if c.kind == 'service' and cs._is_getter_candidate(m):
        return [cs._property_name(m.name), cs._pascal(m.cpp_name)]
    if c.kind == 'service' and cs._is_vector_string_return(m):
        p = cs._pascal(m.name)
        return [p[3:] if p.startswith('Get') and len(p) > 3 and p[3].isupper() else p]
    return [cs._cs_method_name(m, c, module) + '()']


# ── Python ───────────────────────────────────────────────────────────────

def _python(rows) -> str:
    lines = [
        '# SPDX-License-Identifier: BSD-3-Clause',
        '# AUTOGENERATED by tools/codegen/emit_smoke.py - do not edit.',
        '"""Every name the stubs promise exists, and every class a default',
        'constructor makes answers each const, argument-free method once',
        '(WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P7.1)."""',
        '',
        'from __future__ import annotations',
        '',
        'from pathlib import Path',
        '',
        'import pytest',
        'import whiteout',
        '',
        "LOCK = Path(__file__).resolve().parents[2] / 'tools' / 'codegen' / 'names.lock'",
        '',
        '# (module, class, const argument-free methods)',
        'CLASSES = [',
    ]
    for mod, _c, owner, calls in rows:
        names = ''.join(f"'{n}', " for _m, n in calls)
        lines.append(f"    ('{mod}', '{owner}', ({names.rstrip(' ')})),"
                     if calls else f"    ('{mod}', '{owner}', ()),")
    lines += [
        ']',
        '',
        '',
        'def _promised() -> dict[str, list[str]]:',
        '    out: dict[str, list[str]] = {}',
        "    for line in LOCK.read_text(encoding='utf-8').splitlines():",
        "        if line.startswith('python '):",
        "            _lang, mod, name = line.split(' ', 2)",
        '            out.setdefault(mod, []).append(name)',
        '    return out',
        '',
        '',
        'PROMISED = _promised()',
        '',
        '',
        'def _module(name: str):',
        "    if name in ('textures', 'host'):",
        '        return whiteout   # bound on the package itself (module.cpp)',
        '    mod = getattr(whiteout, name, None)',
        '    if mod is None:',
        "        pytest.skip(f'whiteout.{name} is not in this build')",
        '    return mod',
        '',
        '',
        "@pytest.mark.parametrize('mod', sorted(PROMISED))",
        'def test_every_promised_name_exists(mod):',
        '    module = _module(mod)',
        '    missing = []',
        '    for name in PROMISED[mod]:',
        "        owner, _, member = name.partition('.')",
        '        found = getattr(module, owner, None)',
        '        if found is None or (member and not hasattr(found, member)):',
        '            missing.append(name)',
        "    assert not missing, f'whiteout.{mod} lacks {missing}'",
        '',
        '',
        "@pytest.mark.parametrize('mod,cls,methods', CLASSES,",
        "                         ids=[f'{m}.{c}' for m, c, _ in CLASSES])",
        'def test_each_const_method_answers(mod, cls, methods):',
        '    obj = getattr(_module(mod), cls)()',
        '    for name in methods:',
        '        try:',
        '            getattr(obj, name)()',
        '        except whiteout.WhiteoutError:',
        '            pass   # a refusal is an answer; a TypeError is not',
        '',
    ]
    return '\n'.join(lines)


# ── JavaScript ───────────────────────────────────────────────────────────

def _js(services) -> str:
    out = [
        '// SPDX-License-Identifier: BSD-3-Clause',
        '// AUTOGENERATED by tools/codegen/emit_smoke.py - do not edit.',
        '//',
        '// Every member the typings promise a service class exists at run time, and',
        '// every service a default constructor makes answers each const,',
        '// argument-free method once (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P7.1).',
        '',
        'import { test } from "node:test";',
        'import { strict as assert } from "node:assert";',
        'import { readFileSync } from "node:fs";',
        'import { Whiteout, WhiteoutError } from "../../packages/js-ts/index.js";',
        '',
        '// [module, Embind class, typings name, constructible, const argument-free methods]',
        'const SERVICES = [',
    ]
    for mod, c, owner, ctor, calls in services:
        names = ', '.join(f'"{n}"' for _m, n in calls)
        out.append(f'    ["{mod}", "{c.js_name}", "{owner}", {"true" if ctor else "false"}, [{names}]],')
    out += [
        '];',
        '',
        'const promised = new Map();',
        'const lock = new URL("../../tools/codegen/names.lock", import.meta.url);',
        'for (const line of readFileSync(lock, "utf8").split("\\n")) {',
        '    const [lang, mod, name] = line.trim().split(" ");',
        '    if (lang !== "js" || !name || !name.includes(".")) continue;',
        '    const [owner, member] = name.split(".");',
        '    const key = `${mod} ${owner}`;',
        '    if (!promised.has(key)) promised.set(key, []);',
        '    promised.get(key).push(member);',
        '}',
        '',
        'for (const [mod, embind, typed, constructible, methods] of SERVICES) {',
        '    test(`${mod}.${typed}: what the typings promise, and each const method`, async () => {',
        '        const M = (await Whiteout()).module;',
        '        const cls = M[embind];',
        '        assert.ok(cls, `${embind} is bound`);',
        '        const missing = (promised.get(`${mod} ${typed}`) ?? [])',
        '            .filter((n) => n !== "constructor" && !(n in cls.prototype) && !(n in cls));',
        '        assert.deepEqual(missing, [], `${typed} lacks members its typings promise`);',
        '        if (!constructible) return;',
        '        const obj = new cls();',
        '        try {',
        '            for (const name of methods) {',
        '                try {',
        '                    obj[name]();',
        '                } catch (e) {',
        '                    if (!(e instanceof WhiteoutError)) throw e;   // a refusal is an answer',
        '                }',
        '            }',
        '        } finally {',
        '            obj.delete();',
        '        }',
        '    });',
        '}',
        '',
    ]
    return '\n'.join(out)


# ── Rust ─────────────────────────────────────────────────────────────────

def _rust(rows) -> str:
    out = [
        '// SPDX-License-Identifier: BSD-3-Clause',
        '// AUTOGENERATED by tools/codegen/emit_smoke.py - do not edit.',
        '//',
        '// Every class a default constructor makes answers each const, argument-free',
        '// method once (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P7.1).',
    ]
    for mod, c, owner, calls in rows:
        out.append('')
        feature = _RUST_FEATURE.get(mod)
        if feature:
            out.append(f'#[cfg(feature = "{feature}")]')
        out.append('#[test]')
        out.append(f'fn {mod}_{snake(owner)}() {{')
        var = 'o' if calls else '_o'
        out.append(f'    let {var} = whiteout::{mod}::{owner}::new();')
        for m, n in calls:
            out.append(f'    o.{n}();' if _void(m) else f'    let _ = o.{n}();')
        out.append('}')
    out.append('')
    return '\n'.join(out)


# ── C# ───────────────────────────────────────────────────────────────────

def _csharp(rows) -> str:
    from tools.codegen.emit_csharp import _pascal
    out = [
        '// SPDX-License-Identifier: BSD-3-Clause',
        '// AUTOGENERATED by tools/codegen/emit_smoke.py - do not edit.',
        '//',
        '// Every class a default constructor makes answers each const, argument-free',
        '// method once (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P7.1).',
        '',
        'using System;',
        'using Xunit;',
        '',
        'namespace Whiteout.Tests;',
        '',
        'public class SmokeGeneratedTest',
        '{',
        '    // A refusal is an answer; any other exception is not.',
        '    private static void Answers(Action call)',
        '    {',
        '        try',
        '        {',
        '            call();',
        '        }',
        '        catch (WhiteoutException)',
        '        {',
        '        }',
        '    }',
    ]
    for mod, c, owner, calls in rows:
        full = f'global::Whiteout.{_pascal(mod)}.{owner}'
        out += ['', '    [Fact]', f'    public void {pascal(mod)}{owner}()', '    {']
        if c.kind == 'service':
            out.append(f'        using var o = new {full}();')
        else:
            out.append(f'        var o = new {full}();' if calls else f'        _ = new {full}();')
        for m, n in calls:
            out.append(f'        Answers(() => o.{n});' if _void(m)
                       else f'        Answers(() => _ = o.{n});')
        out.append('    }')
    out += ['}', '']
    return '\n'.join(out)


# ── Java ─────────────────────────────────────────────────────────────────

def _java(rows) -> str:
    out = [
        '// SPDX-License-Identifier: BSD-3-Clause',
        '// AUTOGENERATED by tools/codegen/emit_smoke.py - do not edit.',
        '',
        'package whiteout;',
        '',
        'import org.junit.jupiter.api.Test;',
        'import whiteout.common.WhiteoutException;',
        '',
        '/**',
        ' * Every class a default constructor makes answers each const, argument-free',
        ' * method once (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P7.1).',
        ' */',
        'class SmokeGeneratedTest {',
        '    /** A refusal is an answer; any other exception is not. */',
        '    private static void answers(Runnable call) {',
        '        try {',
        '            call.run();',
        '        } catch (WhiteoutException e) {',
        '            // the library said no',
        '        }',
        '    }',
    ]
    for mod, c, owner, calls in rows:
        full = f'whiteout.{mod}.{owner}'
        out += ['', '    @Test', f'    void {mod}{owner}() throws Exception {{']
        body = [f'answers(() -> o.{n}());' for _m, n in calls]
        if c.kind == 'service':
            out.append(f'        try ({full} o = new {full}()) {{')
            out += [f'            {b}' for b in body]
            out.append('        }')
        else:
            out.append(f'        {full} o = new {full}();' if body else f'        new {full}();')
            out += [f'        {b}' for b in body]
        out.append('    }')
    out += ['}', '']
    return '\n'.join(out)


def emit(modules: dict[str, BindModule], lock_text: str) -> dict[str, str]:
    """The five smoke tests. `modules`: every parsed module; `lock_text`: the
    name lock this run writes."""
    lock = _Lock(lock_text)
    files = {
        PYTHON: _python(_rows(modules, lock, 'python', _py_name)),
        RUST: _rust(_rows(modules, lock, 'rust', _rust_name)),
        CSHARP: _csharp(_rows(modules, lock, 'csharp', _cs_name)),
        JAVA: _java(_rows(modules, lock, 'java', _java_name)),
    }
    # JS: services only (data are plain objects, checked by data_*.test.js),
    # constructible or not, for their promised members.
    services = []
    for mod in sorted(modules):
        for c in modules[mod].classes:
            if c.kind != 'service':
                continue
            found = lock.locate('js', modules[mod], c)
            if found is None:
                continue
            at, owner = found
            ctor = not c.no_default_ctor and lock.has('js', at, owner, 'constructor')
            calls = []
            for m in _calls(c):
                n = next((n for n in _js_name(c, m, owner, None) if lock.has('js', at, owner, n)), None)
                if n:
                    calls.append((m, n))
            services.append((at, c, owner, ctor, calls if ctor else []))
    files[JS] = _js(services)
    return files
