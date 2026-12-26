# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""release.py and release_carry.py: another release's names for the primary's, and the port tables
carried with them."""
import ast
import json
import re
import sys
import tempfile
import unittest
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))

from translator.csource import decomp_view  # noqa: E402
from translator.csource import prep  # noqa: E402
from translator.catalogue import release  # noqa: E402
from translator.match import release_carry  # noqa: E402

REPO = HERE.parent.parent.parent


class ReleaseNames(unittest.TestCase):
    def setUp(self):
        self.r = release.Release({
            "names": {"func_00282DD8": "func_00283698", "func_00283698": "func_00283F58",
                      "D_001A7A18": "D_001A7AA0", "func_L05_0041DF58": "func_L05_00422CA8",
                      "func_0026F730": "FUN_0026F5A0", "func_PAL_002907D0": "func_002907D0"},
            "units": {"src/levels/14_x/L14_a.c": {"func_2F5D68": "func_2F7338",
                                                 "func_00283698": "func_V1_00283698"}},
        })

    def test_a_name_keeps_its_suffix(self):
        self.assertEqual(self.r.name("func_00282DD8_7"), "func_00283698_7")
        self.assertEqual(self.r.name("func_00282DD8__game"), "func_00283698__game")
        self.assertEqual(self.r.name("D_001A7A18_sda"), "D_001A7AA0_sda")

    def test_names_it_does_not_know_stay(self):
        self.assertEqual(self.r.name("func_00115200"), "func_00115200")
        self.assertEqual(self.r.name("r1_func_00282DD8"), "r1_func_00282DD8")
        self.assertEqual(self.r.name("F391de845_FUN_00282DD8"), "F391de845_FUN_00282DD8")

    def test_another_spelling_of_one_function(self):
        self.assertEqual(self.r.name("func_0026F730"), "FUN_0026F5A0")
        self.assertEqual(self.r.name("FUN_00282DD8"), "FUN_00283698")

    def test_text_renames_once(self):
        # A name the release gives (func_00283698) is not renamed again as v1.01's of that spelling.
        text = 'func_00282DD8(a); __asm__("func_00282DD8"); D_001A7A18 = 1; func_L05_0041DF58();'
        self.assertEqual(self.r.text(text),
                         'func_00283698(a); __asm__("func_00283698"); D_001A7AA0 = 1; func_L05_00422CA8();')

    def test_a_files_own_names(self):
        text = "func_2F5D68(x); func_00283698(y); func_00282DD8(z);"
        self.assertEqual(self.r.text(text, "src/levels/14_x/L14_a.c"),
                         "func_2F7338(x); func_V1_00283698(y); func_00283698(z);")
        # Another file has none of them: v1.01's names only.
        self.assertEqual(self.r.text(text, "src/game/other.c"),
                         "func_2F5D68(x); func_00283F58(y); func_00283698(z);")

    def test_a_files_own_readable_name(self):
        # The release's own C calls a hook by its readable name, at the place its catalogue gives
        # the name; the alias's v1.01 name elsewhere is the hook its callers pair.
        r = release.Release({"names": {"func_0026F790": "func_0026F600"},
                             "units": {"src/pal/game/a.c": {"stub_empty_17": "func_0026F5F8"}}})
        text = "stub_empty_17(o, 0); stub_empty_170(o); my_stub_empty_17(); func_0026F790(o, 0);"
        self.assertEqual(r.text(text, "src/pal/game/a.c"),
                         "func_0026F5F8(o, 0); stub_empty_170(o); my_stub_empty_17(); func_0026F600(o, 0);")
        self.assertEqual(r.text(text, "src/game/b.c"), text.replace("func_0026F790", "func_0026F600"))

    def test_a_call_to_a_function_the_release_lacks(self):
        # PAL's own Maktar C calls module_l00_call_handler_2 (func_L00_0030CF60), which PAL has no
        # row for; its build linked the call to level 2's copy of func_PAL_0029C7F0 (and level 22's
        # to its copy there). A name the build gave no value, one the release has, one at no row and
        # one two programs link to different functions stay as they are.
        r = release.Release({"names": {"func_L00_0030CF60": "func_V1_L00_0030CF60",
                                       "func_L00_00303530": "func_V1_L00_00303530",
                                       "func_L00_002B1F90": "func_V1_L00_002B1F90",
                                       "func_L01_00321178": "func_V1_L01_00321178",
                                       "func_L00_0030C930": "func_V1_L00_0030C930",
                                       "func_PAL_0029C7F0": "func_0029C7F0",
                                       "func_00283580": "func_00283698"}})
        text = ("module_l00_call_handler_2(); func_L00_0030CF60(); load_scene_chunk(); "
                "func_L00_002B1F90(); func_00283580(); func_L01_00321178(o); func_L00_0030C930();")
        readable = {"module_l00_call_handler_2": "func_L00_0030CF60", "load_scene_chunk": "func_L00_00303530"}
        values = {"02": {"func_L00_0030CF60": 0x00312EC0, "func_00283580": 0x00283698,
                         "func_L01_00321178": 0x00313000, "func_L00_0030C930": 0x00312EC0},
                  "22": {"func_L00_0030CF60": 0x003118A0, "func_L00_0030C930": 0x00311900},
                  "boot": {"func_L00_002B1F90": 0x00290000}}
        rows = {("02", 0x00312EC0): "func_PAL_0029C7F0", ("22", 0x003118A0): "func_PAL_0029C7F0",
                ("22", 0x00311900): "func_PAL_L00_0030F000", ("boot", 0x00290000): "func_PAL_00290000"}
        got = release.gone_words(text, values, readable, r, lambda program, value: rows.get((program, value)))
        self.assertEqual(got, {"module_l00_call_handler_2": "func_0029C7F0", "func_L00_0030CF60": "func_0029C7F0",
                               "func_L00_002B1F90": "func_PAL_00290000"})
        # The unit's table renames the readable name and the address name alike.
        r.units = {"src/pal/levels/02_x/L02_a.c": got}
        self.assertEqual(r.text("module_l00_call_handler_2(); func_L00_0030CF60();", "src/pal/levels/02_x/L02_a.c"),
                         "func_0029C7F0(); func_0029C7F0();")

    def test_a_call_only_the_link_names(self):
        # PAL's own Dobbo hero declares PH_G1 and calls it; no C defines it and no catalogue has it,
        # but its build linked it to level 22's copy of func_002836E0. A labelled declaration, the C
        # library's, one a C body defines and data stay as they are.
        r = release.Release({"names": {"func_PAL_002836E0": "func_002836E0"}})
        text = ("extern float PH_G1(void *);\nextern void lab(void) __asm__(\"func_002A7750\");\n"
                "extern void *memcpy(void *, const void *, unsigned int);\nextern int mine(int);\n"
                "extern s32 PH_D1;\n")
        values = {"22": {"PH_G1": 0x002F5100, "lab": 0x002F5100, "memcpy": 0x002F5100, "mine": 0x002F5100,
                         "PH_D1": 0x002F5100}}
        rows = {("22", 0x002F5100): "func_PAL_002836E0"}
        got = release.link_only_words(text, values, {}, r, lambda program, value: rows.get((program, value)),
                                      {"mine"})
        self.assertEqual(got, {"PH_G1": "func_002836E0"})

    def test_the_releases_own_datum_without_a_row(self):
        # PAL's own D_PAL_L00_001B0800 is at that address in PAL's level 0: with no row it loses
        # its tag. Another tag, or a function, stays as it is.
        r = release.Release({"names": {"D_PAL_001AE200": "D_001AE200"}})
        r.own_tag = "PAL"
        self.assertEqual(r.name("D_PAL_L00_001B0800"), "D_L00_001B0800")
        self.assertEqual(r.name("D_PAL_001AE200"), "D_001AE200")
        self.assertEqual(r.name("D_US2_L00_001B0800"), "D_US2_L00_001B0800")
        self.assertEqual(r.name("func_PAL_L00_00391958"), "func_PAL_L00_00391958")

    def test_a_level_files_names_of_its_level(self):
        # In an Oozla file func_00312B68 is level 1's copy of func_002A9640 (the primary's level
        # catalogue), not the executable's address it states: it is that function in the release.
        r = release.Release({"names": {"func_002A9640": "func_002AA0A8", "func_00312B68": "func_00313FD8",
                                       "func_L01_003BD178": "func_L01_003BF000"}})
        r.level_local = {(1, 0x00312B68): "func_002A9640", (1, 0x003BD178): "func_L01_003BD178"}
        r.release_places = {"func_002A9640": {0: 0x0031EA18, 1: 0x00314908}}
        r.exe_starts = {0x002A9640}
        r.level_base = 0x001A7C80
        text = "func_00312B68(e0); func_002A9640(e1);"
        # Its place in the release's level 1, spelled with the level, as hostgen reads the primary's.
        self.assertEqual(r.text(text, "src/levels/01_oozla/L01_003CC930.c"),
                         "func_L01_00314908_local(e0); func_002AA0A8(e1);")
        # A function of the level the release names on its own: its place there.
        self.assertEqual(r.text("func_003BD178();", "src/levels/01_oozla/L01_a.c"), "func_L01_003BF000_local();")
        # Elsewhere (another level, the executable's files) the name is what it states.
        self.assertEqual(r.text(text, "src/levels/02_x/L02_a.c"), "func_00313FD8(e0); func_002AA0A8(e1);")
        self.assertEqual(r.text(text, "src/game/other.c"), "func_00313FD8(e0); func_002AA0A8(e1);")

    def test_a_gone_definition_is_left_out_under_any_spelling(self):
        # The release has its own function at the primary's place: the primary's definition (here
        # under a readable name) and its assembly marker are left out of the file the table names.
        r = release.Release({"names": {"func_00344848": "FUN_003468F8"}, "gone": ["func_00344848", "func_00344F98"],
                             "gone_in": {"func_00344848": ["src/game/00344848.c"],
                                         "func_00344F98": ["src/game/00344848.c"]}})
        r.readable = {"grid_menu_reposition_widgets": "func_00344848"}
        text = ("void grid_menu_reposition_widgets(char *menu)\n{\n    x();\n}\n"
                'INCLUDE_ASM("asm/game", func_00344F98);\nvoid keep(void)\n{\n}\n')
        out = r.splice(text, "src/game/00344848.c")
        self.assertNotIn("grid_menu_reposition_widgets(char", out)
        self.assertNotIn("INCLUDE_ASM", out)
        self.assertIn("void keep(void)", out)
        self.assertEqual(out.count("\n"), text.count("\n"))
        # Another file is not touched; the named file without the definition stops the build.
        self.assertEqual(r.splice(text, "src/game/other.c"), text)
        with self.assertRaises(ValueError):
            r.splice("void keep(void)\n{\n}\n", "src/game/00344848.c")

    def test_a_gone_definition_the_file_still_uses_leaves_its_prototype(self):
        """The multiplayer voice code installs the vblank handler defined above it."""
        r = release.Release({"gone": ["func_0019BD50"]})
        text = "s32 func_0019BD50(s32 cause)\n{\n    ticks++;\n    return 0;\n}\nvoid start(void)\n{\n    AddHandler(func_0019BD50);\n}\n"
        out = r.splice(text, "src/mp_core/net/voice.c")
        self.assertNotIn("ticks", out)
        self.assertTrue(out.startswith("s32 func_0019BD50(s32 cause);\n"), out)
        self.assertEqual(out.count("\n"), text.count("\n"))
        # Declared elsewhere in the file, or named in a comment only: nothing is added.
        self.assertNotIn("(s32 cause);", r.splice("s32 func_0019BD50();\n" + text, "src/mp_core/net/voice.c"))
        self.assertNotIn("(s32 cause)", r.splice(text.replace("AddHandler(func_0019BD50);", "/* func_0019BD50 */"), "src/x.c"))

    def test_a_gone_old_style_definition_is_left_out(self):
        r = release.Release({"gone": ["func_L39_006D80C8"]})
        text = "void func_L39_006D80C8(arg0)\nS *arg0;\n{\n    arg0->f10 = 0;\n}\nvoid keep(void)\n{\n}\n"
        out = r.splice(text, "src/levels/39.c")
        self.assertNotIn("f10", out)
        self.assertIn("void keep(void)", out)
        self.assertEqual(out.count("\n"), text.count("\n"))
        self.assertEqual(prep._prototype(text, "func_L39_006D80C8"), "void func_L39_006D80C8();")

    def test_defined_names_reads_every_spelling(self):
        readable = {"grid_menu_reposition_widgets": "func_00344848", "cam_set_mode_state": "func_00335300"}
        text = ("void grid_menu_reposition_widgets(char *menu)\n{\n}\n"
                "int cam_set_mode_state_r(int mode) __asm__(\"func_00335300\");\n"
                "int cam_set_mode_state_r(int mode)\n{\n}\n"
                "void func_00344D58(void)\n{\n}\n"
                'INCLUDE_ASM("asm/game", func_00344F98);\n'
                "static void helper(void)\n{\n}\n")
        self.assertEqual(sorted(release.defined_names(text, readable)),
                         ["func_00335300", "func_00344848", "func_00344D58", "func_00344F98"])

    def test_a_readable_name_is_a_use(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "src").mkdir()
            (Path(d) / "src" / "a.c").write_text("void f(void) { grid_menu_reposition_widgets(0); }\n")
            uses = release.used_tokens(Path(d), ["src"], readable={"grid_menu_reposition_widgets": "func_00344848"})
        self.assertEqual(uses["func_00344848"], 1)

    def test_check_gone_finds_a_definition_the_table_misses(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "src" / "game").mkdir(parents=True)
            (Path(d) / "src" / "game" / "00344848.c").write_text("void grid_menu_reposition_widgets(char *m)\n{\n}\n")
            table = {"names": {"func_00344848": "FUN_003468F8"}, "absent": ["func_00344848"],
                     "placed": ["func_00344D58"]}
            readable = {"grid_menu_reposition_widgets": "func_00344848"}
            self.assertEqual(len(release.check_gone(Path(d), table, readable, ["src"], "pal")), 1)
            table["gone_in"] = {"func_00344848": ["src/game/00344848.c"]}
            self.assertEqual(release.check_gone(Path(d), table, readable, ["src"], "pal"), [])
            table["gone_in"] = {"func_00344848": ["src/game/moved.c"]}
            self.assertEqual(len(release.check_gone(Path(d), table, readable, ["src"], "pal")), 2)

    def test_committed_tables_leave_out_every_definition(self):
        # Each carried release's table against the decompilation CI checks out (no disc needed).
        source = self.enterContext(decomp_view.address_view(REPO / "games" / "rac2" / "decomp", "rac2"))
        tables = {}
        for game in ("rac2-pal", "rac2-ntsc2"):
            config = REPO / "port" / "game" / game / "hostgen.json"
            cfg = json.loads(config.read_text())
            tables[game] = (cfg, json.loads((config.parent / cfg["release"]["table"]).read_text()))
        # Strict once any table is rebuilt: every release then needs "placed" and "gone_in".
        if any("placed" in table for _, table in tables.values()):
            for game, (_, table) in tables.items():
                self.assertTrue("placed" in table and "gone_in" in table,
                                f"{game}: rebuild its table with release.py build")
        for game, (cfg, table) in tables.items():
            if not (source / "src").is_dir() or "placed" not in table:
                continue
            problems = release.check_gone(source, table, release.primary_aliases(source, cfg),
                                          cfg.get("sources", ["src"]), cfg["release"]["version"])
            self.assertEqual(problems[:10], [], f"{game}: rebuild its table with release.py build")

    def test_six_digits_in_a_file_of_the_executable(self):
        # func_2802E0 in src/game/ is the executable's func_002802E0 (as hostgen reads it): renamed
        # as that name; in a level's file six digits are that level's, renamed by the file's table.
        r = release.Release({"names": {"func_002802E0": "func_00280C98"}})
        self.assertEqual(r.text("func_2802E0(m);", "src/game/00288D88-g8.c"), "func_00280C98(m);")
        self.assertEqual(r.text("func_2802E0(m);", "src/levels/01_oozla/L01_a.c"), "func_2802E0(m);")
        self.assertEqual(r.text("func_2E5E58(m);", "src/game/00288D88-g8.c"), "func_2E5E58(m);")

    def test_the_tag_is_not_a_level(self):
        m = release.NAME.fullmatch("func_L00_002A3B80")
        self.assertEqual((m.group(2), m.group(3)), (None, "00"))
        m = release.NAME.fullmatch("func_PAL_L01_002BEC60")
        self.assertEqual((m.group(2), m.group(3)), ("PAL", "01"))


class GoneIn(unittest.TestCase):
    """A definition left out in part of the tree only (rac3: one PAL name, two programs)."""

    def test_only_where_it_is_gone(self):
        r = release.Release({"names": {}, "gone": ["func_00382498"],
                             "gone_in": {"func_00382498": ["src/boot_elf/"]}})
        text = "int func_00382498(int a) {\n    return a;\n}\n"
        self.assertNotIn("return a", r.splice(text, "src/boot_elf/text/382380.c"))
        self.assertEqual(r.splice(text, "src/frontbin/382380.c"), text)


class Building(unittest.TestCase):
    """A small decompilation: two programs of each release, catalogues and placed values."""

    def write(self, root: Path, files: dict):
        for name, text in files.items():
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text if isinstance(text, str) else json.dumps(text))

    def test_names_from_catalogues_and_values(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            boot = "# name\taddress\tsize\n"
            levels = "# name\tkind\tsize\tfingerprint\tlevels\tplaces\n"
            self.write(root, {
                "config/boot/functions.tsv": boot + "func_00200000\t00200000\t16\nfunc_00200010\t00200018\t16\n"
                                            "func_00200030\t00200030\t8\n",
                "config/levels/functions.tsv": levels + "func_L00_002B0000\tlevel\t8\tx\t1\t00:002B0000\n",
                "config/pal/boot/functions.tsv": boot + "func_00200000\t00200080\t16\nfunc_00200010\t00200098\t16\n"
                                                "func_PAL_002000B0\t002000B0\t12\n",
                "config/pal/levels/functions.tsv": levels + "func_L00_002B0000\tlevel\t8\tx\t1\t00:002B0100\n",
                "build/boot/placed.json": {"values": {"D_001A7A18": "0x001a7a18"}},
                "build/pal/boot/placed.json": {"functions": {"func_00200000": [0x00200080, 16]},
                                               "values": {"D_001A7A18": "0x001a7aa0", "func_00200030": "0x002000b0"}},
                "build/pal/00_x/placed.json": {"values": {"D_L00_001B0000": "0x001b0040"}},
                "src/game/a.c": "void func_00200030(void) {}\nint D_001A7A18;\nextern int D_L00_001B0000;\n",
            })
            parts = release.build_rac2(root, "pal", None, Counter(["D_L00_001B0000"]))
            names = parts["names"]
            self.assertEqual(names["func_00200000"], "func_00200080")
            # A twin entered away from its name keeps the distance (name 0x200010, entry 0x200018).
            self.assertEqual(names["func_00200010"], "func_00200090")
            self.assertEqual(names["func_PAL_002000B0"], "func_002000B0")
            self.assertEqual(names["func_L00_002B0000"], "func_L00_002B0100")
            self.assertEqual(names["D_001A7A18"], "D_001A7AA0")
            self.assertEqual(names["D_L00_001B0000"], "D_L00_001B0040")
            # v1.01's function the release changed: the address the release's C took, another
            # spelling of the release's own function there.
            self.assertEqual(names["func_00200030"], "FUN_002000B0")
            self.assertIn("func_00200030", parts["absent"])


class Hooks(unittest.TestCase):
    """pair_stubs: the level hooks by the calls that reach them, not by their order."""

    @staticmethod
    def segment(base: int, words: list[int]) -> list[tuple[int, bytes]]:
        return [(base, b"".join(w.to_bytes(4, "little") for w in words))]

    def test_the_callers_say_which_hook(self):
        jr, nop, zero = release.JR_RA, 0, 0x0000102D

        def jal(t):
            return (3 << 26) | (t >> 2)

        def li_a0(v):
            return 0x24040000 | v
        # v1.01: hooks at 0x100 (a result), 0x108, 0x110 and 0x118 (none); callers at 0x200.
        us = self.segment(0x100, [jr, zero, jr, nop, jr, nop, jr, nop] + [0] * 56
                          + [li_a0(1), jal(0x100), nop, li_a0(2), jal(0x108), nop, jr, nop]
                          + [li_a0(3), jal(0x118), nop, jr, nop, 0, 0, 0])
        us_boot = [("func_00000100", 0x100, 8), ("func_00000108", 0x108, 8), ("func_00000110", 0x110, 8),
                   ("func_00000118", 0x118, 8), ("func_00000200", 0x200, 32), ("func_00000220", 0x220, 20)]
        # The release: one more hook first, so each is 8 bytes on; its catalogue pairs them by
        # address (func_00000108 at 0x108), which is another hook.
        rel = self.segment(0x100, [jr, nop, jr, zero, jr, nop, jr, nop, jr, nop] + [0] * 54
                           + [li_a0(1), jal(0x108), nop, li_a0(2), jal(0x110), nop, jr, nop]
                           + [li_a0(3), jal(0x120), nop, jr, nop, 0, 0, 0])
        r_boot = [("func_00000100", 0x100, 8), ("func_00000108", 0x108, 8), ("func_00000110", 0x110, 8),
                  ("func_00000118", 0x118, 8), ("func_X_00000120", 0x120, 8), ("func_00000200", 0x200, 32),
                  ("func_00000220", 0x220, 20)]
        pairs = release.pair_stubs(us, rel, us_boot, r_boot)
        # 0x110 has no caller: between 0x108 and 0x118, which both moved 8 bytes on.
        self.assertEqual(pairs, {"func_00000100": 0x108, "func_00000108": 0x110,
                                 "func_00000110": 0x118, "func_00000118": 0x120})

    def test_a_hook_of_another_kind_is_not_paired(self):
        jr, nop, zero = release.JR_RA, 0, 0x0000102D
        us = self.segment(0x100, [jr, zero] + [0] * 62 + [(3 << 26) | (0x100 >> 2), nop, jr, nop])
        rel = self.segment(0x100, [jr, nop] + [0] * 62 + [(3 << 26) | (0x100 >> 2), nop, jr, nop])
        boot = [("func_00000100", 0x100, 8), ("func_00000200", 0x200, 16)]
        self.assertEqual(release.pair_stubs(us, rel, boot, boot), {})


class Carried(unittest.TestCase):
    def test_host_names_follow_only_live_shared_code(self):
        class P:
            def function(self, name, why=""):
                return {"func_001337F0": "func_00133850", "func_00200000": None}.get(name, name)
        code = {"sound.c": release_carry.code_text(
            "int func_001337F0(void); void func_001337F0__game(void); "
            "void func_00133820(void); void func_00200000(void); "
            "/* func_00132028(); */ const char *s = \"func_001326D8\";")}
        text = release_carry.host_names(P(), code)
        self.assertIn("func_001337F0\tfunc_00133850\n", text)
        self.assertIn("func_001337F0__game\tfunc_00133850__game\n", text)
        self.assertIn("# func_00200000: not in this release\n", text)
        self.assertNotIn("func_00133820", text)
        self.assertNotIn("func_00132028", text)
        self.assertNotIn("func_001326D8", text)

    def test_ps2_float_names_are_spelled_as_hostgen_matches_them(self):
        self.assertEqual(release_carry.ps2_float_name("game_FUN_002A0F68"), "func_002A0F68")
        self.assertEqual(release_carry.ps2_float_name("FUN_002A0F68"), "func_002A0F68")
        self.assertEqual(release_carry.ps2_float_name("func_00283798"), "func_00283798")

    def test_the_hook_run(self):
        table = release.Release({"names": {"func_0026F720": "func_0026F588", "func_0026F728": "func_0026F590"}})

        class P:
            pass
        p = P()
        p.table = table
        p.report = {}
        p.r_boot = [("func_PAL_0026F578", 0x26F578, 8), ("func_PAL_0026F580", 0x26F580, 8),
                    ("func_0026F720", 0x26F588, 8), ("func_0026F728", 0x26F590, 8), ("func_X", 0x26F598, 64)]
        table.names["func_PAL_0026F578"] = "func_0026F578"
        table.names["func_PAL_0026F580"] = "func_0026F580"
        hooks = release_carry.level_hooks(p, ["func_0026F588", "func_0026F590"])
        self.assertEqual(hooks, ["func_0026F578", "func_0026F580", "func_0026F588", "func_0026F590"])
        # A name the release's build gives a hook's place is that hook too.
        with tempfile.TemporaryDirectory() as tmp:
            placed = Path(tmp) / "build/pal/boot/placed.json"
            placed.parent.mkdir(parents=True)
            placed.write_text(json.dumps({"values": {"ref_PAL_0029CD18_00": "0x0026F580", "D_00300000": "0x0026F580"}}))
            p.source, p.version = Path(tmp), "pal"
            hooks = release_carry.level_hooks(p, ["func_0026F588", "func_0026F590"])
        self.assertIn("ref_PAL_0029CD18_00", hooks)
        self.assertNotIn("D_00300000", hooks)


class HandText(unittest.TestCase):
    def test_a_file_of_the_decompilation_keeps_its_name(self):
        p = release_carry.Pairing.__new__(release_carry.Pairing)
        p.table = release.Release({"names": {"func_00278CE0": "func_00278B80"}})
        self.assertEqual(release_carry.release_text(p, "/* func_00278CE0 (nonmatching/functional/func_00278CE0.c) */"),
                         "/* func_00278B80 (nonmatching/functional/func_00278CE0.c) */")


def library_rows(path: Path) -> list[str]:
    """The rows of a libraries.tsv, without its comments."""
    return [r for r in path.read_text().splitlines() if r.count("\t") > 1 and not r.startswith("#")]


class Committed(unittest.TestCase):
    """The releases' tables in port/game: what the shared host C needs, each of them has."""

    def test_each_release_table_answers_the_shared_c(self):
        shared = REPO / "port/game/rac2/host"
        code = {f.name: release_carry.code_text(f.read_text()) for f in shared.glob("*.[ch]")}
        wanted_addr = {m.group(1) for t in code.values() for m in release_carry.HOST_ADDR.finditer(t)}
        wanted_k = {m.group(1) for t in code.values() for m in release_carry.HOST_K.finditer(t)}
        for game in ("rac2-pal", "rac2-ntsc2"):
            header = (REPO / "port/game" / game / "host/rac2_version.h").read_text()
            with self.subTest(game=game):
                missing = sorted(a for a in wanted_addr if f"#define RAC2_ADDR_0x{a}u " not in header)
                self.assertEqual(missing, [], "addresses the shared C uses and the table lacks")
                missing = sorted(k for k in wanted_k if f"#define RAC2_K_{k} " not in header)
                self.assertEqual(missing, [], "constants the shared C uses and the table lacks")

    def test_a_hand_value_is_in_the_releases_facts(self):
        # release_carry.py writes these tables again: a value or a row put into them by hand is
        # lost there, unless release/release.json says it.
        ways = re.compile(r"by hand: |word \d+ of the table at |func_\w+ as \w+: \d+ instructions ")
        primary = {r.split("\t")[2] for r in library_rows(REPO / "port/game/rac2-ntsc/libraries.tsv")}
        for game in ("rac2-pal", "rac2-ntsc2"):
            folder = REPO / "port/game" / game
            facts = release.read_facts(folder / "release" / "release.json")
            header = (folder / "host/rac2_version.h").read_text()
            with self.subTest(game=game):
                rows = re.findall(r"^#define (RAC2_K_\w+) \S+ /\* v1\.01 0x[0-9A-F]+; (.*)", header, re.M)
                self.assertTrue(rows)
                self.assertEqual([k for k, how in rows if not ways.match(how)], [], "constants to put in release.json")
                own = [r for r in library_rows(folder / "libraries.tsv") if r.split("\t")[2] not in primary]
                self.assertEqual(sorted(own), sorted(r for r in facts["extra"]["libraries"]
                                                     if r.split("\t")[2] not in primary))

    def test_ps2_float_lists_name_functions_hostgen_can_match(self):
        for game in ("rac2-pal", "rac2-ntsc2"):
            cfg = json.loads((REPO / "port/game" / game / "hostgen.json").read_text())
            with self.subTest(game=game):
                bad = [n for n in cfg.get("ps2_float", []) if release_carry.ps2_float_name(n) != n]
                self.assertEqual(bad, [])

    def test_rac1_release_hand_c_uses_its_own_data(self):
        # A release's own hand C names its data by the release's addresses. PAL v1's packet builder
        # kept v2's packet cursor (0x161280) and wrote over libc's data on Veldin.
        for game in ("rac1-pal1", "rac1-jp"):
            folder = REPO / "port/game" / game
            names = json.loads((folder / "release" / "release_names.json").read_text())["names"]
            own = set(names.values())
            wrong = []
            for f in sorted((folder / "hand").glob("*.c")):
                for name in sorted(set(re.findall(r"\bD_(?:L\d\d_)?[0-9A-F]{8}\b", f.read_text()))):
                    level = "D_L00_" + name[-8:]
                    moved = [names[k] for k in (name, level) if names.get(k, k) != k]
                    if moved and name not in own and level not in own:
                        wrong.append(f"{f.name}: {name} is {moved[0]} in {game}")
            with self.subTest(game=game):
                self.assertEqual(wrong, [])

    def test_rac1_release_reads_every_form_of_a_difference(self):
        # rac1-decomp writes a release's differences in folders (src/versions/<key>/, or one that two
        # releases share) and in the shared C (#if defined(VERSION_<KEY>)). A form hostgen.json leaves
        # out runs PAL v2.00's code in the release, and nothing else would say so.
        tools = REPO / "games/rac1/decomp/tools"
        if not (tools / "versions.py").is_file():
            self.skipTest("no rac1-decomp here")
        common = re.search(r"^COMMON_FOLDERS = (\{.*?\})", (tools / "versions.py").read_text(), re.M | re.S)
        shared = ast.literal_eval(common.group(1)) if common else {}
        for game, version in (("rac1-pal1", "pal_v1"), ("rac1-jp", "jp")):
            cfg = json.loads((REPO / "port/game" / game / "hostgen.json").read_text())
            folders = [version, *(folder for folder, keys in shared.items() if version in keys)]
            with self.subTest(game=game):
                self.assertEqual(sorted(cfg["release"]["splice"]), sorted(f"src/versions/{f}" for f in folders))
                self.assertIn(f"VERSION_{version.upper()}=1", cfg["defines"])
                self.assertIn(f"include/versions/{version}.h", cfg["aliases"])

    def test_rac1_scene_audio_tick_where_the_release_reads_it(self):
        # scene_actors.c writes a scene chunk's audio start tick where the disc's own C does. PAL
        # v1.00 keeps it at +0x48, as the US disc does; with v2's +0x46 its scenes froze on Veldin.
        # rac1-decomp's struct has the field (sound_start) in both places, by the version.
        header_c = REPO / "games/rac1/decomp/include/structs/cutscene.h"
        if not header_c.is_file():
            self.skipTest("no rac1-decomp here")
        found = re.search(r"#if ([^\n]*)\n\s*s16 sound_start; /\* 0x46.*?\n#else.*?\n\s*s16 sound_start; /\* 0x48",
                          header_c.read_text(), re.S)
        self.assertIsNotNone(found, "cutscene.h has sound_start another way: read it again")
        for game, version in (("rac1-pal1", "PAL_V1"), ("rac1-jp", "JP")):
            wanted = 0x48 if f"!defined(VERSION_{version})" in found.group(1) else 0x46
            header = (REPO / "port/game" / game / "host/rac1_version.h").read_text()
            with self.subTest(game=game):
                self.assertIn(f"#define RAC1_TRANSFER_PAD08 0x{wanted:X}\n", header)

    def test_split_variants_keep_their_own_levels(self):
        # A variant split off a folded function has its own places in the release, level by level,
        # never every place of the function: the release's table is what read_splits writes.
        source = REPO / "games/rac2/decomp"
        if not (source / "config/pal/levels/functions.tsv").is_file():
            self.skipTest("no rac2-decomp here")
        primary = (REPO / "port/game/rac2-ntsc/tables/split_places.tsv").read_text()
        for game, version in (("rac2-pal", "pal"), ("rac2-ntsc2", "us2")):
            folder = REPO / "port/game" / game
            p = release_carry.Pairing(source, version, release.Release.load(folder / "release" / "release_names.json"), None, None)
            p.read_by_hand(release.read_facts(folder / "release" / "release.json"))
            p.read_splits(primary)
            with self.subTest(game=game):
                self.assertEqual("\n".join(p.split_rows) + "\n", (folder / "tables" / "split_places.tsv").read_text())
                levels = {r.split("\t")[1]: {x[:2] for x in r.split("\t")[2].split(",")}
                          for r in p.split_rows if not r.startswith("#")}
                self.assertEqual(levels[p.by_split["func_L08_002F2C48"]], {"08", "09", "19", "30"})

    def test_release_facts_are_the_tools(self):
        # Each release's facts file is what the tools read of it: its places and its own hand C.
        for game, version in (("rac2-pal", "pal"), ("rac2-ntsc2", "us2")):
            folder = REPO / "port/game" / game
            facts = release.read_facts(folder / "release" / "release.json")
            cfg = json.loads((folder / "hostgen.json").read_text())
            with self.subTest(game=game):
                self.assertEqual(facts["version"], version)
                self.assertEqual(release.RAC2_RELEASES[version]["level_base"], int(facts["level_base"], 16))
                self.assertEqual(cfg["relocate"][0], release.RAC2_RELEASES[version]["level_base"])
                self.assertEqual(cfg["asm"]["gp"], facts["gp"])
                for key in ("id", "title", "serial", "frame_rate", "tick_rate"):
                    self.assertEqual(cfg[key], facts[key])
                self.assertTrue((REPO / "port/game" / facts["primary"] / "hostgen.json").is_file())
                self.assertNotIn("primary_hand", cfg)
                table = (folder / "hand" / "hand.tsv").read_text()
                for name, file in facts.get("hand", {}).items():
                    self.assertIn(f"{name}\t{file}\n", table)
                    self.assertTrue((folder / "hand" / file).is_file())

    def test_release_configs_name_their_tables(self):
        for game, version in (("rac2-pal", "pal"), ("rac2-ntsc2", "us2")):
            cfg = json.loads((REPO / "port/game" / game / "hostgen.json").read_text())
            with self.subTest(game=game):
                self.assertEqual(cfg["release"], {"version": version, "table": "release/release_names.json"})
                self.assertEqual(cfg["derived"], {"table": "release/release_names.json"})
                self.assertTrue((REPO / "port/game" / game / "release" / "release_names.json").is_file())
                self.assertEqual(cfg["host_shared"], ["../rac2/host"])


if __name__ == "__main__":
    unittest.main()


class Rac1Release(unittest.TestCase):
    """Ratchet & Clank's releases: rac1-decomp's catalogues and its check (release.build_rac1)."""

    HEAD = "# name\tkind\tsize\tfingerprint\tcounterpart\tmethod\tsimilarity\tsame\tplaces\n"

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.source = root / "decomp"
        (self.source / "config/versions/pal").mkdir(parents=True)
        (self.source / "config/versions/pal_v1").mkdir(parents=True)
        (self.source / "config/versions/pal/functions.tsv").write_text(self.HEAD + "".join([
            "func_00200000\texe\t8\tf\tfunc_00200000\tfingerprint\t1.00\tyes\tboot:00200000\n",
            "func_L00_00300000\tshared\t8\tf\tfunc_L00_00300000\tfingerprint\t1.00\tyes\t00:00300000,01:00310000\n",
            "func_00200100\texe\t8\tf\tfunc_00200100\tfingerprint\t1.00\tyes\tboot:00200100\n",
        ]))
        (self.source / "config/versions/pal_v1/functions.tsv").write_text(self.HEAD + "".join([
            "func_00200000\texe\t8\tf\tfunc_00200000\tfingerprint\t1.00\tyes\tboot:001FFF00\n",
            "func_L00_00300000\tshared\t8\tf\tfunc_L00_00300000\tfingerprint\t1.00\tno\t00:002FFF00,01:0030FF00\n",
            "func_E1_00201000\texe\t8\tf\t-\t-\t-\tno\tboot:00201000\n",
        ]))
        self.relocs = root / "relocs"
        (self.relocs / "boot").mkdir(parents=True)
        (self.relocs / "boot/placed.json").write_text(json.dumps(
            {"values": {"D_00150000": "0x0014FF00", "func_00200000": "0x001FFF00"}}))

    def tearDown(self):
        self.tmp.cleanup()

    def test_names(self):
        uses = Counter({"D_00150000": 1, "D_00160000": 1, "D_E1_00150100": 1, "func_E1_0030FF00": 1})
        parts = release.build_rac1(self.source, "pal_v1", self.relocs, None, uses)
        names = parts["names"]
        self.assertEqual(names["func_00200000"], "func_001FFF00")
        self.assertEqual(names["func_L00_00300000"], "func_L00_002FFF00")
        self.assertEqual(names["func_E1_00201000"], "func_00201000")
        # Its own name for a place that only level 1's program has: that level's function.
        self.assertEqual(names["func_E1_0030FF00"], "func_L01_0030FF00")
        # PAL v2.00's function the release does not have, and a global nothing proves: marked.
        self.assertEqual(names["func_00200100"], "func_V2_00200100")
        self.assertEqual(names["D_00160000"], "D_V2_00160000")
        # The release's check proves one global; the release's own keeps its address.
        self.assertEqual(names["D_00150000"], "D_0014FF00")
        self.assertEqual(names["D_E1_00150100"], "D_00150100")
        self.assertEqual(parts["how"]["func_L00_00300000"], "function: carried (the release's own C for it)")

    def test_a_check_value_of_another_datum(self):
        # rac1-decomp's name for 0x00150000 is the datum at 0x00140000's: the check gave it that
        # datum's place, and versionmap pairs both apart.
        (self.relocs / "boot/placed.json").write_text(json.dumps(
            {"values": {"D_00150000": "0x0013FF00", "D_00160000": "0x0015FF00"}}))
        vmap = self.relocs.parent / "map.json"
        vmap.write_text(json.dumps({"from": "a", "to": "b", "gp": [None, None], "programs": {"boot": {
            "data": {"00140000": "0013FF00", "00150000": "0014FF00", "00160000": "0015FE00"},
            "functions": {}, "sections": {}, "to_sections": {}, "unpaired": []}}}))
        uses = Counter({"D_00150000": 1, "D_00160000": 1})
        parts = release.build_rac1(self.source, "pal_v1", self.relocs, vmap, uses)
        self.assertEqual(parts["names"]["D_00150000"], "D_0014FF00")
        self.assertIn("another datum's address", parts["how"]["D_00150000"])
        # A value the map gives no other address stays the check's.
        self.assertEqual(parts["names"]["D_00160000"], "D_0015FF00")

    def test_one_letter_tag(self):
        m = release.NAME.fullmatch("func_J_001F6B60")
        self.assertEqual((m.group(2), m.group(4)), ("J", "001F6B60"))

    def test_splice(self):
        table = release.Release({"names": {}})
        table.splices = {"src/a.c": [("func_00200000", "int read_x(void) { return 2; }\n"),
                                     ("func_E1_00201000", "void func_E1_00201000(void) {}\n")]}
        table.tag = "E1"
        text = "int other(void) { return 0; }\nint read_x(void) {\n    return 1;\n}\nint after;\n"
        out = table.splice(text, "src/a.c", {"func_00200000": ["read_x"]})
        self.assertIn("int read_x(void) { return 2; }\nint after;", out)
        self.assertTrue(out.rstrip().endswith("void func_E1_00201000(void) {}"))
        with self.assertRaises(ValueError):
            table.splice("int nothing;\n", "src/a.c", {})


class Rac1Carry(unittest.TestCase):
    """release_rac1.py: rac1-pal's tables in a release's names."""

    def setUp(self):
        from translator.match import release_rac1
        self.mod = release_rac1
        raw = {"names": {"func_00200000": "func_001FFF00", "func_00200100": "func_V2_00200100",
                         "func_00200200": "FUN_00201000", "D_00150000": "D_0014FF00"},
               "how": {"func_00200100": "function: not in the release (marked)",
                       "func_00200200": "function: the release's check (its counterpart here)",
                       "D_00150000": "global: the release's check"}}

        class NoMap:
            def function(self, *a):
                return None

            def data(self, *a, **k):
                return None
        self.c = release_rac1.Carry(release.Release(raw), raw, NoMap(), [], [])

    def test_libraries(self):
        text = "# head\nfunc_00200000\tgame\tX\thost\nfunc_00200100\tgame\tY\thost\nfunc_00200200\tgame\tZ\twrap\n"
        out = self.mod.carry_libraries(self.c, text)
        # The function the release has not, and the one whose callers reach another, are left out.
        self.assertEqual(out, "# head\nfunc_001FFF00\tgame\tX\thost\n")
        self.assertEqual(len(self.c.report["dropped"]), 2)

    def test_a_row_of_omitted_host_c_is_left_out(self):
        # release.json "omit": no host function of that name is built, so no row may wrap it.
        self.c.omit = {"func_00200000"}
        out = self.mod.carry_libraries(self.c, "func_00200000\tdraw\tX\twrap\n")
        self.assertEqual(out, "\n")
        self.assertIn("func_00200000", self.c.report["dropped"])

    def test_c_literals(self):
        text = "x = GREF(int, 0x00150000u); /* 0x00150000 */ y = RAC1_ADDR(0x00150000u);"
        self.assertEqual(self.mod.carry_c(self.c, text, "t"),
                         "x = GREF(int, 0x0014FF00u); /* 0x00150000 */ y = RAC1_ADDR(0x00150000u);")

    def test_a_call_reaches_the_counterpart(self):
        self.assertEqual(self.c.function("func_00200200", "t", calls=True), "func_00201000")

    def test_a_level_copy_row_moves_with_its_copy(self):
        # func_L00_00300000 is the first of func_00200000's two copies in level 0; the release has
        # them elsewhere.
        raw = {"names": {}, "how": {}}
        primary = [{"name": "func_00200000", "places": [("boot", 0x200000), (0, 0x300000), (0, 0x300100)]},
                   {"name": "func_00200100", "places": [(0, 0x300200)]}]
        release_rows = [{"name": "func_00200000", "places": [("boot", 0x200000), (0, 0x2FFF00), (0, 0x300000)]}]
        c = self.mod.Carry(release.Release(raw), raw, None, primary, release_rows)
        out = self.mod.carry_libraries(c, "func_L00_00300000\tgame\tX\thost\nfunc_L00_00300100\tgame\tY\thost\n")
        self.assertEqual(out, "func_L00_002FFF00\tgame\tX\thost\nfunc_L00_00300000\tgame\tY\thost\n")
        # A pair a full run recorded (release_carry.json) is read back without a map.
        c.r_places = {}
        c.known = {"func_L00_00300000": {"as": "func_L00_002FFF10"}}
        out = self.mod.carry_libraries(c, "func_L00_00300000\tgame\tX\thost\nfunc_L00_00300100\tgame\tY\thost\n")
        self.assertEqual(out, "func_L00_002FFF10\tgame\tX\thost\nfunc_L00_00300100\tgame\tY\thost\n")

    def test_a_split_variant_keeps_its_name(self):
        # split_places.tsv's variant: the release's file gives it its own places by this name.
        raw = {"names": {}, "how": {}}
        primary = [{"name": "func_00200000", "places": [("boot", 0x200000), (0, 0x300000)]}]
        release_rows = [{"name": "func_00200000", "places": [("boot", 0x200000), (0, 0x2FFF00)]}]
        c = self.mod.Carry(release.Release(raw), raw, None, primary, release_rows)
        c.variants = {"func_L00_00300000"}
        out = self.mod.carry_libraries(c, "func_L00_00300000\tgame\tX\thost\n")
        self.assertEqual(out, "func_L00_00300000\tgame\tX\thost\n")

    def test_a_copy_the_release_folds_elsewhere(self):
        # The release's catalogue folds level 0's copy into another function of the same bytes:
        # the place is found from the function before it, and kept for its fingerprint.
        raw = {"names": {}, "how": {}}
        primary = [{"name": "func_00200000", "fp": "aa", "places": [(0, 0x300000)]},
                   {"name": "func_00200100", "fp": "bb", "places": [("boot", 0x200100), (0, 0x300100)]}]
        release_rows = [{"name": "func_00200000", "fp": "aa", "places": [(0, 0x2FF000)]},
                        {"name": "func_00200100", "fp": "bb", "places": [("boot", 0x200100)]},
                        {"name": "func_00200180", "fp": "bb", "places": [(0, 0x2FF100)]}]
        c = self.mod.Carry(release.Release(raw), raw, None, primary, release_rows)
        self.assertEqual(c.place(0, 0x300100, "test"), 0x2FF100)
        release_rows[2]["fp"] = "cc"
        c = self.mod.Carry(release.Release(raw), raw, None, primary, release_rows)
        self.assertIsNone(c.place(0, 0x300100, "test"))

    def test_the_releases_own_rows_follow(self):
        # release.json "libraries": a function only the release has, in its own name.
        out = self.mod.carry_libraries(self.c, "func_00200000\tgame\tX\thost\n",
                                       {"func_E1_00124000": ["mc", "sceMcChdir", "host", "why"]})
        self.assertEqual(out, "func_001FFF00\tgame\tX\thost\nfunc_E1_00124000\tmc\tsceMcChdir\thost\twhy\n")

    def test_rpc_callers_new_in_a_release(self):
        with tempfile.TemporaryDirectory() as d:
            src = Path(d)
            (src / "include/names").mkdir(parents=True)
            (src / "include/names/executable.h").write_text("#define sceMcOpen func_00123000\n")
            (src / "src/core").mkdir(parents=True)
            (src / "src/core/mc.c").write_text(
                "int sceMcOpen(int a) {\n    return sif_call_rpc(0, 2, 0, 0, 0, 0, 0, 0, 0);\n}\n"
                "int other(void) {\n    return 0;\n}\n")
            (src / "src/versions/v1/core").mkdir(parents=True)
            (src / "src/versions/v1/core/own.c").write_text(
                "int func_E1_00124000(int a) {\n    return sif_call_rpc(0, 12, 0, 0, 0, 0, 0, 0, 0);\n}\n")
            (src / "config/versions/v1").mkdir(parents=True)
            (src / "config/versions/v1/map.tsv").write_text(
                "# head\nfunc_00123000\tsrc/core/mc.c\tmatch\nfunc_E1_00124000\tsrc/versions/v1/core/own.c\tmatch\n")
            self.assertEqual(self.mod.rpc_callers(src, None), {"func_00123000"})
            self.assertEqual(self.mod.rpc_callers(src, "v1"), {"func_00123000", "func_E1_00124000"})
            # rac1-pal's caller is carried; the release's own needs its own row.
            self.assertEqual(self.mod.unbound_rpc_callers(self.c, src, "v1", "func_00123000\tmc\tsceMcOpen\thost\n"),
                             ["func_E1_00124000"])
            self.assertEqual(self.mod.unbound_rpc_callers(self.c, src, "v1", "func_E1_00124000\tmc\tX\thost\n"), [])
