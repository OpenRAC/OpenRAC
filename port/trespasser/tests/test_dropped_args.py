# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""dropped_args.py's reading of game_protos.h (no game needed).

    python3 -m unittest discover -s port/trespasser/tests -p test_dropped_args.py
"""
import tempfile
import unittest
from pathlib import Path

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.checks import dropped_args


class ProtosTest(unittest.TestCase):
    def test_parameter_types_are_read_without_their_names(self):
        text = ("/* Generated */\n"
                "extern void func_00100000(int a, float b);\n"
                "int func_00100100(void);\n"
                "unsigned char *func_00100200(struct moby *m, int);\n")
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "game_protos.h"
            path.write_text(text)
            protos = dropped_args.protos(path)
        self.assertEqual(protos, {
            "func_00100000": ["int", "float"],
            "func_00100100": [],
            "func_00100200": ["struct moby *", "int"],
        })

    def test_only_float_is_a_float_kind(self):
        self.assertEqual(dropped_args.kind(" float "), "f")
        self.assertEqual(dropped_args.kind("double"), "i")
        self.assertEqual(dropped_args.kind("int"), "i")


if __name__ == "__main__":
    unittest.main()
