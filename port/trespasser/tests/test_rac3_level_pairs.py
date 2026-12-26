# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""rac3_level_pairs.py's readers on made-up tables and segments (no disc or decompilation needed).

    python3 -m unittest discover -s port/trespasser/tests -p test_rac3_level_pairs.py
"""
import struct
import tempfile
import unittest
from pathlib import Path

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.match import rac3_level_pairs as lp


class ReadersTest(unittest.TestCase):
    def test_words_come_from_the_segment_that_holds_them(self):
        segs = [(0x100000, struct.pack("<4I", 1, 2, 3, 4)), (0x200000, struct.pack("<I", 9))]
        self.assertEqual(lp.words(segs, 0x100004, 8), [2, 3])
        self.assertEqual(lp.words(segs, 0x200000, 4), [9])
        self.assertIsNone(lp.words(segs, 0x10000C, 8))

    def test_the_catalogue_gives_size_and_places_by_level(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "functions.tsv"
            path.write_text("# name\tkind\tsize\ta\tb\tc\tplaces\n"
                            "func_L03_00300000\tfunc\t40\t-\t-\t-\t03:00300000,05:00310000\n"
                            "short\trow\n")
            self.assertEqual(lp.catalogue(path), {"func_L03_00300000": (40, {3: 0x300000, 5: 0x310000})})

    def test_the_instruction_after_a_call_completes_its_argument(self):
        """lui a0, 0x27; jal; addiu a0, 0x6E60 (the call's argument); addiu a0, 4 (after it: no address)."""
        code = [0x3C040027, 0x0C132BA4, 0x24846E60, 0x24840004]
        self.assertEqual(lp.formed(code, 0x001DC8B0), {0x00276E60: [2]})
        # An upper half loaded there is there after the call; one from before it is not.
        code = [0x3C040027, 0x0C132BA4, 0x3C030020, 0x24840004, 0x24630008]
        self.assertEqual(lp.formed(code, 0x001DC8B0), {0x00200008: [4]})

    def test_a_level_without_a_gp_row_takes_the_default(self):
        with tempfile.TemporaryDirectory() as temp:
            (Path(temp) / "config").mkdir()
            (Path(temp) / "config/gp.tsv").write_text("us\tlevel_03\t001E0000\n")
            self.assertEqual(lp.level_gp(Path(temp), "us", 3), 0x1E0000)
            self.assertEqual(lp.level_gp(Path(temp), "us", 4), 0x001DC8B0)
            self.assertEqual(lp.level_gp(Path(temp), "pal", 3), 0x001DC8B0)


if __name__ == "__main__":
    unittest.main()
