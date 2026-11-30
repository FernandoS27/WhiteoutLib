# SPDX-License-Identifier: BSD-3-Clause
"""Smoke tests for the native Python bindings.

Mirrors tests/wasm/smoke.test.js — same coverage on the same C++ surface
through pybind11 instead of Embind. Field, method, and constant names are
PEP 8 snake_case / UPPER_SNAKE_CASE on the Python side; the JavaScript
build keeps camelCase (matching JS conventions).

Run from the repo root:

    python -m pytest tests/python -q

Pre-requisite: build the extension with `scripts\\build-python.ps1`.
"""

from __future__ import annotations

import sys
import zlib
from pathlib import Path

import pytest

# packages/python/whiteout.<plat>.pyd is staged here by build-python.ps1.
# Adding it to sys.path lets us `import whiteout` without a pip install.
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'packages' / 'python'))

import whiteout as w


def _make_png(width: int, height: int, rgb_pixels: bytes) -> bytes:
    """Build a valid 8-bit RGB PNG from raw pixel bytes (no hand-rolled CRCs)."""

    def _crc32(buf: bytes) -> int:
        return zlib.crc32(buf) & 0xFFFFFFFF

    def _chunk(tag: bytes, data: bytes) -> bytes:
        body = tag + data
        return len(data).to_bytes(4, 'big') + body + _crc32(body).to_bytes(4, 'big')

    sig = b'\x89PNG\r\n\x1a\n'
    ihdr = (width.to_bytes(4, 'big') + height.to_bytes(4, 'big')
            + bytes([8, 2, 0, 0, 0]))  # 8-bit, RGB, no interlace
    stride = width * 3
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        raw.extend(rgb_pixels[y * stride:(y + 1) * stride])
    idat = zlib.compress(bytes(raw))
    return sig + _chunk(b'IHDR', ihdr) + _chunk(b'IDAT', idat) + _chunk(b'IEND', b'')


# ── Texture surface ────────────────────────────────────────────────────────

def test_png_roundtrip():
    parser = w.PngParser()
    tex = parser.parse(_make_png(1, 1, bytes([255, 0, 0])))
    assert tex.width() == 1
    assert tex.height() == 1

    writer = w.PngWriter()
    encoded = writer.write(tex)
    assert encoded[:8] == b'\x89PNG\r\n\x1a\n'

    re_tex = parser.parse(encoded)
    assert re_tex.width() == 1


# ── MDX (full type tree round-trip) ────────────────────────────────────────

def test_mdx_constants_exposed():
    assert w.mdx.NO_PARENT == 0xFFFFFFFF
    assert w.mdx.MULTIPLE_GEOSETS == 0xFFFFFFFF
    assert w.mdx.NO_GLOBAL_SEQUENCE == 0xFFFFFFFF


def test_mdx_full_type_tree_roundtrip():
    model = w.mdx.Model()
    model.version = 800
    model.model_name = "PyTest"
    model.blend_time = 150

    # Extent: bound as plain class; we modify by attribute.
    model.model_extent.bounds_radius = 42.0
    model.model_extent.minimum.x = -1.0

    # Append a sequence — opaque vector via bind_vector works in-place.
    seq = w.mdx.Sequence()
    seq.name = "Stand"
    seq.interval_end = 33
    model.sequences.append(seq)

    # Append a Bone with a Node.
    bone = w.mdx.Bone()
    bone.node.name = "Bone_Root"
    bone.node.parent_id = w.mdx.NO_PARENT
    bone.geoset_id = w.mdx.MULTIPLE_GEOSETS
    model.bones.append(bone)

    # Round-trip through writer.
    encoded = w.mdx.Writer().write(model)
    assert len(encoded) > 100

    # `parse(str)` and `parse(bytes, format)` are both registered now —
    # disambiguate by passing the format explicitly so pybind11 picks
    # the byte-buffer overload (str and bytes both auto-convert, so a
    # 1-arg call resolves to the file-path overload otherwise).
    parsed = w.mdx.Parser().parse(encoded, w.mdx.MDLXFormat.MDX)
    assert parsed.model_name == "PyTest"
    assert parsed.blend_time == 150
    assert parsed.model_extent.bounds_radius == 42.0
    assert len(parsed.sequences) == 1
    assert parsed.sequences[0].name == "Stand"
    assert parsed.sequences[0].interval_end == 33
    assert len(parsed.bones) == 1
    assert parsed.bones[0].node.name == "Bone_Root"


def test_value_object_ctor_and_repr():
    """value_object types (Vector*, Quaternion) accept positional + kwargs
    constructors, and repr() formats them as `Type(field=value, ...)`."""
    v = w.Vector3f(1.0, 2.0, 3.0)
    assert (v.x, v.y, v.z) == (1.0, 2.0, 3.0)
    assert repr(v) == "Vector3f(x=1, y=2, z=3)"

    v2 = w.Vector3f(x=10, y=20, z=30)
    assert (v2.x, v2.y, v2.z) == (10.0, 20.0, 30.0)

    q = w.Quaternion(0.0, 0.0, 0.0, 1.0)
    assert (q.x, q.y, q.z, q.w) == (0.0, 0.0, 0.0, 1.0)
    assert repr(q) == "Quaternion(x=0, y=0, z=0, w=1)"

    v4 = w.Vector4f(1.5, 2.5, 3.5, 4.5)
    assert v4.x == 1.5

    # The default ctor still exists.
    empty = w.Vector3f()
    assert (empty.x, empty.y, empty.z) == (0.0, 0.0, 0.0)


def test_mdx_track_quaternion():
    """A vector of quaternions is an (N, 4) float32 array."""
    tr = w.mdx.TrackQuaternion()
    q = w.Quaternion()
    q.x, q.y, q.z, q.w = 0.0, 0.0, 0.0, 1.0
    tr.keys = [q]
    keys = w._echo(tr).keys
    assert keys.shape == (1, 4)
    assert keys[0, 3] == 1.0


def test_mdx_enum_aliases_share_value():
    assert w.mdx.NodeFlag.UNSHADED.value == 0x8000
    assert w.mdx.NodeFlag.EMITTER_USES_MDL.value == 0x8000
    # Note: pybind11 deduplicates same-value enum entries on the Python side;
    # both names map to the same C++ enumerator.


# ── M2 / M3 (type tree exposed) ────────────────────────────────────────────

def test_m2_model_construction():
    m = w.m2.Model()
    m.model_name = "M2Test"
    assert m.model_name == "M2Test"
    assert len(m.bones) == 0

    bone = w.m2.Bone()
    m.bones.append(bone)
    assert len(m.bones) == 1

    # Extent value-object: minimum/maximum are Vector3f, sphere_radius is f32.
    m.bounding.sphere_radius = 5.0
    assert m.bounding.sphere_radius == 5.0


def test_m3_model_construction():
    m = w.m3.Model()
    m.name = "M3Test"
    m.skin_bone_count = 7
    assert m.name == "M3Test"
    assert m.skin_bone_count == 7

    bone = w.m3.Bone()
    m.bones.append(bone)
    assert len(m.bones) == 1


def test_m3_blendmode_enum_rich():
    # M3's BlendMode has many values; spot-check that they're UPPER_SNAKE.
    assert hasattr(w.m3, 'BlendMode')
    members = [name for name in dir(w.m3.BlendMode) if not name.startswith('_')]
    assert len(members) >= 5
    # Sanity: a couple of well-known names should be UPPER_SNAKE_CASE.
    snake_like = [n for n in members if n.isupper() or '_' in n]
    assert len(snake_like) >= 3, f"expected snake-case enum names, saw {members[:8]}"


# ── Texture parsers/writers from the codegen ──────────────────────────────

def test_blp_parser_constructs():
    # ParseMode/WriteMode enums are gone — parsers are always lenient.
    parser = w.BlpParser()
    assert parser is not None


# ── Wrong and damaged model files ─────────────────────────────────────────

def _m3_with_wild_references() -> bytes:
    """A sound header and index table, and a MODL whose every reference names a
    chunk far outside the table."""
    import struct
    header = b"43DM" + struct.pack("<II", 32, 2) + struct.pack("<III", 1, 1, 0) + bytes(8)
    table = struct.pack("<4sIII", b"43DM", 0, 1, 11) + struct.pack("<4sIII", b"LDOM", 64, 1, 29)
    return header + table + b"\xff" * 2048


_WRONG_FILES = {
    "empty": b"",
    "three bytes": b"\xff\xfe\xfd",
    "a png": b"\x89PNG\r\n\x1a\n" + bytes(32),
    "high bytes": b"\xd2" * 64,
    "mdx, bad chunk": b"MDLX" + b"\xd2" * 32,
    "m3, table outside": b"43DM" + b"\xff" * 60,
    "m3, wild references": _m3_with_wild_references(),
}


def _parsed(parser, *args):
    """The parser after a parse that may fail: a failure raises ParseError
    carrying the parser's issues."""
    try:
        parser.parse(*args)
    except w.ParseError as e:
        assert e.issues == list(parser.get_issues())
    return parser


def _parse_m2(data):
    fs = w.InMemoryFileSystem()
    fs.add_file("models/x.m2", data)
    return _parsed(w.m2.Parser(), fs, "models/x.m2")


def _parse_m3(data):
    return _parsed(w.m3.Parser(), data)


def _parse_mdx(data):
    return _parsed(w.mdx.Parser(), data, w.mdx.MDLXFormat.MDX)


# A `std::string` parameter accepts `bytes`, so with the path overload bound
# first these parsed the file's contents as its name.

def test_m3_parses_bytes_rather_than_taking_them_for_a_path():
    model = w.m3.Model()
    model.name = "from bytes"
    parser = w.m3.Parser()
    # M3 strings keep the file's terminating NUL.
    assert parser.parse(w.m3.Writer().write(model)).name.rstrip("\0") == "from bytes"
    assert not any("Failed to open" in issue for issue in parser.get_issues())


def test_wem_parses_bytes_rather_than_taking_them_for_a_path():
    assert w.wem.Parser().parse(w.wem.Writer().write(w.wem.Document())) is not None


def test_tex_parses_bytes_rather_than_taking_them_for_a_path():
    parser = w.TexParser()
    with pytest.raises(w.ParseError):
        parser.parse(b"not a texture")
    assert not any("open" in issue.lower() for issue in parser.get_issues())


@pytest.mark.parametrize("data", _WRONG_FILES.values(), ids=list(_WRONG_FILES))
@pytest.mark.parametrize("parse", [_parse_m2, _parse_m3, _parse_mdx], ids=["m2", "m3", "mdx"])
def test_a_wrong_file_is_reported_not_fatal(parse, data):
    issues = list(parse(data).get_issues())     # raised UnicodeDecodeError
    assert all(isinstance(issue, str) and issue.isprintable() for issue in issues)
