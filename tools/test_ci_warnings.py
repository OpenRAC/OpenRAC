# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for ci_warnings.py: which log lines are warnings, and which files are OpenRAC's."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ci_warnings  # noqa: E402

LOG = """\
[ 40%] 1234/3085 steps
/w/openrac/port/game/common/frontend.cpp:470:25: warning: null passed [-Wnonnull]
../port/android/gpu_driver.cpp:60:61: warning: missing field 'pNext' initializer
C:\\w\\openrac\\port\\platform\\window.cpp(12,5): warning C4100: 'x': unreferenced parameter
\x1b[1m\x1b[33mwarning\x1b[0m\x1b[1m: constant `BEFORE_PLAY` is never used\x1b[0m
   \x1b[1m\x1b[94m--> \x1b[0msrc-tauri/src/lib.rs:237:7
warning: `openrac-launcher` (lib) generated 1 warning
w: file:///ci-cache/cargo-home/registry/src/tauri-2.12.5/Plugin.kt:125:5 'fun onDestroy(): Unit' is deprecated.
warning: [options] source value 8 is obsolete
"""

TRACKED = {"port/game/common/frontend.cpp", "port/android/gpu_driver.cpp", "port/platform/window.cpp",
           "launcher/src-tauri/src/lib.rs", "launcher/src/lib.rs"}


class WarningsTest(unittest.TestCase):
    def test_reads_each_compiler(self):
        found = list(ci_warnings.warnings_in(LOG.splitlines()))
        self.assertEqual([(path, line) for path, line, _ in found], [
            ("/w/openrac/port/game/common/frontend.cpp", 470),
            ("../port/android/gpu_driver.cpp", 60),
            ("C:\\w\\openrac\\port\\platform\\window.cpp", 12),
            ("src-tauri/src/lib.rs", 237),
            ("/ci-cache/cargo-home/registry/src/tauri-2.12.5/Plugin.kt", 125),
        ])
        self.assertEqual(found[2][2], "C4100: 'x': unreferenced parameter")
        self.assertEqual(found[3][2], "constant `BEFORE_PLAY` is never used")

    def test_own_files(self):
        own = [ci_warnings.own_path(path, Path("/w/openrac"), TRACKED)
               for path, _, _ in ci_warnings.warnings_in(LOG.splitlines())]
        self.assertEqual(own, ["port/game/common/frontend.cpp", "port/android/gpu_driver.cpp", None,
                               "launcher/src-tauri/src/lib.rs", None])
        windows = ci_warnings.own_path("C:\\w\\openrac\\port\\platform\\window.cpp", Path("C:/w/openrac"), TRACKED)
        self.assertEqual(windows, "port/platform/window.cpp")

    def test_unclear_end_is_not_own(self):
        # src/lib.rs ends two tracked files, so it is nobody's.
        self.assertIsNone(ci_warnings.own_path("src/lib.rs", Path("/w/openrac"), TRACKED))


if __name__ == "__main__":
    unittest.main()
