# SPDX-License-Identifier: BSD-3-Clause
"""Module config for the generator tests' fixture header."""

from tools.codegen.ir import ModuleConfig

HEADER = 'tools/codegen/tests/fixture/include/whiteout/fixture/fixture.h'

CONFIG = ModuleConfig(
    name='fixture',
    cpp_namespace='whiteout::fixture',
    js_prefix='Fx',
    embind_block='fixture',
    headers=[HEADER],
    output_path='bindings/wasm/fixture_bindings.cpp',
    include_dirs=['include', 'tools/codegen/tests/fixture/include'],
    auto_bind=False,
)
