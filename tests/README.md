# Tests

The suite is Catch2 (fetched at configure time), with every test case registered
as a CTest test of its own.

## Build and run

```bash
cmake --preset tests          # everything that has tests, Release, into build-tests/
cmake --build --preset tests
ctest --preset quick          # no game data, no network, nothing slow
```

Presets need CMake 3.21. Without them, configure with
`-DWHITEOUT_BUILD_TESTS=ON` plus the modules to test (`WHITEOUT_ENABLE_CASC`,
`WHITEOUT_ENABLE_MPQ`, `WHITEOUT_ENABLE_DATABASE`, `WHITEOUT_WEM_EDIT`): a test
whose module is off is not built.

`casc_ow_open_bench`, a benchmark, does not link on Linux where TBB's headers are
installed. `cmake --build --preset tests -- -k 0` builds the rest past it.

## Choosing what to run

| Test preset | Runs |
|---|---|
| `all` | everything |
| `quick` | everything but the kinds below |
| `core`, `textures`, `models`, `wem`, `sno`, `casc`, `mpq`, `database` | one area (`models` includes MDL) |

The presets select by label. A test's label is `<area>/<binary>`, or
`<area>/<binary>/<kind>` for one tagged as:

| Kind | Catch2 tag | Means |
|---|---|---|
| `network` | `[online]`, `[network]` | talks to Blizzard's CDN |
| `install` | `[install]` | reads an installed game |
| `corpus` | `[corpus]` | reads game files from `Corpus/` or a directory a variable names |
| `bench` | `[bench]` | a benchmark |
| `slow` | `[slow]` | takes 10 s or more in a Release build |

`-L` and `-LE` take regexes over the labels, `-R` over the names, and they combine
with a preset:

```bash
ctest --preset all -L /casc_index_test        # one binary
ctest --preset casc -LE '/(network|corpus)$'  # an area without some kinds
ctest --preset all --rerun-failed
```

A binary can also be run directly, from the repository root. That is the way to
run hidden tests (tags starting with a dot), which CTest does not list:

```bash
build-tests/tests/wem_boolean_test "[.boolean-probe]"
```

## Parallel jobs

The committed presets set no job count. Set yours with `-j`, with the environment
variables `CMAKE_BUILD_PARALLEL_LEVEL` and `CTEST_PARALLEL_LEVEL`, or in a
`CMakeUserPresets.json` next to `CMakePresets.json`, which git ignores:

```json
{
  "version": 3,
  "buildPresets": [{ "name": "tests6", "inherits": "tests", "jobs": 6 }],
  "testPresets": [{ "name": "quick6", "inherits": "quick", "execution": { "jobs": 6 } }]
}
```

Most tests need little memory; `jpeg_test`, `deflate_test` and `mpq_semantics_test`
use 500 to 800 MB each. CTest has no memory limit of its own. On Linux,
`ulimit -v 6000000` in the shell first turns a runaway allocation into a failed
test.

## Game data

Nothing of Blizzard's is committed. The tag of a test says that its data is optional:
without it the test skips, which CTest reports as `Skipped` and not as a failure. A
test without such a tag has to have all its data in the repository.

Loose files go in `Corpus/` at the repository root, which git ignores: for example
`Corpus/MDL` (Warcraft III), `Corpus/WoW`, `Corpus/D3`, `Corpus/CASC`, `Corpus/MPQ`.
Installed games are found through Battle.net's records. These variables name other
places:

| Variable | Names |
|---|---|
| `WEM_MDX_CORPUS_DIR`, `WEM_M3_CORPUS_DIR`, `WEM_M2_CORPUS_DIR` | directories of `.mdx`, `.m3`, `.m2` for the WEM sweeps |
| `WEM_FBX_CORPUS_DIR`, `GLTF_SAMPLE_ASSETS_DIR` | directories of `.fbx` files, of the glTF sample assets |
| `M2_CORPUS_DIR`, `M3_CORPUS_DIR` | directories for the M2 and M3 parser tests |
| `M3_PHYSICS_LIST` | a list of `.m3` paths, one a line |
| `M2_DIAG_FILE` | the one `.m2` `m2_diag_test` reads |
| `WHITEOUT_CASC_D2R`, `WHITEOUT_CASC_D3`, `WHITEOUT_CASC_D4` | Diablo II: Resurrected, III and IV installs |
| `WHITEOUT_OW_PATH` | an Overwatch install |
| `WHITEOUT_STATIC_CASC_PATH` | an install with a static CASC layout (`.build.config`) |
| `WMO_WOW_DIR`, `WMO_LISTFILE` | a World of Warcraft install, a community listfile |
| `WHITEOUT_MNDX_ROOT`, `WHITEOUT_MNDX_LISTING` | a BLTE-decoded StarCraft II root, a CascLib listing to check it against |

A variable that names a path which does not exist fails the tests that read it.

`WEM_CORPUS_LIMIT`, `M3_CORPUS_LIMIT` and `WHITEOUT_RT_LIMIT` cap the number of
files a sweep reads. Variables for debugging one test are described in its source.

## Writing a test

- Register it with `whiteout_add_test` in the section of its area.
- Tag it with its kind, if it has one. A kind new to a file reaches CTest at the
  next configure.
- If it needs game data, read its path variable with `test::pathFromEnv`
  (`test_data.h`) and `SKIP` when the whole data set is absent. A file missing from
  a data set that is there, or one that does not parse, fails the test. A test that
  also checks something without the data goes untagged, and skips after those checks.
- Write files through `test::tempPath` (`test_helpers.h`). CTest runs the tests
  from the source tree, several at once.
