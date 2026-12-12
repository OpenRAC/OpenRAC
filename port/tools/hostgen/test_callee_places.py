# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for asmc.Translator._callee: which function a jal in a level's retail code calls.

    python3 -m unittest port/tools/hostgen/test_callee_places.py

A level's code overlays the executable above the level's text base, and the level carries its own
copy of every boot function there, at an address that is another boot function's in the executable.
Deadlocked's level 4 has func_00473A88 (set_state, 60 bytes) at 0x544548, where the executable has
func_00544548 (3796 bytes): a jal 0x544548 in level 4 is set_state. Taking the executable's function
left the Sarathos rope in state 0, which re-ran its init every tick and hung the game.
"""
from __future__ import annotations

import sys
import types
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import asmc  # noqa: E402

PLACES = {
    "func_00544548": [(-1, 0x544548), (4, 0x66A2E8)],
    "func_00473A88": [(-1, 0x473A88), (4, 0x544548)],
    "func_00120000": [(-1, 0x120000)],
}


def translator(home: int, by_place: dict):
    program = types.SimpleNamespace(
        functions={name: object() for name in PLACES},
        code_names=[],
        canonical=lambda sym: sym,
        by_place=by_place,
        code_places=lambda sym: PLACES[sym],
    )
    return types.SimpleNamespace(program=program, home=home)


class CalleePlacesTest(unittest.TestCase):
    def callee(self, home, target, by_place=None):
        by_place = {(-1, 0x544548): "func_00544548", (-1, 0x120000): "func_00120000"} if by_place is None else by_place
        return asmc.Translator._callee(translator(home, by_place), target, None)

    def test_a_level_calls_its_own_copy_at_an_address_the_executable_has_another_function_at(self):
        self.assertEqual(self.callee(4, 0x544548), "func_00473A88")

    def test_the_executable_is_the_callee_where_the_level_has_nothing(self):
        self.assertEqual(self.callee(4, 0x120000), "func_00120000")

    def test_the_executables_own_code_keeps_its_places(self):
        self.assertEqual(self.callee(-1, 0x544548), "func_00544548")

    def test_a_place_the_catalogue_names_for_the_level_still_comes_first(self):
        by_place = {(4, 0x544548): "func_00473A88", (-1, 0x544548): "func_00544548"}
        self.assertEqual(self.callee(4, 0x544548, by_place), "func_00473A88")


if __name__ == "__main__":
    unittest.main()
