# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for never_run.py: what a small made-up program can reach.

    python3 -m unittest port/trespasser/tests/test_never_run.py      (no Clang needed)
"""
from __future__ import annotations

import struct
import tempfile
import unittest
from pathlib import Path

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.checks import never_run
from translator.disc import retail

JR_RA, NOP = 0x03E00008, 0


def jal(target: int) -> int:
    """A call."""
    return 3 << 26 | (target >> 2) & 0x3FFFFFF


def formed(address: int) -> list[int]:
    """lui and addiu of an address, into $a0."""
    return [0x3C040000 | (address + 0x8000) >> 16, 0x24840000 | address & 0xFFFF]


CODE = {
    0x00100000: [jal(0x00100020), NOP, JR_RA, NOP],      # the entry, no C
    0x00100020: [*formed(0x00100040), JR_RA, NOP],       # called; forms an address
    0x00100040: [NOP + 0x24020001, 0x24030002, NOP + 0x24020001, 0x24030002],   # goes on into the next
    0x00100050: [JR_RA, NOP, 0, 0],
    0x00100060: [jal(0x00100070), NOP, JR_RA, NOP],      # nothing calls it
    0x00100070: [JR_RA, NOP, 0, 0],                      # only the one before calls it
    0x00100080: [jal(0x00100090), NOP, JR_RA, NOP],      # the host's
    0x00100090: [JR_RA, NOP, 0, 0],                      # only the host's calls it
    0x001000A0: [JR_RA, NOP, 0, 0],                      # its address is in the data
    0x001000B0: [JR_RA, NOP, 0, 0],                      # only the unwinder's description names it
    0x001000C0: [JR_RA, NOP, 0, 0],                      # with C, which C that runs calls
    0x001000D0: [JR_RA, NOP, 0, 0],                      # only another executable's level calls it
}
DATA = [0x001000A0, 7, 0x1C, 0x40, 0x001000B0, 0x10]


class Runs(unittest.TestCase):
    def reach(self) -> never_run.Reach:
        words = [w for at in sorted(CODE) for w in (CODE[at] + [0] * 8)[:(0x20 if at < 0x00100040 else 0x10) // 4]]
        memory = retail.Retail(None, {}, 0x00200000)
        memory.exe = [retail.Part(".text", 0x00100000, struct.pack(f"<{len(words)}I", *words), True),
                      retail.Part(".data", 0x00180000, struct.pack(f"<{len(DATA)}I", *DATA), False)]
        names = {at: f"func_{at:08X}" for at in CODE}
        report = {"without_c_places": {n: {"places": [[-1, n[5:]]], "kind": "asm"} for n in names.values() if n != "func_001000C0"},
                  "call_graph": {"func_00100020": ["func_001000C0"], "func_L39_00300000": ["func_001000D0"]}}
        import re
        return never_run.Reach({}, report, {-1: names}, memory, [re.compile("^func_L39_")])

    def test_what_runs(self):
        reach = self.reach()
        ran = reach.run({"func_00100000", "func_00100080"}, set(reach.data), {"func_00100080"}, set(), set())
        self.assertEqual(sorted(ran), [f"func_001000{x}" for x in ("00", "20", "40", "50", "80", "A0", "C0")])
        self.assertEqual(ran["func_00100050"], "flow of func_00100040")

    def test_a_look_by_hand_ends_it(self):
        reach = self.reach()
        ran = reach.run({"func_00100000"}, set(), set(), set(), {"func_00100040"})
        self.assertNotIn("func_00100040", ran)
        self.assertNotIn("func_00100050", ran)


    def test_a_level_function_of_the_ports_own_c(self):
        memory = retail.Retail(None, {}, 0x00200000)
        code = [jal(0x00300020), NOP, JR_RA, NOP, 0, 0, 0, 0, JR_RA, NOP, 0, 0]
        memory.exe = []
        for level in (1, 2):
            memory.levels[level] = [retail.Part(".text", 0x00300000, struct.pack(f"<{len(code)}I", *code), True)]
        names = {0x00300000: "func_L01_00300000", 0x00300020: "func_L01_00300020"}
        report = {"without_c_places": {}, "call_graph": {}}

        def ran(levels: tuple[int, ...]) -> list[str]:
            reach = never_run.Reach({}, report, {level: names for level in levels}, memory, [])
            return sorted(reach.run({"func_L01_00300000"}, set(), set(), {"func_L01_00300000"}, set()))

        self.assertEqual(ran((1,)), ["func_L01_00300000"])     # the C calls nothing
        self.assertEqual(ran((1, 2)), sorted(names.values()))  # another level's copy may call that level's own


class PortNames(unittest.TestCase):
    """What the port's own sources and tables name."""

    def test_a_second_executables_names_have_its_prefix(self):
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / "a.c").write_text("// mp_func_00100040\nmp_func_00100000(); mp_func_00100020__game(); func_00100060();\n")
            self.assertEqual(never_run.port_names([Path(folder)], "mp_"), {"func_00100000", "func_00100020"})
            self.assertEqual(never_run.port_names([Path(folder)]), {"func_00100060"})

    def test_places_a_table_pastes_a_name_from(self):
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / "maps.h").write_text("#define MP_MAP_HUD(level, hud, draw)\nMP_MAP_HUD(40, 00468298, 004682F0)\n")
            self.assertEqual(never_run.pasted_places(Path(folder)), {(40, 0x00468298), (40, 0x004682F0)})


if __name__ == "__main__":
    unittest.main()
