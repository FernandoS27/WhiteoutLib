# SPDX-License-Identifier: BSD-3-Clause
"""CASC bindings: the writable round trip, `Storage.open_online` against a
handler with nothing to serve, and the objects a storage keeps alive.

No game install and no network: an online open that must fail still drives the
handler, the threads and the completion callback.
"""

from __future__ import annotations

import gc
import subprocess
import sys
import weakref
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'packages' / 'python'))

import whiteout as w


def _vector(data: bytes) -> w.VectorU8:
    out = w.VectorU8()
    out.extend(data)
    return out


# ── Writable storage ──────────────────────────────────────────────────────

def test_a_writable_storage_is_a_storage() -> None:
    storage = w.casc.StorageWritable.create()
    assert isinstance(storage, w.casc.Storage)
    storage.write_file("data\\hello.txt", _vector(b"hello"))
    assert storage.file_exists("data\\hello.txt")
    assert storage.read_file("data\\hello.txt") == b"hello"
    storage.close()


# ── A storage keeps what it holds a pointer to ────────────────────────────

def _kept_until_closed(make) -> None:
    pool = w.SimpleThreadPool(2)
    held = weakref.ref(pool)
    storage = make(pool)
    del pool
    gc.collect()
    assert held() is not None, "the pool was freed under the storage"
    del storage
    gc.collect()
    assert held() is None


def test_casc_storage_keeps_its_pool() -> None:
    _kept_until_closed(lambda pool: w.casc.StorageWritable.create(pool=pool))


def test_mpq_storage_keeps_its_pool() -> None:
    _kept_until_closed(lambda pool: w.mpq.Storage.create(pool=pool))


def test_mpq_filesystem_keeps_its_storage() -> None:
    storage = w.mpq.Storage.create()
    storage.write_file("a.txt", b"bytes")
    held = weakref.ref(storage)
    fs = w.mpq.FileSystem(storage)
    del storage
    gc.collect()
    assert held() is not None
    assert fs.read_file("a.txt") == b"bytes"


# ── open_online ───────────────────────────────────────────────────────────

class _NotFound(w.HttpHandler):
    def __init__(self) -> None:
        super().__init__()
        self.urls: list[str] = []

    def get_async(self, url, complete):
        self.urls.append(url)
        complete(w.HttpResponse(status_code=404))

    def get_range_async(self, url, start, end, complete):
        self.get_async(url, complete)


def test_open_online_asks_the_python_handler() -> None:
    handler = _NotFound()
    with pytest.raises(w.OpenError):
        w.casc.Storage.open_online("w3", handler, region="eu")
    assert sorted(handler.urls) == [
        "https://eu.version.battle.net/v2/products/w3/cdns",
        "https://eu.version.battle.net/v2/products/w3/versions",
    ]


def _run_child(script: str) -> subprocess.CompletedProcess:
    # Well under the library's 60 s wait for a reply: a lost reply, or a
    # deadlock, is a failure here rather than a slow pass.
    root = str(Path(w.__file__).resolve().parents[1])   # holds the package
    done = subprocess.run(
        [sys.executable, "-c", f"import sys; sys.path.insert(0, {root!r})\n{script}"],
        timeout=30, capture_output=True, text=True)
    assert done.returncode == 0, done.stderr
    return done


def test_open_online_with_replies_from_another_thread() -> None:
    _run_child("""
import threading
import whiteout as w

class Later(w.HttpHandler):
    def get_async(self, url, complete):
        threading.Timer(0.05, lambda: complete(w.HttpResponse(status_code=404))).start()
    def get_range_async(self, url, start, end, complete):
        self.get_async(url, complete)

try:
    w.casc.Storage.open_online("w3", Later())
except w.OpenError:
    pass
else:
    raise AssertionError("opened")
""")


def test_open_online_reports_a_raising_handler() -> None:
    done = _run_child("""
import whiteout as w

class Broken(w.HttpHandler):
    def get_async(self, url, complete):
        raise RuntimeError("handler is broken")
    def get_range_async(self, url, start, end, complete):
        raise RuntimeError("handler is broken")

try:
    w.casc.Storage.open_online("w3", Broken())
except w.OpenError:
    pass
else:
    raise AssertionError("opened")
""")
    assert "handler is broken" in done.stderr


def test_open_online_reports_a_handler_without_get_async() -> None:
    done = _run_child("""
import whiteout as w
try:
    w.casc.Storage.open_online("w3", w.HttpHandler())
except w.OpenError:
    pass
else:
    raise AssertionError("opened")
""")
    assert "get_async" in done.stderr
