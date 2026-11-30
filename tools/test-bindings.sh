#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
#
# Run every binding's tests against one CMake build: gate B of
# WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md. The build needs the C, JNI and
# Python bindings (-DWHITEOUT_BUILD_C_BINDINGS=ON -DWHITEOUT_BUILD_JNI_BINDINGS=ON
# -DWHITEOUT_BUILD_PYTHON_BINDINGS=ON, with MPQ and CASC); it provides
# <build>/c-dist and <build>/python-dist. JS needs the packages
# tools/build-ci-wasm.sh writes to packages/js-*, and Emscripten's node.
#
#   tools/test-bindings.sh build                  # every binding
#   tools/test-bindings.sh build python rust      # some of them
#
# Prints one line per binding and exits non-zero when any failed.

set -u
repo="$(cd "$(dirname "$0")/.." && pwd)"
build="$(cd "${1:?usage: test-bindings.sh <build-dir> [binding...]}" && pwd)"
shift
only=("$@")
[ ${#only[@]} -eq 0 ] && only=(python rust csharp java js)
python="${PYTHON:-python3}"
node="${NODE:-node}"

native="$(find "$build/c-dist" \( -name 'libwhiteout_native.so' -o -name 'libwhiteout_native.dylib' \
          -o -name 'whiteout_native.dll' \) | head -n1)"
native_dir="$(dirname "$native")"
declare -A results
order=()

step() {
    local name="$1"; shift
    echo "== $name"
    (cd "$repo" && "$@")
    local rc=$?
    order+=("$name")
    if [ $rc -eq 0 ]; then results[$name]=ok; else results[$name]="FAILED ($rc)"; fi
}

run_python() { PYTHONPATH="$build/python-dist" "$python" -m pytest tests/python -q; }
run_rust() {
    cd bindings/rust || return 1
    export WHITEOUT_LIB_DIR="$native_dir" LD_LIBRARY_PATH="$native_dir:${LD_LIBRARY_PATH:-}" \
           DYLD_LIBRARY_PATH="$native_dir:${DYLD_LIBRARY_PATH:-}"
    cargo test --no-default-features --features casc,mpq &&
        cargo clippy --no-default-features --features casc,mpq --all-targets -- -D warnings &&
        cargo fmt --all -- --check
}
run_csharp() { WHITEOUT_NATIVE_PATH="$native" dotnet test bindings/csharp/Whiteout.Tests; }
# Always clean: an IDE's compiler can leave classes that only throw.
run_java() { cd bindings/java && mvn -B clean test "-Dwhiteout.native.path=$native"; }
run_js() {
    cd tests/wasm || return 1
    "$node" --test smoke.test.js node-features.test.js formats.test.js surface.test.js \
        smoke_generated.test.js readme.test.js data_*.test.js
}

for b in "${only[@]}"; do
    case "$b" in
        python|rust|csharp|java|js) step "$b" "run_$b" ;;
        *) echo "unknown binding: $b" >&2; exit 2 ;;
    esac
done

echo
failed=0
for b in "${order[@]}"; do
    printf '%-8s %s\n' "$b" "${results[$b]}"
    [ "${results[$b]}" = ok ] || failed=1
done
exit $failed
