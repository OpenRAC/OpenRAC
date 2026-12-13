# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""parallel_unittest.py on a small folder of tests: results, failures and child processes."""

from pathlib import Path
import subprocess
import sys
import tempfile
import textwrap
import unittest

TOOL = Path(__file__).resolve().parent / "parallel_unittest.py"

TESTS = textwrap.dedent('''
    import unittest
    from concurrent.futures import ProcessPoolExecutor

    import helper


    class Sample(unittest.TestCase):
        def test_passes(self):
            self.assertEqual(helper.VALUE, 1)

        def test_starts_processes_of_its_own(self):
            with ProcessPoolExecutor(2) as pool:
                self.assertEqual(list(pool.map(abs, [-1, -2])), [1, 2])

        @unittest.skip("not here")
        def test_skipped(self):
            pass
''')


class ParallelUnittest(unittest.TestCase):
    def run_tool(self, extra=""):
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / "helper.py").write_text("VALUE = 1\n")
            (Path(folder) / "test_sample.py").write_text(TESTS + extra)
            return subprocess.run([sys.executable, str(TOOL), "-s", folder, "-j", "2"],
                                  capture_output=True, text=True, timeout=120, check=False)

    def test_every_test_runs_and_a_pass_exits_0(self):
        run = self.run_tool()
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("test_sample.Sample.test_starts_processes_of_its_own ... ok", run.stdout)
        self.assertIn("test_sample.Sample.test_skipped ... skipped", run.stdout)
        self.assertIn("Ran 3 tests", run.stdout)

    def test_a_failure_is_shown_and_exits_1(self):
        run = self.run_tool("\n    def test_fails(self):\n        self.assertEqual(2, 3)\n")
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        self.assertIn("FAIL: test_sample.Sample.test_fails", run.stdout)
        self.assertIn("AssertionError: 2 != 3", run.stdout)


if __name__ == "__main__":
    unittest.main()
