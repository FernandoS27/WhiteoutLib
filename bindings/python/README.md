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

The wheel is the `whiteout` package around one extension module
(`whiteout/_native.*.pyd` on Windows, `.so` on Linux / macOS) with the
library linked into it; NumPy is its only Python dependency. It uses the system for the rest: the Microsoft Visual C++
runtime on Windows, and on Linux, for `SimpleHttpHandler` only, libcurl.

---

## Install

```bash
pip install whiteout
```

The package ships its type stubs inline (PEP 561, `py.typed`), so PyCharm,
VS Code / Pyright, and mypy get autocomplete and type checking.

---

## Quick start

Every example below runs as a test (`tests/python/test_readme.py`), in a
folder holding the files it opens; those that need a game install or the
network are only compiled.

```python
from pathlib import Path

import whiteout as w

# ── Any model or texture, by its extension ──────────────────────────────
model = w.load("model.mdx")             # also .mdl .m3 .m2 .blp .dds .png ...
w.save(model, "model.mdl")              # the extension picks the format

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
for name in ("models/character.m2", "models/character00.skin"):
    fs.add_file(name, Path(name).read_bytes())
m2_model = w.m2.Parser().parse(fs, "models/character.m2")

# Real-disk variant (uses the host extras):
disk_fs = w.OsFileSystem("models")
m2_model = w.m2.Parser().parse(disk_fs, "character.m2")

# ── M3 (StarCraft II / HotS) ────────────────────────────────────────────
m3_model = w.m3.Parser().parse(Path("model.m3"))     # a path, or its bytes

# ── Textures ────────────────────────────────────────────────────────────
tex = w.BlpParser().parse(open("texture.blp", "rb").read())
print(f"{tex.width()}x{tex.height()}")
png_bytes = w.PngWriter().write(tex)

# ── Math types: positional or keyword, pretty-printed ──────────────────
v = w.Vector3f(1.0, 2.0, 3.0)
q = w.Quaternion(x=0, y=0, z=0, w=1)
print(repr(v))                  # Vector3f(x=1, y=2, z=3)
```

A call that fails raises (see "Errors" below). A parse that succeeds with
warnings returns the model; the warnings are on `parser.get_issues()`.

---

## Errors

Every failure raises a `whiteout.WhiteoutError`, and `issues` holds what the
library reported:

| Raised by | Error |
|---|---|
| `parse` that produced no model (wrong or damaged file) | `ParseError` |
| `write`, `save`, `write_file` that could not write | `WriteError` |
| `Storage.open`, `open_online` | `OpenError` |
| anything else (`generate_mipmaps`, `split_channels`, ...) | `WhiteoutError` |

```python
try:
    model = w.mdx.Parser().parse(b"not a model", w.mdx.MDLXFormat.MDX)
except w.ParseError as e:
    print(e, e.issues)
```

A call that only reports success (`write`, `write_file`, `save`) returns
`None`. A lookup whose miss is normal (`read_file` of a name not in an
archive) still returns `None` and does not raise.

## Paths

Every parameter that names a file takes a `str` or any `os.PathLike`
(`pathlib.Path`). Keyword arguments are snake_case:
`w.Texture.create_2d(fmt=w.PixelFormat.RGBA8, width=64, height=64)`.

## A file system in Python

The M2 parser and writer read sibling files through a
`VirtualPathFileSystem`. Subclass it to serve them from anywhere:

```python
import zipfile

class ZipFileSystem(w.VirtualPathFileSystem):
    def __init__(self, archive):
        super().__init__()
        self.archive = archive

    def read_file(self, path):                # bytes; b"" when missing
        return self.archive.read(path.replace("\\", "/"))

    def file_exists(self, path):
        return path.replace("\\", "/") in self.archive.namelist()

model = w.m2.Parser().parse(ZipFileSystem(zipfile.ZipFile("models.zip")), "a.m2")
```

An exception in an override is reported through `sys.unraisablehook`, and
the library sees a missing file.

## Textures and NumPy

```python
texture = w.load("texture.blp")
pixels = texture.to_numpy()                  # (height, width, channels)
texture = w.Texture.from_numpy(pixels)       # uint8 RGBA -> RGBA8, float32 -> RGBA32F, ...
```

A block-compressed texture converts first:
`texture.copy_as_format(w.PixelFormat.RGBA8).to_numpy()`.

---

## Models are Python values

A parsed model, and every struct in it (`Bone`, `Geoset`, `Sequence`, …), is
a plain Python object (base class `whiteout.Data`): its fields were copied
out of C++ when `parse` returned, and are copied back in when you pass it to
`write`. Nothing in it points into the library, so you can keep any part of
it, change it freely, compare (`==`) and `copy.deepcopy` it.

- A list of structs is a Python `list` (`model.bones.append(w.mdx.Bone())`).
- A list of numbers, math values (`Vector3f`, `Quaternion`, …) or colours
  is a NumPy array the value owns: shape `(N,)`, or `(N, k)` for `k`
  components. A byte blob is `bytes`.
- Structs are built with keywords; a field left out keeps the library's
  default: `w.mdx.Sequence(name="Stand", interval_end=1000)`.

```python
import numpy as np

model = w.load("model.mdx")
pivots = model.pivot_points          # (N, 3) float32, owned by `model`
pivots *= 2                          # changes the value; `write` takes it
model.pivot_points = np.vstack([pivots, [[0, 0, 1]]])   # grow by assigning
```

A field holding something that does not fit raises when the value goes back
into C++, naming the field: `TypeError: Model.bones[2].node.name: expected
str, got int`.

---

## Archives (MPQ + CASC)

```python
import whiteout as w

# ── MPQ (Warcraft III, WoW Classic) ─────────────────────────────────────
with w.mpq.Storage.open("war3.mpq") as mpq:     # closed at the end of `with`
    data = mpq.read_file("textures/character/footman.blp")
    tex = w.BlpParser().parse(data)
```

<!-- readme: compile only, needs a CASC install -->
```python
# ── CASC (WoW retail, Diablo, Overwatch) — local install ────────────────
with w.casc.Storage.open("/path/to/Game") as casc:
    print(f"{casc.total_file_count()} files indexed")
    data = casc.read_file("World/Maps/Azeroth/Azeroth_31_46.adt")
```

A storage that cannot be opened raises `OpenError`, with the reason.

`casc.Storage.open` accepts an optional `WorkerPool` for parallel BLTE
decoding:

<!-- readme: compile only, needs a CASC install -->
```python
pool = w.SimpleThreadPool(8)
casc = w.casc.Storage.open("/path/to/Game", pool)
```

### Online CASC

`open_online` reads a product straight from Blizzard's CDN. It needs an
`HttpHandler`: `SimpleHttpHandler`, or your own subclass.

<!-- readme: compile only, needs the network -->
```python
try:
    casc = w.casc.Storage.open_online(
        "w3", w.SimpleHttpHandler(), region="eu",
        cache_dir="casc-cache", pool=w.SimpleThreadPool(8),
    )
except w.OpenError:
    print(f"error code {w.casc.Storage.last_error()}")
    raise
```

Your own handler subclasses `HttpHandler`:

<!-- readme: compile only, needs the network -->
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

The wheel is the `whiteout` package, its stubs inline (PEP 561 marker file
`py.typed`):

```
whiteout/
├── __init__.py       the Python layer: errors, paths, load and save, NumPy
├── _native.*.pyd     the extension (`.so` on Linux and macOS)
├── py.typed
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

```bash
python -m tools.codegen.codegen all --only python
```

---

## Layout

```
bindings/python/
├── CMakeLists.txt          pybind11_add_module target (`whiteout._native`).
├── whiteout/               The package: __init__.py (the Python layer),
│                           __init__.pyi and py.typed.
├── module.cpp              Hand-written umbrella: PYBIND11_MODULE, file
│                           systems, HTTP handler, submodule wiring.
├── *_bindings.cpp          AUTOGENERATED by `tools/codegen/emit_pybind.py`.
├── *_data.{h,cpp}          AUTOGENERATED by `tools/codegen/emit_py_data.py`.
└── README.md               (this file)
```

The `*_bindings.cpp` files carry an `AUTOGENERATED` banner — change the
C++ headers (or `tools/codegen/modules/`) and re-run codegen rather than
hand-editing.

---

## Memory & exception model

- **No exceptions** from the C++ side. The library is built with
  `-fno-exceptions` and reports failure by its return values; the
  package's Python layer raises `WhiteoutError` from them (see "Errors").
- **Automatic lifetime** — pybind11 manages ownership; you don't have
  to call `.delete()` like in the WASM bindings.
- **HTTP callbacks** run on the handler's worker threads. An exception one
  raises is reported through `sys.unraisablehook`; the handler carries on.
  The same goes for your own `HttpHandler`: the request it raised on fails.
- **A model is a copy.** Changing a value changes nothing in C++ until you
  pass it back (see "Models are Python values" above).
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
| Subclassing `HttpHandler` in Python crashes              | The trampoline keeps Python alive on the C++ side — make sure the handler isn't garbage-collected while CASC is still using it. |

---

## See also

- [`bindings/wasm/README.md`](https://github.com/FernandoS27/WhiteoutLib/blob/master/bindings/wasm/README.md) — the browser / Node.js sibling bindings.
- [`tests/python/`](https://github.com/FernandoS27/WhiteoutLib/tree/master/tests/python) — pytest suite covering every binding category.
- [`tools/codegen/README.md`](https://github.com/FernandoS27/WhiteoutLib/blob/master/tools/codegen/README.md) — how the `*_bindings.cpp` and `.pyi` files are generated.

## License

BSD-3-Clause
