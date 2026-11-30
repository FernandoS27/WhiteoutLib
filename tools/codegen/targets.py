# SPDX-License-Identifier: BSD-3-Clause
"""Which backend runs for which module: the one table every caller reads.

`python -m tools.codegen.codegen all` generates exactly this table, and
`--only` / `--modules` narrow it. The build scripts, CI and the Python wheel
call the driver with those flags instead of keeping lists of their own.
"""

from __future__ import annotations

# The eight modules every native build compiles.
NATIVE = ('textures', 'mdx', 'm2', 'm3', 'utils', 'host', 'mpq', 'casc')

# backend -> modules it generates, in the order a build runs them.
MODULE_TARGETS: dict[str, tuple[str, ...]] = {
    'c-header': NATIVE,
    'c-source': NATIVE,
    'java': NATIVE,
    'jni': NATIVE,
    'csharp': NATIVE,
    'pybind11': NATIVE + ('wem',),
    # Python data by value; WEM keeps handles (Q2).
    'py-data': NATIVE,
    'pyi': NATIVE + ('wem',),
    # host, casc and wem have committed Embind sources too; the wasm build
    # compiles only the six that `build-ci-wasm.sh` names (WASM below).
    'embind': ('mdx', 'm2', 'm3', 'textures', 'mpq', 'utils', 'host', 'casc', 'wem'),
    # JS data by value; WEM keeps handles (Q2).
    'wasm-data': ('mdx', 'm2', 'm3', 'textures', 'mpq', 'utils', 'host', 'casc'),
    # The JS surface tables (surface.js), for the modules the packages compile
    # (the Node build binds its own CASC storage by hand).
    'js-surface': ('mdx', 'm2', 'm3', 'textures', 'mpq', 'utils', 'wem'),
    'dts': ('mdx', 'm2', 'm3', 'textures', 'mpq', 'utils'),
    'rust': ('textures', 'mdx', 'm2', 'm3', 'host', 'casc', 'mpq'),
    'wem-native': ('mdx', 'm2', 'm3', 'd3'),
}

# Backends whose output does not depend on a module, in build order.
GLOBAL_TARGETS: tuple[str, ...] = (
    'c-common-header', 'c-common', 'java-common', 'csharp-common',
    'rust-abi-header', 'rust-abi-source', 'rust-math',
)

# Modules the wasm packages compile (`tools/build-ci-wasm.sh`).
WASM = ('mdx', 'm2', 'm3', 'textures', 'mpq', 'utils')

# Backends whose output lands under `packages/`, which git ignores: build
# products, written by `all` but neither committed nor compared by `--check`.
UNCOMMITTED: frozenset[str] = frozenset({'pyi', 'dts'})

# Shorthands for `--only`.
GROUPS: dict[str, tuple[str, ...]] = {
    'c': ('c-common-header', 'c-common', 'c-header', 'c-source'),
    'java': ('java-common', 'java'),
    'csharp': ('csharp-common', 'csharp'),
    'python': ('pybind11', 'py-data', 'pyi'),
    'wasm': ('embind', 'wasm-data', 'js-surface', 'dts'),
    'rust': ('rust-abi-header', 'rust-abi-source', 'rust-math', 'rust'),
}


def all_backends() -> tuple[str, ...]:
    return GLOBAL_TARGETS + tuple(MODULE_TARGETS)


def expand_backends(spec: str) -> list[str]:
    """`c,python,rust` -> the backend names, in table order. A name that is
    both a group and a backend (`java`, `rust`, `csharp`) means the group."""
    wanted: set[str] = set()
    for item in (s.strip() for s in spec.split(',')):
        if not item:
            continue
        if item in GROUPS:
            wanted.update(GROUPS[item])
        elif item in all_backends():
            wanted.add(item)
        else:
            raise ValueError(f'unknown backend or group {item!r}; known: '
                             f'{", ".join(sorted(set(all_backends()) | set(GROUPS)))}')
    return [b for b in all_backends() if b in wanted]
