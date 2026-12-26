# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Disc-backed level comparisons on synthetic R5900 programs."""

from pathlib import Path
import struct
import unittest
from unittest.mock import patch

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.mips import asmc
from translator.checks import level_variants
from translator.catalogue.program import Program, split_places
from translator.disc.retail import Part, Retail


BASE = 0x210000
OTHER = 0x220000
LOW = 0x150000
RETURN = 0x03E00008
NOP = 0


def lui(high):
    return 0x3C020000 | high


def addiu(low):
    return 0x24430000 | (low & 0xFFFF)


def jal(address):
    return (3 << 26) | (address >> 2)


def text(base, words):
    return Part("text", base, struct.pack(f"<{len(words)}I", *words), True)


def copies(left, right, other=OTHER):
    program = Program()
    program.relocate = [LOW, 0x500000]
    program.places["caller"] = [(4, BASE), (11, other)]
    program.sizes["caller"] = 4 * len(left)
    code = Retail(None, {4: [text(BASE, left)], 11: [text(other, right)]}, LOW)
    return program, code


def scan(pair, gp=None):
    return level_variants.scan(*pair, gp)


def site(pair, gp=None):
    item, = scan(pair, gp)["findings"]
    result, = item["sites"]
    return result


class LevelVariants(unittest.TestCase):
    def test_level_numbers_are_grouped_by_value(self):
        pair = copies([lui(0), NOP, addiu(4)], [lui(0), NOP, addiu(11)])
        result = site(pair)
        self.assertEqual(result["offset"], 8)
        self.assertEqual(result["kind"], "literal")
        self.assertEqual(result["variants"], {"0x00000004": ["04:00210000"],
                                              "0x0000000B": ["11:00220000"]})

    def test_high_half_signed_low_and_logical_low(self):
        result = site(copies([lui(0x13), addiu(-4)], [lui(0x14), addiu(-4)]))
        self.assertEqual(result["kind"], "resident")
        self.assertEqual(set(result["variants"]), {"0x0012FFFC", "0x0013FFFC"})
        logical = site(copies([lui(0x12), 0x3443FFFF], [lui(0x12), 0x3443FFFE]))
        self.assertEqual(set(logical["variants"]), {"0x0012FFFF", "0x0012FFFE"})

    def test_gp_load_needs_a_known_base(self):
        pair = copies([0x8F82FFF0], [0x8F82FFF4])
        self.assertEqual(scan(pair)["counts"]["unresolved_operands"], 1)
        self.assertEqual(set(site(pair, 0x140000)["variants"]), {"0x0013FFF0", "0x0013FFF4"})

    def test_relocation_in_a_return_slot_is_not_a_changed_constant(self):
        pair = copies([lui(0x24), RETURN, 0x8C420010], [lui(0x25), RETURN, 0x8C420020])
        self.assertFalse(scan(pair)["findings"])
        self.assertEqual(scan(pair)["counts"]["overlay_operands"], 1)

    def test_return_slot_beyond_catalogue(self):
        p, code = copies([RETURN, NOP], [RETURN, 0x0000102D])
        p.sizes["caller"] = 4
        result = site((p, code))
        self.assertEqual((result["kind"], result["offset"]), ("return_delay", 4))
        self.assertIn("nop", result["variants"])
        code.levels[11] = [text(OTHER, [RETURN])]
        self.assertEqual(scan((p, code))["counts"]["incomplete_families"], 1)

    def test_branch_likely_slot_and_clobbered_upper_are_not_evidence(self):
        for prefix in ([0x45020003, lui(0x12)], [lui(0x12), 0x8C820000],
                       [lui(0x12), jal(0x180000), NOP], [lui(0x12), 0x14400003]):
            with self.subTest(prefix=prefix):
                pair = copies([*prefix, addiu(4)], [*prefix, addiu(8)])
                self.assertFalse(scan(pair)["findings"])

    def test_level_target_identity_and_call_table(self):
        p, code = copies([jal(BASE + 64)], [jal(OTHER + 64)])
        p.by_place = {(4, BASE + 64): "one", (11, OTHER + 64): "one"}
        self.assertFalse(scan((p, code))["findings"])
        p.by_place[11, OTHER + 64] = "two"
        self.assertEqual(site((p, code))["kind"], "direct_call")
        p.call_copy_callees = {"caller": [("one", None), ("two", {1})]}
        self.assertEqual(site((p, code))["kind"], "direct_call")
        p.call_copy_callees["caller"][1] = ("two", {0})
        self.assertEqual(scan((p, code))["counts"]["listed_call"], 1)

    def test_identical_words_can_name_different_callees(self):
        p, code = copies([jal(BASE + 64)], [jal(BASE + 64)], other=BASE)
        p.by_place = {(4, BASE + 64): "one", (11, BASE + 64): "two"}
        p.call_copy_callees = {"caller": [("one", None), ("two", None)]}
        result = site((p, code))
        self.assertEqual(result["kind"], "same_caller_address")
        self.assertEqual(result["variants"], {"one": ["04:00210000"], "two": ["11:00210000"]})

    def test_shorter_entry_at_an_alias_bounds_the_comparison(self):
        p, code = copies([NOP, NOP, addiu(4)], [NOP, NOP, addiu(11)])
        p.places["short"] = [(11, OTHER)]
        p.sizes["short"] = 8
        report = scan((p, code))
        self.assertEqual(report["counts"]["shortened_families"], 1)
        self.assertFalse(report["findings"])

    def test_jump_inside_a_body_is_relative(self):
        pair = copies([(2 << 26) | ((BASE + 4) >> 2), NOP],
                      [(2 << 26) | ((OTHER + 4) >> 2), NOP])
        self.assertFalse(scan(pair)["findings"])

    def test_target_with_no_unique_owner_is_not_guessed(self):
        p, code = copies([jal(BASE + 64)], [jal(OTHER + 64)])
        p.places.update(one=[(4, BASE + 64)], two=[(4, BASE + 64)], three=[(11, OTHER + 64)])
        report = scan((p, code))
        self.assertEqual(report["counts"]["unknown_target"], 1)
        self.assertFalse(report["findings"])

    def test_branch_likely_does_not_erase_an_earlier_operand(self):
        # A taken bc1fl uses the following lui. The addiu on the fall-through
        # path instead sees a high half from before the branch.
        pair = copies([lui(0x20), 0x45020003, lui(0x12), addiu(4)],
                      [lui(0x21), 0x45020003, lui(0x12), addiu(8)])
        self.assertEqual(scan(pair)["counts"]["unresolved_operands"], 1)
        self.assertFalse(scan(pair)["findings"])

    def test_level_hook_is_counted_apart(self):
        p, code = copies([jal(BASE + 64)], [jal(OTHER + 64)])
        p.by_place = {(4, BASE + 64): "one", (11, OTHER + 64): "two"}
        p.level_hooks = {"stub"}
        code.exe = [text(0x100000, [jal(0x110000)])]
        with patch.object(p, "code_places", side_effect=lambda s: [(-1, 0x110000 if s == "stub" else 0x100000)]):
            self.assertEqual(scan((p, code))["counts"]["level_hook"], 1)
        self.assertNotIn("level_hook", scan((p, code))["counts"])

    def test_same_target_address_but_different_owners_and_registers(self):
        p, code = copies([jal(0x280000)], [jal(0x280000)])
        p.by_place = {(4, 0x280000): "one", (11, 0x280000): "two"}
        self.assertEqual(site((p, code))["kind"], "direct_call")
        result = site(copies([addiu(4)], [0x24440004]))
        self.assertEqual(result["kind"], "instruction")
        self.assertEqual(len(result["variants"]), 2)

    def test_multiple_copies_in_one_level(self):
        p, code = copies([lui(0), addiu(4)], [lui(0), addiu(4)])
        p.places["caller"].append((4, BASE + 8))
        code.levels[4].append(text(BASE + 8, [lui(0), addiu(11)]))
        self.assertEqual(site((p, code))["variants"]["0x0000000B"], ["04:00210008"])

    def test_split_places_stay_separate(self):
        p, code = copies([addiu(4)], [addiu(11)])
        split_places(p, "caller", "custom", [(11, OTHER)])
        self.assertFalse(scan((p, code))["findings"])
        self.assertEqual(p.places["custom"], [(11, OTHER)])

    def test_scan_is_opt_in_and_disc_only(self):
        for enabled, present in ((False, True), (True, False), (True, True)):
            p, code = copies([lui(0), addiu(4)], [lui(0), addiu(11)])
            cfg = {"asm": {"enabled": True, "level_variants": enabled}}
            with patch.object(asmc, "retail_source", return_value=code if present else None):
                stage, _ = asmc.run(p, cfg, Path("."))
            self.assertEqual(stage.level_variants is not None, enabled and present)
            if stage.level_variants:
                self.assertEqual(stage.level_variants["counts"]["literal"], 1)
                self.assertIn("| caller | 0x4 | literal | 2 | 04:00210000 -> 0x00000004",
                              "\n".join(level_variants.markdown(stage.level_variants)))
            self.assertEqual(p.places["caller"], [(4, BASE), (11, OTHER)])
