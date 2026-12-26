# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""game_copies_rac3.py on made-up names and instructions (no disc).

    python3 -m unittest discover -s port/trespasser/tests -p test_game_copies_rac3.py
"""
import tempfile
import unittest
from pathlib import Path

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.match import game_copies_rac3 as game

GP = 0x001DC8B0
MP_GP = 0x00248140
JR_RA = 0x03E00008


def jal(address: int) -> int:
    return 0x03 << 26 | address >> 2


def lui(register: int, value: int) -> int:
    return 0x0F << 26 | register << 16 | value


def lw(base: int, register: int, offset: int) -> int:
    return 0x23 << 26 | base << 21 | register << 16 | (offset & 0xFFFF)


def story() -> game.Story:
    """A front-end function (level 1 has a copy), one of level 1 that level 39 has too, and one of level 3."""
    made = game.Story.__new__(game.Story)
    made.table = [("func_00380000", "frontbin", 24, [(1, 0x00410000), (39, 0x00590000)]),
                  ("func_L01_00420000", "shared", 24, [(1, 0x00420000), (3, 0x00430000), (39, 0x005A0000)]),
                  ("func_L03_00440000", "level", 24, [(3, 0x00440000)])]
    made.placed = {3: {"D_L01_001E0000": 0x001E0040}}
    made.values = {"D_PAL_00200000": 0x00200080}
    made.front = {"func_00380000": {1: 0x00410000, 39: 0x00590000}}
    made.by_place = {place: dict(places) for _, _, _, places in made.table for place in places}
    made.sizes = {place: size for _, _, size, places in made.table for place in places}
    made.starts = {}
    return made


class Names(unittest.TestCase):
    """What the main game's C means by a name."""

    def test_a_function_is_the_one_of_the_program_the_c_is_written_for(self):
        s = story()
        self.assertEqual(s.function("func_L01_00420000", 1), 0x00420000)
        self.assertEqual(s.function("func_L01_00420000", 3), 0x00430000)
        self.assertIsNone(s.function("func_L03_00440000", 1))
        self.assertEqual(s.function("func_00380000", game.FRONT), 0x00380000)
        self.assertEqual(s.function("fe_func_00380000", 1), 0x00410000)
        self.assertEqual(s.function("func_00118E80", 1), 0x00118E80)  # the executable's
        for name in ("func_00380000_00420000", "func_00380000_00420000_00420000", "func_00380000_hc2", "func_00380000_A6520"):
            self.assertEqual(s.function(name, 1), 0x00410000)  # a caller's own spelling

    def test_a_global_is_where_its_level_has_it(self):
        s = story()
        self.assertEqual(s.datum("D_L03_001E0000", 3), 0x001E0000)
        self.assertEqual(s.datum("D_L01_001E0000", 3), 0x001E0040)
        self.assertIsNone(s.datum("D_L01_001E0000", 4))
        self.assertEqual(s.datum("D_PAL_00200000", 1), 0x00200080)
        self.assertIsNone(s.datum("D_PAL_00200004", 1))

    def test_a_spelling_the_tool_does_not_read_is_told(self):
        self.assertEqual(game.odd_name("extern int D_L01_GP_3650; int f(void) { return D_L01_GP_3650; }"), "D_L01_GP_3650")
        self.assertIsNone(game.odd_name("extern int D_L01_001E0000; int f(void) { return D_L01_001E0000; }"))
        self.assertIsNone(game.odd_name("extern int D_L01_GP_3650; extern int D_L01_001E0000; int f(void) { return D_L01_001E0000; }"))

    def test_the_multiplayer_game_names_its_own(self):
        name = game.namer(39, 0x00300000, {39: {0x005A0000: "func_L39_005A0000"}, game.CORE: {0x0011D380: "func_0011D380"}},
                          {39: {}}, {"D_00230000": 0x00230040})
        self.assertEqual(name("func", 0x005A0000), "func_L39_005A0000")
        self.assertEqual(name("func", 0x0011D380), "func_0011D380")
        self.assertIsNone(name("func", 0x005A0004))
        self.assertEqual(name("D", 0x00240000), "D_00240000")
        self.assertEqual(name("D", 0x00230000), "D_00230000_1")  # D_00230000 is another address there


class Rows(unittest.TestCase):
    """The table's rows, from both programs' instructions."""

    body = "extern int D_00200040; int func_00118E80(void);\nint func_L01_00420000(void) { D_00200040 = 1; return func_00118E80(); }\n"
    main = [lui(2, 0x20), lw(2, 3, 0x40), jal(0x00118E80), 0, JR_RA, 0]

    def rows(self, copy: list[int], left_out: set[str] = frozenset(), functions: dict | None = None):
        import struct
        code = {True: (0x00420000, self.main), False: (0x005A0000, copy)}

        def programs(_level: int, main: bool) -> list:
            at, words = code[main]
            return [(at, struct.pack(f"<{len(words)}I", *words))]

        functions = functions or {39: {0x005A0000: "func_L39_005A0000"}, game.CORE: {0x0011D380: "func_0011D380"}}
        return game.rows(story(), {game.FRONT: {}, 0: {"func_L01_00420000": ("src/levels/shared/x.c", self.body)}}, programs,
                         lambda level, _main: GP if level < 39 else MP_GP, [39], 0x00300000, functions, {39: {}}, {}, set(left_out))

    def test_every_name_of_the_c_goes_to_the_address_the_copy_has(self):
        table, _ = self.rows([lui(2, 0x21), lw(2, 3, 0x80), jal(0x0011D380), 0, JR_RA, 0])
        self.assertEqual(table, [("func_L39_005A0000", "func_L01_00420000", "src/levels/shared/x.c",
                                  "D_00200040=D_00210080,func_00118E80=func_0011D380,func_L01_00420000=func_L39_005A0000")])

    def test_other_code_or_c_of_its_own_is_left_out(self):
        table, why = self.rows([lui(2, 0x21), lw(2, 4, 0x80), jal(0x0011D380), 0, JR_RA, 0])
        self.assertEqual((table, sum(why.values())), ([], 2))  # (the front end's has no C here)
        table, _ = self.rows([lui(2, 0x21), lw(2, 3, 0x80), jal(0x0011D380), 0, JR_RA, 0], {"func_L39_005A0000"})
        self.assertEqual(table, [])

    def test_a_global_named_after_another_levels(self):
        # Level 1's C reads D_L39_00240300, and level 39's copy of it reads 0x00240300 where its own code reads 0x001E0010.
        def pair(level: int, at: int) -> game.Pairs:
            self.assertEqual((level, at), (39, 0x005A0000))
            return {}, {0x001E0010: {0x00240300}, 0x001E0020: {0x00240310}}

        named = {"D_L39_00240300": None, "D_L39_00240300_00420000": None, "D_L05_001F0000": None, "D_L01_001E0020": 0x001E0020}
        self.assertEqual(game.by_other_levels(named, {39: 0x005A0000}, pair),
                         {"D_L39_00240300": 0x001E0010, "D_L39_00240300_00420000": 0x001E0010})
        self.assertEqual(game.by_other_levels(named, {39: 0x005A0000}, lambda *_: "other code"), {})

    def test_a_variant_split_off_a_function_runs_its_c(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "split_places.tsv"
            path.write_text("# name, variant, places\nfunc_L01_00420000\tfunc_L40_00460000\t40:00460000,02:00425000\n"
                            "func_L03_00440000\tfunc_L05_00440000\t05:00440000\n")
            self.assertEqual(game.variants(path, story().table, {39, 40}),
                             [("func_L01_00420000", "shared", 24, [(40, 0x00460000)])])

    def test_the_shared_host_c_is_renamed_as_its_build_is(self):
        with tempfile.TemporaryDirectory() as folder:
            self.assertEqual(game.shared_names(Path(folder), "mp_")("func_L39_005D69C0"), "func_L39_005D69C0")
            (Path(folder) / "host").mkdir()
            (Path(folder) / "host/rac3_names.tsv").write_text(
                "# PAL's\tNTSC-U's\nfunc_L39_005D69C0\tfunc_L39_00000000\nmp_func_L39_005D69C0\tmp_func_L39_005D4450\n")
            name = game.shared_names(Path(folder), "mp_")
            self.assertEqual(name("func_L39_005D69C0"), "func_L39_005D4450")
            self.assertEqual(name("func_L39_004B3910"), "func_L39_004B3910")

    def test_c_with_the_pieces_it_calls_in_it(self):
        s = story()
        named = {0x00420000}

        def pair(at: int, copy_at: int, size: int) -> game.Pairs:
            self.assertEqual((at, copy_at, size), (0x00410000, 0x00590000, 24))
            return {0x00118E80: {0x0011D380}}, {0x00200040: {0x00210080}}

        # A piece the C does not name, whose own calls and data the C has; and a label of the routine's own.
        got = game.with_inlined(({0x00410000: {0x00590000}}, {0x00420010: {0x005A0010}}), s, named, (1, 0x00420000), (39, 0x005A0000), pair)
        self.assertEqual(got, ({0x00118E80: {0x0011D380}}, {0x00200040: {0x00210080}}))
        # Another function's address in the copy: not the same piece, so it stays, and renames() refuses it.
        other = ({0x00410000: {0x00590100}}, {})
        self.assertEqual(game.with_inlined(other, s, named, (1, 0x00420000), (39, 0x005A0000), pair), other)
        self.assertIn("00410000", game.with_inlined(({0x00410000: {0x00590000}}, {}), s, named, (1, 0x00420000), (39, 0x005A0000),
                                                    lambda *_: "other code"))

    def test_a_piece_called_again_or_entered_past_its_start(self):
        s = story()
        # The piece calls itself; the routine jumps to its third word.
        inner = {0x00410000: {0x00590000}, 0x00118E80: {0x0011D380}}, {}
        got = game.with_inlined(({0x00410008: {0x00590008}}, {}), s, {0x00420000}, (1, 0x00420000), (39, 0x005A0000), lambda *_: inner)
        self.assertEqual(got, ({0x00118E80: {0x0011D380}}, {}))
        self.assertEqual([s.start(1, a) for a in (0x00410008, 0x00410018, 0x00100000)], [0x00410000, 0x00410018, 0x00100000])

    def test_a_call_of_what_is_no_function_is_left_out(self):
        table, why = self.rows([lui(2, 0x21), lw(2, 3, 0x80), jal(0x0011D384), 0, JR_RA, 0])
        self.assertEqual(table, [])
        self.assertTrue(any("does not name" in reason for reason in why), why)

    def test_the_decompilations_own_c_runs_but_where_the_ports_is_there(self):
        import struct
        code = {True: (0x00420000, self.main), False: (0x005A0000, [lui(2, 0x21), lw(2, 3, 0x80), jal(0x0011D380), 0, JR_RA, 0])}

        def table(by_hand: set[str]) -> int:
            return len(game.rows(story(), {game.FRONT: {}, 0: {"func_L01_00420000": ("x.c", self.body)}},
                                 lambda _level, main: [(code[main][0], struct.pack("<6I", *code[main][1]))],
                                 lambda level, _main: GP if level < 39 else MP_GP, [39], 0x00300000,
                                 {39: {0x005A0000: "func_L39_005A0000"}, game.CORE: {0x0011D380: "func_0011D380"}}, {39: {}}, {}, set(),
                                 {"func_L39_005A0000"}, by_hand)[0])

        self.assertEqual(table(set()), 0)
        self.assertEqual(table({"func_L01_00420000"}), 1)


class Core(unittest.TestCase):
    """The main executable's library functions in the multiplayer game's core."""

    def test_each_function_of_the_same_shape_is_a_copy(self):
        import struct
        main = [lui(2, 0x20), lw(2, 3, 0x40), jal(0x00118E80), 0, JR_RA, 0]
        core = [lui(2, 0x21), lw(2, 3, 0x80), jal(0x0011D380), 0, JR_RA, 0]
        other = [lui(2, 0x21), lw(2, 4, 0x80), jal(0x0011D380), 0, JR_RA, 0]
        found = game.core_rows({0x00100000: ("func_00100000", 24)}, [(0x00100000, struct.pack("<6I", *main))],
                               [(0x00110000, struct.pack("<18I", *core, *other, *core))], [0x00110000, 0x00110018, 0x00110030])
        self.assertEqual(found, [("func_00100000", "core", 24, [(game.CORE, 0x00110000)]),
                                 ("func_00100000", "core", 24, [(game.CORE, 0x00110030)])])

    def test_its_copy_has_the_addresses_of_its_own_executable(self):
        import struct
        s = story()
        s.table = [("func_00100000", "core", 24, [(game.CORE, 0x00110000)])]
        code = {True: (0x00100000, [lui(2, 0x20), lw(2, 3, 0x40), jal(0x00118E80), 0, JR_RA, 0]),
                False: (0x00110000, [lui(2, 0x21), lw(2, 3, 0x80), jal(0x0011D380), 0, JR_RA, 0])}
        table, _ = game.rows(s, {game.CORE: {"func_00100000": ("x.c", Rows.body.replace("func_L01_00420000", "func_00100000"))}},
                             lambda _level, main: [(code[main][0], struct.pack("<6I", *code[main][1]))],
                             lambda _level, main: GP if main else MP_GP, [39], 0x00300000,
                             {game.CORE: {0x00110000: "func_00110000", 0x0011D380: "func_0011D380"}}, {}, {}, set())
        self.assertEqual(table, [("func_00110000", "func_00100000", "x.c",
                                  "D_00200040=D_00210080,func_00100000=func_00110000,func_00118E80=func_0011D380")])


if __name__ == "__main__":
    unittest.main()
