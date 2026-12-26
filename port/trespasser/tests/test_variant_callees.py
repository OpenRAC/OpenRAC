# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""variant_callees.py's reading of the catalogue (no disc or decompilation needed).

    python3 -m unittest discover -s port/trespasser/tests -p test_variant_callees.py
"""
import tempfile
import unittest
from pathlib import Path

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.links import variant_callees


class CatalogueTest(unittest.TestCase):
    def test_variant_callees_reads_name_size_and_places(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "functions.tsv"
            path.write_text("# header\n"
                            "func_L01_003B2DC8\tfunc\t28\t-\t-\t-\t01:003B2DC8,05:003C0000\n")
            self.assertEqual(variant_callees.catalogue(path),
                             [("func_L01_003B2DC8", 28, [(1, 0x3B2DC8), (5, 0x3C0000)])])


if __name__ == "__main__":
    unittest.main()
