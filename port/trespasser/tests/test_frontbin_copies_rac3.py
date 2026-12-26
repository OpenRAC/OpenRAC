# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for frontbin_copies_rac3.py and hostgen's frontbin_copy_units: the levels' copies of
front-end functions that run the front end's C, renamed.

    python3 -m unittest port/trespasser/tests/test_frontbin_copies_rac3.py
"""
from __future__ import annotations

import json
import re
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))

from translator.csource import ctype  # noqa: E402
from translator.match import frontbin_copies_rac3 as fc  # noqa: E402
from translator import hostgen  # noqa: E402
from translator.lower import lower  # noqa: E402
from translator.catalogue import program  # noqa: E402

GP = 0x001DC8B0
NOP, JR_RA = 0, 0x03E00008


def jal(target: int) -> int:
    return 0x0C000000 | (target >> 2)


def lui(rt: int, high: int) -> int:
    return 0x3C000000 | (rt << 16) | high


def addiu(rt: int, rs: int, low: int) -> int:
    return 0x24000000 | (rs << 21) | (rt << 16) | (low & 0xFFFF)


FRONT = (0x00381000, 0x00400000)
NAMES_AT = {(1, 0x0040E0D8): "func_L01_0040E0D8"}


class PairTest(unittest.TestCase):
    def test_calls_and_globals_pair(self):
        front = (lui(4, 0x002D), addiu(4, 4, 0x2100), jal(0x0038CB78), NOP, JR_RA, NOP)
        copy = (lui(4, 0x001F), addiu(4, 4, 0x4B40), jal(0x0040E0D8), NOP, JR_RA, NOP)
        code, data = fc.pair(front, copy, GP)
        self.assertEqual(code, {0x0038CB78: {0x0040E0D8}})
        self.assertEqual(data, {0x002D2100: {0x001F4B40}})

    def test_jumps(self):
        def j(to: int) -> int:
            return 0x08000000 | to >> 2

        front, copy = (j(0x00381004), NOP, j(0x0038CB78), NOP), (j(0x0040A004), NOP, j(0x0040E0D8), NOP)
        self.assertEqual(fc.pair(front, copy, GP, entries=(0x00381000, 0x0040A000)), ({0x0038CB78: {0x0040E0D8}}, {}))
        self.assertIsInstance(fc.pair(front, (j(0x0040A000), *copy[1:]), GP, entries=(0x00381000, 0x0040A000)), str)

    def test_other_word_differs(self):
        self.assertIsInstance(fc.pair((NOP, JR_RA), (addiu(2, 0, 1), JR_RA), GP), str)


class RenamesTest(unittest.TestCase):
    BODY = ("extern u8 D_2D2100[];\nextern void func_0038CB78(void *);\n"
            "void func_003822C8(void) { func_0038CB78(D_2D2100 + 4); }\n")

    def renames(self, body: str, code: dict, data: dict):
        return fc.renames(body, code, data, 1, NAMES_AT, FRONT, 0x003822C8)

    def test_renamed(self):
        out = self.renames(self.BODY, {0x0038CB78: {0x0040E0D8}}, {0x002D2104: {0x001F4B44}})
        self.assertEqual(out, {"func_0038CB78": "func_L01_0040E0D8", "D_2D2100": "D_L01_001F4B40"})

    def test_a_number_that_is_another_globals_name_takes_a_second_name(self):
        # On NTSC-U, D_L01_001F4B40 can be PAL's name for the global at 0x001F4BC0. Every level crashed: the
        # texture lists went to address 0, their pointers being written 0x80 past their place.
        out = fc.renames(self.BODY, {0x0038CB78: {0x0040E0D8}}, {0x002D2104: {0x001F4B44}}, 1, NAMES_AT, FRONT, 0x003822C8,
                         {"D_L01_001F4B40": 0x001F4BC0, "D_L01_001F4AC0": 0x001F4B40})
        self.assertEqual(out["D_2D2100"], "D_L01_001F4B40_1")
        self.assertEqual(fc.global_name(1, 0x1F4B40, {"D_L01_001F4B40": 0x1F4B40}), "D_L01_001F4B40")
        self.assertEqual(fc.global_name(1, 0x1F4B40, {"D_L01_001F4B40": 0, "D_L01_001F4B40_1": 0}), "D_L01_001F4B40_2")

    def test_a_name_whose_number_is_no_address(self):
        """NTSC-U's own C has D_PAL_002D2100 for a global PAL has at 0x002D2100: the release's table says where."""
        body = self.BODY.replace("D_2D2100", "D_PAL_002D2100") + "extern void func_PAL_00400000(void);\n"
        code, data = {0x0038CB78: {0x0040E0D8}}, {0x002C1004: {0x001F4B44}}
        table = {"D_PAL_002D2100": 0x002C1000}
        out = fc.renames(body, code, data, 1, NAMES_AT, FRONT, 0x003822C8, None, table)
        self.assertEqual((out["D_PAL_002D2100"], out["func_PAL_00400000"]),
                         ("D_L01_001F4B40", "unused_func_PAL_00400000"))
        used = fc.renames(body + "void f(void) { func_PAL_00400000(); }", code, data, 1, NAMES_AT, FRONT, 0x003822C8, None, table)
        self.assertIn("func_PAL_00400000", used)
        self.assertIsInstance(used, str)

    def test_global_moved_two_ways(self):
        out = self.renames(self.BODY, {}, {0x002D2100: {0x001F4B40}, 0x002D2104: {0x001F0000}})
        self.assertIsInstance(out, str)

    def test_unnamed_global(self):
        self.assertIsInstance(self.renames(self.BODY, {}, {0x00350000: {0x001F0000}}), str)

    def test_front_end_name_with_no_pair(self):
        # The call is the same word in both: the C names a front-end function the copy does not move.
        self.assertIsInstance(self.renames(self.BODY, {}, {}), str)

    def test_moving_literal(self):
        body = self.BODY.replace("D_2D2100 + 4", "(u8 *)0x2D2100")
        out = self.renames(body, {0x0038CB78: {0x0040E0D8}}, {0x002D2100: {0x001F4B40}})
        self.assertEqual(out["0x2D2100"], "D_L01_001F4B40_002D2100")
        text = hostgen.frontbin_copy_text("/* localdecomp:start func_003822C8 */\nint func_003822C8(void) { return *(int *)0x2D2100; }\n"
                                          "/* localdecomp:end func_003822C8 */\n", "func_003822C8", out)
        self.assertIn("extern unsigned char D_L01_001F4B40_002D2100[];", text)
        self.assertIn("*(int *)((unsigned int)D_L01_001F4B40_002D2100)", text)

    def test_two_spellings_stay_apart(self):
        body = "extern u8 D_2D2100[];\nextern s32 D_002D2100;\nint func_003822C8(void) { return D_2D2100[0] + D_002D2100; }\n"
        self.assertEqual(self.renames(body, {}, {0x002D2100: {0x001F4B40}}),
                         {"D_2D2100": "D_L01_001F4B40", "D_002D2100": "D_L01_001F4B40_002D2100"})

    def test_the_ports_own_c_steps_from_the_other_end(self):
        # The routine forms 0x2D2100 and adds to it; the C written for it names the word it ends at.
        body = "extern s32 D_002D2140;\ns32 func_003822C8(void) { return D_002D2140; }\n"
        self.assertIsInstance(self.renames(body, {}, {0x002D2100: {0x001F4B40}}), str)
        self.assertEqual(self.renames(body + fc.HAND, {}, {0x002D2100: {0x001F4B40}}), {"D_002D2140": "D_L01_001F4B80"})


class BlocksTest(unittest.TestCase):
    def test_only_the_programs_own_folders_are_read(self):
        # PAL's table took a block of src/us, another release's function of the same name.
        block = "/* localdecomp:start func_003822C8 */\nvoid func_003822C8(void) {{ {} }}\n/* localdecomp:end func_003822C8 */\n"
        with tempfile.TemporaryDirectory() as tmp:
            for folder, body in (("src/frontbin", "pal();"), ("src/us/frontbin", "us();")):
                (Path(tmp) / folder).mkdir(parents=True)
                (Path(tmp) / folder / "a.c").write_text(block.format(body))
            file, text = fc.blocks(Path(tmp), ["src/frontbin"])["func_003822C8"]
            self.assertEqual(file, "src/frontbin/a.c")
            self.assertIn("pal();", text)
            self.assertIn("us();", fc.blocks(Path(tmp), ["src/frontbin", "src/us/frontbin"])["func_003822C8"][1])
            # A file hostgen.json leaves out gives way to the one that runs.
            own = {path.relative_to(tmp).as_posix() for path in Path(tmp).glob("src/us/frontbin/*.c")}
            both = fc.blocks(Path(tmp), ["src/frontbin", "src/us/frontbin"], skip=own)
            self.assertNotIn("us();", both["func_003822C8"][1])

    def test_a_prepared_copys_aliases(self):
        # clangast.py's names for what a file declares twice or not at all, ahead of the definition on its line. The
        # port's own C at the file's end has one in its heading too when the file declares the function before it.
        name, called = "func_003822C8", "func_00382300"
        alias = f"{name}__openrac_decl_9"
        old_style = (f"/* localdecomp:start {name} */\nint {called}__openrac_implicit_3() __asm__(\"{called}\"); "
                     f"void {name}(o, a) char *o; int a; {{\n    {called}__openrac_implicit_3(o, a);\n}}\n"
                     f"/* localdecomp:end {name} */\n")
        blanked = (f"/* localdecomp:start {name} */\n/* localdecomp:end {name} */\n\n"
                   f"/* hostgen: {alias} from the port's own C, not the matched C (overrides) */\n"
                   f"void {alias}(int a) __asm__(\"{name}\"); void {alias}(int a) {{ own(a); }}\n")
        for text, has in (old_style, f"{called}__openrac_implicit_3(o, a);"), (blanked, f"void {name}(int a) {{ own(a); }}"):
            with self.subTest(has=has), tempfile.TemporaryDirectory() as tmp:
                (Path(tmp) / "src/frontbin").mkdir(parents=True)
                (Path(tmp) / "src/frontbin/a.c").write_text(text)
                self.assertIn(has, fc.blocks(Path(tmp), ["src/frontbin"])[name][1])

    def test_a_plain_name_of_the_tables_is_the_executables(self):
        # NTSC-U's movie player is func_003AFAA8 of the executable, and the front end has a function there.
        self.assertEqual(fc.copies_only(["func_003AFAA8", "func_003C5E70__frontbin", "func_L01_00400000"]), {"func_L01_00400000"})


class AdapterTest(unittest.TestCase):
    """A copy the port's own C names keeps the type it has there."""
    COPY = "func_L01_00400000"

    def adapted(self, c: str, wanted: str) -> str | None:
        return fc.adapter(self.COPY, program.Signature.of(ctype.parse(c)), {}, wanted)

    def test_registers_by_kind(self):
        self.assertEqual(self.adapted("void (float, int)", "void (float, int)"), "")
        self.assertEqual(self.adapted("int (float, void *)", "int (int, float)"),
                         "int func_L01_00400000(int a0, float a1) { return (int)front_L01_00400000(a1, (void *)a0); }")

    def test_a_result_the_c_has_not(self):
        self.assertIsNone(self.adapted("void (int)", "int (int)"))
        self.assertIsNone(self.adapted("int (int)", "float (int)"))
        self.assertIsNone(self.adapted("void (int, int)", "void (int)"))

    def test_text(self):
        text = hostgen.frontbin_copy_text(
            "/* localdecomp:start func_00381000 */\nextern int func_00381000(void *);\nint func_00381000(void *p) { return *(int *)p; }\n"
            "/* localdecomp:end func_00381000 */\n", "func_00381000", {"func_00381000": self.COPY},
            f"int {self.COPY}(int a0) {{ return (int)front_L01_00400000((void *)a0); }}")
        self.assertIn("\nstatic int front_L01_00400000(void *p) { return", text)
        self.assertNotIn("extern", text)
        self.assertEqual(text.count(self.COPY + "("), 1)


class PortTypesTest(unittest.TestCase):
    def test_a_releases_tables_are_in_its_own_names(self):
        """func_L01_00000100 of the shared host C is the release's 180, and the 100 of its own table is another function."""
        with tempfile.TemporaryDirectory() as folder:
            game, host = Path(folder) / "rel", Path(folder) / "pal/host"
            game.mkdir(), host.mkdir(parents=True)
            (host / "a.c").write_text("void func_L01_00000100(int id);\n/* func_L01_00000500 */\n")
            (game / "libraries.tsv").write_text("func_L01_00000300\tdraw\n")
            port = fc.port_types(game, {"asm": {"signatures": {"func_L01_00000100": "int (void)"}}}, [game / "libraries.tsv"],
                                 [host / "a.c"], {"func_L01_00000100": "func_L01_00000180"}.get)
            self.assertEqual(port, {"func_L01_00000100": ("int (void)", False), "func_L01_00000180": ("void (int)", True),
                                    "func_L01_00000300": ("", False)})


class SeedTest(unittest.TestCase):
    """discdiff.py's seed files of a front-end function, read for its copy."""

    def test_addresses(self):
        front = (lui(4, 0x002D), addiu(4, 4, 0x2100), jal(0x0038CB78), NOP, JR_RA, NOP)
        copy = (lui(4, 0x001F), addiu(4, 4, 0x4B40), jal(0x0040E0D8), NOP, JR_RA, NOP)
        moved = fc.moved_addresses([(0x00381000, front, 0x0040A000, copy)], GP)
        self.assertEqual(moved, {0x00381000: 0x0040A000, 0x002D2100: 0x001F4B40, 0x0038CB78: 0x0040E0D8})
        self.assertEqual(fc.in_copy("W32(0x002D2104u, 0x20); if (at == 0x0038CB78) x = 0x70000000;", moved),
                         "W32(0x001F4B44u, 0x20); if (at == 0x0040E0D8) x = 0x70000000;")


class WithHelpersTest(unittest.TestCase):
    def test_a_routine_the_c_does_itself(self):
        # The routine at 0x381000 calls 0x381100, which its C does not name but does the work of.
        front = {0x00381000: (jal(0x00381100), NOP, JR_RA, NOP), 0x00381100: (lui(4, 0x002D), addiu(4, 4, 0x2100), JR_RA, NOP)}
        copy = {0x0040A000: (jal(0x0040A100), NOP, JR_RA, NOP), 0x0040A100: (lui(4, 0x001F), addiu(4, 4, 0x4B40), JR_RA, NOP)}
        code, data = fc.pair(front[0x00381000], copy[0x0040A000], GP)
        paired = fc.with_helpers("s32 func_00381000(void) { return D_002D2100; }", code, data,
                                 lambda at, size: (front.get(at), copy.get(at)), {0x00381100: 16}, {}, 1, GP)
        self.assertEqual(paired, ({}, {0x002D2100: {0x001F4B40}}))


class HandTest(unittest.TestCase):
    """The port's own C for hand-written assembly, which prep puts at the end of the file."""
    FILE = ('#include "common.h"\n'
            "extern s32 D_001D4000;\n\n"
            "/* hostgen: func_00381000 from a candidate, not the matched C */\n"
            "#define LIMIT 4\n#define OTHER D_001D5000\nextern s32 D_001D5000;\n"
            "static s32 clamp_hc1(s32 a) { return a > LIMIT ? LIMIT : a; }\n"
            "static s32 other_hc1(void) { return OTHER; }\n"
            "s32 func_00381000(s32 a) { return clamp_hc1(a) + D_001D4000; }\n"
            "s32 func_00381040(s32 a) { return func_00381000(a) + other_hc1(); }\n")

    def test_only_what_it_needs(self):
        text = hostgen.frontbin_copy_text(self.FILE, "func_00381000", {"func_00381000": "func_L01_00400000", "D_001D4000": "D_L01_001D5000"})
        self.assertIn("static s32 clamp_hc1", text)
        self.assertIn("extern s32 D_L01_001D5000;", text)
        self.assertNotIn("other_hc1", text)
        self.assertNotIn("func_00381040", text)

    def test_the_files_own_declaration_of_it_goes(self):
        # The file declares the routine it has in assembly without its arguments; the port's C has them.
        file = self.FILE.replace("extern s32 D_001D4000;\n", "extern s32 D_001D4000;\nextern void func_00381000();\n", 1)
        text = hostgen.frontbin_copy_text(file, "func_00381000", {"func_00381000": "func_L01_00400000", "D_001D4000": "D_L01_001D5000"})
        self.assertNotIn("extern void func_L01_00400000", text)
        self.assertIn("s32 func_L01_00400000(s32 a) {", text)

    def test_another_routine_of_the_file_is_declared(self):
        text = hostgen.frontbin_copy_text(self.FILE, "func_00381040", {"func_00381000": "func_L01_00400000", "func_00381040": "func_L01_00400040"})
        self.assertIn("s32 func_L01_00400000(s32 a);", text)
        self.assertIn("static s32 other_hc1", text)


class TextTest(unittest.TestCase):
    FILE = ('#include "common.h"\n'
            "extern void func_00399999(void);\n"
            "/* --- end of declarations from other files --- */\n"
            "/* localdecomp:start func_00381000 */\n"
            '#include "vu0.h"\n'
            "typedef struct { s32 a; } T_381000;\n"
            "static s32 count;\n"
            "void func_00381000(T_381000 *t) { if (t) { t->a = '}'; } }\n"
            "/* localdecomp:end func_00381000 */\n"
            "/* localdecomp:start func_00381100 */\n"
            "void func_00381100(T_381000 *t) { func_00381000(t); }\n"
            "/* localdecomp:end func_00381100 */\n")

    def test_earlier_types_and_headers_kept(self):
        text = hostgen.frontbin_copy_text(self.FILE, "func_00381100", {"func_00381100": "func_L01_00400000"})
        self.assertIn('#include "vu0.h"', text)
        self.assertIn("} T_381000;", text)
        self.assertNotIn("static s32 count", text)  # the front end's own datum
        self.assertNotIn("t->a", text)  # another function's definition
        self.assertNotIn("func_00399999", text)
        self.assertIn("void func_L01_00400000(T_381000 *t)", text)

    def test_a_releases_own_names_are_renamed(self):
        """D_PAL_001D9A98_003848D8 kept its place in the front end: ten of NTSC-U's copies wrote there."""
        file = self.FILE.replace("func_00381000(t);", "D_PAL_001D9A98[t->a] = 1;").replace(
            "extern void func_00399999(void);", "extern s32 D_PAL_001D9A98[2];\nextern s32 D_PAL_001D9A90[2];")
        text = hostgen.frontbin_copy_text(file, "func_00381100", {"D_PAL_001D9A98": "D_L01_001DF898"})
        self.assertIn("extern s32 D_L01_001DF898[2];", text)
        self.assertIn("D_L01_001DF898[t->a] = 1;", text)
        self.assertNotIn("D_PAL_", text)

    def test_items(self):
        items = hostgen.top_level_items("int f(void) { return '{'; }\ntypedef struct { int a; } S;\n"
                                        "/* a comment */\n#define X 1\n")
        self.assertEqual([d for _, d in items], [True, False, False])
        self.assertTrue(items[2][0].strip().endswith("#define X 1"))


class UnitsTest(unittest.TestCase):
    def test_unit_written_renamed(self):
        with tempfile.TemporaryDirectory() as tmp:
            game, root = Path(tmp) / "game", Path(tmp) / "prep"
            (root / "src/frontbin").mkdir(parents=True)
            game.mkdir()
            (root / "src/frontbin/381140.c").write_text(
                '#include "common.h"\n'
                "extern void func_00399999(void);\n"
                "extern u8 D_2D2100[];\n"
                "/* --- end of declarations from other files --- */\n\n"
                "/* localdecomp:start func_003822C8 */\n"
                "extern void func_0038CB78(void *);\n"
                "void func_003822C8(void) { func_0038CB78(D_2D2100); }\n"
                "/* localdecomp:end func_003822C8 */\n")
            (game / "copies.tsv").write_text(
                "# header\nfunc_L01_003F2988\tfunc_003822C8\tsrc/frontbin/381140.c\t"
                "D_2D2100=D_L01_001F4B40,func_003822C8=func_L01_003F2988,func_0038CB78=func_L01_0040E0D8\n")
            cfg = {"frontbin_copies": "copies.tsv"}
            cfg["frontbin_copy_units"] = hostgen.frontbin_copy_rows(game, cfg)
            units = hostgen.frontbin_copy_units(cfg, root)
            self.assertIn(units[0], hostgen.units_of(Path(tmp), {**cfg, "sources": [], "skip": []}))
            self.assertEqual(units, ["src/levels/frontbin_copies/func_L01_003F2988.c"])
            text = (root / units[0]).read_text()
            self.assertIn("void func_L01_003F2988(void) { func_L01_0040E0D8(D_L01_001F4B40); }", text)
            self.assertIn("extern u8 D_L01_001F4B40[];", text)
            self.assertNotIn("func_00399999", text)  # a declaration the block does not use
            self.assertNotIn("func_003822C8", text)


class LevelFileTest(unittest.TestCase):
    def test_a_copys_static_helpers_read_the_loaded_levels_data(self):
        # func_L01_005153A8's helper read the menu's root at Veldin's 0x001E15E0 on every planet, so
        # the pause menu never closed on Florana (0x001DFF60 there).
        unit = lower.Unit.__new__(lower.Unit)
        unit.program = program.Program()
        unit.program.level_short_names = re.compile("x")
        for name, level in (("src/levels/frontbin_copies/func_L01_005153A8.c", True),
                            ("src/levels/shared/L01_00500000.c", True),
                            ("src/frontbin/3E5DC0.c", False)):
            unit.unit = name
            self.assertEqual(unit._in_a_level_file(), level, name)


class SizeTest(unittest.TestCase):
    def test_a_callers_own_spelling_of_a_function_has_its_size(self):
        # func_L01_004B8ED0_003F08C8 is func_L01_004B8ED0 (2072 bytes). Taken as 1024, its call at
        # +0x740 was not looked for in Florana's copy, and Ratchet stood still there.
        p = program.Program()
        p.code_names = [re.compile(r"func_L(?P<overlay>\d\d)_(?P<addr>[0-9A-F]{8})")]
        p.places = {"func_L01_004B8ED0": [(1, 0x4B8ED0), (2, 0x48F428)]}
        p.sizes = {"func_L01_004B8ED0": 2072}
        self.assertEqual(p.size_of("func_L01_004B8ED0"), 2072)
        self.assertEqual(p.size_of("func_L01_004B8ED0_003F08C8"), 2072)
        self.assertIsNone(p.size_of("func_L01_00400000"))


class TableTest(unittest.TestCase):
    def test_copies_left_out_by_hand_are_not_in_the_table(self):
        table = Path(__file__).resolve().parents[2] / "game/rac3-pal/tables/frontbin_copies.tsv"
        copies = {line.split("\t")[0] for line in table.read_text().splitlines()}
        self.assertEqual(sorted(copies & set(fc.LEFT_OUT)), [])

    def test_a_renamed_global_is_at_the_number_it_states(self):
        for game in ("rac3-pal", "rac3-ntsc"):
            folder = Path(__file__).resolve().parents[2] / "game" / game
            placed = fc.level_places(folder, json.loads((folder / "hostgen.json").read_text(encoding="utf-8")))
            wrong = [f"{copy}: {new}" for copy, _, _, renames, _ in hostgen.frontbin_copy_rows(folder, {"frontbin_copies": "tables/frontbin_copies.tsv"})
                     for new in renames.values() if (m := re.fullmatch(r"D_L(\d\d)_([0-9A-F]{8})(?:_\d+)?", new))
                     and placed.get(int(m[1]), {}).get(new, int(m[2], 16)) != int(m[2], 16)]
            self.assertEqual(wrong, [], game)


if __name__ == "__main__":
    unittest.main()
