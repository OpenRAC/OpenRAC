# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""data_moves.py on a made-up map: runs of pairs that moved alike, written and read back.

    python3 -m unittest discover -s port/trespasser/tests -p test_data_moves.py
"""
import tempfile
import unittest
from pathlib import Path

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.match import data_moves

MAP = {"programs": {
    "boot": {"data": {"00100000": "00100010", "00100004": "00100014", "00100008": "00100020"}},
    "level:03": {"data": {"00200000": "001FFF00"}},
}}


class DataMovesTest(unittest.TestCase):
    def test_pairs_that_moved_alike_make_one_run(self):
        self.assertEqual(data_moves.runs(MAP), [
            ("boot", 0x100000, 0x100004, 0x10, 2),
            ("boot", 0x100008, 0x100008, 0x18, 1),
            ("level:03", 0x200000, 0x200000, -0x100, 1),
        ])

    def test_the_written_table_reads_back_and_moves_an_address_inside_a_run(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "data_moves.tsv"
            path.write_text(data_moves.write(MAP, "test"))
            table = data_moves.read(path)
        self.assertEqual(table["boot"], [(0x100000, 0x100004, 0x10), (0x100008, 0x100008, 0x18)])
        self.assertEqual(data_moves.moved(table, "boot", 0x100002), 0x100012)
        self.assertEqual(data_moves.moved(table, "level:03", 0x200000), 0x1FFF00)
        self.assertIsNone(data_moves.moved(table, "boot", 0x10000C))
        self.assertIsNone(data_moves.moved(table, "level:04", 0x200000))


if __name__ == "__main__":
    unittest.main()
