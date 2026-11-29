#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
#
# Unified CI build — one cmake configure + one cmake build that produces:
#
#   build-ci/c-dist/libwhiteout_native.{so,dylib}      Java FFM native
#   build-ci/python-dist/whiteout.cp<ver>-<plat>.so    pybind11 module
#   build-ci/<lib + examples>                          C++ static lib + examples
#
# Counterpart to tools/build-ci.ps1 (Windows). Identical configure flags;
# both build with Ninja (this script falls back to Makefiles without it).

set -euo pipefail

repo_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")"/.. && pwd)"
build_dir="${repo_root}/build-ci"

command -v cmake >/dev/null || { echo "cmake not found on PATH" >&2; exit 1; }

# Pick a Python ≥3.10 (cmake's `find_package(Python 3.10 REQUIRED)` in
# bindings/python/CMakeLists.txt enforces that). The CI install step writes
# the resolved interpreter to ci_python.env so this script, cmake, and the
# downstream after_build step all use the same one — important on macOS,
# where the first `python3` on PATH is Xcode's 3.9 but cmake finds brew's
# 3.12 (different interpreter, different site-packages, different pybind11).
PYTHON="${CI_PYTHON:-}"
if [ -z "${PYTHON}" ]; then
    # Pin Python 3.12. The published wheels must share a single cp tag
    # across all platform jobs (cp312-cp312-{platform}) so PyPI can serve
    # the right wheel for any consumer. If 3.12 isn't on PATH, fall back
    # to the highest 3.x but warn loudly — a mismatched cp tag means the
    # wheel collation step ships an inconsistent matrix.
    for cand in python3.12 python3.13 python3.11 python3.10 python3 python; do
        if command -v "$cand" >/dev/null 2>&1; then
            if "$cand" -c 'import sys; sys.exit(0 if sys.version_info >= (3,10) else 1)' 2>/dev/null; then
                PYTHON="$(command -v "$cand")"
                break
            fi
        fi
    done
fi
[ -n "${PYTHON}" ] || { echo "no python >=3.10 on PATH" >&2; exit 1; }
echo "using python: ${PYTHON} ($(${PYTHON} --version))"

# ── 1. Codegen ───────────────────────────────────────────────────────────
#
# AppVeyor CI runs codegen in a dedicated job and ships the result as a
# shared artifact; per-OS jobs download + extract it, then set
# `WHITEOUT_SKIP_CODEGEN=1` so this section becomes a no-op. The flag
# guarantees every OS compiles byte-identical generated sources.

modules=(textures mdx m2 m3 utils host mpq casc)

cd "${repo_root}"
export PYTHONIOENCODING=utf-8

# Surface the picked Python to subprocesses so cmake's find_package(Python)
# (and the codegen call inside bindings/python/CMakeLists.txt when
# WHITEOUT_BUILD_PYTHON_WHEEL=ON) inherit it via the env.
export Python_EXECUTABLE="${PYTHON}"

# Sentinel file alternative to WHITEOUT_SKIP_CODEGEN — keeps the build
# script in sync with build-ci.ps1, where the appveyor CLI isn't reliably
# on PATH for cross-step env var persistence. CI's poller drops the
# `.codegen-done` marker after extracting the codegen tarball.
if [ -f "${repo_root}/.codegen-done" ] && [ "${WHITEOUT_SKIP_CODEGEN:-}" != "1" ]; then
    WHITEOUT_SKIP_CODEGEN=1
fi

if [ "${WHITEOUT_SKIP_CODEGEN:-}" = "1" ]; then
    echo "WHITEOUT_SKIP_CODEGEN=1 — skipping codegen step (using pre-generated sources)"
else
    # C ABI.
    "${PYTHON}" -m tools.codegen.codegen textures --backend c-common-header
    "${PYTHON}" -m tools.codegen.codegen textures --backend c-common
    for mod in "${modules[@]}"; do
        for backend in c-header c-source; do
            "${PYTHON}" -m tools.codegen.codegen "${mod}" --backend "${backend}"
        done
    done

    # Java FFM.
    "${PYTHON}" -m tools.codegen.codegen textures --backend java-common
    for mod in "${modules[@]}"; do
        "${PYTHON}" -m tools.codegen.codegen "${mod}" --backend java
    done

    # Python pybind11 + .pyi stubs.
    for mod in "${modules[@]}"; do
        "${PYTHON}" -m tools.codegen.codegen "${mod}" --backend pybind11
        "${PYTHON}" -m tools.codegen.codegen "${mod}" --backend pyi
    done
fi

# ── 2. Configure ─────────────────────────────────────────────────────────

# macOS targets Apple Silicon, but every macOS runner AppVeyor offers is
# Intel (macos-sonoma, x86_64), so the arm64 slice is cross-compiled. That
# only works because nothing here executes what it builds: tests are OFF,
# examples are built but never run, and the .pyi stubs come from the
# source-level codegen rather than by importing the extension. Keep it that
# way — an Intel host cannot run arm64 code (Rosetta only goes the other
# direction), so adding a smoke-test that imports the module or runs an
# example would break this job, not just slow it down.
#
# Set WHITEOUT_OSX_ARCHS to override, e.g. "x86_64;arm64" for a universal
# binary or "x86_64" when building natively on an Intel Mac.
cmake_platform_args=()
if [ "$(uname -s)" = "Darwin" ]; then
    cmake_platform_args+=(
        -DCMAKE_OSX_ARCHITECTURES="${WHITEOUT_OSX_ARCHS:-arm64}"
        -DCMAKE_OSX_DEPLOYMENT_TARGET="${WHITEOUT_OSX_DEPLOYMENT_TARGET:-11.0}"
    )
fi
# The Linux binaries ship to other distributions: load libcurl at run time, and
# keep this host's newer libstdc++ out of what they require.
if [ "$(uname -s)" = "Linux" ]; then
    cmake_platform_args+=(-DWHITEOUT_CURL_DLOPEN=ON -DWHITEOUT_STATIC_STDCXX=ON)
fi

# Ninja when there is one (CI pip-installs it beside the Python it picked):
# Makefiles build each library before starting the next, which idles the
# cores at every target's tail and against AppVeyor's 60-minute cap.
ninja_bin="$(command -v ninja || true)"
if [ -z "${ninja_bin}" ] && [ -x "$(dirname "${PYTHON}")/ninja" ]; then
    ninja_bin="$(dirname "${PYTHON}")/ninja"
fi
if [ -n "${ninja_bin}" ]; then
    cmake_platform_args+=(-G Ninja -DCMAKE_MAKE_PROGRAM="${ninja_bin}")
fi

cmake -S "${repo_root}" -B "${build_dir}" \
    "${cmake_platform_args[@]+"${cmake_platform_args[@]}"}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DPython_EXECUTABLE="${PYTHON}" \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DWHITEOUT_BUILD_C_BINDINGS=ON \
    -DWHITEOUT_BUILD_JNI_BINDINGS=ON \
    -DWHITEOUT_BUILD_PYTHON_BINDINGS=ON \
    -DWHITEOUT_BUILD_PYTHON_WHEEL=ON \
    -DWHITEOUT_BUILD_EXAMPLES=ON \
    -DWHITEOUT_BUILD_TESTS=OFF \
    -DWHITEOUT_ENABLE_MPQ=ON \
    -DWHITEOUT_ENABLE_CASC=ON \
    -DWHITEOUT_WARNINGS_AS_ERRORS=ON \
    -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.15

# ── 3. Build ─────────────────────────────────────────────────────────────
#
# AppVeyor's Linux workers have 2 vCPUs and ~7 GB of RAM. When concurrent
# pybind11 compiles exceed that, the runner loses its agent: every compile
# is killed, the step still reports exit 0, after_build never runs, and the
# job goes green with NO artifacts (the package job then fails on
# "missing linux native"). Codegen splits the large binding modules so no
# TU peaks above ~2.5 GB (see PART_BUDGET_GB in tools/codegen/emit_pybind.py);
# that only holds at this parallelism.
#
# Cap parallelism on Linux to match vCPU count (2), unless CI explicitly
# overrides via CMAKE_BUILD_PARALLEL_LEVEL. macOS workers have more RAM
# headroom; keep their default at 4. Detect host explicitly so a future
# beefier Linux runner can lift the cap.

if [ -n "${CMAKE_BUILD_PARALLEL_LEVEL:-}" ]; then
    parallel="${CMAKE_BUILD_PARALLEL_LEVEL}"
elif [ "$(uname -s)" = "Linux" ]; then
    parallel=2
else
    parallel=4
fi
echo "build parallelism: ${parallel}"

# WHITEOUT_BUILD_BUDGET_MIN: part 1 of a build split across two CI jobs
# (macOS and Linux, see appveyor.yml). Build until the budget runs out, then leave
# build-ci/ for the next job to resume. ninja is run directly because it
# stops its compilers and drops their partial outputs on SIGINT.
if [ -n "${WHITEOUT_BUILD_BUDGET_MIN:-}" ]; then
    [ -n "${ninja_bin}" ] || { echo "WHITEOUT_BUILD_BUDGET_MIN needs ninja" >&2; exit 1; }
    "${ninja_bin}" -C "${build_dir}" -j "${parallel}" &
    ninja_pid=$!
    deadline=$(( $(date +%s) + WHITEOUT_BUILD_BUDGET_MIN * 60 ))
    while kill -0 "${ninja_pid}" 2>/dev/null && [ "$(date +%s)" -lt "${deadline}" ]; do
        sleep 10
    done
    if kill -0 "${ninja_pid}" 2>/dev/null; then
        kill -INT "${ninja_pid}"
        wait "${ninja_pid}" || true
        echo "build budget of ${WHITEOUT_BUILD_BUDGET_MIN} min reached;" \
             "$("${ninja_bin}" -C "${build_dir}" -n | grep -c '^\[') steps left for the next job"
        exit 0
    fi
    wait "${ninja_pid}"
else
    cmake --build "${build_dir}" --config Release --parallel "${parallel}"
fi

# ── 4. Report outputs ────────────────────────────────────────────────────

case "$(uname -s)" in
    Darwin) native_lib_pat="libwhiteout_native.dylib" ;;
    *)      native_lib_pat="libwhiteout_native.so"    ;;
esac
native_lib="$(find "${build_dir}/c-dist" -name "${native_lib_pat}" 2>/dev/null | head -n1 || true)"
py_ext="$(find "${build_dir}/python-dist" -name 'whiteout*.so' 2>/dev/null | head -n1 || true)"

echo "── build-ci summary ──"
echo "build dir       : ${build_dir}"
echo "java native     : ${native_lib:-<not found>}"
echo "python extension: ${py_ext:-<not found>}"

# Always log the c-dist and python-dist layouts. AppVeyor's artifact
# globs silently no-op on path mismatches, so when a downstream job
# fails with "missing native binary", the first useful diagnostic is
# what the build actually produced and where.
echo "── c-dist contents ──"
if [ -d "${build_dir}/c-dist" ]; then
    find "${build_dir}/c-dist" -mindepth 1 -printf '%P\n' 2>/dev/null \
        || find "${build_dir}/c-dist" -mindepth 1 | sed "s|^${build_dir}/c-dist/||"
else
    echo "(no c-dist directory)"
fi
echo "── python-dist contents ──"
if [ -d "${build_dir}/python-dist" ]; then
    find "${build_dir}/python-dist" -mindepth 1 -printf '%P\n' 2>/dev/null \
        || find "${build_dir}/python-dist" -mindepth 1 | sed "s|^${build_dir}/python-dist/||"
else
    echo "(no python-dist directory)"
fi

# Fail loud if the native library is missing — the job otherwise exits 0
# and the package job loses 30 minutes polling before it finds out.
if [ -z "${native_lib}" ]; then
    echo "FATAL: native library ${native_lib_pat} not produced by the build" >&2
    exit 1
fi
# Same for the Python pybind11 extension. `cmake --build` should already
# fail when a translation unit can't compile, but AppVeyor's Linux agent
# has been observed to mask OOM-kill exit codes (the OOM killer takes
# out a pybind11 instantiation mid-compile, make exits non-zero, but
# the runner ends up reporting exit 0 to the orchestrator). This check
# turns that masked failure into an explicit one here.
if [ -z "${py_ext}" ]; then
    echo "FATAL: Python extension not produced by the build " \
         "(likely OOM during pybind11 compilation; reduce parallelism)" >&2
    exit 1
fi

# The macOS outputs are cross-compiled and can't be executed on the Intel
# builder, so their architecture is the only property CI can verify — and
# it's the one that silently breaks consumers. A dylib that quietly came
# out x86_64 would ship under runtimes/osx-arm64/ and fail at dlopen on
# every Apple Silicon machine, with nothing upstream to catch it.
if [ "$(uname -s)" = "Darwin" ]; then
    want_archs="${WHITEOUT_OSX_ARCHS:-arm64}"
    for artefact in "${native_lib}" "${py_ext}"; do
        got="$(lipo -archs "${artefact}" 2>/dev/null || true)"
        [ -n "${got}" ] || { echo "FATAL: lipo could not read ${artefact}" >&2; exit 1; }
        for want in $(printf '%s\n' "${want_archs}" | tr ';' ' '); do
            case " ${got} " in
                *" ${want} "*) ;;
                *) echo "FATAL: ${artefact} is [${got}], expected ${want}" >&2; exit 1 ;;
            esac
        done
        echo "arch ok: $(basename "${artefact}") [${got}]"
    done
fi
