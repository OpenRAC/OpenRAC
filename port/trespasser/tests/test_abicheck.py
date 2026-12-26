# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The ABI check follows generated copy helpers without guessing dynamic targets."""

import tempfile
import unittest
from pathlib import Path

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.checks import abicheck


def jal(address):
    return (3 << 26) | (address >> 2)


class Disc:
    def __init__(self):
        self.words = {
            (-1, 0x1000): jal(0x2000), (-1, 0x1004): 0, (-1, 0x1008): jal(0x2000),
            (0, 0x3000): jal(0x3100), (0, 0x3008): jal(0x3200),
            (1, 0x4000): jal(0x4100), (1, 0x4008): jal(0x4200),
        }

    def word(self, level, address):
        return self.words.get((level, address))


def hook(k):
    return f"openrac_hook_in_copy(0x1000u, 12u, 0, 0x3000u, 0x2000u, {k}u)"


class CopyTargets(unittest.TestCase):
    def setUp(self):
        self.disc = Disc()
        self.at = {(-1, 0x2000): ["stub"], (0, 0x3000): ["caller"], (1, 0x4000): ["caller"],
                   (0, 0x3100): ["one"], (0, 0x3200): ["two"],
                   (1, 0x4100): ["three"], (1, 0x4200): ["four"]}

    def test_canonical_code_address(self):
        self.assertEqual(abicheck.targets("(openrac_code_in_copy(2, 0x100u, 16u, self, 0x400u))", {0}),
                         [(2, 0x400)])
        self.assertEqual(abicheck.targets("openrac_code_formed(2, 0x100u, 16u, self, 0x400u, "
                                          "OPENRAC_LCODE(1, 0x800u))", {0}), [(2, 0x400)])
        self.assertIsNone(abicheck.targets("openrac_code_in_copy(2, 0x100u, 16u, self, callback)", {0}))

    def test_kth_and_merged_calls(self):
        self.assertEqual(abicheck.hook_targets(hook(1), self.at, self.disc), [(0, 0x3200), (1, 0x4200)])
        self.assertEqual(abicheck.hook_targets(hook(2), self.at, self.disc), [(0, 0x3100), (1, 0x4100)])
        self.disc.words[1, 0x4000] = 0
        self.assertEqual(abicheck.hook_targets(hook(0), self.at, self.disc), [(0, 0x3100), (-1, 0x2000)])

    def test_missing_or_ambiguous_evidence(self):
        self.assertIsNone(abicheck.hook_targets(hook(0), self.at, None))
        self.assertIsNone(abicheck.hook_targets(hook(0), {**self.at, (1, 0x5000): ["caller"]}, self.disc))
        del self.disc.words[1, 0x4000]
        self.assertIsNone(abicheck.hook_targets(hook(0), self.at, self.disc))

    def test_later_level_mismatch_without_all(self):
        with tempfile.TemporaryDirectory() as d:
            gen = Path(d)
            (gen / "functions.c").write_text("""
static const openrac_fn_entry k_overlay_00[] = {
    {0x3000u, (openrac_host_fn)caller, "caller"},
    {0x3100u, (openrac_host_fn)one, "one"},
};
static const openrac_fn_entry k_overlay_01[] = {
    {0x4000u, (openrac_host_fn)caller, "caller"},
    {0x4100u, (openrac_host_fn)three, "three"},
};
""")
            (gen / "game_protos.h").write_text("void one(int a);\nvoid three(float a);\n")
            (gen / "caller.c").write_text("void caller(void)\n{\n    GFN(void (*)(int), " + hook(0) + ")(1);\n}\n")
            self.assertEqual(abicheck.check(gen)[1]["unknown"], 1)
            errors, stats = abicheck.check(gen, disc=self.disc)
            self.assertEqual(stats["known"], 1)
            self.assertEqual(len(errors), 1)
            self.assertIn("calls three at L01:0x00004100", errors[0])
