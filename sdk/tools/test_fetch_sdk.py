# SPDX-License-Identifier: MIT
# Copyright (c) 2026 the OpenRAC contributors
"""Tests of template/tools/fetch_sdk.py: python3 -m unittest discover -s sdk/tools"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

FETCH = Path(__file__).resolve().parent.parent / "template" / "tools" / "fetch_sdk.py"


@unittest.skipUnless(shutil.which("git"), "no git")
class FetchSdk(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        # A small OpenRAC: sdk/ and one file beside it, three releases (1.3.0 an annotated tag).
        self.origin = self.tmp / "origin"
        (self.origin / "sdk" / "cmake").mkdir(parents=True)
        (self.origin / "README.md").write_text("not the SDK\n")
        self.commits = {}
        self.git("init", "-q", "-b", "develop")
        for version in ("1.2.0", "1.3.0", "1.3.1"):
            (self.origin / "sdk" / "cmake" / "VERSION").write_text(version + "\n")
            self.git("add", "-A")
            self.git("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", version)
            tag = ["-a", "-m", version] if version == "1.3.0" else []
            self.git("-c", "user.name=t", "-c", "user.email=t@t", "tag", *tag, f"sdk-v{version}")
            self.commits[version] = self.git("rev-parse", "HEAD").strip()
        self.mod = self.tmp / "mod"
        (self.mod / "tools").mkdir(parents=True)
        shutil.copy(FETCH, self.mod / "tools")
        # The first address is gone: the next one is tried.
        self.lock({"version": "dev", "git": [str(self.tmp / "gone"), str(self.origin)], "commit": ""})

    def git(self, *args: str) -> str:
        return subprocess.run(["git", "-C", str(self.origin), *args], check=True, capture_output=True,
                              text=True).stdout

    def lock(self, lock: dict | None = None) -> dict:
        path = self.mod / "sdk.lock"
        if lock is not None:
            path.write_text(json.dumps(lock))
        return json.loads(path.read_text())

    def fetch(self, *args: str) -> subprocess.CompletedProcess:
        return subprocess.run([sys.executable, str(self.mod / "tools" / "fetch_sdk.py"), *args],
                              capture_output=True, text=True)

    def test_first_fetch_pins_the_newest_stable_release(self):
        out = self.fetch()
        self.assertEqual(out.returncode, 0, out.stderr)
        self.assertEqual(self.lock()["version"], "1.3.0")
        self.assertEqual(self.lock()["commit"], self.commits["1.3.0"])
        sdk = Path(out.stdout.strip())
        self.assertEqual(sdk, self.mod / ".sdk" / "openrac-mod-sdk-1.3.0")
        self.assertEqual((sdk / "cmake" / "VERSION").read_text(), "1.3.0\n")
        self.assertFalse((sdk / "README.md").exists())
        self.assertEqual(sorted(p.name for p in sdk.parent.iterdir()),
                         ["openrac-mod-sdk-1.3.0", "openrac-mod-sdk-1.3.0.commit"])
        self.assertEqual(self.fetch().returncode, 0)

    def test_update_pins_a_named_release(self):
        out = self.fetch("--update", "1.3.1")
        self.assertEqual(out.returncode, 0, out.stderr)
        self.assertEqual(self.lock()["commit"], self.commits["1.3.1"])
        self.assertEqual((self.mod / ".sdk" / "openrac-mod-sdk-1.3.1" / "cmake" / "VERSION").read_text(), "1.3.1\n")
        self.assertNotEqual(self.fetch("--update", "9.9.9").returncode, 0)

    def test_a_lock_with_a_version_pins_that_release(self):
        self.lock({"version": "1.2.0", "git": [str(self.origin)], "commit": ""})
        self.assertEqual(self.fetch().returncode, 0)
        self.assertEqual(self.lock()["commit"], self.commits["1.2.0"])

    def test_the_commit_is_what_counts(self):
        # A moved tag does not change what a pinned lock gets.
        self.lock({"version": "1.2.0", "git": [str(self.origin)], "commit": self.commits["1.2.0"]})
        self.git("tag", "-f", "sdk-v1.2.0", self.commits["1.3.1"])
        out = self.fetch()
        self.assertEqual(out.returncode, 0, out.stderr)
        self.assertEqual((Path(out.stdout.strip()) / "cmake" / "VERSION").read_text(), "1.2.0\n")
        self.lock({"version": "1.2.0", "git": [str(self.origin)], "commit": "0" * 40})
        self.assertNotEqual(self.fetch().returncode, 0)
        self.lock({"version": "1.2.0", "git": [str(self.origin)], "commit": "abc"})
        self.assertNotEqual(self.fetch().returncode, 0)

    def test_from_tries_a_local_clone_first(self):
        self.lock({"version": "1.2.0", "git": [str(self.tmp / "gone")], "commit": self.commits["1.2.0"]})
        self.assertNotEqual(self.fetch().returncode, 0)
        self.assertEqual(self.fetch("--from", str(self.origin)).returncode, 0)

    def test_bad_locks_stop_with_a_reason(self):
        for lock, why in (({"version": "1.2.0", "git": str(self.origin), "commit": self.commits["1.2.0"]}, "list"),
                          ({"version": "../../x", "git": [str(self.origin)], "commit": self.commits["1.2.0"]},
                           "X.Y.Z")):
            self.lock(lock)
            out = self.fetch()
            self.assertNotEqual(out.returncode, 0)
            self.assertIn(why, out.stderr)
            self.assertNotIn("Traceback", out.stderr)
        self.assertFalse((self.tmp / "x").exists())

    def test_no_git_says_so(self):
        out = subprocess.run([sys.executable, str(self.mod / "tools" / "fetch_sdk.py")], capture_output=True,
                             text=True, env={"PATH": str(self.tmp / "empty")})
        self.assertNotEqual(out.returncode, 0)
        self.assertIn("needs git", out.stderr)

    def test_the_users_git_settings_do_not_change_the_files(self):
        # Windows' usual autocrlf=true, and a hook in the user's git template.
        (self.origin / "sdk" / "cmake" / "x.txt").write_text("a\nb\n")
        self.git("add", "-A")
        self.git("-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "x")
        hooks = self.tmp / "template" / "hooks"
        hooks.mkdir(parents=True)
        (hooks / "post-checkout").write_text(f"#!/bin/sh\ntouch {self.tmp / 'hook-ran'}\n")
        (hooks / "post-checkout").chmod(0o755)
        config = self.tmp / "gitconfig"
        config.write_text(f"[core]\n\tautocrlf = true\n[init]\n\ttemplateDir = {self.tmp / 'template'}\n")
        self.lock({"version": "1.3.2", "git": [str(self.origin)], "commit": self.git("rev-parse", "HEAD").strip()})
        out = subprocess.run([sys.executable, str(self.mod / "tools" / "fetch_sdk.py")], capture_output=True,
                             text=True, env={**os.environ, "GIT_CONFIG_GLOBAL": str(config)})
        self.assertEqual(out.returncode, 0, out.stderr)
        self.assertEqual((Path(out.stdout.strip()) / "cmake" / "x.txt").read_bytes(), b"a\nb\n")
        self.assertFalse((self.tmp / "hook-ran").exists())

    def test_update_keeps_the_mods_own_keys(self):
        self.lock({"version": "1.0.0", "url": "https://example.invalid/x.zip", "sha256": "0" * 64, "dev_ref": "abc"})
        self.assertEqual(self.fetch("--update").returncode, 0)
        lock = self.lock()
        self.assertEqual(lock["dev_ref"], "abc")
        self.assertNotIn("url", lock)
        self.assertNotIn("sha256", lock)

    def test_an_archive_lock_still_works(self):
        top = "openrac-mod-sdk-1.0.0"
        archive = self.tmp / f"{top}.zip"
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr(f"{top}/cmake/VERSION", "1.0.0\n")
        sha = hashlib.sha256(archive.read_bytes()).hexdigest()
        self.lock({"version": "1.0.0", "url": "https://example.invalid/x.zip", "sha256": sha})
        out = self.fetch("--from", str(archive))
        self.assertEqual(out.returncode, 0, out.stderr)
        self.assertEqual(Path(out.stdout.strip()), self.mod / ".sdk" / top)
        self.lock({"version": "1.0.0", "url": "https://example.invalid/x.zip", "sha256": "0" * 64})
        self.assertNotEqual(self.fetch("--from", str(archive)).returncode, 0)


if __name__ == "__main__":
    unittest.main()
