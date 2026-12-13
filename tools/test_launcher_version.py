"""The launcher's version in its four files (launcher_version.py)."""
import shutil
import tempfile
import unittest
from pathlib import Path

import launcher_version


class LauncherVersion(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        for name in ("package.json", "src-tauri/tauri.conf.json", "Cargo.toml", "Cargo.lock"):
            (self.root / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(launcher_version.LAUNCHER / name, self.root / name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_sets_every_file_and_nothing_else(self):
        launcher_version.set_version("9.8.7", self.root)
        changed = {}
        for name in ("package.json", "src-tauri/tauri.conf.json", "Cargo.toml", "Cargo.lock"):
            before = (launcher_version.LAUNCHER / name).read_text().splitlines()
            after = (self.root / name).read_text().splitlines()
            self.assertEqual(len(before), len(after))
            changed[name] = sum(a != b for a, b in zip(before, after))
        self.assertEqual(changed, {"package.json": 1, "src-tauri/tauri.conf.json": 1, "Cargo.toml": 1,
                                   "Cargo.lock": len(launcher_version.PACKAGES)})
        for name in ("package.json", "src-tauri/tauri.conf.json", "Cargo.toml"):
            self.assertIn('"9.8.7"', (self.root / name).read_text())

    def test_refuses_a_bad_version(self):
        for bad in ("v1.2.3", "1.2", "1.2.3-rc.1", "01.2.3", " 1.2.3"):
            with self.assertRaises(SystemExit, msg=bad):
                launcher_version.set_version(bad, self.root)


if __name__ == "__main__":
    unittest.main()
