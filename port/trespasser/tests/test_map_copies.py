#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for the maps' copies that run another function's C (hostgen.json "level_copies" "run_c"), and for the C
rac3-decomp sets aside ("set_aside_c").

    python3 -m unittest port/trespasser/tests/test_map_copies.py
"""
from __future__ import annotations

import sys
import types
import unittest
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.csource import ctype  # noqa: E402
from translator import hostgen  # noqa: E402
from translator.csource import prep  # noqa: E402
from translator.lower.lower import FnReport, Unit  # noqa: E402
from translator.catalogue.program import Function, Program, Signature  # noqa: E402

MENUS = "func_L39_00500000"
MAP = "func_L40_00400000"
PLACES = [(39, 0x00500000), (40, 0x00400000), (41, 0x00410000)]


def function(name: str, text: str, unit: str | None = "a.c") -> Function:
    return Function(name, Signature.of(ctype.parse(text)), unit)


class MapCopies(unittest.TestCase):
    """func_L39_00500000's copy on map 40, which the port names."""

    def program(self, text: str = "int (int, float)", unit: str | None = "a.c", **sets: set) -> Program:
        program = Program()
        program.places = {MENUS: list(PLACES)}
        program.functions = {MENUS: function(MENUS, text, unit)}
        for key in ("host", "wrap", "ps2_float"):
            setattr(program, key, sets.get(key, set()))
        return program

    def settle(self, program: Program, roots: tuple[str, ...] = (), run_c: bool = True, host_text: str = "",
               **prototypes: str) -> dict:
        cfg = {"level_copies": {"from": 39, "levels": [40, 41], "run_c": run_c}, "roots": list(roots),
               "prefix": "mp_", "asm": {"copy_signatures": prototypes}}
        self.assertEqual(hostgen.split_named_copies(program, cfg, host_text), set())
        hostgen.settle_map_copies(program, cfg)
        return program.copy_of

    def test_a_root_runs_the_shared_c(self):
        program = self.program()
        self.assertEqual(self.settle(program, roots=(MAP,)), {MAP: MENUS})
        self.assertEqual(program.places[MAP], [(40, 0x00400000)])
        self.assertNotIn((40, 0x00400000), program.places[MENUS])
        text = hostgen.map_copy_text(program, MAP, MENUS)
        self.assertIn(f"{MENUS}((int)a0, (float)a1);", text)

    def test_a_copy_the_ports_c_calls_runs_the_shared_c(self):
        self.assertEqual(self.settle(self.program(), host_text=f"x = mp_{MAP}(1, 2.0f);"), {MAP: MENUS})
        self.assertEqual(self.settle(self.program(), host_text=f"/* {MAP}: a copy */"), {})

    def test_the_shared_c_runs_where_its_copies_are(self):
        # func_L39_005A8280, all of whose copies have a name, read the maps' moby table at the menu's address.
        program = self.program()
        self.settle(program, roots=(MAP, "func_L41_00410000"))
        self.assertEqual(program.code_places(MENUS), PLACES[:1])
        self.assertEqual(program.run_places(MENUS), PLACES)
        self.assertEqual(program.run_places(MAP), PLACES[1:2])
        unit = Unit.__new__(Unit)
        unit.program, unit.fn = program, types.SimpleNamespace(code=MENUS)
        program.relocate = (0x00241B80, 0x00700000)
        self.assertEqual(unit._shared_level(), 39)

    def test_an_entry_inside_a_function_is_no_place_of_its_own(self):
        program = self.program()
        program.places["func_00183C2C"] = [(-1, 0x00183C2C)]
        program.copy_of = {"func_00183C2C": MENUS}  # hostgen.json "same_c"
        self.assertEqual(program.run_places(MENUS), PLACES)

    def test_a_wrapped_copy_gives_its_own_c_that_of_the_wrapped_one(self):
        program = self.program(wrap={MAP, MENUS})
        self.settle(program)
        text = hostgen.map_copy_text(program, MAP, MENUS)
        self.assertIn(f"{MAP}__game(int a0, float a1) {{", text)
        self.assertIn(f"{MENUS}__game(", text)

    def test_the_ees_floats_alone_do_not_split_a_copy(self):
        program = self.program(ps2_float={MAP})
        self.assertEqual(self.settle(program), {})
        self.assertEqual(program.places, {MENUS: PLACES})
        self.assertEqual(program.ps2_float, {MENUS})

    def test_a_copy_whose_function_has_no_c_keeps_its_instructions(self):
        program = self.program(unit=None)
        self.assertEqual(self.settle(program, roots=(MAP,)), {})
        self.assertIn(MAP, program.places)
        self.assertNotIn(MAP, program.functions)

    def test_a_prototype_that_gives_too_few_arguments_is_refused(self):
        program = self.program()
        self.assertEqual(self.settle(program, roots=(MAP,), **{MAP: "int (int)"}), {})

    def test_a_prototype_in_another_order_is_given_by_kind(self):
        program = self.program(text="void (int, float)")
        self.assertEqual(self.settle(program, roots=(MAP,), **{MAP: "int (float, int)"}), {MAP: MENUS})
        text = hostgen.map_copy_text(program, MAP, MENUS)
        self.assertIn("(int)a1, (float)a0);", text)
        self.assertIn("return 0;", text)

    def test_a_copy_returns_what_its_function_inherits(self):
        for prototypes, result in ({}, "int"), ({MAP: "void (int)"}, "void"):
            program = self.program(text="void (int)")
            self.settle(program, roots=(MAP,), **prototypes)
            program.functions[MENUS].sig = Signature.of(ctype.parse("int (int)"))
            hostgen.give_copies_their_results(program, prototypes)
            self.assertIn(f"{result} {MAP}(int a0) {{", hostgen.map_copy_text(program, MAP, MENUS))

    def test_a_copy_calls_the_function_whose_c_it_runs(self):
        # The multiplayer's vector routines, reached only past their first stores, were stubs nobody missed.
        fns = [FnReport("func_X", "translated", calls={MAP}), FnReport("func_Y", "stub", calls={MENUS})]
        calls = hostgen.call_graph(fns, {MAP: MENUS})
        self.assertEqual(calls, {MAP: [MENUS], "func_X": [MAP]})
        table = {MENUS: {"why": "nothing calls it", "callers": []}}
        self.assertEqual(hostgen.never_run_guard({"call_graph": calls}, table, {}, {}), [f"{MAP} calls {MENUS}"])

    def test_without_the_key_a_named_copy_stays_apart(self):
        program = self.program(ps2_float={MAP})
        self.assertEqual(self.settle(program, run_c=False), {})
        self.assertIn(MAP, program.places)


class SetAsideC(unittest.TestCase):
    def test_only_the_c_versions_are_read(self):
        text = ("#if 0 /* C version (12 diffs) */\nint f(void) { return 1; }\n#endif\n"
                "#if 0 /* an old note */\nint g(void);\n#endif\n")
        self.assertEqual(prep.read_set_aside(text), text.replace("#if 0 /* C version", "#if 1 /* C version"))


class Doubles(unittest.TestCase):
    """A double the decompilation declares as an s32 (hostgen.json "doubles_as_integers"), as rac3's multiplayer reads
    its weapon settings and prints its statistics."""
    TABLE = {"results": ["func_00118F70", "func_001321C8"], "parameters": ["func_00131ED8"]}

    def test_the_functions_are_declared_as_they_are(self):
        text = ("extern s32 func_118F70(char *);\nextern f32 func_131ED8(s32);\nextern s32 func_00118F88(char *);\n"
                "f32 f(char *t) { return func_131ED8(func_118F70(t)); }\n")
        self.assertEqual(prep.declare_doubles(text, self.TABLE), text.replace("s32 func_118F70", "double func_118F70")
                         .replace("func_131ED8(s32)", "func_131ED8(double)"))

    def test_so_is_a_variable_that_holds_one(self):
        text = ("extern s32 func_001321C8(f32);\nvoid f(void) { s32 r; r = 1; }\nvoid g(char *out, f32 x) {\n"
                "    s32 r;\n    s32 v = func_001321C8(x);\n    r = func_001321C8(x);\n    print(out, r, v);\n}\n")
        self.assertEqual(prep.declare_doubles(text, self.TABLE),
                         text.replace("s32 func_", "double func_").replace("    s32 r;", "    double r;")
                         .replace("s32 v", "double v"))


class SecondW(unittest.TestCase):
    """The vector sums that keep the second vector's w (hostgen.json "second_w"), as retail's streak particle does."""

    def test_the_listed_sums_alone_take_it(self):
        text = ("void func_L01_00467928(P *p) {\n    vec_add_ab(&p->head, &p->head, &step);\n"
                "    vec_sub_ba(&p->end, &p->end, &step);\n}\nvoid f(void) {\n    vec_add_ab(a, a, b);\n}\n")
        self.assertEqual(prep.keep_the_seconds_w(text, {"func_L01_00467928": [0]}),
                         text.replace("vec_add_ab(&p->head", "vec_add_w_of_b(&p->head"))
        self.assertEqual(prep.keep_the_seconds_w(text, {"func_L01_00467928": [1]}),
                         text.replace("vec_sub_ba", "vec_sub_w_of_b"))

    def test_a_call_that_opens_a_block_is_not_the_definition(self):
        text = "void f(P *p) {\n    if (!func_L30_0034D1E8(p, 1.0f)) {\n        p->state = 1;\n    }\n}\n"
        self.assertEqual(prep.keep_the_seconds_w(text, {"func_L30_0034D1E8": [8]}), text)

    def test_so_does_inline_assembly(self):
        text = ('void func_L39_0061CC50(S *s) {\n'
                '    __asm__("vsub.xyz %0, %1, %2" : "=j"(d) : "j"(p), "j"(q));\n}\n')
        self.assertEqual(prep.keep_the_seconds_w(text, {"func_L39_0061CC50": [0]}), text.replace('"j"(q)', '"0"(q)'))

    def test_a_number_past_the_last_sum_is_an_error(self):
        with self.assertRaisesRegex(ValueError, "second_w: func_L01_00467928 has 0 vector sums"):
            prep.keep_the_seconds_w("void func_L01_00467928(void) {\n}\n", {"func_L01_00467928": [0]})


class ArgumentsLeftOut(unittest.TestCase):
    """The arguments that a call leaves in their registers (hostgen.json "arguments_left_out")."""

    TEXT = ("extern s32 done(void);\ns32 turn(f32) __asm__(\"other\");\n"
            "s32 f(M *m) {\n    s32 link = m->link;\n    return done() || turn(m->at + (1));\n}\n")

    def test_the_listed_calls_pass_them(self):
        text = prep.pass_left_out(self.TEXT, {"f": {"done": ["link"], "turn": ["m->at", "m->by"]}, "g": {"done": ["a"]}})
        self.assertEqual(text, self.TEXT.replace("(void)", "()").replace("(f32)", "()").replace("return done()", "return done(link)")
                         .replace("m->at + (1)", "m->at, m->by"))

    def test_a_call_that_is_not_there_is_an_error(self):
        with self.assertRaisesRegex(ValueError, "arguments_left_out: f does not call other"):
            prep.pass_left_out(self.TEXT, {"f": {"other": ["link"]}})


class OwnName(unittest.TestCase):
    """src/levels/shared/L03_003DA010.c's func_L03_003DA0E0, which that file calls func_L03_003DA0E0_probe."""

    def test_a_labelled_definition_goes_by_its_label(self):
        text = ('extern f32 D_L03_001DF0B4;\nvoid func_L03_003DA0E0_probe(s32 i) __asm__("func_L03_003DA0E0");\n'
                "void func_L03_003DA0E0_probe(s32 i) {\n}\n")
        self.assertEqual(prep.by_its_own_name(text), "extern f32 D_L03_001DF0B4;\nvoid func_L03_003DA0E0(s32 i);\n"
                         "void func_L03_003DA0E0(s32 i) {\n}\n")

    def test_another_functions_label_stays(self):
        text = 'void func_L03_003DA0E0_probe(s32 i) __asm__("func_L03_003DA148");\n'
        self.assertEqual(prep.by_its_own_name(text), text)


if __name__ == "__main__":
    unittest.main()
