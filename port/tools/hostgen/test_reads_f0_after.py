# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for asmc.Translator._f0_after: whether a call through a code address keeps its float result.

    python3 -m unittest port/tools/hostgen/test_reads_f0_after.py

Deadlocked's func_L01_0056DF50 calls a moby class's float getter through a code address, branches to its
epilogue and returns $f0 (Valix's Power Up! orb markers waited for it). Its vehicle check func_0053EF90 reads
the height getter's $f0 in the delay slot of the branch after the call (Kronos's turret prompt). But
func_L00_005DDF50 branches to the epilogue of a float function after reading a matrix through the $v0 its
call returned: that call returns an integer (Battledome's troopers and win need it).
"""
from __future__ import annotations

import sys
import types
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import asm  # noqa: E402
import asmc  # noqa: E402
import ctype  # noqa: E402


def code(ret: str, *, at_0x10c: asm.Insn | None = None, at_0x200: asm.Insn | None = None):
    insns = [
        asm.Insn("jalr", 0x100, 0, rs=2, rd=31),         # the call through a code address
        asm.Insn("sll", 0x104, 0),                        # its delay slot (nop)
        asm.Insn("beq", 0x108, 0, rs=0, rt=0, target=0x200),
        at_0x10c or asm.Insn("ld", 0x10C, 0, rs=29, rt=16),   # the branch's delay slot
        at_0x200 or asm.Insn("ld", 0x200, 0, rs=29, rt=31),
        asm.Insn("jr", 0x204, 0, rs=31),
        asm.Insn("addiu", 0x208, 0, rs=29, rt=29, imm=16),
    ]
    by = {i.addr: i for i in insns}
    return types.SimpleNamespace(
        at=by.get,
        reach=set(by),
        sig=types.SimpleNamespace(ret=ctype.Base(ret), params=[]),
        program=types.SimpleNamespace(typedefs={}),
    )


class F0AfterTest(unittest.TestCase):
    def where(self, t):
        return asmc.Translator._f0_after(t, 0x100)

    def test_a_branch_to_the_epilogue_of_a_float_function_hands_f0_back(self):
        self.assertEqual(self.where(code("float")), "return")

    def test_a_branch_to_the_epilogue_of_an_int_function_does_not(self):
        self.assertIsNone(self.where(code("int")))

    def test_f0_written_before_the_return_is_not_the_calls_result(self):
        self.assertIsNone(self.where(code("float", at_0x200=asm.Insn("mtc1", 0x200, 0, rt=0, fs=0))))

    def test_a_read_in_the_branchs_delay_slot_reads_f0(self):
        mov = asm.Insn("mov.s", 0x10C, 0, fs=0, fd=1)   # func_0053EF90: mov.s $f1, $f0 in the b's slot
        self.assertEqual(self.where(code("int", at_0x10c=mov)), "code")

    def test_v0_read_on_the_way_makes_it_an_integer_call(self):
        lqc2 = asm.Insn("lqc2", 0x10C, 0, rs=2)          # func_L00_005DDF50: lqc2 vf2, 0($v0)
        self.assertIsNone(self.where(code("float", at_0x10c=lqc2)))

    def test_v0_written_before_it_is_read_does_not(self):
        li = asm.Insn("addiu", 0x10C, 0, rs=0, rt=2, imm=1)   # li $v0, 1: the callee's $v0 is not used
        self.assertEqual(self.where(code("float", at_0x10c=li)), "return")


if __name__ == "__main__":
    unittest.main()
