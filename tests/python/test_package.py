# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
"""The `whiteout` package around the `_native` extension (P6): errors raised
from the library's failure reports, `os.PathLike` paths, context managers,
a file system written in Python, textures as NumPy arrays, `load` and `save`."""

from __future__ import annotations

import copy
import sys
from pathlib import Path

import numpy as np
import pytest

import whiteout as w


# ── Layout ────────────────────────────────────────────────────────────────

def test_the_extension_lives_in_the_package() -> None:
    assert w._native.__name__ == "whiteout._native"
    import whiteout.mdx
    from whiteout.m3 import Model

    assert whiteout.mdx is w.mdx
    assert Model is w.m3.Model


def test_types_name_their_public_module() -> None:
    assert w.mdx.Model.__module__ == "whiteout.mdx"
    assert w.mdx.Parser.__module__ == "whiteout.mdx"
    assert w.Texture.__module__ == "whiteout"
    assert w.MipLevel.__module__ == "whiteout"


# ── Failures raise ────────────────────────────────────────────────────────

def test_a_failed_parse_raises_with_the_parsers_issues() -> None:
    parser = w.mdx.Parser()
    with pytest.raises(w.ParseError) as raised:
        parser.parse(b"junk", w.mdx.MDLXFormat.MDX)
    assert raised.value.issues == list(parser.get_issues())
    assert "MDLX" in str(raised.value)
    assert isinstance(raised.value, w.WhiteoutError)


def test_a_parse_with_warnings_returns_the_model() -> None:
    model = w.m3.Parser().parse(w.m3.Writer().write(w.m3.Model()))
    assert isinstance(model, w.m3.Model)


def test_a_failed_write_raises_and_a_good_one_returns_none(tmp_path: Path) -> None:
    model = w.mdx.Model()
    assert w.mdx.Writer().write(tmp_path / "a.mdx", model) is None
    with pytest.raises(w.WriteError):
        w.mdx.Writer().write(tmp_path / "no-such-folder" / "a.mdx", model)
    with pytest.raises(w.WriteError):
        w.m3.Writer().write(tmp_path / "no-such-folder" / "a.m3", w.m3.Model())


def test_a_failed_open_raises_with_the_reason(tmp_path: Path) -> None:
    with pytest.raises(w.OpenError) as raised:
        w.mpq.Storage.open(tmp_path / "missing.mpq")
    assert str(raised.value) != "Storage.open failed"
    with pytest.raises(w.OpenError) as raised:
        w.casc.Storage.open(tmp_path)
    assert str(raised.value) != "Storage.open failed"


def test_a_failure_message_raises() -> None:
    texture = w.Texture.create_2d(w.PixelFormat.RGBA8, 4, 4, 1)
    assert texture.generate_mipmaps(3) is None
    assert texture.mip_count() == 3
    with pytest.raises(w.WhiteoutError):
        texture.generate_mipmaps(99)


def test_a_failure_is_documented() -> None:
    assert "Raises ParseError on failure." in w.mdx.Parser.parse.__doc__
    assert "Raises OpenError on failure." in w.mpq.Storage.open.__doc__


# ── Paths and keywords ────────────────────────────────────────────────────

def test_paths_take_path_like_objects(tmp_path: Path) -> None:
    model = w.mdx.Model()
    model.model_name = "pathlike"
    w.mdx.Writer().write(file_path=tmp_path / "k.mdx", mdlx=model)
    assert w.mdx.Parser().parse(file_path=tmp_path / "k.mdx").model_name == "pathlike"


def test_keywords_are_snake_case() -> None:
    texture = w.Texture.create_2d(fmt=w.PixelFormat.RGBA8, width=2, height=3, mip_count=1)
    assert (texture.width(), texture.height()) == (2, 3)


# ── Context managers ──────────────────────────────────────────────────────

def test_a_storage_closes_at_the_end_of_with() -> None:
    with w.mpq.Storage.create() as storage:
        storage.write_file("a.txt", b"abc")
        assert storage.read_file("a.txt") == b"abc"
    assert storage.read_file("a.txt") is None


def test_with_returns_the_storage_itself() -> None:
    storage = w.casc.StorageWritable.create()
    with storage as same:
        assert same is storage


# ── A file system written in Python ───────────────────────────────────────

class _DictFileSystem(w.VirtualPathFileSystem):
    def __init__(self) -> None:
        super().__init__()
        self.files: dict[str, bytes] = {}

    def read_file(self, path):
        return self.files.get(path, b"")

    def write_file(self, path, data):
        self.files[path] = bytes(data)
        return True

    def file_exists(self, path):
        return path in self.files


def test_the_library_reads_and_writes_a_python_file_system() -> None:
    fs = _DictFileSystem()
    model = w.m2.Model()
    model.model_name = "from python"
    w.m2.Writer().write(fs, "a.m2", model)
    assert "a.m2" in fs.files
    assert w.m2.Parser().parse(fs, "a.m2").model_name == "from python"


def test_a_raising_file_system_reads_as_missing(monkeypatch) -> None:
    class Broken(w.VirtualPathFileSystem):
        def read_file(self, path):
            raise RuntimeError("broken file system")

        def file_exists(self, path):
            return True

    # The library has no exceptions: the raise is reported, not propagated.
    reported = []
    monkeypatch.setattr(sys, "unraisablehook", reported.append)
    with pytest.raises(w.ParseError):
        w.m2.Parser().parse(Broken(), "a.m2")
    assert [str(r.exc_value) for r in reported] == ["broken file system"]


# ── Textures and NumPy ────────────────────────────────────────────────────

def test_rgb_gains_an_opaque_alpha() -> None:
    pixels = np.zeros((4, 8, 3), np.uint8)
    pixels[..., 0] = 200
    texture = w.Texture.from_numpy(pixels)
    assert texture.format() == w.PixelFormat.RGBA8
    assert (texture.width(), texture.height()) == (8, 4)
    back = texture.to_numpy()
    assert back.shape == (4, 8, 4)
    np.testing.assert_array_equal(back[..., :3], pixels)
    assert (back[..., 3] == 255).all()


@pytest.mark.parametrize("dtype, channels, fmt", [
    (np.uint8, 1, "R8"), (np.uint16, 2, "RG16"), (np.float16, 4, "RGBA16F"),
    (np.float32, 4, "RGBA32F"),
])
def test_the_format_follows_the_array(dtype, channels, fmt) -> None:
    pixels = (np.arange(3 * 5 * channels) % 7).astype(dtype).reshape(3, 5, channels)
    texture = w.Texture.from_numpy(pixels)
    assert texture.format().name == fmt
    np.testing.assert_array_equal(texture.to_numpy(), pixels)


def test_a_compressed_texture_does_not_convert() -> None:
    texture = w.Texture.from_numpy(np.zeros((4, 4, 4), np.uint8))
    with pytest.raises(w.WhiteoutError):
        texture.copy_as_format(w.PixelFormat.BC1).to_numpy()
    with pytest.raises(ValueError):
        w.Texture.from_numpy(np.zeros((4, 4, 4), np.float64))


# ── load and save ─────────────────────────────────────────────────────────

@pytest.mark.parametrize("name", ["a.mdx", "a.mdl"])
def test_an_mdx_model_round_trips_through_a_file(tmp_path: Path, name: str) -> None:
    model = w.mdx.Model()
    model.model_name = "saved"
    w.save(model, tmp_path / name)
    assert w.load(tmp_path / name).model_name == "saved"


def test_m3_and_m2_models_round_trip_through_a_file(tmp_path: Path) -> None:
    m3 = w.m3.Model()
    w.save(m3, tmp_path / "a.m3")
    assert isinstance(w.load(tmp_path / "a.m3"), w.m3.Model)
    m2 = w.m2.Model()
    m2.model_name = "saved"
    w.save(m2, str(tmp_path / "a.m2"))
    assert w.load(tmp_path / "a.m2").model_name == "saved"


@pytest.mark.parametrize("suffix", [".png", ".tga", ".bmp", ".dds"])
def test_a_texture_round_trips_through_a_file(tmp_path: Path, suffix: str) -> None:
    pixels = (np.arange(4 * 4 * 4) * 3 % 256).astype(np.uint8).reshape(4, 4, 4)
    w.save(w.Texture.from_numpy(pixels), tmp_path / f"t{suffix}")
    back = w.load(tmp_path / f"t{suffix}")
    np.testing.assert_array_equal(back.copy_as_format(w.PixelFormat.RGBA8).to_numpy(), pixels)


def test_load_reports_what_it_cannot_read(tmp_path: Path) -> None:
    with pytest.raises(FileNotFoundError):
        w.load(tmp_path / "missing.mdx")
    with pytest.raises(ValueError):
        w.load(tmp_path / "a.unknown")
    (tmp_path / "junk.mdx").write_bytes(b"junk")
    with pytest.raises(w.ParseError):
        w.load(tmp_path / "junk.mdx")
    with pytest.raises(TypeError):
        w.save(copy.copy(w.mdx.Bone()), tmp_path / "a.mdx")
