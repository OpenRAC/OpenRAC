# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""What the argument proof reads in a caller's and a callee's code. A whole run needs a disc."""
import struct
import sys
import unittest
from pathlib import Path

ROOT = next(p for p in Path(__file__).resolve().parents if (p / "CONTRIBUTING.md").is_file())
sys.path.insert(0, str(ROOT / "port" / "trespasser"))

from translator.disc.retail import Part  # noqa: E402
from translator.proof import argument_proof  # noqa: E402
from translator.proof.run_proof import Function  # noqa: E402

BASE, CALLEE, OTHER = 0x200000, 0x201000, 0x202000
JR_RA, NOP = 0x03E00008, 0
LW_A0, MOVE_S0_A0, MOVE_A0_S0, MOVE_V0_A0 = 0x8E040004, 0x0080802D, 0x0200202D, 0x0080102D


def jal(address: int) -> int:
    return 0x0C000000 | address >> 2


class Disc:
    """One program of three functions."""

    def __init__(self, caller, callee, other):
        self.parts = [Part("code", at, struct.pack(f"<{len(words)}I", *words), True)
                      for at, words in ((BASE, caller), (CALLEE, callee), (OTHER, other))]

    def program(self, _):
        return self.parts


def lines(caller, callee=(MOVE_V0_A0, JR_RA, NOP), other=(JR_RA, 0x24040001)):
    """The proof's answer for a call of `callee` that leaves its argument out."""
    names = {(-1, BASE): ["caller"], (-1, CALLEE): ["callee"], (-1, OTHER): ["other"]}
    code = argument_proof.Code(Disc(caller, callee, other), names, {})
    report = {"arguments_passed_through": {"caller": ["callee argument 1"]}, "arguments_filled_with_zero": {}}
    result = argument_proof.compare(report, {"callee": Function("callee", "int", ["int"], False)}, code, frozenset())
    return len(result.set_by_disc), len(result.left_over)


class ArgumentProof(unittest.TestCase):
    """A call whose argument the C leaves out."""

    def test_the_callers_own_argument_is_right(self):
        self.assertEqual(lines((jal(CALLEE), NOP, JR_RA, NOP)), (0, 0))

    def test_another_value_is_reported(self):
        self.assertEqual(lines((jal(CALLEE), LW_A0, JR_RA, NOP)), (1, 0))

    def test_not_when_the_callee_does_not_read_it(self):
        self.assertEqual(lines((jal(CALLEE), LW_A0, JR_RA, NOP), callee=(LW_A0, MOVE_V0_A0, JR_RA, NOP)), (0, 0))

    def test_the_callers_argument_put_back_after_a_call_is_right(self):
        self.assertEqual(lines((MOVE_S0_A0, jal(OTHER), NOP, jal(CALLEE), MOVE_A0_S0, JR_RA, NOP)), (0, 0))

    def test_what_a_call_leaves_is_counted_apart(self):
        words = (jal(OTHER), NOP, jal(CALLEE), NOP, JR_RA, NOP)
        self.assertEqual(lines(words, other=(LW_A0, JR_RA, NOP)), (0, 1))
        self.assertEqual(lines(words, other=(NOP, JR_RA, NOP)), (0, 0))

    def test_a_float_comes_in_its_own_registers(self):
        function = Function("f", "int", ["int", "float", "int", "float"], False)
        self.assertEqual([argument_proof.register_of(function, n) for n in (1, 2, 3, 4)],
                         [("i", 4), ("f", 12), ("i", 5), ("f", 13)])


if __name__ == "__main__":
    unittest.main()
