# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""variant_check.py's reading of variant_callees.tsv (no Clang needed).

    python3 -m unittest discover -s port/trespasser/tests -p test_variant_check.py
"""
import tempfile
import unittest
from pathlib import Path

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.links import variant_check


class ReadTest(unittest.TestCase):
    def test_rows_split_their_register_lists_and_drop_the_dash(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "variant_callees.tsv"
            path.write_text("# caller\tcallee\tlevel\tplace\tword\tpasses\tresult\n"
                            "func_L01_003B2DC8\tfunc_L01_00459AF8\t1\t003B2DC8\t2\ta0 a1\tv0\n"
                            "func_L01_003B2DC8\tfunc_L05_00400000\t5\t003B2DC8\t2\t-\t-\n"
                            "short\trow\n")
            rows = variant_check.read(path)
        self.assertEqual(rows, [
            ("func_L01_003B2DC8", "func_L01_00459AF8", 1, "003B2DC8", 2, {"a0", "a1"}, {"v0"}),
            ("func_L01_003B2DC8", "func_L05_00400000", 5, "003B2DC8", 2, set(), set()),
        ])


if __name__ == "__main__":
    unittest.main()
