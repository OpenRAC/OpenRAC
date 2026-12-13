"""The games a dev release keeps for a stable release (release_copy.py)."""
import os
import sys
import tempfile
import unittest
from pathlib import Path

import release_copy


class ReleaseCopy(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name) / "repo"
        self.copy = self.root / "launcher/resources/openrac"
        (self.copy / "bin").mkdir(parents=True)
        self.game = self.copy / "bin/openrac-rac1-pal"
        self.game.write_bytes(b"game")
        self.game.chmod(0o755)
        (self.copy / "README.txt").write_text("copy")
        (self.copy / "libopenrac_launcher_lib.so").write_bytes(b"launcher")
        if sys.platform != "win32":
            (self.copy / "bin/game").symlink_to("openrac-rac1-pal")
        self.archive = Path(self.tmp.name) / "copy.tar"
        release_copy.pack(self.archive, "abc", "linux", ["launcher/resources/openrac"], root=self.root)

    def tearDown(self):
        self.tmp.cleanup()

    def test_round_trip_keeps_modes_and_links(self):
        manifest = release_copy.unpack(self.archive, "abc", "linux", root=self.root)
        self.assertNotIn("launcher/resources/openrac/libopenrac_launcher_lib.so", manifest["files"])
        self.assertEqual(self.game.read_bytes(), b"game")
        if sys.platform != "win32":
            self.assertTrue(os.access(self.game, os.X_OK))
            self.assertEqual(os.readlink(self.copy / "bin/game"), "openrac-rac1-pal")
        self.assertEqual(release_copy.check(manifest, self.root), [])

    def test_the_checkout_files_are_replaced(self):
        (self.copy / "stale.txt").write_text("from the checkout")
        release_copy.unpack(self.archive, "abc", "linux", root=self.root)
        self.assertFalse((self.copy / "stale.txt").exists())

    def test_wrong_commit_or_system_stops(self):
        with self.assertRaisesRegex(SystemExit, "not of def"):
            release_copy.unpack(self.archive, "def", "linux", root=self.root)
        with self.assertRaisesRegex(SystemExit, "not of macos"):
            release_copy.unpack(self.archive, "abc", "macos", root=self.root)

    def test_check_finds_a_changed_or_new_file(self):
        manifest = release_copy.read_manifest(self.archive)
        self.game.write_bytes(b"other")
        (self.copy / "new.txt").write_text("new")
        self.assertEqual(release_copy.check(manifest, self.root),
                         ["launcher/resources/openrac/bin/openrac-rac1-pal",
                          "launcher/resources/openrac/new.txt"])

    def test_missing_path_stops_pack(self):
        with self.assertRaisesRegex(SystemExit, "does not exist"):
            release_copy.pack(self.archive, "abc", "linux", ["nowhere"], root=self.root)


if __name__ == "__main__":
    unittest.main()
