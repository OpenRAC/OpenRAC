#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests rac3_pal60.py's choice of words and hostgen's retail patches.

Run with python3 -m unittest discover -s port/trespasser/tests -p test_rac3_pal60.py.
No disc is needed: the words are made here.
"""
import json
import re
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.mips import asmc  # noqa: E402
from translator.csource import patched_c  # noqa: E402
from translator.match import rac3_pal60  # noqa: E402
from translator.match import rac3_pal60_check  # noqa: E402
from translator.disc import retail  # noqa: E402
from translator.match.rac3_pal60 import (  # noqa: E402
    FRAME_HEIGHT,
    FULL_HEIGHT,
    WORDS,
    address_half,
    aligned_timing_words,
    confirmed,
    data_words,
    fifths,
    frame_height,
    left_alone,
    lone_ratio,
    number_words,
    partners,
    timing_words,
    whole_timing,
    wide_number,
)


def i_type(op: int, rs: int, rt: int, imm: int) -> int:
    """An instruction with a 16-bit immediate."""
    return (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)


ADDIU, LUI, ORI, LW, SLTI = 0x09, 0x0F, 0x0D, 0x23, 0x0A
JR_RA = 0x03E00008


def r_type(function: int, rs: int, rt: int, rd: int, shift: int = 0) -> int:
    """A three-register instruction."""
    return (rs << 21) | (rt << 16) | (rd << 11) | (shift << 6) | function


def f_type(function: int, fs: int, ft: int, fd: int) -> int:
    """Arithmetic on single floats."""
    return (0x11 << 26) | (16 << 21) | (ft << 16) | (fs << 11) | (fd << 6) | function


def set_float(value: float, register: int, at: int = 1) -> list[int]:
    """The code that makes VALUE in a float register: lui, ori where it needs one, mtc1."""
    bits = struct.unpack("<I", struct.pack("<f", value))[0]
    low = [i_type(ORI, at, at, bits)] if bits & 0xFFFF else []
    return [i_type(LUI, 0, at, bits >> 16), *low, (0x11 << 26) | (4 << 21) | (at << 16) | (register << 11)]


SLL, ADDU, DIV, MFLO, MFHI = 0x00, 0x21, 0x1A, 0x12, 0x10
ADD_S, MUL_S, DIV_S, MOV_S = 0, 2, 3, 6
SW, SWC1 = 0x2B, 0x39
# (a0 * 5 + 2) in v0, PAL's count of 50 Hz ticks before its division by 6.
TIMES_FIVE = [r_type(SLL, 0, 4, 2, 2), r_type(ADDU, 2, 4, 2), i_type(ADDIU, 2, 2, 2)]


class Numbers(unittest.TestCase):
    def test_whole_counts_only_grow(self):
        self.assertTrue(whole_timing(150, 180))
        self.assertTrue(whole_timing(8, 10))
        self.assertFalse(whole_timing(180, 150))
        self.assertFalse(whole_timing(1, 2))
        self.assertFalse(whole_timing(500, 620))

    def test_an_address_half(self):
        self.assertTrue(address_half([i_type(LUI, 0, 2, 0x1D), i_type(ADDIU, 2, 2, 0x5000)], 1))
        self.assertFalse(address_half([i_type(LW, 4, 2, 0), i_type(ADDIU, 2, 2, 50)], 1))
        # Nothing shows what the register holds: an address, to be safe.
        self.assertTrue(address_half([i_type(ADDIU, 2, 2, 50)], 0))

    def test_a_number_of_two_instructions(self):
        lui, ori = i_type(LUI, 0, 2, 180000 >> 16), i_type(ORI, 2, 2, 180000)
        self.assertEqual(wide_number([lui, ori], 0), (180000, 1))
        self.assertIsNone(wide_number([lui, i_type(ADDIU, 2, 2, 180000)], 0))

    def test_lone_numbers(self):
        self.assertTrue(lone_ratio(("float", 1.44), ("float", 1.2)))
        self.assertTrue(lone_ratio(("float", 1 / 17), ("float", 1 / 20)))
        self.assertFalse(lone_ratio(("float", 0.4), ("float", 0.45)))
        self.assertFalse(lone_ratio(("whole", 9), ("whole", 10)))  # rows of a page


class Table(unittest.TestCase):
    def test_a_word_once(self):
        rows = [line.split("\t")[:3] for line in rac3_pal60.TABLE.read_text(encoding="utf-8").splitlines()
                if not line.startswith("#")]
        self.assertEqual(len({tuple(row) for row in rows}), len(rows))

    def test_no_half_of_an_address(self):  # the first table had 18
        for line in rac3_pal60.TABLE.read_text(encoding="utf-8").splitlines():
            row = line.split("\t")
            if line.startswith("#"):
                continue
            old, new = int(row[3], 16), int(row[4], 16)
            if old >> 26 == new >> 26 == LUI:  # 0x001D0000: where the programs are, no float or count
                self.assertFalse(0x10 <= old & 0xFFFF < 0x80, line)

class Conversions(unittest.TestCase):
    def test_a_count_converted_is_the_count(self):
        code = [*TIMES_FIVE, i_type(ADDIU, 0, 3, 6), r_type(DIV, 2, 3, 0), r_type(MFLO, 0, 0, 2), JR_RA, 0]
        self.assertEqual(fifths(code), {3: (i_type(ADDIU, 0, 3, 5), "6 -> 5")})

    def test_a_remainder_by_six_stays(self):
        code = [i_type(ADDIU, 0, 3, 6), r_type(DIV, 4, 3, 0), r_type(MFHI, 0, 0, 2), JR_RA, 0]
        self.assertEqual(fifths(code), {})

    def test_a_six_stored_too_stays(self):
        code = [*TIMES_FIVE, i_type(ADDIU, 0, 3, 6), r_type(DIV, 2, 3, 0), r_type(MFLO, 0, 0, 2),
                i_type(SW, 5, 3, 0), JR_RA, 0]
        # n * 5 + 2 is n * 5 + n, so the division by 6 gives n.
        self.assertEqual(fifths(code), {2: (r_type(ADDU, 2, 4, 2), "n * 5 + 2 -> n * 6")})

    def test_places_that_share_a_division_agree(self):
        beq = 4 << 26 | 5 << 21  # to the division, with the 6 in its delay slot
        code = [beq | 7, 0, *TIMES_FIVE, beq | 7, i_type(ADDIU, 0, 3, 6),
                i_type(SW, 5, 3, 0), 0, *TIMES_FIVE, i_type(ADDIU, 0, 3, 6), i_type(SW, 5, 3, 0),
                r_type(DIV, 2, 3, 0), r_type(MFLO, 0, 0, 2), JR_RA, 0]
        code[5] = beq | (len(code) - 4 - 6)
        out = fifths(code)
        # Neither 6 is made 5, and both dividends are n * 6.
        self.assertEqual(sorted(out), [4, 11])
        self.assertTrue(all(what == "n * 5 + 2 -> n * 6" for _, what in out.values()))

    def test_a_float_conversion_is_a_move(self):
        code = [*set_float(5, 1), *set_float(2, 2), *set_float(6, 3),
                f_type(MUL_S, 12, 1, 4), f_type(ADD_S, 4, 2, 4), f_type(DIV_S, 4, 3, 0), i_type(SWC1, 5, 0, 0), JR_RA, 0]
        out = fifths(code)
        self.assertEqual(sorted(out), [6, 7, 8])
        self.assertTrue(all(word & 0x3F == MOV_S for word, _ in out.values()))

    def test_a_float_division_by_six_stays(self):
        code = [*set_float(6, 3), f_type(DIV_S, 12, 3, 0), JR_RA, 0]
        self.assertEqual(fifths(code), {})


class Twins(unittest.TestCase):
    def test_a_number_both_have_is_no_timing(self):
        pal = [i_type(ADDIU, 0, 4, 50), i_type(ADDIU, 0, 5, 60), JR_RA, 0]
        found = {0: (i_type(ADDIU, 0, 4, 60), "50 -> 60")}
        self.assertEqual(confirmed(pal, pal, found, {}), {})

    def test_a_number_only_the_twin_has(self):
        pal = [i_type(ADDIU, 0, 4, 50), JR_RA, 0]
        us = [i_type(ADDIU, 0, 4, 60), JR_RA, 0]
        found = {0: (us[0], "50 -> 60")}
        self.assertEqual(confirmed(pal, us, found, {}), found)

    def test_numbers_in_line(self):
        pal = [i_type(ADDIU, 0, 4, 100), i_type(LW, 5, 2, 8), i_type(ADDIU, 0, 6, 7), JR_RA, 0]
        us = [i_type(ADDIU, 0, 4, 120), i_type(LW, 5, 3, 12), 0, i_type(ADDIU, 0, 6, 7), JR_RA, 0]
        self.assertEqual(number_words(pal, us), {0: (us[0], "100 -> 120")})

    def test_a_factor_the_twin_has_not(self):
        pal = [*set_float(1.2, 1), f_type(MUL_S, 12, 1, 0), JR_RA, 0]
        us = [f_type(MOV_S, 12, 0, 0), JR_RA, 0]
        self.assertEqual({k: w for k, (w, _) in left_alone(pal, us, set()).items()},
                         {0: i_type(LUI, 0, 1, 0x3F80), 1: i_type(ORI, 1, 1, 0)})

    def test_partners(self):
        body = [i_type(LW, 4, n % 8 + 8, 4 * n) for n in range(24)]
        other = [i_type(ADDIU, 0, n % 8 + 8, n) for n in range(24)]
        self.assertEqual(partners({("levels", "a"): (body, {1})},
                                  {("levels", "b"): (body, {1}), ("levels", "c"): (other, {1}),
                                   ("levels", "d"): (body, {2})}), {("levels", "a"): "b"})

    def test_partners_as_like_as_each_other(self):
        body = [i_type(LW, 4, n % 8 + 8, 4 * n) for n in range(24)]
        # The one in the most of its levels (the explosion's func_L01_00330820, level 20's own apart).
        self.assertEqual(partners({("levels", "a"): (body, {1, 2, 20})},
                                  {("levels", "b"): (body, {1, 2}), ("levels", "c"): (body, {20})}),
                         {("levels", "a"): "b"})
        # Then the one between its neighbours' own pairs; with nothing to tell them apart, none.
        both = {("levels", "b"): (body, {1}), ("levels", "c"): (body, {1})}
        self.assertEqual(partners({("levels", "a"): (body, {1})}, both, lambda _name, us: int(us == "c")),
                         {("levels", "a"): "c"})
        self.assertEqual(partners({("levels", "a"): (body, {1})}, both), {})

    def test_a_short_one_has_to_be_the_same(self):
        body = [i_type(LW, 4, n % 8 + 8, 4 * n) for n in range(12)]
        near = [*body[:11], i_type(ADDIU, 0, 3, 7)]
        ours = {("levels", "a"): (body, {1})}
        self.assertEqual(partners(ours, {("levels", "b"): (body, {1})}), {("levels", "a"): "b"})
        self.assertEqual(partners(ours, {("levels", "b"): (near, {1})}), {})

    def test_a_count_added_to_a_timer(self):
        pal = [i_type(LW, 4, 2, 0x718), i_type(ADDIU, 2, 2, 17), i_type(SW, 4, 2, 8), JR_RA, 0]
        us = [pal[0], i_type(ADDIU, 2, 2, 20), *pal[2:]]
        self.assertEqual(rac3_pal60.added_ticks(pal, us), {1: (us[1], "17 -> 20")})
        self.assertEqual(list(rac3_pal60_check.left_adds(pal, us)), [1])
        self.assertEqual(rac3_pal60_check.left_adds(us, us), {})

    def test_an_address_is_no_count(self):
        pal = [LUI << 26 | 4 << 16 | 0x47, i_type(ADDIU, 4, 4, 1280), JR_RA, 0]
        us = [pal[0], i_type(ADDIU, 4, 4, 1536), JR_RA, 0]
        self.assertEqual(rac3_pal60.added_ticks(pal, us), {})
        self.assertEqual(rac3_pal60_check.left_adds(pal, us), {})


class Check(unittest.TestCase):
    """rac3_pal60_check.py: a number followed to its use, through any register."""

    us = [i_type(ADDIU, 0, 3, 60), i_type(SW, 4, 3, 8), i_type(ADDIU, 0, 2, 7), i_type(SW, 4, 2, 12), JR_RA, 0]

    def test_a_number_made_right(self):
        pal = [i_type(ADDIU, 0, 2, 50), i_type(SW, 4, 2, 8), i_type(ADDIU, 0, 2, 7), i_type(SW, 4, 2, 12), JR_RA, 0]
        count, wrong = rac3_pal60_check.compare(pal, [i_type(ADDIU, 0, 2, 60), *pal[1:]], self.us)
        self.assertEqual((count["uses"], count["same"], count["made the same"], wrong), (2, 2, 1, {}))

    def test_a_number_forgotten(self):
        pal = [i_type(ADDIU, 0, 2, 50), i_type(SW, 4, 2, 8), i_type(ADDIU, 0, 2, 7), i_type(SW, 4, 2, 12), JR_RA, 0]
        self.assertEqual(list(rac3_pal60_check.compare(pal, pal, self.us)[1]), [0])

    def test_a_right_number_broken(self):
        broken = [*self.us[:2], i_type(ADDIU, 0, 2, 100), *self.us[3:]]
        self.assertEqual(list(rac3_pal60_check.compare(self.us, broken, self.us)[1]), [2])


class ByHand(unittest.TestCase):
    def test_each_row_says_why(self):
        rows = [line.split("\t") for line in rac3_pal60.HAND.read_text(encoding="utf-8").splitlines()
                if line and not line.startswith("#")]
        self.assertTrue(rows)
        self.assertEqual(len({(r[0], r[1]) for r in rows}), len(rows))
        for row in rows:
            self.assertEqual(len(row), 6)
            self.assertTrue(row[4] and row[5], row)


class TimingWords(unittest.TestCase):
    def test_a_count_in_ticks(self):
        pal = [i_type(ADDIU, 0, 2, 150), JR_RA]
        us = [i_type(ADDIU, 0, 2, 180), JR_RA]
        self.assertEqual(timing_words(pal, us), {0: (us[0], "150 -> 180")})

    def test_a_float_takes_its_lower_half_along(self):
        # 0.02 (0x3CA3D70A) and 1/60 (0x3C888889): lui $1, then ori $1, $1.
        pal = [i_type(LUI, 0, 1, 0x3CA3), i_type(ORI, 1, 1, 0xD70A), JR_RA]
        us = [i_type(LUI, 0, 1, 0x3C88), i_type(ORI, 1, 1, 0x8889), JR_RA]
        self.assertEqual(sorted(timing_words(pal, us)), [0, 1])

    def test_a_whole_float_count_may_be_rounded(self):
        pal = [i_type(LUI, 0, 1, 0x4080), JR_RA]  # 4.0 and 5.0
        us = [i_type(LUI, 0, 1, 0x40A0), JR_RA]
        self.assertEqual(timing_words(pal, us), {0: (us[0], "float 4 -> 5")})
        self.assertIsNone(timing_words([i_type(LUI, 0, 1, 0x40B0), JR_RA], us))  # 5.5 and 5.0

    def test_what_a_speed_keeps_each_tick(self):
        # 0.9 (0x3F666666) and 0.916 (0x3F6A7EFA): the same after a second.
        pal = [i_type(LUI, 0, 1, 0x3F66), i_type(ORI, 1, 1, 0x6666), JR_RA]
        us = [i_type(LUI, 0, 1, 0x3F6A), i_type(ORI, 1, 1, 0x7EFA), JR_RA]
        self.assertEqual(sorted(timing_words(pal, us)), [0, 1])
        self.assertIsNone(timing_words(pal, [i_type(LUI, 0, 1, 0x3F73), pal[1], JR_RA]))  # 0.95

    def test_a_field_offset_is_never_timing(self):
        pal = [i_type(LW, 4, 2, 0x50), i_type(SLTI, 2, 2, 25), JR_RA]
        us = [i_type(LW, 4, 2, 0x60), i_type(SLTI, 2, 2, 30), JR_RA]
        self.assertEqual(sorted(timing_words(pal, us)), [1])

    def test_another_constant_leaves_the_function_out(self):
        pal = [i_type(ADDIU, 0, 2, 3), JR_RA]
        us = [i_type(ADDIU, 0, 2, 9), JR_RA]
        self.assertIsNone(timing_words(pal, us))

    def test_another_register_leaves_the_function_out(self):
        pal = [i_type(ADDIU, 0, 2, 25), JR_RA]
        us = [i_type(ADDIU, 0, 3, 30), JR_RA]
        self.assertIsNone(timing_words(pal, us))


class AlignedTimingWords(unittest.TestCase):
    def test_an_extra_instruction_keeps_the_rest_in_line(self):
        # PAL loads a float in two halves where NTSC-U needs one; its screen position stays PAL's.
        pal = [i_type(LUI, 0, 1, 0x439D), i_type(ORI, 1, 1, 0x8000), i_type(SLTI, 2, 2, 75), JR_RA]
        us = [i_type(LUI, 0, 1, 0x4388), i_type(SLTI, 2, 2, 90), JR_RA]
        self.assertIsNone(timing_words(pal[:3], us + [0]))
        self.assertEqual(aligned_timing_words(pal, us), {2: (us[1], "75 -> 90")})

    def test_only_rounded_numbers_are_not_enough(self):
        pal = [i_type(ADDIU, 0, 3, 0x1FDB), i_type(SLTI, 2, 2, 7), JR_RA]
        us = [i_type(ADDIU, 0, 3, 0x19D), i_type(SLTI, 2, 2, 8), JR_RA, 0]
        self.assertEqual(aligned_timing_words(pal, us), {})

    def test_several_rounded_numbers_are_enough(self):
        pal = [i_type(ADDIU, 0, 6, 8), i_type(ADDIU, 0, 6, 17), i_type(ADDIU, 0, 6, 8), JR_RA]
        us = [i_type(ADDIU, 0, 6, 10), i_type(ADDIU, 0, 6, 20), i_type(ADDIU, 0, 6, 10), JR_RA, 0]
        self.assertEqual(sorted(aligned_timing_words(pal, us)), [0, 1, 2])


class DataWords(unittest.TestCase):
    def test_numbers_between_the_runs_both_hold(self):
        run = [0x11111, 0x22222, 0x33333, 0x44444]
        pal = [*run, 50, 0x3DA3D70B, 492, None, *(w + 1 for w in run)]  # 0.08; 492 is no tick count
        us = [*run, 60, 0x3D888889, 432, None, *(w + 1 for w in run)]
        self.assertEqual(data_words(pal, us), {4: 60, 5: 0x3D888889})

    def test_a_part_of_another_size_is_left(self):
        run = [0x11111, 0x22222, 0x33333, 0x44444]
        self.assertEqual(data_words([*run, 50, *(w + 1 for w in run)], [*run, 60, 0, *(w + 1 for w in run)]), {})


class FrameHeight(unittest.TestCase):
    def test_the_height_of_the_2d_shapes_is_pals_at_60_hz(self):
        pal = [7, *FRAME_HEIGHT, 1, 0x3F7AE148]  # another 0.98 is left
        self.assertEqual(frame_height(pal), {5: FULL_HEIGHT})

    def test_every_program_has_it(self):
        rows = re.findall(r"\{(-?\d+), 0x\w+u, 0x3F7AE148u, 0x3F8097B4u\}", WORDS.read_text(encoding="utf-8"))
        programs = {int(p) for p in rows}
        self.assertEqual(len(rows), len(programs))
        self.assertLessEqual({-1, 100, 1, 2, 14, 36, 39, 40, 55}, programs)


class LevelCopies(unittest.TestCase):
    """The levels' own copies of the front end's functions."""

    def test_named_after_the_first_place(self):
        self.assertEqual(rac3_pal60.level_copy("func_003C6680", {2: 0x0042ED58, 1: 0x00457738}), "func_L01_00457738")

    def test_table_has_the_front_ends_words_in_the_levels_copy(self):
        # The hover of Ratchet's ship (NTSC-U func_003C1130): 1/50 s a tick -> 1/60.
        table = [row for row in retail.read_patches(rac3_pal60.TABLE) if row[1] in ("func_003C6680", "func_L01_00457738")]
        front = [row[2:] for row in table if row[0] == "frontbin"]
        self.assertEqual(front, [(0x1EC, 0x3C013CA3, 0x3C013C88), (0x1F0, 0x3421D70B, 0x34218889)])
        self.assertEqual([row[2:] for row in table if row[0] == "levels"], front)


class MatchClock(unittest.TestCase):
    """The clock of a match without a server, in the multiplayer executable's network code."""

    def test_table_has_both_places_of_the_step(self):
        step = [f"{word:08X}" for word in rac3_pal60.CLOCK_STEP]
        rows = [line.split("\t") for line in rac3_pal60.TABLE.read_text().splitlines()]
        self.assertEqual([row[1] for row in rows if row[0] == "mp_boot" and row[3:5] == step],
                         ["func_00195C7C", "func_00195C90"])


class RateFactors(unittest.TestCase):
    """rac3_pal60_check.py: the factors between the two rates that only PAL's code has."""

    def test_counts_them_by_factor(self):
        # A new object's animation speed, 0.8333333f (func_003C25D8), beside another number.
        code = [0x3C013F55, 0x34215555, 0x44810000, 0x3C013F00, 0x44810000]
        self.assertEqual(rac3_pal60_check.rate_factors(code), {5 / 6: 1})


class RetailPatches(unittest.TestCase):
    def test_read_and_put(self):
        with tempfile.TemporaryDirectory() as tmp:
            table = Path(tmp) / "pal60.tsv"
            table.write_text("# header\nlevels\tfunc_L01_00001000\t4\t24020096\t240200B4\tfunc_X\t150 -> 180\n"
                             "boot_elf\tfunc_00200000\t0\t24020019\t2402001E\tfunc_Y\t25 -> 30\n")
            rows = retail.read_patches(table)
        self.assertEqual(rows[0], ("levels", "func_L01_00001000", 4, 0x24020096, 0x240200B4))
        level = retail.Part("text", 0x1000, struct.pack("<3I", 0, 0x24020096, JR_RA), True)
        exe = retail.Part("text", 0x200000, struct.pack("<2I", 0x24020019, JR_RA), True)
        found = retail.Retail(None, {1: [level], 2: [level]}, 0x100000)
        found.exe = [exe]
        program = SimpleNamespace(retail_patches=rows, retail_patch_programs={"boot_elf": -1},
                                  retail_patch_places=None, places={"func_L01_00001000": [(1, 0x1000), (3, 0x1000)]})
        words = asmc.patch_words(program, found)
        # Level 3 is not read here; level 2 holds no place of the function.
        self.assertEqual(words, [(1, 0x1004, 0x24020096, 0x240200B4), (-1, 0x200000, 0x24020019, 0x2402001E)])
        self.assertEqual(found.patch(words + [(2, 0x1000, 0x11111111, 0)]), [(2, 0x1000)])
        self.assertEqual(found.levels[1][0].word(0x1004), 0x240200B4)
        self.assertEqual(found.levels[2][0].word(0x1004), 0x24020096)
        self.assertEqual(found.exe[0].word(0x200000), 0x2402001E)

    def test_patched_functions_by_the_names_hostgen_knows(self):
        rows = [("frontbin", "func_00380000", 0, 0, 0), ("frontbin", "func_00390000", 0, 0, 0),
                ("i5bootn", "func_00100000", 0, 0, 0), ("levels", "func_L01_00001000", 0, 0, 0)]
        program = SimpleNamespace(retail_patches=rows, retail_patch_programs={"frontbin": 100},
                                  functions={"func_00380000__frontbin": 1, "func_00380000": 1,
                                             "func_00390000": 1, "func_00100000": 1, "func_L01_00001000": 1})
        self.assertEqual(asmc.patched_functions(program),
                         {"func_00380000__frontbin", "func_00390000", "func_L01_00001000"})


    def test_patched_functions_hold_a_row_named_inside_them(self):
        # The multiplayer executable's rows name a word's own address (func_00195C7C, a word of
        # func_001959F8): its function is translated from the patched assembly, not from its C.
        rows = [("mp_boot", "func_00195C7C", 0, 0, 0), ("mp_boot", "func_0027B428", 0, 0, 0),
                ("mp_boot", "func_00180000", 8, 0, 0)]
        program = SimpleNamespace(retail_patches=rows, retail_patch_programs={"mp_boot": -1},
                                  functions={"func_001959F8": 1, "func_00195D00": 1, "func_0027B410": 1,
                                             "func_00180000": 1, "func_L39_00195C00": 1})
        self.assertEqual(asmc.patched_functions(program),
                         {"func_001959F8", "func_0027B410", "func_00180000"})
        # "c" and "c_by_hand" keep their C.
        program.patched_c, program.patched_by_hand = {"func_0027B410": ("", {})}, {"func_00180000"}
        self.assertEqual(asmc.patched_functions(program), {"func_001959F8"})
        # The rows are the holder's, measured from its start (what patched_c reads the code by).
        held = asmc.patched_rows(program)
        self.assertEqual(held["func_001959F8"], [("mp_boot", "func_001959F8", 0x284, 0, 0)])
        self.assertEqual(held["func_0027B410"], [("mp_boot", "func_0027B410", 0x18, 0, 0)])
        self.assertEqual(held["func_00180000"], [("mp_boot", "func_00180000", 8, 0, 0)])

    def test_a_level_row_patches_only_the_levels_a_program_loads(self):
        # The multiplayer loads maps 39-53: a story level's function there keeps its C.
        rows = [("levels", "func_L01_00300000", 0, 0, 0), ("levels", "func_L01_00310000", 4, 0, 0)]
        program = SimpleNamespace(retail_patches=rows, retail_patch_programs={}, retail_patch_levels={40},
                                  retail_patch_places={"func_L01_00300000": [(1, 0x300000)],
                                                       "func_L01_00310000": [(1, 0x310000), (40, 0x3C0000)]},
                                  places={}, functions={"func_L01_00300000": 1, "func_L01_00310000": 1})
        self.assertEqual(set(asmc.patched_rows(program)), {"func_L01_00310000"})
        program.retail_patch_levels = None   # a program that names none: every level's row
        self.assertEqual(set(asmc.patched_rows(program)), {"func_L01_00300000", "func_L01_00310000"})

    def test_a_function_has_its_new_numbers_once(self):
        # hostgen.json "retail_patches": hand C written with them ("c_by_hand") has no row in "c" that changes them
        # again, and literals found by reading ("c_checked") are ones a row names.
        game = Path(__file__).resolve().parents[2] / "game/rac3-pal"
        for config in (game / "hostgen.json", game / "mp/hostgen.json"):
            patches = json.loads(config.read_text(encoding="utf-8"))["retail_patches"]
            table = patched_c.read(config.parent / patches["c"])
            with self.subTest(config=config.parent.name):
                self.assertEqual(set(patches.get("c_by_hand", {})) & set(table), set())
                for name in patches.get("c_checked", {}):
                    self.assertTrue(table[name][1].get("n"), name)


if __name__ == "__main__":
    unittest.main()
