# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""tar_cache.py against a small GET/PUT server and a folder: what is restored, saved and skipped."""

import argparse
import contextlib
import io
import os
from pathlib import Path
import sys
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import tar_cache  # noqa: E402

KEYS = {"sources": "sources-v1-x", "prep": "prep-v1-x", "hostgen": "hostgen-v1-x"}


class Store:
    """GET serves the latest PUT of a path, 404 otherwise."""

    def __init__(self):
        self.files, self.puts = {}, []
        store = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                data = store.files.get(self.path)
                self.send_response(200 if data is not None else 404)
                self.send_header("Content-Length", str(len(data or b"")))
                self.end_headers()
                self.wfile.write(data or b"")

            def do_PUT(self):
                store.files[self.path] = self.rfile.read(int(self.headers["Content-Length"]))
                store.puts.append(self.path)
                self.send_response(201)
                self.send_header("Content-Length", "0")
                self.end_headers()

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_port}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()


def build_tree(root, inputs="a"):
    build = Path(root) / "port/build/release"
    (build / "_deps/sdl3-src").mkdir(parents=True)
    (build / "_deps/sdl3-src/CMakeLists.txt").write_text("sdl")
    (build / "_deps/openrac_compressonator-src").mkdir()
    (build / "CMakeCache.txt").write_text("cache")
    (build / "CMakeFiles/3.31.0").mkdir(parents=True)
    (build / "CMakeFiles/3.31.0/CMakeSystem.cmake").write_text("system")
    gen = build / "games/rac3-pal/gen"
    (gen / "prep").mkdir(parents=True)
    (gen / "prep/big").write_text("not kept")
    (gen / "inputs.sha256").write_text(inputs)
    (gen / "out.c").write_text("int x;")


class TestTarCache(unittest.TestCase):
    def setUp(self):
        self.store = Store()
        # Cleanups run last first: stop serving, then close the socket.
        self.addCleanup(self.store.server.server_close)
        self.addCleanup(self.store.server.shutdown)
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        cwd = os.getcwd()
        os.chdir(self.dir.name)
        self.addCleanup(os.chdir, cwd)
        patcher = mock.patch.object(tar_cache, "keys", return_value=dict(KEYS))
        patcher.start()
        self.addCleanup(patcher.stop)

    def restore(self, url=None, zones=tar_cache.ZONES):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            tar_cache.restore(argparse.Namespace(url=url or self.store.url, part="rac3-pal", preset="release",
                                                 zones=zones))
        return out.getvalue()

    def save(self):
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            tar_cache.save(argparse.Namespace(force=False))

    def test_a_cold_run_saves_all_then_a_warm_run_gets_them_back(self):
        self.assertNotIn("=hit", self.restore())
        build_tree(".")
        self.save()
        self.assertEqual(sorted(self.store.puts), ["/hostgen/hostgen-v1-x", "/prep/prep-v1-x", "/sources/sources-v1-x"])

        # A fresh VM: nothing on disk.
        os.chdir(tempfile.mkdtemp(dir=self.dir.name))
        found = self.restore()
        for zone in KEYS:
            self.assertIn(f"{zone}=hit", found)
        build = Path("port/build/release")
        self.assertEqual((build / "_deps/sdl3-src/CMakeLists.txt").read_text(), "sdl")
        self.assertFalse((build / "_deps/openrac_compressonator-src").exists())
        self.assertEqual((build / "CMakeFiles/3.31.0/CMakeSystem.cmake").read_text(), "system")
        self.assertEqual((build / "games/rac3-pal/gen/out.c").read_text(), "int x;")
        self.assertFalse((build / "games/rac3-pal/gen/prep").exists(), "hostgen's prep folder is not kept")

        # Nothing changed: nothing is sent again.
        self.store.puts.clear()
        self.save()
        self.assertEqual(self.store.puts, [])

        # A game's inputs changed: only hostgen goes again.
        (build / "games/rac3-pal/gen/inputs.sha256").write_text("b")
        self.save()
        self.assertEqual(self.store.puts, ["/hostgen/hostgen-v1-x"])

    def test_no_server_is_no_cache(self):
        found = self.restore("http://127.0.0.1:9")
        self.assertNotIn("=hit", found)
        build_tree(".")
        self.save()  # no error either

    def test_a_broken_tar_leaves_nothing_behind(self):
        self.store.files["/prep/prep-v1-x"] = b"not a tar"
        self.assertNotIn("prep=hit", self.restore())
        self.assertFalse(Path("port/build/release/CMakeCache.txt").exists())

    def test_save_without_restore_does_nothing(self):
        build_tree(".")
        self.save()
        self.assertEqual(self.store.puts, [])

    def test_a_folder_keeps_only_the_zones_asked_for(self):
        folder = Path(self.dir.name) / "tars"
        self.assertNotIn("=hit", self.restore(str(folder), ("sources",)))
        build_tree(".")
        self.save()
        self.assertEqual(sorted(p.relative_to(folder).as_posix() for p in folder.rglob("*") if p.is_file()),
                         ["sources/sources-v1-x"])

        os.chdir(tempfile.mkdtemp(dir=self.dir.name))
        self.assertEqual(self.restore(str(folder), ("sources",)).strip(), "sources=hit")
        self.assertEqual(Path("port/build/release/_deps/sdl3-src/CMakeLists.txt").read_text(), "sdl")

    def test_a_save_in_a_folder_removes_only_long_unused_tars(self):
        folder = Path(self.dir.name) / "tars"
        (folder / "sources").mkdir(parents=True)
        old, recent = folder / "sources/sources-v1-old", folder / "sources/sources-v1-recent"
        old.write_text("old")
        recent.write_text("recent")
        weeks_ago = time.time() - (tar_cache.UNUSED_DAYS + 1) * 86400
        os.utime(old, (weeks_ago, weeks_ago))
        self.restore(str(folder), ("sources",))
        build_tree(".")
        self.save()
        self.assertFalse(old.exists())
        self.assertTrue(recent.exists())
        self.assertTrue((folder / "sources/sources-v1-x").exists())


if __name__ == "__main__":
    unittest.main()
