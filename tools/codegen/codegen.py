# SPDX-License-Identifier: BSD-3-Clause
"""Codegen CLI.

    python -m tools.codegen.codegen all [--only c,python] [--modules mdx,m2] [--check]
    python -m tools.codegen.codegen <module> [--backend embind]

`all` parses each module once and runs every backend that `targets.py` lists
for it. `--check` generates in memory, compares with the tree and exits 1 on a
difference, writing nothing. The second form runs one backend for one module,
as the READMEs and the `Regenerate via` banners describe.

Every committed output is listed in `tools/codegen/outputs.manifest`. A file in
the manifest that no backend produces any more is deleted by `all` and reported
by `--check`.
"""

from __future__ import annotations

import argparse
import copy
import importlib
import re
import shutil
import sys
import tempfile
import time
from pathlib import Path

from tools.codegen import targets

MANIFEST = 'tools/codegen/outputs.manifest'
ABI_LOCK = 'tools/codegen/abi.lock'
NAMES_LOCK = 'tools/codegen/names.lock'
_GLOBAL = '-'   # the module column of a module-independent output


class CodegenError(Exception):
    pass


def _load_module_config(name: str):
    mod = importlib.import_module(f'tools.codegen.modules.{name}')
    return mod.CONFIG


# ── generation: backend -> {repo-relative path: text} ───────────────────────

def _generate_global(backend: str) -> dict[str, str]:
    if backend == 'c-common-header':
        from tools.codegen import emit_c
        return {'bindings/c/whiteout_c_common.h': emit_c.emit_common_header()}
    if backend == 'c-common':
        from tools.codegen import emit_c
        return {'bindings/c/whiteout_c_common.cpp': emit_c.emit_common()}
    if backend == 'java-common':
        from tools.codegen import emit_java
        return emit_java.emit_common_java()
    if backend == 'csharp-common':
        from tools.codegen import emit_csharp
        return emit_csharp.emit_common()
    if backend == 'rust-abi-header':
        from tools.codegen import emit_rust_abi
        return {'bindings/c/whiteout_v.h': emit_rust_abi.emit_header()}
    if backend == 'rust-abi-source':
        from tools.codegen import emit_rust_abi
        return {'bindings/c/whiteout_v.cpp': emit_rust_abi.emit_source()}
    if backend == 'rust-math':
        from tools.codegen import emit_rust
        return {'bindings/rust/whiteout/src/math.rs': emit_rust.emit_math()}
    raise CodegenError(f'unknown module-independent backend {backend!r}')


def _pybind_files(config, module) -> dict[str, str]:
    from tools.codegen import emit_pybind
    parts = emit_pybind.emit_parts(module, config.pybind_parts, config.by_value)
    over = [k for k, (_, gb) in enumerate(parts) if gb > emit_pybind.PART_BUDGET_GB]
    if over:
        worst = max(gb for _, gb in parts)
        raise CodegenError(
            f'{config.name} pybind11 part(s) {over} estimated at up to '
            f'{worst:.2f} GB of GCC peak memory, over the '
            f'{emit_pybind.PART_BUDGET_GB} GB budget. Raise pybind_parts (now '
            f'{config.pybind_parts}) in tools/codegen/modules/{config.name}.py '
            f'and list the new part files in bindings/python/CMakeLists.txt.')
    out_rel = config.pybind_output_path or f'bindings/python/{config.name}_bindings.cpp'
    stem = out_rel[:-len('.cpp')]
    return {(out_rel if k == 0 else f'{stem}_{k}.cpp'): text
            for k, (text, _) in enumerate(parts)}


def _generate_module(backend: str, config, module, wem_root: Path,
                     wem_bump: set, report: list[str]) -> dict[str, str]:
    from tools.codegen import support
    try:
        return _run_backend(backend, config, module, wem_root, wem_bump, report)
    except support.Unsupported as e:
        raise CodegenError(str(e)) from None


def _run_backend(backend: str, config, module, wem_root: Path,
                 wem_bump: set, report: list[str]) -> dict[str, str]:
    if backend == 'embind':
        from tools.codegen import emit_embind
        return {config.output_path: emit_embind.emit(module, by_value=config.by_value)}
    if backend == 'wasm-data':
        # JS data by value: C++ packing and the JS that reads it (P5.2).
        from tools.codegen import emit_wasm_data
        try:
            js = emit_wasm_data.emit_js(module)
            return {f'bindings/wasm/{config.name}_data.h':
                        emit_wasm_data.emit_header(module, config.unpack_hooks,
                                                   config.native_roundtrip),
                    f'bindings/templates/js-ts/data/{config.name}.js': js,
                    f'bindings/templates/js-node/data/{config.name}.js': js,
                    f'tests/wasm/data_{config.name}.test.js': emit_wasm_data.emit_js_test(module)}
        except emit_wasm_data.DataError as e:
            raise CodegenError(str(e)) from None
    if backend == 'js-surface':
        # What the package's surface.js installs on the Embind classes (P6).
        from tools.codegen import emit_js_surface
        js = emit_js_surface.emit(module, by_value=config.by_value)
        return {f'bindings/templates/js-ts/surface/{config.name}.js': js,
                f'bindings/templates/js-node/surface/{config.name}.js': js}
    if backend == 'pybind11':
        return _pybind_files(config, module)
    if backend == 'py-data':
        # Python data by value: the converters and casters (P5.2).
        from tools.codegen import emit_py_data
        try:
            return {f'bindings/python/{config.name}_data.h': emit_py_data.emit_header(module),
                    f'bindings/python/{config.name}_data.cpp':
                        emit_py_data.emit_source(module, config.unpack_hooks,
                                                 config.native_roundtrip),
                    f'tests/python/test_data_{config.name}.py': emit_py_data.emit_test(module)}
        except emit_py_data.DataError as e:
            raise CodegenError(str(e)) from None
    if backend == 'pyi':
        from tools.codegen import emit_pyi
        # PEP 561 stub package alongside the .pyd extension, inside the
        # publishable Python distribution at packages/python/.
        return {(config.pyi_output_path
                 or f'packages/python/whiteout-stubs/{config.name}.pyi'):
                    emit_pyi.emit(module, by_value=config.by_value)}
    if backend == 'dts':
        from tools.codegen import emit_dts
        return {(config.dts_output_path
                 or f'packages/js-ts/types/{config.name}.d.ts'):
                    emit_dts.emit(module, by_value=config.by_value)}
    if backend == 'c-header':
        from tools.codegen import emit_c
        return {(config.c_header_output_path
                 or f'bindings/c/whiteout_{config.name}.h'): emit_c.emit_header(module)}
    if backend == 'c-source':
        from tools.codegen import emit_c
        return {(config.c_source_output_path
                 or f'bindings/c/whiteout_{config.name}.cpp'): emit_c.emit_source(module)}
    if backend == 'java':
        from tools.codegen import emit_java
        return emit_java.emit(module, config.by_value, config.unpack_hooks)
    if backend == 'jni':
        # Lets Java implement the abstract interfaces in
        # include/whiteout/interfaces.h through a C++ wrapper that forwards
        # each virtual override into Java over JNI.
        from tools.codegen import emit_jni
        return emit_jni.emit(module)
    if backend == 'csharp':
        from tools.codegen import emit_csharp
        return emit_csharp.emit(module, config.by_value, config.unpack_hooks)
    if backend == 'rust':
        from tools.codegen import emit_rust
        files = {f'bindings/rust/whiteout/src/{config.name}.rs':
                     emit_rust.emit_module(module, config.by_value, config.unpack_hooks,
                                           lib_surface=True)}
        if config.by_value:
            files[f'bindings/rust/whiteout/tests/data_{config.name}.rs'] = \
                emit_rust.emit_data_test(module)
        return files
    if backend == 'wem-native':
        from tools.codegen import emit_wem_native
        try:
            files = emit_wem_native.emit(module, config, wem_root, wem_bump)
        except emit_wem_native.GenerationError as e:
            raise CodegenError(str(e)) from None
        report.extend(files.pop('_report', []))
        return files
    raise CodegenError(f'unknown backend {backend!r}')


def _parse(config, repo_root: Path, strict: bool):
    from tools.codegen.parser import parse_module
    from tools.codegen.annotations import AnnotationError
    started = time.monotonic()
    try:
        module = parse_module(config, repo_root)
    except AnnotationError as e:
        raise CodegenError(str(e)) from None
    print(f'parsed {config.name} in {time.monotonic() - started:.1f} s')
    in_repo = [t for r, t in module.clang_errors if r]
    if in_repo:
        raise CodegenError(f'{config.name}: {len(in_repo)} clang error(s) in this '
                           f'repo\'s headers; the IR cannot be trusted')
    if strict and module.clang_errors:
        raise CodegenError(f'{config.name}: {len(module.clang_errors)} clang '
                           f'error(s) in system headers (--strict)')
    return module


# ── writing and comparing ───────────────────────────────────────────────────

def _read_text(path: Path) -> str | None:
    if not path.is_file():
        return None
    # The checkout may be autocrlf; generated text is always LF.
    return path.read_text(encoding='utf-8').replace('\r\n', '\n')


def _write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    # Path.write_text(newline=...) is Python 3.10+; the explicit open()
    # form keeps codegen working on the Python 3.9 that ships with Xcode.
    with open(path, 'w', encoding='utf-8', newline='\n') as fp:
        fp.write(text)


def _read_manifest(repo_root: Path) -> list[tuple[str, str, str]]:
    text = _read_text(repo_root / MANIFEST) or ''
    rows = []
    for line in text.splitlines():
        if not line.strip() or line.startswith('#'):
            continue
        backend, module, rel = line.split(maxsplit=2)
        rows.append((backend, module, rel))
    return rows


def _manifest_text(rows) -> str:
    out = ['# Generated by `python -m tools.codegen.codegen all`: every committed',
           '# file the generator writes, as <backend> <module> <path>. Do not edit.']
    width_b = max(len(b) for b, _, _ in rows)
    width_m = max(len(m) for _, m, _ in rows)
    for backend, module, rel in sorted(rows, key=lambda r: r[2]):
        out.append(f'{backend:<{width_b}} {module:<{width_m}} {rel}')
    return '\n'.join(out) + '\n'


def run_all(args) -> int:
    repo_root: Path = args.repo_root
    try:
        backends = (targets.expand_backends(args.only) if args.only
                    else list(targets.all_backends()))
    except ValueError as e:
        print(f'error: {e}', file=sys.stderr)
        return 2
    wanted_modules = [m.strip() for m in args.modules.split(',') if m.strip()] \
        if args.modules else None
    wem_bump = {b.strip() for b in args.wem_bump.split(',') if b.strip()}

    # (backend, module) pairs this run is responsible for, in table order.
    jobs: list[tuple[str, str]] = []
    for backend in backends:
        if backend in targets.GLOBAL_TARGETS:
            jobs.append((backend, _GLOBAL))
            continue
        for mod in targets.MODULE_TARGETS[backend]:
            if wanted_modules is None or mod in wanted_modules:
                jobs.append((backend, mod))
    if wanted_modules:
        unknown = [m for m in wanted_modules
                   if not any(m in mods for mods in targets.MODULE_TARGETS.values())]
        if unknown:
            print(f'error: no backend generates module(s) {", ".join(unknown)}',
                  file=sys.stderr)
            return 2
    if not jobs:
        print('error: nothing to generate', file=sys.stderr)
        return 2

    produced: dict[str, tuple[str, str, str]] = {}   # rel -> (backend, module, text)
    report: list[str] = []
    failures: list[str] = []
    from tools.codegen import coverage
    skipped: dict[str, list] = {}   # module -> [(backend, kind, member, reason)]
    parsed_modules: dict = {}   # module -> its parse, for the smoke tests
    totals: dict[str, tuple[int, int]] = {}

    def add(backend: str, mod: str, files: dict[str, str]) -> None:
        for rel, text in files.items():
            prev = produced.get(rel)
            if prev is not None and prev[2] != text:
                failures.append(f'{rel}: written differently by {prev[0]}/{prev[1]} '
                                f'and {backend}/{mod}')
            produced[rel] = (backend, mod, text)

    with tempfile.TemporaryDirectory() as td:
        # wem-native reads and rewrites its schema lock. It runs against a
        # copy, and the copy's final text is one more output, so `--check`
        # never touches the real one.
        wem_root = Path(td)
        lock_rel = 'tools/codegen/wem_schema.lock'
        if (repo_root / lock_rel).is_file():
            (wem_root / lock_rel).parent.mkdir(parents=True)
            shutil.copyfile(repo_root / lock_rel, wem_root / lock_rel)

        for backend, mod in jobs:
            if mod != _GLOBAL:
                continue
            try:
                add(backend, mod, _generate_global(backend))
            except CodegenError as e:
                failures.append(f'{backend}: {e}')

        by_module: dict[str, list[str]] = {}
        for backend, mod in jobs:
            if mod != _GLOBAL:
                by_module.setdefault(mod, []).append(backend)
        for mod, mod_backends in by_module.items():
            config = _load_module_config(mod)
            try:
                parsed = _parse(config, repo_root, args.strict)
            except CodegenError as e:
                failures.append(str(e))
                continue
            parsed_modules[mod] = parsed
            skipped[mod] = coverage.parser_skips(parsed)
            totals[mod] = coverage.totals(parsed)
            if 'c-header' in mod_backends:
                # The by-value converters render this plan; every C function
                # it names must exist (dataplan.py).
                from tools.codegen import dataplan
                try:
                    dataplan.plan(copy.deepcopy(parsed))
                except dataplan.PlanError as e:
                    failures.append(f'{mod}: {e}')
            for backend in mod_backends:
                # Emitters annotate the IR as they go (emit_jni sets packages),
                # so each one gets the module as a fresh parse would give it.
                module = copy.deepcopy(parsed)
                try:
                    add(backend, mod, _generate_module(backend, config, module,
                                                       wem_root, wem_bump, report))
                except CodegenError as e:
                    failures.append(f'{mod}/{backend}: {e}')
                skipped[mod].extend(s for s in module.skipped if s not in skipped[mod])
        if any(b == 'wem-native' for b, _ in jobs):
            add('wem-native', _GLOBAL, {lock_rel: _read_text(wem_root / lock_rel) or ''})

    for line in report:
        print(line)

    # Every skip needs a line in coverage.allow (support.py); a full run also
    # writes the coverage report.
    from tools.codegen import support
    new_skips = [line for mod in sorted(skipped)
                 for line in support.unaccepted(mod, skipped[mod])]
    if new_skips and args.accept_skips:
        coverage.accept(new_skips)
        print(f'accepted {len(new_skips)} skip(s) into tools/codegen/coverage.allow')
    elif new_skips:
        failures.extend(f'skipped without a reason in tools/codegen/coverage.allow: {s}'
                        for s in new_skips)
    # A member that binds now must leave the list, or the list stops saying
    # what is missing. Only a full run sees every skip.
    full = not args.only and not args.modules
    gone = support.stale(skipped) if full and not failures else []
    if gone and args.accept_skips:
        coverage.prune(gone)
        print(f'removed {len(gone)} line(s) from tools/codegen/coverage.allow that nothing skips')
    elif gone:
        failures.extend(f'listed in tools/codegen/coverage.allow but bound now: {" ".join(k)}'
                        for k in gone)
    if full and not failures:
        add('coverage', _GLOBAL, {coverage.REPORT: coverage.report(totals, skipped)})

    # Every Java, C# and Rust native declaration must match the C prototype
    # it calls. Checked on the output before anything is written.
    abi_backends = {'c-header', 'c-common-header', 'java', 'java-common', 'csharp',
                    'rust', 'rust-abi-header'}
    if not failures and any(b in abi_backends for b, _ in jobs):
        from tools.codegen import abicheck
        overlay = {rel: text for rel, (b, _, text) in produced.items()
                   if b not in targets.UNCOMMITTED}
        for line in abicheck.mismatches(abicheck.Tree(repo_root, overlay)):
            failures.append(f'ABI: {line}')

    # The ABI lock: a C function that disappears or changes fails unless
    # accepted by name.
    headers = {rel: text for rel, (b, _, text) in produced.items()
               if b in ('c-header', 'c-common-header', 'rust-abi-header')}
    if not failures and headers:
        from tools.codegen import abilock
        accept = {s.strip() for s in args.abi_accept.split(',') if s.strip()}
        lock_text, errors = abilock.update(_read_text(repo_root / ABI_LOCK) or '',
                                           headers, accept)
        failures.extend(f'ABI lock: {e}' for e in errors)
        add('c-header', _GLOBAL, {ABI_LOCK: lock_text})

    # The public-name lock (redesign plan P6): a name a binding exposed that
    # disappears fails unless accepted, as `<language>:<name>`.
    lang_of = {'pyi': 'python', 'rust': 'rust', 'csharp': 'csharp', 'java': 'java', 'dts': 'js'}
    langs = {lang_of[b] for b, _m, _t in produced.values() if b in lang_of}
    owner = next((b for b in ('rust', 'csharp', 'java', 'pybind11', 'embind')
                  if any(pb == b for pb, _m, _t in produced.values())), None)
    if not failures and langs and owner:
        from tools.codegen import nameslock
        accept = {s.strip() for s in args.abi_accept.split(',') if s.strip()}
        files = {rel: text for rel, (b, _m, text) in produced.items() if b in lang_of}
        names_text, errors = nameslock.update(_read_text(repo_root / NAMES_LOCK) or '',
                                              files, accept, langs)
        failures.extend(f'name lock: {e}' for e in errors)
        add(owner, _GLOBAL, {NAMES_LOCK: names_text})
        # The smoke tests (plan P7.1) call what the lock says each language
        # binds; only a full run has every module and language.
        if full and not errors:
            from tools.codegen import emit_smoke
            add('smoke', _GLOBAL, emit_smoke.emit(
                {m: copy.deepcopy(p) for m, p in parsed_modules.items()}, names_text))

    if failures:
        for f in failures:
            print(f'error: {f}', file=sys.stderr)
        return 1

    # The manifest: rows this run owns are replaced, the rest kept.
    scope = set(jobs)
    if any(b == 'smoke' for b, _m, _t in produced.values()):
        scope.add(('smoke', _GLOBAL))
    if any(b == 'wem-native' for b, _ in jobs):
        scope.add(('wem-native', _GLOBAL))
    old_rows = _read_manifest(repo_root)
    kept = [r for r in old_rows if (r[0], r[1]) not in scope and r[2] not in produced]
    new_rows = kept + [(b, m, rel) for rel, (b, m, _) in produced.items()
                       if b not in targets.UNCOMMITTED]
    stale = sorted({r[2] for r in old_rows if (r[0], r[1]) in scope} -
                   {rel for rel in produced})
    manifest = _manifest_text(new_rows)

    if args.check:
        differ: list[str] = []
        for rel, (backend, mod, text) in sorted(produced.items()):
            if backend in targets.UNCOMMITTED:
                continue
            have = _read_text(repo_root / rel)
            if have is None:
                differ.append(f'missing  {rel}')
            elif have != text:
                differ.append(f'differs  {rel}')
        for rel in stale:
            if (repo_root / rel).exists():
                differ.append(f'stale    {rel}')
        if not args.only and not args.modules and _read_text(repo_root / MANIFEST) != manifest:
            differ.append(f'differs  {MANIFEST}')
        for line in differ:
            print(line)
        if differ:
            print(f'{len(differ)} file(s) differ from the generator. Run '
                  f'`python -m tools.codegen.codegen all` and commit the result.')
            return 1
        print(f'ok: {len(produced)} generated file(s) match the tree')
        return 0

    written = 0
    for rel, (_, _, text) in sorted(produced.items()):
        path = repo_root / rel
        if _read_text(path) == text:
            continue   # unchanged: keep the timestamp, so builds don't redo it
        _write_text(path, text)
        written += 1
        print(f'wrote    {rel}')
    removed = 0
    for rel in stale:
        path = repo_root / rel
        if path.exists():
            path.unlink()
            removed += 1
            print(f'removed  {rel}')
    if _read_text(repo_root / MANIFEST) != manifest:
        _write_text(repo_root / MANIFEST, manifest)
        print(f'wrote    {MANIFEST}')
    print(f'{len(produced)} file(s) generated, {written} changed, {removed} removed')
    return 0


# ── the single-backend form ─────────────────────────────────────────────────

def _emit_files(args, files: dict[str, str]) -> int:
    if args.stdout:
        # The files are UTF-8, and a Windows console's code page is not.
        sys.stdout.reconfigure(encoding='utf-8')
        for rel, text in files.items():
            if len(files) > 1:
                sys.stdout.write(f'// ── {rel} ──\n')
            sys.stdout.write(text)
            if len(files) > 1:
                sys.stdout.write('\n')
        return 0
    for rel, text in files.items():
        _write_text((args.repo_root / rel).resolve(), text)
        print(f'Wrote {rel} ({len(text)} bytes)')
    return 0


def run_one(args) -> int:
    if args.backend in targets.GLOBAL_TARGETS:
        return _emit_files(args, _generate_global(args.backend))

    config = _load_module_config(args.module)
    try:
        module = _parse(config, args.repo_root, args.strict)
        report: list[str] = []
        files = _generate_module(
            args.backend, config, module, args.repo_root,
            {b.strip() for b in args.wem_bump.split(',') if b.strip()}, report)
    except CodegenError as e:
        print(f'error: {e}', file=sys.stderr)
        return 1

    if args.backend == 'pybind11' and not args.stdout:
        # A module that now needs fewer parts leaves old part files behind.
        out_rel = next(iter(files))
        stem = Path(out_rel[:-len('.cpp')]).name
        out_dir = (args.repo_root / out_rel).resolve().parent
        part_re = re.compile(re.escape(stem) + r'_\d+\.cpp')
        keep = {Path(rel).name for rel in files}
        for old in sorted(out_dir.iterdir()):
            if part_re.fullmatch(old.name) and old.name not in keep:
                old.unlink()
                print(f'Removed {old.relative_to(args.repo_root)}')
    rc = _emit_files(args, files)
    for line in report:
        print(line)
    return rc


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description='Generate the language bindings from the C++ headers.')
    p.add_argument('module', help='"all", or a module name under tools/codegen/modules/ (e.g. "mdx")')
    p.add_argument('--backend', choices=list(targets.all_backends()), default='embind',
                   help='single-module form only: the backend to run')
    p.add_argument('--only', default='',
                   help='all only: comma-separated backends or groups '
                        f'({", ".join(targets.GROUPS)})')
    p.add_argument('--modules', default='',
                   help='all only: comma-separated modules to generate')
    p.add_argument('--check', action='store_true',
                   help='all only: compare with the tree instead of writing; exit 1 on a difference')
    p.add_argument('--strict', action='store_true',
                   help='fail on clang errors in system headers too')
    p.add_argument('--accept-skips', action='store_true',
                   help='all only: add every skip coverage.allow lacks to it, with the '
                        "emitter's reason, and drop the lines nothing skips, instead "
                        'of failing')
    p.add_argument('--abi-accept', default='',
                   help='all only: comma-separated C symbols (or "all") whose removal or '
                        'signature change is accepted into tools/codegen/abi.lock')
    p.add_argument('--wem-bump', default='',
                   help='wem-native only: comma-separated native block names (or "all") '
                        'whose schema change is accepted, raising their chunk version. '
                        'Without this a changed block fails generation.')
    p.add_argument('--repo-root', default=Path(__file__).resolve().parents[2],
                   type=lambda s: Path(s).resolve(),
                   help='Repository root (defaults to autodetect)')
    p.add_argument('--stdout', action='store_true',
                   help='single-module form only: print instead of writing')
    args = p.parse_args(argv)

    if args.module == 'all':
        return run_all(args)
    if args.only or args.modules or args.check:
        p.error('--only, --modules and --check go with "all"')
    return run_one(args)


if __name__ == '__main__':
    raise SystemExit(main())
