# SPDX-License-Identifier: BSD-3-Clause
# Hand-maintained: the surface of `whiteout/__init__.py` and of
# `bindings/python/module.cpp` (math types, file systems, threading, HTTP).
# The per-format submodules' stubs are generated (`codegen ... --backend pyi`)
# and installed beside this file.

from __future__ import annotations

import os
from typing import Any, ClassVar, Iterable, Iterator, Sequence, TypeVar, overload

from typing_extensions import Self

from . import mdx as mdx
from . import m2 as m2
from . import m3 as m3
from . import wem as wem
from . import mpq as mpq
from . import casc as casc
from . import utils as utils


# ── Errors ────────────────────────────────────────────────────────────────

class WhiteoutError(Exception):
    """A library call failed. `issues` holds what it reported, if anything."""
    issues: list[str]
    def __init__(self, message: str, issues: list[str] | None = None) -> None: ...

class ParseError(WhiteoutError):
    """Data could not be read as its format."""

class WriteError(WhiteoutError):
    """A model, texture, file or archive could not be written."""

class OpenError(WhiteoutError):
    """An archive or storage could not be opened."""


# ── load and save ─────────────────────────────────────────────────────────

def load(path: str | os.PathLike[str]) -> mdx.Model | m3.Model | m2.Model | Texture:
    """Read a model (`.mdx`, `.mdl`, `.m3`, `.m3a`, `.m2`) or a texture
    (`.blp`, `.dds`, `.png`, `.jpg`, `.bmp`, `.tga`, `.tif`, `.tex`), by
    its extension. Raises ParseError when the file is not what its extension
    says, and OSError when it cannot be read."""

def save(value: mdx.Model | m3.Model | m2.Model | Texture, path: str | os.PathLike[str]) -> None:
    """Write a model (`mdx.Model` to `.mdx` or `.mdl`, `m3.Model`, `m2.Model`)
    or a `Texture` (`.blp`, `.dds`, `.png`, `.jpg`, `.bmp`, `.tga`, `.tif`),
    the format chosen by the extension. Raises WriteError on failure."""


# ── Data classes ──────────────────────────────────────────────────────────
# Base of every data class (`bindings/python/py_wire.h`).

class Data:
    """A value the library reads or writes: its fields, copied into C++ and
    back on each call, so nothing in it is shared with the library.

    Construct with keywords (`Bone(name="Root")`); a field not named keeps
    the library's default. Equal when every field is (NumPy arrays by
    value); `copy.copy` and `copy.deepcopy` copy it."""
    _fields: ClassVar[tuple[str, ...]]
    __match_args__: ClassVar[tuple[str, ...]]
    def __init__(self, **fields: Any) -> None: ...
    def __eq__(self, other: object) -> bool: ...
    def __copy__(self) -> Self: ...
    def __deepcopy__(self, memo: dict[int, Any]) -> Self: ...

_D = TypeVar("_D", bound=Data)

def _echo(value: _D) -> _D:
    """A data value read into C++ and written back: the round-trip tests."""


# ── Shared math types ─────────────────────────────────────────────────────
# Bound at root in `module.cpp` (re-exported from mdx_bindings.cpp). Values:
# equal by component, and `copy.copy` / `copy.deepcopy` copy them.

class Vector2f:
    x: float
    y: float
    def __init__(self, x: float = ..., y: float = ...) -> None: ...
    def __eq__(self, other: object) -> bool: ...
    def __copy__(self) -> Vector2f: ...
    def __deepcopy__(self, memo: dict[int, Any]) -> Vector2f: ...

class Vector3f:
    x: float
    y: float
    z: float
    def __init__(self, x: float = ..., y: float = ..., z: float = ...) -> None: ...
    def __eq__(self, other: object) -> bool: ...
    def __copy__(self) -> Vector3f: ...
    def __deepcopy__(self, memo: dict[int, Any]) -> Vector3f: ...

class Vector4f:
    x: float
    y: float
    z: float
    w: float
    def __init__(self, x: float = ..., y: float = ..., z: float = ..., w: float = ...) -> None: ...
    def __eq__(self, other: object) -> bool: ...
    def __copy__(self) -> Vector4f: ...
    def __deepcopy__(self, memo: dict[int, Any]) -> Vector4f: ...

class Quaternion:
    x: float
    y: float
    z: float
    w: float
    def __init__(self, x: float = ..., y: float = ..., z: float = ..., w: float = ...) -> None: ...
    def __eq__(self, other: object) -> bool: ...
    def __copy__(self) -> Quaternion: ...
    def __deepcopy__(self, memo: dict[int, Any]) -> Quaternion: ...

class Matrix44f:
    """A 4x4 float matrix, row-major: `m[row, col]`. `numpy.asarray(m)` is a
    4x4 float32 view of it."""
    @overload
    def __init__(self) -> None: ...
    @overload
    def __init__(self, rows: Sequence[Sequence[float]]) -> None: ...
    @staticmethod
    def identity() -> Matrix44f: ...
    def __getitem__(self, index: tuple[int, int]) -> float: ...
    def __setitem__(self, index: tuple[int, int], value: float) -> None: ...
    def to_list(self) -> list[list[float]]: ...


# ── Texture surface ───────────────────────────────────────────────────────
# `Texture`, `PixelFormat` and the per-format parsers and writers are bound on
# `whiteout` itself; their codegen'd stubs are re-exported here.

from .textures import *


# ── Virtual filesystems ───────────────────────────────────────────────────

class VirtualPathFileSystem:
    """A file system the library reads through (M2 siblings, archives).
    Subclass it and override `read_file`, `file_exists` and, to be written
    to, `write_file`; a method not overridden reads as missing. A raise in an
    override is reported as unraisable and the library sees a missing file.
    Concrete subclasses: InMemoryFileSystem, OsFileSystem, mpq.FileSystem."""
    def __init__(self) -> None: ...
    def read_file(self, path: str) -> bytes:
        """The file's contents; empty when it is missing."""
    def write_file(self, path: str, data: Any) -> bool | None:
        """Write a file (`data` is bytes); False when it could not be written."""
    def file_exists(self, path: str) -> bool: ...
    def list_directory(self, path: str) -> Iterable[tuple[str, bool]]:
        """`(name, is_directory)` for each entry."""

class InMemoryFileSystem(VirtualPathFileSystem):
    def __init__(self) -> None: ...
    def add_file(self, path: str, data: bytes, /) -> None: ...

class OsFileSystem(VirtualPathFileSystem):
    """VirtualPathFileSystem backed by the host disk.

    Construct with a root directory; subsequent reads / writes resolve
    `root_path / path`. Suitable for feeding M2/CASC/MPQ parsers
    directly without staging files into an in-memory map first."""
    def __init__(self, root_path: str) -> None: ...
    def read_file(self, path: str | os.PathLike[str]) -> bytes: ...
    def write_file(self, path: str | os.PathLike[str], data: bytes) -> None:
        """Raises WriteError on failure."""
    def file_exists(self, path: str | os.PathLike[str]) -> bool: ...


# ── Threading ─────────────────────────────────────────────────────────────

class WorkerPool:
    """Abstract worker pool. Concrete subclass: SimpleThreadPool."""

class SimpleThreadPool(WorkerPool):
    """std::thread-backed worker pool. Pass to pool-aware library calls
    (Texture.generate_mipmaps, mpq.Storage.open, ...) to parallelise
    BC7 encode / Kaiser mip filtering / archive decompression."""
    def __init__(self, n_threads: int) -> None: ...
    def wait_idle(self) -> None: ...
    def thread_count(self) -> int: ...

class JobGroup:
    """Counter-based completion latch for grouped jobs. `wait` releases the
    GIL, so `done` may be called from another thread or from a callback."""
    def __init__(self) -> None: ...
    def add(self, n: int = ...) -> None: ...
    def done(self) -> None: ...
    def wait(self) -> None: ...
    def is_ready(self) -> bool: ...


# ── HTTP ──────────────────────────────────────────────────────────────────

from typing import Callable

HTTP_CAPABILITY_NONE: int
HTTP_CAPABILITY_HTTP2_MULTIPLEXING: int

class HttpResponse(Data):
    """HTTP response payload returned by an HttpHandler callback."""
    status_code: int
    body: bytes
    error: str
    def __init__(
        self,
        *,
        status_code: int = ...,
        body: bytes = ...,
        error: str = ...,
    ) -> None: ...

class HttpHandler:
    """Abstract HTTP handler. Subclass and implement ``get_async`` (and
    optionally ``get_range_async`` / ``capabilities``) to plug a Python
    HTTP client into CASC online storage. The ``complete`` argument is a
    callable ``(HttpResponse) -> None`` that MUST be invoked exactly once
    per request."""
    def __init__(self) -> None: ...
    def capabilities(self) -> int: ...
    def get_async(
        self,
        url: str,
        complete: Callable[[HttpResponse], None],
    ) -> None: ...
    def get_range_async(
        self,
        url: str,
        start: int,
        end: int,
        complete: Callable[[HttpResponse], None],
    ) -> None: ...

class SimpleHttpHandler(HttpHandler):
    """Concrete HttpHandler using WinHTTP (Windows) or libcurl (Linux /
    macOS). Runs requests on an internal worker pool; ``n_threads``
    controls the max number of in-flight requests."""
    def __init__(self, n_threads: int = 4) -> None: ...
