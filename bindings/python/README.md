# whiteout

Python bindings for [WhiteoutLib](https://github.com/FernandoS27/WhiteoutLib) —
pure-C++ parsers and writers for Blizzard model, texture, and archive
formats.

| Domain    | Formats / surface                                                                |
| --------- | -------------------------------------------------------------------------------- |
| Models    | MDX / MDL (Warcraft III), M2 (WoW), M3 (StarCraft II / HotS)                     |
| Textures  | BLP, DDS, PNG, JPEG, BMP, TGA, GIF (write), APNG                                 |
| Archives  | MPQ (read + write), CASC (local installs and CDN)                                |
| WEM       | `whiteout.wem`, the editable model document                                      |
| Host extras | `OsFileSystem` (disk I/O), `SimpleThreadPool`, subclassable `HttpHandler`      |
| Math      | `Vector{2,3,4}f`, `Quaternion`, `Matrix33f`, `Matrix44f` — NumPy-friendly        |

The wheel is a single extension module (`whiteout.pyd` on Windows, `.so` on
Linux / macOS) with the library linked into it; NumPy is its only Python
dependency. It uses the system for the rest: the Microsoft Visual C++
runtime on Windows, and on Linux, for `SimpleHttpHandler` only, libcurl.

---

## Install

```bash
pip install whiteout
```

The package ships PEP 561 type stubs (`whiteout-stubs/`), so PyCharm,
VS Code / Pyright, and mypy get autocomplete and type checking.

---

## Quick start

```python
import whiteout as w

# ── MDX (Warcraft III) ──────────────────────────────────────────────────
# Field names are snake_case in Python (camelCase in C++); enums are
# UPPER_SNAKE_CASE.
parser = w.mdx.Parser()
model = parser.parse(open("model.mdx", "rb").read(), w.mdx.MDLXFormat.MDX)
print(f"{model.model_name} v{model.version}: {len(model.geosets)} geosets")
if parser.has_issues():
    for issue in parser.get_issues():
        print(f"  warning: {issue}")

# Encode as MDL text (HiveWorkshop dialect):
mdl_bytes = w.mdx.Writer().write(
    model, w.mdx.MDLXFormat.MDL, w.mdx.MdlFormat.HIVEWORKSHOP,
)

# ── M2 (WoW) — multi-file via in-memory FS or disk ──────────────────────
fs = w.InMemoryFileSystem()
fs.add_file("models/character.m2",     open("character.m2",     "rb").read())
fs.add_file("models/character00.skin", open("character00.skin", "rb").read())
m2_model = w.m2.Parser().parse(fs, "models/character.m2")

# Real-disk variant (uses the host extras):
disk_fs = w.OsFileSystem("C:/path/to/models")
m2_model = w.m2.Parser().parse(disk_fs, "character.m2")

# ── M3 (StarCraft II / HotS) ────────────────────────────────────────────
m3_model = w.m3.Parser().parse(open("model.m3", "rb").read())

# ── Textures ────────────────────────────────────────────────────────────
tex = w.BlpParser().parse(open("texture.blp", "rb").read())
print(f"{tex.width()}x{tex.height()}")
png_bytes = w.PngWriter().write(tex)

# ── Math types: positional or keyword, pretty-printed ──────────────────
v = w.Vector3f(1.0, 2.0, 3.0)
q = w.Quaternion(x=0, y=0, z=0, w=1)
print(repr(v))                  # Vector3f(x=1, y=2, z=3)
```

The library is **exception-free**: a corrupt file produces a best-effort
result plus issues on `parser.get_issues()`, not a Python exception.

---

## NumPy zero-copy access

Vectors of primitive types (`u8`/`u16`/`u32`/`f32`/…) and the standard
math types (`Vector2f`, `Vector3f`, `Vector4f`, `Quaternion`, `ColorBGRA`)
expose the buffer protocol. `np.asarray(vec)` returns a view that shares
memory with the underlying C++ `std::vector` — **no copy**, mutations
write through.

```python
import numpy as np

# 1D buffer for primitive vectors: shape = (N,)
keys = np.asarray(track.keys)             # dtype=float32
keys[:] *= 2                              # writes through to C++

# 2D buffer for math-struct vectors: shape = (N, components)
pivots   = np.asarray(model.pivot_points) # shape=(N, 3), dtype=float32
tangents = np.asarray(geo.tangents)       # shape=(N, 4), dtype=float32
```

**Caveat — resize invalidates the view.** `append` / `extend` / `clear`
may reallocate the C++ buffer, in which case the previously-acquired
numpy view points at freed memory. Re-acquire (`np.asarray(vec)`) after
any size-changing operation.

---

## Archives (MPQ + CASC)

```python
import whiteout as w

# ── MPQ (Warcraft III, WoW Classic) ─────────────────────────────────────
mpq = w.mpq.Storage.open("war3.mpq")
try:
    data = mpq.read_file("textures/character/footman.blp")
    tex = w.BlpParser().parse(data)
finally:
    mpq.close()

# ── CASC (WoW retail, Diablo, Overwatch) — local install ────────────────
casc = w.casc.Storage.open("/path/to/Game")
try:
    print(f"{casc.total_file_count()} files indexed")
    data = casc.read_file("World/Maps/Azeroth/Azeroth_31_46.adt")
finally:
    casc.close()
```

`casc.Storage.open` accepts an optional `WorkerPool` for parallel BLTE
decoding:

```python
pool = w.SimpleThreadPool(8)
casc = w.casc.Storage.open("/path/to/Game", pool)
```

### Online CASC

`open_online` reads a product straight from Blizzard's CDN. It needs an
`HttpHandler`: `SimpleHttpHandler`, or your own subclass.

```python
casc = w.casc.Storage.open_online(
    "w3", w.SimpleHttpHandler(), region="eu",
    cache_dir="casc-cache", pool=w.SimpleThreadPool(8),
)
if casc is None:
    raise RuntimeError(f"open failed: {w.casc.Storage.last_error()}")
```

Your own handler subclasses `HttpHandler`:

```python
import urllib.error
import urllib.request

class UrllibHandler(w.HttpHandler):
    def get_async(self, url, complete):
        self._send(urllib.request.Request(url), complete)

    def get_range_async(self, url, start, end, complete):
        headers = {"Range": f"bytes={start}-{end}"}
        self._send(urllib.request.Request(url, headers=headers), complete)

    def _send(self, request, complete):
        try:
            with urllib.request.urlopen(request, timeout=30) as reply:
                complete(w.HttpResponse(status_code=reply.status, body=reply.read()))
        except urllib.error.HTTPError as e:
            complete(w.HttpResponse(status_code=e.code))

casc = w.casc.Storage.open_online("w3", UrllibHandler(), region="eu")
```

Call `complete` once per request, from any thread. The storage keeps the
handler and the pool alive.

---

## Threaded texture pipelines

```python
import whiteout as w

pool = w.SimpleThreadPool(8)
tex  = w.PngParser().parse(open("source.png", "rb").read())

tex.generate_mipmaps(pool)                  # fans out across the pool
tex.format(w.PixelFormat.BC7)               # in-place transcode
open("out.dds", "wb").write(w.DdsWriter().write(tex))
```

Without a pool `generate_mipmaps` runs on the calling thread — slower but
correct.

---

## Types & stubs

The wheel ships `whiteout-stubs/` (PEP 561 marker file `py.typed`):

```
whiteout-stubs/
├── __init__.pyi      whiteout.* (math types, filesystems, threading, HTTP)
├── mdx.pyi           whiteout.mdx
├── m2.pyi            whiteout.m2
├── m3.pyi            whiteout.m3
├── wem.pyi           whiteout.wem
├── textures.pyi      Texture, PixelFormat, parsers, writers (all on whiteout.*)
├── mpq.pyi           whiteout.mpq
├── casc.pyi          whiteout.casc
└── utils.pyi         whiteout.utils
```

A type-checker reads these without loading the native extension.

---

## Building from source

Requires Python ≥ 3.10, a C++ 20 toolchain (MSVC 2022 / Clang 16+ /
GCC 13+) and CMake. From the repo root:

```bash
pip install .
```

pip fetches pybind11 and libclang for the build, which also generates the
`.pyi` stubs. The `*_bindings.cpp` files are committed; regenerate them after
changing a C++ header:

```pwsh
foreach ($mod in 'mdx','m2','m3','textures','mpq','utils','host','casc') {
    python -m tools.codegen.codegen $mod --backend pybind11
}
```

---

## Layout

```
bindings/python/
├── CMakeLists.txt          pybind11_add_module target.
├── module.cpp              Hand-written umbrella: PYBIND11_MODULE, math
│                           types, InMemoryFileSystem, submodule wiring.
├── *_bindings.cpp          AUTOGENERATED by `tools/codegen/emit_pybind.py`.
└── README.md               (this file)
```

The `*_bindings.cpp` files carry an `AUTOGENERATED` banner — change the
C++ headers (or `tools/codegen/modules/`) and re-run codegen rather than
hand-editing.

---

## Memory & exception model

- **No exceptions** from the C++ side. The library is built with
  `-fno-exceptions`; parsing or writing a corrupt input never throws.
  Issues are surfaced through `parser.has_issues()` / `get_issues()`.
- **Automatic lifetime** — pybind11 manages ownership; you don't have
  to call `.delete()` like in the WASM bindings.
- **HTTP callbacks** run on the handler's worker threads. An exception one
  raises is reported through `sys.unraisablehook`; the handler carries on.
  The same goes for your own `HttpHandler`: the request it raised on fails.
- **Buffer views are not stable across resize.** See the NumPy caveat
  above — re-acquire the view after any operation that may reallocate.
- **Native exceptions in Python** — programming errors that *do* abort
  (out-of-range access on a custom optional, etc.) surface as
  `RuntimeError`, not a clean Python exception, because the library is
  exception-free internally. This is rare in normal API use.

---

## Troubleshooting

| Symptom                                                  | Cause / fix                                                                                              |
| -------------------------------------------------------- | -------------------------------------------------------------------------------------------------------- |
| `ImportError: DLL load failed` (Windows)                 | Missing VC++ 2022 runtime. Install [Microsoft VC++ Redistributable x64](https://aka.ms/vs/17/release/vc_redist.x64.exe). |
| `libcurl: not installed on this system` (Linux)          | `SimpleHttpHandler` loads libcurl when first used. Install it (`libcurl4` on Debian/Ubuntu, `libcurl` on Fedora). |
| `AttributeError: module 'whiteout' has no attribute 'X'` | Stub / runtime drift. Reinstall (`pip install --force-reinstall whiteout`) to align stubs and `.pyd`.   |
| `RuntimeError: Cannot register type 'X' twice`           | Two binding TUs registered the same type. Hits only source builds — re-run codegen and rebuild.          |
| NumPy view returns garbage after `.append(...)`          | The C++ vector reallocated and the view points at freed memory. Re-acquire with `np.asarray(vec)`.       |
| Subclassing `HttpHandler` in Python crashes              | The trampoline keeps Python alive on the C++ side — make sure the handler isn't garbage-collected while CASC is still using it. |

---

## See also

- [`bindings/wasm/README.md`](https://github.com/FernandoS27/WhiteoutLib/blob/master/bindings/wasm/README.md) — the browser / Node.js sibling bindings.
- [`tests/python/`](https://github.com/FernandoS27/WhiteoutLib/tree/master/tests/python) — pytest suite covering every binding category.
- [`tools/codegen/README.md`](https://github.com/FernandoS27/WhiteoutLib/blob/master/tools/codegen/README.md) — how the `*_bindings.cpp` and `.pyi` files are generated.

## License

BSD-3-Clause
