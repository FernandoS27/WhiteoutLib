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
#   pwsh tools/test-bindings.ps1 -BuildDir build
#   pwsh tools/test-bindings.ps1 -BuildDir build -Only python,rust
#
# Prints one line per binding and exits non-zero when any failed.

param(
    [Parameter(Mandatory = $true)] [string]$BuildDir,
    [string[]]$Only = @('python', 'rust', 'csharp', 'java', 'js'),
    [string]$Python = 'python',
    [string]$Node = 'node'
)

$ErrorActionPreference = 'Continue'
$repo = Split-Path -Parent $PSScriptRoot
$build = (Resolve-Path $BuildDir).Path
$cdist = Join-Path $build 'c-dist'
$native = Get-ChildItem $cdist -Recurse -Include 'whiteout_native.dll', 'libwhiteout_native.so', 'libwhiteout_native.dylib' |
    Select-Object -First 1
$results = [ordered]@{}

function Invoke-Step([string]$Name, [scriptblock]$Body) {
    Write-Host "== $Name" -ForegroundColor Cyan
    Push-Location $repo
    try {
        & $Body
        $results[$Name] = if ($LASTEXITCODE -eq 0) { 'ok' } else { "FAILED ($LASTEXITCODE)" }
    } finally {
        Pop-Location
    }
}

if ($Only -contains 'python') {
    Invoke-Step 'python' {
        $env:PYTHONPATH = Join-Path $build 'python-dist'
        & $Python -m pytest tests/python -q
    }
}

if ($Only -contains 'rust') {
    Invoke-Step 'rust' {
        $env:WHITEOUT_LIB_DIR = $native.DirectoryName
        $env:PATH = "$($native.DirectoryName)$([IO.Path]::PathSeparator)$env:PATH"
        Set-Location bindings/rust
        cargo test --no-default-features --features casc,mpq
        if ($LASTEXITCODE -eq 0) {
            cargo clippy --no-default-features --features casc,mpq --all-targets -- -D warnings
        }
        if ($LASTEXITCODE -eq 0) { cargo fmt --all -- --check }
    }
}

if ($Only -contains 'csharp') {
    Invoke-Step 'csharp' {
        $env:WHITEOUT_NATIVE_PATH = $native.FullName
        dotnet test bindings/csharp/Whiteout.Tests
    }
}

if ($Only -contains 'java') {
    Invoke-Step 'java' {
        Set-Location bindings/java
        # Always clean: an IDE's compiler can leave classes that only throw.
        mvn -B clean test "-Dwhiteout.native.path=$($native.FullName)"
    }
}

if ($Only -contains 'js') {
    Invoke-Step 'js' {
        Set-Location tests/wasm
        $files = @('smoke.test.js', 'node-features.test.js', 'formats.test.js', 'surface.test.js',
            'smoke_generated.test.js', 'readme.test.js') +
            (Get-ChildItem -Filter 'data_*.test.js' | ForEach-Object { $_.Name })
        & $Node --test @files
    }
}

Write-Host ''
$failed = $false
foreach ($k in $results.Keys) {
    Write-Host ('{0,-8} {1}' -f $k, $results[$k])
    if ($results[$k] -ne 'ok') { $failed = $true }
}
if ($failed) { exit 1 }
