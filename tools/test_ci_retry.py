# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""ci_retry.py: which network failures are tried again, and which are not sent twice."""

import os
from pathlib import Path
import socket
import sys
import tempfile
import unittest
import urllib.error

sys.path.insert(0, str(Path(__file__).parent))
import ci_retry


class TestCiRetry(unittest.TestCase):
    def setUp(self):
        os.environ["CI_RETRY_WAIT"] = "0.001"
        self.addCleanup(os.environ.pop, "CI_RETRY_WAIT")

    def failing(self, *errors):
        """An attempt that raises ERRORS in turn, then answers "ok"; it counts its calls."""
        calls = []

        def attempt():
            calls.append(1)
            if len(calls) <= len(errors):
                raise errors[len(calls) - 1]
            return "ok"
        return attempt, calls

    def busy(self, code=502):
        return urllib.error.HTTPError("http://x", code, "busy", {}, None)

    def test_a_busy_server_is_asked_again_for_a_get(self):
        attempt, calls = self.failing(self.busy(), self.busy(503))
        self.assertEqual(ci_retry.call("GET", attempt, idempotent=True), "ok")
        self.assertEqual(len(calls), 3)

    def test_a_post_the_server_may_have_done_is_not_sent_twice(self):
        for error in (self.busy(), urllib.error.URLError(TimeoutError()), ConnectionResetError()):
            attempt, calls = self.failing(error)
            with self.assertRaises(type(error)):
                ci_retry.call("POST", attempt, idempotent=False)
            self.assertEqual(len(calls), 1)

    def test_a_post_that_never_reached_the_server_is_sent_again(self):
        attempt, calls = self.failing(urllib.error.URLError(socket.gaierror(-2, "Name or service not known")),
                                      urllib.error.URLError(ConnectionRefusedError()))
        self.assertEqual(ci_retry.call("POST", attempt, idempotent=False), "ok")
        self.assertEqual(len(calls), 3)

    def test_a_plain_refusal_is_not_asked_again(self):
        attempt, calls = self.failing(self.busy(404))
        with self.assertRaises(urllib.error.HTTPError):
            ci_retry.call("GET", attempt, idempotent=True)
        self.assertEqual(len(calls), 1)

    def test_it_gives_up_after_four_tries(self):
        attempt, calls = self.failing(*[self.busy()] * 5)
        with self.assertRaises(urllib.error.HTTPError):
            ci_retry.call("GET", attempt, idempotent=True)
        self.assertEqual(len(calls), 4)

    def test_git_is_run_again_only_on_a_network_failure(self):
        with tempfile.TemporaryDirectory() as work:
            count = Path(work) / "count"
            script = Path(work) / "git.py"
            script.write_text(
                "import sys, pathlib\n"
                f"p = pathlib.Path({str(count)!r})\n"
                "n = int(p.read_text()) if p.exists() else 0\n"
                "p.write_text(str(n + 1))\n"
                "if n < int(sys.argv[2]):\n"
                "    sys.stderr.write(sys.argv[1] + '\\n'); sys.exit(128)\n")
            network = "fatal: unable to access 'https://git.openrac.dev/x.git/': Could not resolve host: git.openrac.dev"
            self.assertEqual(ci_retry.git([sys.executable, str(script), network, "2"]), 0)
            self.assertEqual(count.read_text(), "3")
            count.unlink()
            self.assertEqual(ci_retry.git([sys.executable, str(script), "fatal: couldn't find remote ref x", "9"]), 128)
            self.assertEqual(count.read_text(), "1", "a real error is not tried again")


if __name__ == "__main__":
    unittest.main()
