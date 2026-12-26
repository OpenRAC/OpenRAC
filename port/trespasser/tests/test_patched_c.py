#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests patched_c.py: which retail_patches words a function's C can take in its literals.

Run with python3 -m unittest discover -s port/trespasser/tests -p test_patched_c.py.
The literals are read with Clang where it is there; the words are made here.
"""
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import types
import unittest
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.lower import lower  # noqa: E402
from translator.csource import patched_c  # noqa: E402
from translator.csource.patched_c import ADDIU, LUI, ORI, SLTI  # noqa: E402

ZERO, AT, V0, A0 = 0, 1, 2, 4
MTC1 = (0x11 << 26) | (4 << 21)


def i_type(op: int, rs: int, rt: int, imm: int) -> int:
    return (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)


def mtc1(rt: int, fs: int) -> int:
    return MTC1 | (rt << 16) | (fs << 11)


def float_words(value: float, reg: int = AT) -> list[int]:
    bits = struct.unpack("<I", struct.pack("<f", value))[0]
    return [i_type(LUI, 0, reg, bits >> 16), i_type(ORI, reg, reg, bits & 0xFFFF), mtc1(reg, 0)]


def int_use(value: int, imm, sign: int = 1) -> dict:
    return {"kind": "int", "value": value, "effective": sign * value, "sign": sign, "imm": imm,
            "folded": False, "node": {"kind": "IntegerLiteral", "value": str(value)}}


def float_use(value: float, folded: bool = False, text: str | None = None) -> dict:
    return {"kind": "float", "bits": patched_c.float_bits(value), "sign": 1, "imm": None, "folded": folded,
            "integral": False, "node": {"kind": "FloatingLiteral", "value": text or repr(value)}}


class Decide(unittest.TestCase):
    def test_a_float_loaded_once_takes_its_new_value(self):
        before = float_words(0.02)
        after = float_words(1 / 60)
        change, why = patched_c.decide([float_use(0.02)], before, after)
        self.assertEqual(why, "")
        self.assertEqual(change["f"], {patched_c.float_bits(0.02): patched_c.float_bits(1 / 60)})
        uses = [float_use(0.02)]
        self.assertEqual(patched_c.apply(uses, change), 1)
        self.assertEqual(patched_c.float_bits(float(uses[0]["node"]["value"])), patched_c.float_bits(1 / 60))

    def test_a_float_the_c_has_twice_and_the_code_loads_once(self):
        # one load for both is the compiler's way; not where another literal is worked out with one
        change, why = patched_c.decide([float_use(0.02), float_use(0.02)], float_words(0.02),
                                       float_words(1 / 60))
        self.assertIsNotNone(change)
        change, why = patched_c.decide([float_use(0.02), float_use(0.02), float_use(2.0, folded=True)],
                                       float_words(0.02), float_words(1 / 60))
        self.assertIsNone(change)
        self.assertIn("loads it 1 times", why)

    def test_a_float_worked_out_with_another_number_stays_code(self):
        change, _ = patched_c.decide([float_use(0.02, folded=True)], float_words(0.02), float_words(1 / 60))
        self.assertIsNone(change)

    def test_a_float_changed_in_one_place_only_stays_code(self):
        before = float_words(0.02) + float_words(0.02, V0)
        after = float_words(1 / 60) + float_words(0.02, V0)
        change, why = patched_c.decide([float_use(0.02), float_use(0.02)], before, after)
        self.assertIsNone(change)
        self.assertIn("some places only", why)

    def test_an_immediate_and_a_comparison(self):
        # a = 150; if (x <= 49) ...: li 150, slti 50
        before = [i_type(ADDIU, ZERO, V0, 150), i_type(SLTI, A0, AT, 50)]
        after = [i_type(ADDIU, ZERO, V0, 180), i_type(SLTI, A0, AT, 60)]
        uses = [int_use(150, 150), int_use(49, 50)]
        change, why = patched_c.decide(uses, before, after)
        self.assertEqual(why, "")
        self.assertEqual(change["i"], {150: 180, 50: 60})
        patched_c.apply(uses, change)
        self.assertEqual([u["node"]["value"] for u in uses], ["180", "59"])

    def test_a_subtraction_takes_the_new_step(self):
        before = [i_type(ADDIU, A0, V0, -25)]
        after = [i_type(ADDIU, A0, V0, -30)]
        uses = [dict(int_use(25, -25), slope=-1)]
        change, _ = patched_c.decide(uses, before, after)
        patched_c.apply(uses, change)
        self.assertEqual(uses[0]["node"]["value"], "30")

    def test_one_load_for_two_literals(self):
        before = [i_type(ADDIU, ZERO, V0, 150)]
        after = [i_type(ADDIU, ZERO, V0, 180)]
        change, why = patched_c.decide([int_use(150, 150), int_use(150, 150)], before, after)
        self.assertEqual(change["i"], {150: 180})

    def test_the_same_number_where_its_word_cannot_be_told_stays_code(self):
        # two literals give 150 and the code has it once: the third might have been it
        before = [i_type(ADDIU, ZERO, V0, 150)]
        after = [i_type(ADDIU, ZERO, V0, 180)]
        change, why = patched_c.decide([int_use(150, 150), int_use(150, 150), int_use(150, None)], before, after)
        self.assertIsNone(change)
        self.assertIn("cannot tell", why)

    def test_a_multiplication_gives_no_other_number(self):
        # (x * 5 + 2) / 6 twice, li 6 once: the 5s are no 6
        before = [i_type(ADDIU, ZERO, V0, 6)]
        after = [i_type(ADDIU, ZERO, V0, 5)]
        times = dict(int_use(5, None), maybe=[5])
        change, why = patched_c.decide([times, int_use(6, 6), dict(times), int_use(6, 6)], before, after)
        self.assertEqual(change["i"], {6: 5})

    def test_more_in_the_code_than_in_the_c_stays_code(self):
        before = [i_type(ADDIU, ZERO, V0, 150), i_type(ADDIU, ZERO, A0, 150)]
        after = [i_type(ADDIU, ZERO, V0, 180), i_type(ADDIU, ZERO, A0, 180)]
        change, why = patched_c.decide([int_use(150, 150)], before, after)
        self.assertIsNone(change)

    def test_a_rewritten_instruction_stays_code(self):
        before = [i_type(ADDIU, ZERO, V0, 5)]
        after = [i_type(ORI, ZERO, V0, 5)]
        change, why = patched_c.decide([int_use(5, 5)], before, after)
        self.assertIsNone(change)
        self.assertIn("another instruction", why)

    def test_the_table_reads_back(self):
        rows = {"func_00100000": ("0123456789abcdef", {"f": {0x3CA3D70A: 0x3C888889}, "i": {-25: -30}})}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "c.tsv"
            patched_c.write(path, rows)
            self.assertEqual(patched_c.read(path), rows)

    def test_a_row_names_its_literals(self):
        """Only the literal a "#" item names changes, not another of the same number."""
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "table.tsv"
            rows = {"func_00100000": ("0123456789abcdef",
                                      {"f": {}, "i": {}, "n": {1: ("i", 5), 2: ("f", patched_c.float_bits(0.25))}})}
            patched_c.write(path, rows)
            self.assertIn("#1>i5 #2>f3E800000", path.read_text())
            change = patched_c.read(path)["func_00100000"][1]
            self.assertEqual(change, rows["func_00100000"][1])
        uses = [int_use(6, 6), int_use(6, 6), float_use(0.3)]
        self.assertEqual(patched_c.apply(uses, change), 2)
        self.assertEqual([u["node"]["value"] for u in uses], ["6", "5", "0.25"])


@unittest.skipUnless(shutil.which("clang"), "needs Clang")
class Literals(unittest.TestCase):
    def uses(self, body: str) -> list[dict]:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "t.c"
            path.write_text("typedef float f32; extern int g(int);\n"
                            f"void f(int x, f32 y, int *p) {{ {body} }}\n")
            out = subprocess.run(["clang", "-Xclang", "-ast-dump=json", "-fsyntax-only", str(path)],
                                 capture_output=True, text=True, check=True).stdout
        fn = next(d for d in json.loads(out)["inner"] if d.get("name") == "f")
        body_node = next(c for c in fn["inner"] if c["kind"] == "CompoundStmt")
        return patched_c.literal_uses(body_node)

    def test_where_the_code_has_each_number(self):
        uses = self.uses("int a = 150; if (x <= 49) a = x - 25; a += g(30) + p[50]; x = x * 5 + x / 6 + (x & 3);")
        self.assertEqual([(u["value"], u["imm"]) for u in uses],
                         [(150, 150), (49, 50), (25, -25), (30, 30), (50, None), (5, None), (6, 6), (3, 3)])

    def test_floats(self):
        uses = self.uses("f32 z = y * 0.02f; z = -0.5f * y + 50; z = 2.0f * 3.0f;")
        self.assertEqual([u["kind"] for u in uses], ["float"] * 5)
        self.assertEqual(patched_c.bits_float(uses[1]["bits"]), -0.5)
        self.assertTrue(uses[2]["integral"])
        self.assertTrue(uses[3]["folded"] and uses[4]["folded"])


class PatchedSymbolTest(unittest.TestCase):
    """Whose words a definition's literals take: a level's copy with a type of its own calls its C, front_L01_...."""

    def symbol(self, name: str, static: bool, names: list[str]) -> str:
        unit = types.SimpleNamespace(ast={"inner": [{"name": n} for n in names]}, _defined_symbol=lambda decl: decl["name"])
        decl = {"name": name, "storageClass": "static"} if static else {"name": name}
        return lower.Unit._patched_symbol(unit, decl)

    def test_symbols(self):
        both = ["front_L01_004050C0", "func_L01_004050C0"]
        self.assertEqual(self.symbol("front_L01_004050C0", True, both), "func_L01_004050C0")
        self.assertEqual(self.symbol("func_L01_004050C0", False, both), "")
        self.assertEqual(self.symbol("func_L01_004050C0", False, both[1:]), "func_L01_004050C0")
        self.assertEqual(self.symbol("helper", True, both), "")


if __name__ == "__main__":
    unittest.main()
