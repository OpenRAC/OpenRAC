#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for level_calls.py: level C that calls a function its own level does not have.

    python3 -m unittest port/trespasser/tests/test_level_calls.py
"""
from __future__ import annotations

import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.links import level_calls  # noqa: E402

CATALOGUE = """\
# name\tkind\tsize\tfingerprint\tremnant\tlevels\tplaces
func_L03_0032D348\tlevel\t336\taa\t0\t1\t03:0032D348
func_L07_00333E48\tlevel\t336\taa\t0\t1\t07:00333E48
func_L07_003AA4C0\tlevel\t64\tbb\t0\t1\t07:003AA4C0
func_L01_00402498\tshared\t80\tcc\t0\t3\t01:00402498,03:003EFD70,07:004039F8
func_003883C8\tfrontbin\t48\tdd\t0\t2\t01:0040BCE8,07:0040C5F8
func_L39_00587B70\tshared\t64\tee\t0\t1\t39:00587B70
"""
CALLER = """\
void func_L07_003AA4C0(gaddr o)
{
    func_L01_0040BCE8(o);
    func_L01_00402498(o);
    GFN(void (*)(gaddr), openrac_folded_call((const uint32_t[]){0x0432D348u}, 1, OPENRAC_LCODE(3, 0x0032D348u)))(o);
    %s
}
"""


class LevelCalls(unittest.TestCase):
    """Calls from a level's generated C, by the level catalogue."""

    def run_on(self, call: str, more: dict[str, str] | None = None, name: str = "func_L07_003AA4C0", below: str = "39",
               prefix: str = "") -> tuple[int, str]:
        """The status and what is printed for a caller NAME that makes CALL, with hostgen.json's more_places and prefix."""
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "gen").mkdir()
            (root / "gen/stubs.c").write_text("")
            (root / "gen/a.c").write_text((CALLER % call).replace("func_L07_003AA4C0", prefix + name))
            (root / "functions.tsv").write_text(CATALOGUE)
            (root / "hostgen.json").write_text(json.dumps({"more_places": more or {}, "prefix": prefix}))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                status = level_calls.main(["--gen", str(root / "gen"), "--game", str(root / "hostgen.json"),
                                           "--catalogue", str(root / "functions.tsv"), "--levels-below", below])
            return status, out.getvalue()

    def test_a_call_to_another_levels_function_is_found(self):
        """By its address in the other level or by its name; not one that follows the running copy's jal."""
        for call in ("GFN(void (*)(gaddr), OPENRAC_LCODE(3, 0x0032D348u))(o);", "func_L03_0032D348(o);"):
            status, text = self.run_on(call)
            self.assertEqual(status, 1)
            self.assertIn("func_L07_003AA4C0 calls func_L03_0032D348, which level 7 does not have", text)

    def test_the_levels_own_functions_are_not(self):
        """Its own, one it shares, a front-end function's copy, and one more_places gives it."""
        self.assertEqual(self.run_on("func_L07_00333E48(o);")[0], 0)
        self.assertEqual(self.run_on("func_L03_0032D348(o);", {"func_L03_0032D348": "07:00333E48"})[0], 0)

    def test_the_multiplayer_levels_can_be_left_out(self):
        """--levels-below, for the program that does not run them."""
        self.assertEqual(self.run_on("func_L03_0032D348(o);", name="func_L39_00587B70")[0], 0)
        self.assertEqual(self.run_on("func_L03_0032D348(o);", name="func_L39_00587B70", below="56")[0], 1)

    def test_a_second_executables_names_have_a_prefix(self):
        """hostgen.json's "prefix"."""
        status, text = self.run_on("mp_func_L03_0032D348(o);", name="func_L39_00587B70", below="56", prefix="mp_")
        self.assertEqual(status, 1)
        self.assertIn("func_L39_00587B70 calls func_L03_0032D348", text)


if __name__ == "__main__":
    unittest.main()
