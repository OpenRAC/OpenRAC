# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""ci_discs.py: which image a disc run takes, and why it passes others over."""

import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import ci_discs
from test_openrac import image

PAL = ci_discs.programs()["rac1-pal"]


def disc(path: Path, serial: str = "SCES_509.16", size: int | None = None) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(image({"SYSTEM.CNF": f"BOOT2 = cdrom0:\\{serial};1\r\n".encode(),
                            serial: b"\x7fELF" + bytes(100)}))
    os.truncate(path, PAL["disc"]["size"] if size is None else size)  # sparse: no real 4 GB
    return path


class FindTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        env = mock.patch.dict(os.environ, {"OPENRAC_DISCS": ""})
        env.start()
        self.addCleanup(env.stop)

    def find(self, *dirs):
        return ci_discs.find("rac1-pal", ci_discs.search_dirs([str(d) for d in dirs]))

    def test_every_port_program_has_a_disc(self):
        ported = {p.parent.name for p in (ci_discs.ROOT / "port/game").glob("*/hostgen.json")}
        self.assertEqual(set(ci_discs.programs()), ported)

    def test_takes_the_named_image(self):
        iso = disc(self.dir / "rac1-pal.iso")
        self.assertEqual(self.find(self.dir), (iso.resolve(), []))

    def test_no_image(self):
        image_, reasons = self.find(self.dir, self.dir / "missing")
        self.assertIsNone(image_)
        self.assertIn("no rac1-pal.iso in", reasons[0])

    def test_other_names_do_not_count(self):
        disc(self.dir / "SCES_509.16.iso")
        self.assertIsNone(self.find(self.dir)[0])

    def test_wrong_size(self):
        disc(self.dir / "rac1-pal.iso", size=PAL["disc"]["size"] - 2048)
        image_, reasons = self.find(self.dir)
        self.assertIsNone(image_)
        self.assertIn("bytes, not", reasons[0])

    def test_wrong_disc(self):
        disc(self.dir / "rac1-pal.iso", serial="SCUS_971.99")
        image_, reasons = self.find(self.dir)
        self.assertIsNone(image_)
        self.assertIn("boots SCUS_971.99", reasons[0])

    def test_not_a_disc(self):
        iso = self.dir / "rac1-pal.iso"
        iso.write_bytes(b"")
        os.truncate(iso, PAL["disc"]["size"])
        image_, reasons = self.find(self.dir)
        self.assertIsNone(image_)
        self.assertIn("boots nothing", reasons[0])

    def test_a_folder_with_the_name_is_skipped(self):
        (self.dir / "rac1-pal.iso").mkdir()
        self.assertIsNone(self.find(self.dir)[0])

    def test_environment_folders_come_first(self):
        first, second = self.dir / "a", self.dir / "b"
        disc(first / "rac1-pal.iso", size=1 << 20)
        good = disc(second / "rac1-pal.iso")
        with mock.patch.dict(os.environ, {"OPENRAC_DISCS": os.pathsep.join([str(first), str(second)])}):
            image_, reasons = self.find()
        self.assertEqual(image_, good.resolve())
        self.assertEqual(len(reasons), 1)

    def test_damaged_image_is_passed_over_when_hashed(self):
        iso = disc(self.dir / "rac1-pal.iso")
        self.assertEqual(self.find(self.dir)[0], iso.resolve())  # size and boot program only
        image_, reasons = ci_discs.find("rac1-pal", [self.dir], hashed=True)
        self.assertIsNone(image_)
        self.assertIn("damaged", reasons[0])

    def test_good_hash_is_remembered(self):
        iso = disc(self.dir / "rac1-pal.iso")
        digest = ci_discs.hashlib.sha1(iso.read_bytes()).hexdigest()
        stamps = self.dir / "stamps"
        good = {**PAL, "disc": {**PAL["disc"], "sha1": digest}}
        with mock.patch.object(ci_discs, "programs", return_value={"rac1-pal": good}):
            self.assertEqual(ci_discs.find("rac1-pal", [self.dir], True, stamps)[0], iso.resolve())
            with mock.patch.object(ci_discs.hashlib, "sha1", side_effect=AssertionError("hashed")):
                self.assertEqual(ci_discs.find("rac1-pal", [self.dir], True, stamps)[0], iso.resolve())
            os.truncate(iso, PAL["disc"]["size"])  # touched: hashed again
            iso.touch()
            self.assertEqual(ci_discs.find("rac1-pal", [self.dir], True, stamps)[0], iso.resolve())

    def test_one_program_only(self):
        disc(self.dir / "rac1-pal.iso")
        self.assertIsNotNone(self.find(self.dir)[0])
        self.assertIsNone(ci_discs.find("rac1-ntsc", [self.dir])[0])
        self.assertIsNone(ci_discs.find("rac2-pal", [self.dir])[0])

    def test_unknown_program(self):
        image_, reasons = ci_discs.find("rac9-pal", [self.dir])
        self.assertIsNone(image_)
        self.assertIn("no such program", reasons[0])

    def test_command_line(self):
        disc(self.dir / "rac1-pal.iso")
        self.assertEqual(ci_discs.main(["find", "rac1-pal", str(self.dir)]), 0)
        self.assertEqual(ci_discs.main(["find", "rac1-ntsc", str(self.dir)]), 1)
        self.assertEqual(ci_discs.main(["list", str(self.dir)]), 0)
        self.assertEqual(ci_discs.main([]), 2)
        self.assertEqual(ci_discs.main(["find"]), 2)
        self.assertEqual(ci_discs.main(["find", "rac1-pal", "--hash", str(self.dir)]), 1)
        self.assertEqual(ci_discs.main(["find", "rac1-pal", "--stamps"]), 2)


if __name__ == "__main__":
    unittest.main()
