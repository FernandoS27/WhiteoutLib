# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
"""Parsers and writers for Blizzard model, texture and archive formats.

The library itself is the extension `whiteout._native`. This package adds what
is Python's own: a failure raises a `WhiteoutError`, a path may be any
`os.PathLike`, `load` and `save` read and write a file by its extension, and a
`Texture` converts to and from a NumPy array.
"""

from __future__ import annotations

import errno as _errno
import functools as _functools
import os as _os
import sys as _sys

from . import _native
from ._native import *  # noqa: F401,F403  textures, host types, math, Data
from ._native import _echo  # noqa: F401  the round-trip tests use it


class WhiteoutError(Exception):
    """A library call failed. `issues` holds what it reported, if anything."""

    def __init__(self, message: str, issues: list[str] | None = None):
        super().__init__(message)
        self.issues: list[str] = list(issues or [])


class ParseError(WhiteoutError):
    """Data could not be read as its format."""


class WriteError(WhiteoutError):
    """A model, texture, file or archive could not be written."""


class OpenError(WhiteoutError):
    """An archive or storage could not be opened."""


# By `tools/codegen/surface.error_kind`, as the stubs name them.
_ERRORS = {'parse': ParseError, 'write': WriteError, 'open': OpenError, '': WhiteoutError}


# ── Submodules ───────────────────────────────────────────────────────────

for _name in ('mdx', 'm2', 'm3', 'wem', 'utils', 'mpq', 'casc'):
    _module = getattr(_native, _name, None)   # mpq and casc are build options
    if _module is not None:
        globals()[_name] = _module
        _sys.modules[f'{__name__}.{_name}'] = _module

# What is bound on the extension itself belongs to the package.
for _obj in list(vars(_native).values()):
    if isinstance(_obj, type) and getattr(_obj, '__module__', None) == _native.__name__:
        try:
            _obj.__module__ = __name__
        except (AttributeError, TypeError):
            pass

# A vector container (`VectorString`, `VectorVector3f`, ...) lives in the first
# module that binds it, but each module's stub declares the ones it uses.
_modules = [_native] + [m for m in vars(_native).values() if type(m) is type(_native)]
_vectors = {n: v for m in _modules for n, v in vars(m).items()
            if n.startswith('Vector') and isinstance(v, type)}
for _module in _modules[1:]:
    for _vname, _vector in _vectors.items():
        if not hasattr(_module, _vname):
            setattr(_module, _vname, _vector)


# ── Failures and paths (`Class.__whiteout__`, emit_pybind._emit_surface) ──

def _fspath(value):
    return _os.fsdecode(value) if isinstance(value, _os.PathLike) else value


def _failure(error, where, owner, reasons, result):
    reason = ''
    issues: list[str] = []
    for source in reasons:
        if source == 'message' and isinstance(result, str):
            reason = reason or result
        elif source == 'error_param':
            reason = _native._take_reason() or reason
        elif source == 'issues' and owner is not None:
            issues = list(owner.get_issues())
        elif source == 'last_error' and owner is not None:
            reason = reason or owner.last_error()
    detail = reason or (issues[-1] if issues else '')
    return error(f'{where} failed: {detail}' if detail else f'{where} failed', issues)


def _wrap(cls, row):
    name, kinds, reasons, family, takes_path = row
    fn = getattr(cls, name)
    if hasattr(fn, '__wrapped__'):
        return   # already wrapped (the package was reloaded)
    static = isinstance(cls.__dict__.get(name), staticmethod)
    kinds = frozenset(kinds.split())
    reasons = tuple(reasons.split())
    error = _ERRORS[family]
    where = f'{cls.__name__}.{name}'

    def call(owner, args, kwargs):
        if takes_path:
            args = [_fspath(a) for a in args]
            kwargs = {k: _fspath(v) for k, v in kwargs.items()}
        result = fn(*args, **kwargs) if static else fn(owner, *args, **kwargs)
        if not kinds:
            return result
        if ('false' in kinds and result is False
                or 'empty' in kinds and result is None
                or 'message' in kinds and result is not None
                or 'parse_failed' in kinds and owner.last_parse_failed()):
            raise _failure(error, where, owner, reasons, result)
        if 'message' in kinds or ('false' in kinds and result is True):
            return None
        return result

    if static:
        @_functools.wraps(fn)
        def method(*args, **kwargs):
            return call(None, args, kwargs)
    else:
        @_functools.wraps(fn)
        def method(self, *args, **kwargs):
            return call(self, args, kwargs)
    if kinds:
        method.__doc__ = f'{fn.__doc__ or ""}\n\nRaises {error.__name__} on failure.'.lstrip()
    setattr(cls, name, staticmethod(method) if static else method)


def _install(module):
    for obj in list(vars(module).values()):
        if isinstance(obj, type):
            for row in obj.__dict__.get('__whiteout__', ()):
                _wrap(obj, row)


_install(_native)
for _name in ('mdx', 'm2', 'm3', 'wem', 'utils', 'mpq', 'casc'):
    if _name in globals():
        _install(globals()[_name])


# ── Textures and NumPy ───────────────────────────────────────────────────

# Uncompressed formats: NumPy dtype and channel count.
_TEXELS = {
    'R8': ('u1', 1), 'RG8': ('u1', 2), 'RGBA8': ('u1', 4),
    'R16': ('<u2', 1), 'RG16': ('<u2', 2), 'RGBA16': ('<u2', 4),
    'R16F': ('<f2', 1), 'RG16F': ('<f2', 2), 'RGBA16F': ('<f2', 4),
    'R32F': ('<f4', 1), 'RG32F': ('<f4', 2), 'RGBA32F': ('<f4', 4),
}


def _to_numpy(self, mip: int = 0, layer: int = 0):
    """One mip level of one layer as a new NumPy array: (height, width,
    channels), or (depth, height, width, channels) for a volume. A
    block-compressed format raises; `copy_as_format(PixelFormat.RGBA8)` first."""
    import numpy as np
    fmt = self.format()
    texel = _TEXELS.get(fmt.name)
    if texel is None:
        raise WhiteoutError(f'Texture.to_numpy: {fmt.name} is block-compressed; '
                            f'convert it with copy_as_format first')
    level = self.mip_level(mip, layer)
    shape = (level.height, level.width, texel[1])
    if level.depth > 1:
        shape = (level.depth,) + shape
    return np.frombuffer(self.mip_data(mip, layer), dtype=texel[0]).reshape(shape).copy()


def _from_numpy(array, fmt=None):
    """A 2D texture of one mip level from an array of shape (height, width) or
    (height, width, channels). Three channels gain an opaque alpha. `fmt`
    defaults to the format of the array's dtype and channels (uint8 RGBA is
    RGBA8, float32 is RGBA32F, ...)."""
    import numpy as np
    a = np.asarray(array)
    if a.ndim == 2:
        a = a[:, :, None]
    if a.ndim != 3 or a.shape[2] not in (1, 2, 3, 4):
        raise ValueError('Texture.from_numpy: expected an array of shape (height, width) '
                         f'or (height, width, 1..4), not {np.asarray(array).shape}')
    if a.shape[2] == 3:
        opaque = np.iinfo(a.dtype).max if a.dtype.kind in 'ui' else 1
        a = np.concatenate([a, np.full(a.shape[:2] + (1,), opaque, a.dtype)], axis=2)
    channels = a.shape[2]
    if fmt is None:
        fmt = next((getattr(PixelFormat, name) for name, (dtype, n) in _TEXELS.items()  # noqa: F405
                    if n == channels and np.dtype(dtype) == a.dtype.newbyteorder('<')), None)
        if fmt is None:
            raise ValueError(f'Texture.from_numpy: no pixel format holds {channels} '
                             f'channel(s) of {a.dtype}')
    texel = _TEXELS.get(fmt.name)
    if texel is None or texel[1] != channels:
        raise ValueError(f'Texture.from_numpy: {fmt.name} does not hold {channels} channel(s)')
    data = np.ascontiguousarray(a, dtype=texel[0]).reshape(-1).view(np.uint8)
    texture = Texture.create_2d(fmt, a.shape[1], a.shape[0], 1)  # noqa: F405
    texture.set_data(VectorU8(data))  # noqa: F405
    return texture


Texture.to_numpy = _to_numpy  # noqa: F405
Texture.from_numpy = staticmethod(_from_numpy)  # noqa: F405


# ── load and save ────────────────────────────────────────────────────────

_TEXTURE_PARSERS = {
    '.blp': 'BlpParser', '.dds': 'DdsParser', '.png': 'PngParser', '.jpg': 'JpegParser',
    '.jpeg': 'JpegParser', '.bmp': 'BmpParser', '.tga': 'TgaParser', '.tif': 'TiffParser',
    '.tiff': 'TiffParser', '.tex': 'TexParser',
}
_TEXTURE_WRITERS = {
    '.blp': 'BlpWriter', '.dds': 'DdsWriter', '.png': 'PngWriter', '.jpg': 'JpegWriter',
    '.jpeg': 'JpegWriter', '.bmp': 'BmpWriter', '.tga': 'TgaWriter', '.tif': 'TiffWriter',
    '.tiff': 'TiffWriter',
}


def _suffix(path: str) -> str:
    return _os.path.splitext(path)[1].lower()


def load(path):
    """Read a model (`.mdx`, `.mdl`, `.m3`, `.m3a`, `.m2`) or a texture
    (`.blp`, `.dds`, `.png`, `.jpg`, `.bmp`, `.tga`, `.tif`, `.tex`), by
    its extension. Raises ParseError when the file is not what its extension
    says, and OSError when it cannot be read."""
    path = _os.fsdecode(path)
    suffix = _suffix(path)
    if suffix == '.m2':
        # Its skins and animation files are read from the same folder.
        if not _os.path.isfile(path):
            raise FileNotFoundError(_errno.ENOENT, _os.strerror(_errno.ENOENT), path)
        folder, name = _os.path.split(_os.path.abspath(path))
        return m2.Parser().parse(OsFileSystem(folder), name)  # noqa: F405
    if suffix not in ('.mdx', '.mdl', '.m3', '.m3a') and suffix not in _TEXTURE_PARSERS:
        raise ValueError(f'load: no reader for {suffix or "a file without an extension"}')
    with open(path, 'rb') as f:
        data = f.read()
    if suffix in ('.mdx', '.mdl'):
        kind = mdx.MDLXFormat.MDL if suffix == '.mdl' else mdx.MDLXFormat.MDX
        return mdx.Parser().parse(data, kind)
    if suffix in ('.m3', '.m3a'):
        return m3.Parser().parse(data)
    return getattr(_native, _TEXTURE_PARSERS[suffix])().parse(data)


def save(value, path) -> None:
    """Write a model (`mdx.Model` to `.mdx` or `.mdl`, `m3.Model`, `m2.Model`)
    or a `Texture` (`.blp`, `.dds`, `.png`, `.jpg`, `.bmp`, `.tga`, `.tif`),
    the format chosen by the extension. Raises WriteError on failure."""
    path = _os.fsdecode(path)
    suffix = _suffix(path)
    if isinstance(value, mdx.Model):
        mdx.Writer().write(path, value)
    elif isinstance(value, m3.Model):
        m3.Writer().write(path, value)
    elif isinstance(value, m2.Model):
        folder, name = _os.path.split(_os.path.abspath(path))
        m2.Writer().write(OsFileSystem(folder), name, value)  # noqa: F405
    elif isinstance(value, Texture):  # noqa: F405
        name = _TEXTURE_WRITERS.get(suffix)
        if name is None:
            raise ValueError(f'save: no texture writer for {suffix or "a file without an extension"}')
        writer = getattr(_native, name)()
        data = writer.write(value)
        if not data:
            issues = list(writer.get_issues()) if hasattr(writer, 'get_issues') else []
            raise WriteError(f'{name}.write failed' + (f': {issues[-1]}' if issues else ''), issues)
        with open(path, 'wb') as f:
            f.write(data)
    else:
        raise TypeError(f'save: cannot write a {type(value).__name__}')


del _name, _module, _obj, _modules, _vectors, _vname, _vector
