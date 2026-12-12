# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for asm.void_value_definitions (asmc.void_value_definitions, asmc.result_readers): a C
definition matched `void` whose retail code returns a value in $v0/$f0 that its retail callers read.

    python3 -m unittest port/tools/hostgen/test_void_values.py
"""
from __future__ import annotations

import struct
import unittest

import asm
import asmc
import ctype
import retail
from program import Function, Program, Signature, canon

JR_RA, NOP = 0x03E00008, 0
LW_V0_A0 = 0x8C820000       # lw $v0, 0($a0)
LWC1_F0_A0 = 0xC4800000     # lwc1 $f0, 0($a0)
LI_V0_1 = 0x24020001        # addiu $v0, $zero, 1
SW_V0_S0 = 0xAE020004       # sw $v0, 4($s0)
SWC1_F0_S0 = 0xE6000008     # swc1 $f0, 8($s0)


def jal(target: int) -> int:
    return 0x0C000000 | ((target >> 2) & 0x3FFFFFF)


def code(words: dict[int, list[int]]) -> retail.Retail:
    r = retail.Retail(None, {}, 0x00200000)
    r.exe = [retail.Part("text", base, struct.pack(f"<{len(w)}I", *w), True) for base, w in words.items()]
    return r


# The executable's code (below `low`, so every place is the executable's, program -1):
#   0x100000 loads $v0 and returns it         (C: void)  - a caller stores $v0: moved, int
#   0x100200 returns nothing                  (C: void)  - a caller stores $v0, but nothing sets it: kept
#   0x100300 sets $v0                         (C: void)  - no caller reads it: kept
#   0x100400 loads $f0 and returns it         (C: void)  - a caller stores $f0: moved, float
#   0x100500 loads $v0 and returns it         (C: int)   - not void: left alone
#   0x100100 the caller of them all.
WORDS = {
    0x100000: [LW_V0_A0, JR_RA, NOP],
    0x100100: [jal(0x100000), NOP, SW_V0_S0,
               jal(0x100200), NOP, SW_V0_S0,
               jal(0x100300), NOP,
               jal(0x100400), NOP, SWC1_F0_S0,
               jal(0x100500), NOP, SW_V0_S0,
               JR_RA, NOP],
    0x100200: [JR_RA, NOP],
    0x100300: [LI_V0_1, JR_RA, NOP],
    0x100400: [LWC1_F0_A0, JR_RA, NOP],
    0x100500: [LW_V0_A0, JR_RA, NOP],
}


def void_sig(*params: str) -> Signature:
    return Signature(ctype.Base("void"), tuple(ctype.Base(p) for p in params), False, True)


def setup(words=WORDS, declared=None):
    source_of = code(words)
    program = Program()
    for addr in words:
        sym = f"func_{addr:08X}"
        sig = void_sig("int")
        if addr == 0x100500:
            sig = Signature(ctype.Base("int"), (ctype.Base("int"),), False, True)
        program.functions[sym] = Function(sym, sig, f"src/{addr:08X}.c",
                                          declared=list((declared or {}).get(sym, [])))
    program.index_places()
    tr = asmc.Translator(program, None, None, "host")
    index = asm.read_index([], tr.overlay_of)
    from_retail = retail.RetailCode(source_of, retail.starts_of(program), source_of.low)
    from_retail.read_pairs(1)
    index.code = retail.CombinedCode(index.code, from_retail)
    tr.index = index
    return program, tr, source_of


class ResultReaders(unittest.TestCase):
    def test_a_read_after_the_call_is_a_use_and_a_call_or_a_write_ends_the_look(self):
        r = asmc.result_readers(code(WORDS), {(-1, a) for a in WORDS})
        self.assertEqual(r[(-1, 0x100000)]["v0"], [(-1, 0x100100)])
        self.assertEqual(r[(-1, 0x100200)]["v0"], [(-1, 0x10010C)])
        # A call straight after: the result is not looked at.
        self.assertEqual(r[(-1, 0x100300)], {"calls": 1, "v0": [], "f0": []})
        self.assertEqual(r[(-1, 0x100400)]["f0"], [(-1, 0x100120)])
        self.assertEqual(r[(-1, 0x100400)]["v0"], [])

    def test_a_register_written_before_it_is_read_is_not_the_result(self):
        words = {0x100000: [LW_V0_A0, JR_RA, NOP],
                 0x100100: [jal(0x100000), NOP, LI_V0_1, SW_V0_S0, JR_RA, NOP]}
        r = asmc.result_readers(code(words), {(-1, 0x100000)})
        self.assertEqual(r[(-1, 0x100000)], {"calls": 1, "v0": [], "f0": []})

    def test_the_delay_slot_is_before_the_call_returns(self):
        # sw $v0 in the delay slot stores the value from before the call: not the result.
        words = {0x100000: [LW_V0_A0, JR_RA, NOP],
                 0x100100: [jal(0x100000), SW_V0_S0, JR_RA, NOP]}
        r = asmc.result_readers(code(words), {(-1, 0x100000)})
        self.assertEqual(r[(-1, 0x100000)]["v0"], [])


class VoidValueDefinitions(unittest.TestCase):
    def test_only_a_void_definition_whose_value_reaches_a_reading_caller_moves(self):
        program, tr, source_of = setup(declared={"func_00100000": [void_sig("int")]})
        found = asmc.void_value_definitions(tr, program, source_of, set())
        self.assertEqual(sorted(found), ["func_00100000", "func_00100400"])
        self.assertTrue(found["func_00100000"].startswith("int: 1 caller(s) read it, first at core:00100100"))
        self.assertTrue(found["func_00100400"].startswith("float:"))
        for sym, ret in (("func_00100000", "int"), ("func_00100400", "float")):
            f = program.functions[sym]
            self.assertIsNone(f.unit)
            self.assertTrue(f.asm)
            self.assertEqual(canon(f.sig.ret, program.typedefs), ret)
            self.assertEqual(len(f.sig.params), 1)  # the definition's parameters are kept
            self.assertIn(sym, program.from_assembly)
        for sym in ("func_00100200", "func_00100300", "func_00100500", "func_00100100"):
            self.assertIsNotNone(program.functions[sym].unit, sym)
            self.assertNotIn(sym, program.from_assembly)
        self.assertEqual(canon(program.functions["func_00100200"].sig.ret, program.typedefs), "void")

    def test_a_declaration_with_a_result_is_noted(self):
        decl = Signature(ctype.Base("s32"), (), False, True)
        program, tr, source_of = setup(declared={"func_00100000": [decl]})
        found = asmc.void_value_definitions(tr, program, source_of, set())
        self.assertIn("declared s32 elsewhere", found["func_00100000"])

    def test_host_wrapped_static_and_left_functions_keep_their_c(self):
        program, tr, source_of = setup()
        program.host.add("func_00100000")
        program.functions["func_00100400"].static = True
        found = asmc.void_value_definitions(tr, program, source_of, set())
        self.assertEqual(found, {})
        program, tr, source_of = setup()
        found = asmc.void_value_definitions(tr, program, source_of, {"func_00100000", "func_00100400"})
        self.assertEqual(found, {})

    def test_without_the_retail_program_nothing_moves(self):
        program, tr, _ = setup()
        self.assertEqual(asmc.void_value_definitions(tr, program, None, set()), {})
        self.assertIsNotNone(program.functions["func_00100000"].unit)


if __name__ == "__main__":
    unittest.main()
