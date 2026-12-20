# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for frontbin_copies_rac3.py and hostgen's frontbin_copy_units: the levels' copies of
front-end functions that run the front end's C, renamed.

    python3 -m unittest port/tools/hostgen/test_frontbin_copies_rac3.py
"""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import frontbin_copies_rac3 as fc  # noqa: E402
import hostgen  # noqa: E402

GP = 0x001DC8B0
NOP, JR_RA = 0, 0x03E00008


def jal(target: int) -> int:
    return 0x0C000000 | (target >> 2)


def lui(rt: int, high: int) -> int:
    return 0x3C000000 | (rt << 16) | high


def addiu(rt: int, rs: int, low: int) -> int:
    return 0x24000000 | (rs << 21) | (rt << 16) | (low & 0xFFFF)


FRONT = (0x00381000, 0x00400000)
NAMES_AT = {(1, 0x0040E0D8): "func_L01_0040E0D8"}


class PairTest(unittest.TestCase):
    def test_calls_and_globals_pair(self):
        front = (lui(4, 0x002D), addiu(4, 4, 0x2100), jal(0x0038CB78), NOP, JR_RA, NOP)
        copy = (lui(4, 0x001F), addiu(4, 4, 0x4B40), jal(0x0040E0D8), NOP, JR_RA, NOP)
        code, data = fc.pair(front, copy, GP)
        self.assertEqual(code, {0x0038CB78: {0x0040E0D8}})
        self.assertEqual(data, {0x002D2100: {0x001F4B40}})

    def test_other_word_differs(self):
        self.assertIsInstance(fc.pair((NOP, JR_RA), (addiu(2, 0, 1), JR_RA), GP), str)


class RenamesTest(unittest.TestCase):
    BODY = ("extern u8 D_2D2100[];\nextern void func_0038CB78(void *);\n"
            "void func_003822C8(void) { func_0038CB78(D_2D2100 + 4); }\n")

    def renames(self, body: str, code: dict, data: dict):
        return fc.renames(body, code, data, 1, NAMES_AT, FRONT, 0x003822C8)

    def test_renamed(self):
        out = self.renames(self.BODY, {0x0038CB78: {0x0040E0D8}}, {0x002D2104: {0x001F4B44}})
        self.assertEqual(out, {"func_0038CB78": "func_L01_0040E0D8", "D_2D2100": "D_L01_001F4B40"})

    def test_global_moved_two_ways(self):
        out = self.renames(self.BODY, {}, {0x002D2100: {0x001F4B40}, 0x002D2104: {0x001F0000}})
        self.assertIsInstance(out, str)

    def test_unnamed_global(self):
        self.assertIsInstance(self.renames(self.BODY, {}, {0x00350000: {0x001F0000}}), str)

    def test_front_end_name_with_no_pair(self):
        # The call is the same word in both: the C names a front-end function the copy does not move.
        self.assertIsInstance(self.renames(self.BODY, {}, {}), str)

    def test_moving_literal(self):
        body = self.BODY.replace("D_2D2100 + 4", "(u8 *)0x2D2100")
        out = self.renames(body, {0x0038CB78: {0x0040E0D8}}, {0x002D2100: {0x001F4B40}})
        self.assertIsInstance(out, str)


class TextTest(unittest.TestCase):
    FILE = ('#include "common.h"\n'
            "extern void func_00399999(void);\n"
            "/* --- end of declarations from other files --- */\n"
            "/* localdecomp:start func_00381000 */\n"
            '#include "vu0.h"\n'
            "typedef struct { s32 a; } T_381000;\n"
            "static s32 count;\n"
            "void func_00381000(T_381000 *t) { if (t) { t->a = '}'; } }\n"
            "/* localdecomp:end func_00381000 */\n"
            "/* localdecomp:start func_00381100 */\n"
            "void func_00381100(T_381000 *t) { func_00381000(t); }\n"
            "/* localdecomp:end func_00381100 */\n")

    def test_earlier_types_and_headers_kept(self):
        text = hostgen.frontbin_copy_text(self.FILE, "func_00381100", {"func_00381100": "func_L01_00400000"})
        self.assertIn('#include "vu0.h"', text)
        self.assertIn("} T_381000;", text)
        self.assertNotIn("static s32 count", text)  # the front end's own datum
        self.assertNotIn("t->a", text)  # another function's definition
        self.assertNotIn("func_00399999", text)
        self.assertIn("void func_L01_00400000(T_381000 *t)", text)

    def test_items(self):
        items = hostgen.top_level_items("int f(void) { return '{'; }\ntypedef struct { int a; } S;\n"
                                        "/* a comment */\n#define X 1\n")
        self.assertEqual([d for _, d in items], [True, False, False])
        self.assertTrue(items[2][0].strip().endswith("#define X 1"))


class UnitsTest(unittest.TestCase):
    def test_unit_written_renamed(self):
        with tempfile.TemporaryDirectory() as tmp:
            game, root = Path(tmp) / "game", Path(tmp) / "prep"
            (root / "src/frontbin").mkdir(parents=True)
            game.mkdir()
            (root / "src/frontbin/381140.c").write_text(
                '#include "common.h"\n'
                "extern void func_00399999(void);\n"
                "extern u8 D_2D2100[];\n"
                "/* --- end of declarations from other files --- */\n\n"
                "/* localdecomp:start func_003822C8 */\n"
                "extern void func_0038CB78(void *);\n"
                "void func_003822C8(void) { func_0038CB78(D_2D2100); }\n"
                "/* localdecomp:end func_003822C8 */\n")
            (game / "copies.tsv").write_text(
                "# header\nfunc_L01_003F2988\tfunc_003822C8\tsrc/frontbin/381140.c\t"
                "D_2D2100=D_L01_001F4B40,func_003822C8=func_L01_003F2988,func_0038CB78=func_L01_0040E0D8\n")
            cfg = {"frontbin_copies": "copies.tsv"}
            cfg["frontbin_copy_units"] = hostgen.frontbin_copy_rows(game, cfg)
            units = hostgen.frontbin_copy_units(cfg, root)
            self.assertIn(units[0], hostgen.units_of(Path(tmp), {**cfg, "sources": [], "skip": []}))
            self.assertEqual(units, ["src/levels/frontbin_copies/func_L01_003F2988.c"])
            text = (root / units[0]).read_text()
            self.assertIn("void func_L01_003F2988(void) { func_L01_0040E0D8(D_L01_001F4B40); }", text)
            self.assertIn("extern u8 D_L01_001F4B40[];", text)
            self.assertNotIn("func_00399999", text)  # a declaration the block does not use
            self.assertNotIn("func_003822C8", text)


if __name__ == "__main__":
    unittest.main()
