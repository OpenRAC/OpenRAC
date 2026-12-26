# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""release_rac3.py's table, on a small decompilation."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.catalogue import release  # noqa: E402
from translator.match import release_rac3  # noqa: E402

FRONT_ROW = "func_003C2880\tfrontbin\tfunc_003BD360\t003BD360\t200\tC\tmatch\n"
US_FILE = "src/us/levels/func_L01_00400000.c"
PAL_FILE = "src/levels/shared/L01_00500000.c"
FILES = {
    "config/us/map.tsv": "func_L01_00500000\tlevels\tfunc_L01_004F0000\t01:004F0000\t16\tC\tmatch\n" + FRONT_ROW,
    "config/us/names.tsv": "",
    "config/us/levels/names.tsv": "01\tD_001D8058_sda\t001D8058\n02\tD_001D8058_sda\t001D7F18\n"
                                   "39\tD_001D8058_sda\t002437A8\n",
    "config/us/levels/functions.tsv": "func_L01_00400000\tlevel\t16\tx\t2\t-\t01:00400000,39:00410000\n",
    "config/gp.tsv": "us\tlevel_01\t0x001DC8B0\t-\nus\tlevel_02\t0x001DC8B0\t-\nus\tlevel_39\t0x00248140\t-\n",
    US_FILE: "extern int D_001D8058_sda;\nextern int D_001D52FC_sda;\n"
             "int func_L01_00400000(void) {\n    return D_001D8058_sda + D_001D52FC_sda;\n}\n",
    PAL_FILE: "extern int D_001D8058_sda;\nint func_L01_00500000(void) {\n    return D_001D8058_sda;\n}\n",
}


def build(files: dict[str, str], twins: dict[str, str] | None = None,
          pairs: dict[str, str] | None = None, **by_hand: dict[str, int]) -> release.Release:
    """The release table of a decompilation with FILES."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for name, text in files.items():
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
        cfg: dict = {"sources": ["src"], "includes": []}
        if by_hand.get("programs") == release_rac3.MP_PROGRAMS:
            cfg["place_levels"] = [39]
        return release.Release(release_rac3.build(root, cfg, pairs, twins=twins, **by_hand))


class FrontCalls(unittest.TestCase):
    """A level's C names a front-end function by PAL's address, in src/us/levels too."""

    def test_an_fe_name_is_the_ntsc_u_function(self):
        text = "void fe_func_003C2880_00350750(int);\nvoid f(void) {\n    fe_func_003C2880();\n}\n"
        table = build({**FILES, US_FILE: text, PAL_FILE: text})
        for unit in (US_FILE, PAL_FILE):
            self.assertEqual(table.text(text, unit), text.replace("003C2880", "003BD360"))

    def test_an_fe_name_of_a_levels_own_function_is_its_twin(self):
        """fe_func_00443948: a function only levels have, by its own place."""
        text = "void fe_func_00443948(int);\nvoid f(void) {\n    fe_func_00443948(1);\n}\n"
        table = build({**FILES, PAL_FILE: text}, {"func_00443948": "func_00440848"})
        self.assertEqual(table.text(text, PAL_FILE), text.replace("00443948", "00440848"))


class Multiplayer(unittest.TestCase):
    """The multiplayer executable: its own addresses, and levels 39 to 55 alone."""

    files = {**FILES, "config/us/map.tsv": FILES["config/us/map.tsv"]
             + "func_0019C000\tmp_core\tfunc_0019BD50\t0019BD50\t64\tC\tmatch\n"
             + "func_0019C000\tboot_elf\tfunc_0019C100\t0019C100\t64\tC\tmatch\n",
             "src/mp_core/net/voice.c": "int func_0019C000(void) {\n    return 1;\n}\n",
             "src/boot_elf/x.c": "int func_0019C000(void) {\n    return 2;\n}\n"}

    def test_each_executable_has_its_own_table(self):
        for programs, unit, name in ((release_rac3.MP_PROGRAMS, "src/mp_core/net/voice.c", "func_0019BD50"),
                                     (release_rac3.PROGRAMS, "src/boot_elf/x.c", "func_0019C100")):
            table = build(self.files, programs=programs)
            self.assertIn(f"int {name}(void)", table.text(self.files[unit], unit))

    def test_its_own_twins_name_the_executables_functions(self):
        """func_0027B1C0, whose address main keeps: map.tsv has a row without a pair, and release.json "mp_twins" the name."""
        unit = "src/mp_core/net/voice.c"
        text = "int func_0019C100(void) { return 1; }\nint f(void) { return func_0019C100(); }\n"
        files = {**self.files, unit: text, "config/us/map.tsv": self.files["config/us/map.tsv"]
                 + "func_0019C100\tmp_core\t-\t-\t64\tC\tnone\n"}
        for twins, name in (({}, "func_PAL_0019C100"), ({"func_0019C100": "func_0019BE50"}, "func_0019BE50")):
            table = build(files, programs=release_rac3.MP_PROGRAMS, mp_twins=twins)
            self.assertIn(f"return {name}();", table.text(text, unit))

    def test_a_call_by_a_place_in_the_level_is_the_function_there(self):
        """func_L39_00590508, frontbin's function where level 39 has it, and func_L39_0019C000, the executable's:
        neither is a name of map.tsv, and marked they were calls that did nothing."""
        unit = "src/levels/39_multiplayer_menu/x.c"
        text = "void f(void) {\n    func_L39_00510000();\n    func_L39_0019C000();\n    func_L39_00590000();\n}\n"
        files = {**self.files, unit: text,
                 "config/us/map.tsv": self.files["config/us/map.tsv"]
                 + "func_L01_00520000\tlevels\tfunc_L01_00400000\t01:00400000\t16\tC\tmatch\n",
                 "config/levels/functions.tsv": "func_L01_00520000\tlevel\t16\tx\t2\t-\t01:00520000,39:00510000\n"}
        self.assertEqual(build(files, programs=release_rac3.MP_PROGRAMS).text(text, unit),
                         "void f(void) {\n    func_L39_00410000();\n    func_L39_0019BD50();\n    func_PAL_L39_00590000();\n}\n")

    def test_a_levels_function_by_its_address_alone(self):
        """func_00510000 in level 39's file: that level's, as hostgen reads it. Another file's level is another function."""
        text = "void f(void) {\n    func_00510000();\n    func_19C000();\n    func_0019C010();\n}\n"
        files = {**self.files, "src/levels/shared/L39_00520000.c": text, "src/levels/shared/L40_00520000.c": text,
                 "config/us/map.tsv": self.files["config/us/map.tsv"]
                 + "func_L01_00520000\tlevels\tfunc_L01_00400000\t01:00400000\t16\tC\tmatch\n",
                 "config/levels/functions.tsv": "func_L01_00520000\tlevel\t16\tx\t2\t-\t01:00520000,39:00510000\n"}
        table = build(files, programs=release_rac3.MP_PROGRAMS)
        for unit, name in (("src/levels/shared/L39_00520000.c", "func_L39_00410000"),
                           ("src/levels/shared/L40_00520000.c", "func_PAL_00510000")):
            # (The executable's by six digits stays as short; one entered past its start is as far into NTSC-U's.)
            self.assertEqual(table.text(text, unit),
                             f"void f(void) {{\n    {name}();\n    func_19BD50();\n    func_0019BD60();\n}}\n")

    def test_a_slot_the_levels_table_has_by_its_readers_only(self):
        """A static function's C keeps the slot's own name (D_001D59B0_sda): it was compiled into a stub."""
        slots = {"D_001D59B0_sda_005C0100": 0x241240, "D_001D59B0_sda_006D67D0": 0x241240, "D_001D5000_sda_005C0100": 1,
                 "D_001D5000_sda_005C0200": 2, "D_001D4000_sda": 3, "D_001D4000_sda_005C0100": 4}
        self.assertEqual(release_rac3.shared_slots(slots), {"D_001D59B0_sda": 0x241240})

    def test_a_function_named_after_a_story_level_goes_by_its_first_place_here(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "functions.tsv"
            path.write_text(FILES["config/us/levels/functions.tsv"] + "func_L41_00420000\tlevel\t16\tx\t1\t-\t41:00420000\n"
                            "func_L02_00430000\tlevel\t16\tx\t1\t-\t02:00430000\n")
            self.assertEqual(release_rac3.places_here(path, [39, 40, 41]), {"func_L01_00400000": "func_L39_00410000"})


class LevelCalls(unittest.TestCase):
    """src/us/levels' C calls some functions by PAL's name: a name only PAL's levels have."""

    files = {**FILES, "config/levels/functions.tsv": "func_L01_00500000\tlevel\t16\tx\t2\t-\t01:00500000\n",
             "config/us/levels/functions.tsv": FILES["config/us/levels/functions.tsv"]
             + "func_L01_004F0000\tlevel\t16\tx\t1\t-\t01:004F0000\n"}

    def test_pals_name_is_the_twins(self):
        text = "void func_L01_00500000(void);\nvoid f(void) {\n    func_L01_00500000();\n}\n"
        self.assertEqual(build({**self.files, US_FILE: text}).text(text, US_FILE),
                         text.replace("00500000", "004F0000"))

    def test_a_copy_named_by_its_address_is_the_paired_function(self):
        text = "void func_U_00500000(void);\nvoid f(void) {\n    func_U_00500000();\n}\n"
        files = {**self.files, US_FILE: text}
        self.assertIn("    func_00500000();", build(files).text(text, US_FILE))
        self.assertIn("    func_003BD360();", build(files, pairs={"func_U_00500000": "func_003BD360"}).text(text, US_FILE))

    def test_a_marked_name_is_the_files_levels_own_function(self):
        """The front end has a function at that address too, which the level does not call."""
        text = "void func_U_003BD360(void);\nvoid f(void) {\n    func_U_003BD360();\n}\n"
        places = self.files["config/us/levels/functions.tsv"]
        files = {**self.files, US_FILE: text, "config/us/levels/functions.tsv":
                 places + "func_L03_00300000\tlevel\t16\tx\t2\t-\t03:00300000,01:003BD360\n"}
        self.assertIn("    func_L03_00300000();", build(files).text(text, US_FILE))

    def test_a_comment_renames_nothing(self):
        text = "/* NTSC-U counterpart of func_L01_00500000. */\nvoid f(void) {}\n"
        self.assertNotIn(US_FILE, build({**self.files, US_FILE: text}).table["units"])


class LevelGlobals(unittest.TestCase):
    """release.json "level_globals": a level's datum names.tsv has no row for."""

    text = "extern int D_L01_001D9000[];\nint func_L01_00500000(void) {\n    return D_L01_001D9000[0];\n}\n"

    def test_a_datum_gets_the_levels_value(self):
        table = build({**FILES, PAL_FILE: self.text}, level_globals={"L01:D_L01_001D9000": 0x001D9040}).table
        self.assertEqual(table["level_data"]["1"]["D_L01_001D9000"], "0x001D9040")

    def test_a_name_ntsc_u_has_for_another_datum_is_renamed_in_pals_files(self):
        files = {**FILES, US_FILE: self.text, PAL_FILE: self.text,
                 "config/us/levels/names.tsv": FILES["config/us/levels/names.tsv"] + "01\tD_L01_001D9000\t001D9000\n"}
        table = build(files, level_globals={"L01:D_L01_001D9000": 0x001D9040})
        self.assertIn("return D_L01_001D9040[0]", table.text(self.text, PAL_FILE))
        self.assertIn("return D_L01_001D9000[0]", table.text(self.text, US_FILE))


class PairsData(unittest.TestCase):
    """A pair by hand: names.tsv has no rows for what its C reads."""

    def test_a_datum_nothing_places_stops(self):
        files = {**FILES, PAL_FILE: LevelGlobals.text}
        pairs = {"func_L01_00500000": "func_L01_004F0000"}
        with self.assertRaisesRegex(SystemExit, "reads D_L01_001D9000"):
            build(files, pairs=pairs)
        build(files, pairs=pairs, level_globals={"L01:D_L01_001D9000": 0x001D9040})


class DataOfItsLevel(unittest.TestCase):
    """A function whose file is another level's: PAL's level 18 one is level 1's on NTSC-U, or in both."""

    file = "src/levels/18_aridia/L18_00500000.c"
    text = "extern int D_L18_001D9000;\nint func_L18_00500000(void) {\n    return D_L18_001D9000;\n}\n"
    files = {**FILES, file: text, "config/us/map.tsv": "func_L18_00500000\tlevels\tfunc_L01_004F0000\t01:004F0000\t16\tC\tmatch\n",
             "config/us/levels/names.tsv": "01\tD_L18_001D9000\t001D8040\n",
             "config/us/levels/functions.tsv": "func_L01_004F0000\tlevel\t16\tx\t1\t-\t01:004F0000\n"}

    def test_the_data_is_level_1s(self):
        self.assertIn("return D_L01_001D8040;", build(self.files).text(self.text, self.file))

    def test_a_function_of_level_18_too_keeps_the_name(self):
        both = {**self.files, "config/us/levels/functions.tsv": "func_L01_004F0000\tlevel\t16\tx\t2\t-\t01:004F0000,18:004E0000\n"}
        self.assertIn("return D_L18_001D9000;", build(both).text(self.text, self.file))

    def test_a_name_two_levels_functions_read_keeps_it(self):
        text = self.text + "int func_L18_00500100(void) {\n    return D_L18_001D9000;\n}\n"
        files = {**self.files, self.file: text, "config/us/levels/functions.tsv":
                 self.files["config/us/levels/functions.tsv"] + "func_L18_00500100\tlevel\t16\tx\t1\t-\t18:00500100\n"}
        self.assertIn("return D_L18_001D9000;", build(files).text(text, self.file))
        other = "func_L18_00500100\tlevels\tfunc_L18_00500100\t18:00500100\t16\tC\tdiffers\n"  # left out: only one reads it
        files["config/us/map.tsv"] = self.files["config/us/map.tsv"] + other
        self.assertIn("return D_L01_001D8040;", build(files).text(text, self.file))

    def test_a_name_pal_has_for_another_datum_is_marked(self):
        for level in ("01", "18"):  # the function's level, the file's
            rows = self.files["config/us/levels/names.tsv"] + f"{level}\tD_L01_001D8040\t001D8080\n"
            table = build({**self.files, "config/us/levels/names.tsv": rows})
            self.assertIn("return D_L01_001D8040_1;", table.text(self.text, self.file))


class HandOver(unittest.TestCase):
    """release.json "hand_over": a function with its own C on each disc that the port's hand C stands for."""

    files = {**FILES, "config/us/map.tsv": FILES["config/us/map.tsv"].replace("\tmatch\n" + FRONT_ROW, "\tdiffers\n" + FRONT_ROW)}

    def test_pals_definition_is_left_out(self):
        self.assertEqual(build(self.files).table["gone"], ["func_L01_00500000"])

    def test_one_the_hand_c_stands_for_stays_for_it_to_replace(self):
        table = build(self.files, hand_over={"func_L01_00500000"})
        self.assertEqual(table.table["gone"], [])
        self.assertIn("int func_L01_004F0000(void) {", table.text(FILES[PAL_FILE], PAL_FILE))


class UnitGlobals(unittest.TestCase):
    """release.json "unit_globals": a datum names.tsv has no row for, placed for one file."""

    def test_the_other_files_name_stays_marked(self):
        text = "extern int D_001D59B0;\nint f(void) {\n    return D_001D59B0;\n}\n"
        files = {**FILES, "src/boot_elf/a.c": text, "src/boot_elf/b.c": text}
        table = build(files, unit_globals={"src/boot_elf/a.c": {"D_001D59B0": 0x001D5A30}})
        self.assertIn("return D_001D5A30;", table.text(text, "src/boot_elf/a.c"))
        self.assertIn("return D_PAL_001D59B0;", table.text(text, "src/boot_elf/b.c"))


class UnitFunctions(unittest.TestCase):
    """release.json "unit_functions": the function one file's calls mean, where map.tsv crosses two of the same code."""

    ROWS = ("func_L01_00600000\tlevels\tfunc_L01_005F0100\t01:005F0100\t16\tC\tmatch\n"
            "func_L01_00600100\tlevels\tfunc_L01_005F0000\t01:005F0000\t16\tC\tmatch\n")
    TEXT = "void func_L01_00600000(void);\nvoid f(void) {\n    func_L01_00600000();\n}\n"

    def test_the_other_files_and_the_definitions_keep_the_pair(self):
        other = "src/levels/shared/L01_00700000.c"
        files = {**FILES, "config/us/map.tsv": FILES["config/us/map.tsv"] + self.ROWS, PAL_FILE: self.TEXT, other: self.TEXT}
        table = build(files, unit_functions={PAL_FILE: {"func_L01_00600000": "func_L01_005F0000"}})
        self.assertIn("    func_L01_005F0000();", table.text(self.TEXT, PAL_FILE))
        self.assertIn("    func_L01_005F0100();", table.text(self.TEXT, other))

    def test_one_the_file_does_not_name_stops(self):
        with self.assertRaisesRegex(SystemExit, "does not name func_L01_00600900"):
            build(FILES, unit_functions={PAL_FILE: {"func_L01_00600900": "func_L01_005F0000"}})


class Twins(unittest.TestCase):
    """release.json "twins": functions with their own C on each disc."""

    def test_calls_go_to_ntsc_us(self):
        row = "func_L01_00600000\tlevels\t-\t-\t16\tC\tnone\n"
        text = "void func_L01_00600000(void);\nvoid f(void) {\n    func_L01_00600000();\n}\n"
        files = {**FILES, "config/us/map.tsv": FILES["config/us/map.tsv"] + row, PAL_FILE: text}
        self.assertIn("func_PAL_L01_00600000();", build(files).text(text, PAL_FILE))
        table = build(files, {"func_L01_00600000": "func_L01_005F0000"})
        self.assertIn("    func_L01_005F0000();", table.text(text, PAL_FILE))
        self.assertIn("func_L01_00600000", table.table["gone"])  # PAL's C stays out

    def test_a_name_with_no_row(self):
        text = "void func_L01_00700000(void);\nvoid f(void) {\n    func_L01_00700000();\n}\n"
        table = build({**FILES, PAL_FILE: text}, {"func_L01_00700000": "func_L01_006F0000"})
        self.assertIn("    func_L01_006F0000();", table.text(text, PAL_FILE))


class PairWithOwnC(unittest.TestCase):
    """release.json "pairs": a function NTSC-U has C of its own for keeps that C (the pad reader, func_0039DB38)."""

    def test_pals_definition_stays_out(self):
        text = "void func_003A2DC8(void) {\n}\nvoid f(void) {\n    func_003A2DC8();\n}\n"
        rows = "func_003A2DC8\tfrontbin\t-\t-\t16\tC\tnone\n"
        own = "-\tfrontbin\tfunc_0039DB38\t0039DB38\t16\tC\tmatch\n"
        for more in ("", own):
            files = {**FILES, "config/us/map.tsv": FILES["config/us/map.tsv"] + rows + more, "src/frontbin/a.c": text}
            table = build(files, pairs={"func_003A2DC8__frontbin": "func_0039DB38"})
            with self.subTest(own=more):
                self.assertIn("    func_0039DB38();", table.text(text, "src/frontbin/a.c"))
                self.assertEqual("func_003A2DC8" in table.table["gone"], bool(more))


class OwnNumbers(unittest.TestCase):
    """A plain global of src/us/levels states NTSC-U's address, whatever PAL has at that number."""

    def setUp(self):
        text = "extern int D_00142430, D_00142500;\nint func_L01_00400000(void) {\n    return D_00142430 + D_00142500;\n}\n"
        self.text = text
        self.table = build({**FILES, US_FILE: text, PAL_FILE: text.replace("func_L01_00400000", "f"),
                            "config/us/names.tsv": "boot_elf\tD_00142430\t001425B0\n"})

    def test_ntsc_us_own_c_keeps_the_number(self):
        self.assertIn("return D_00142430 + D_00142500;", self.table.text(self.text, US_FILE))

    def test_pals_c_has_the_ntsc_u_address(self):
        self.assertIn("return D_001425B0 + ", self.table.text(self.text, PAL_FILE))

    def test_a_row_of_the_functions_level_stands(self):
        files = {**FILES, US_FILE: self.text, "config/us/names.tsv": "boot_elf\tD_00142430\t001425B0\n",
                 "config/us/levels/names.tsv": FILES["config/us/levels/names.tsv"] + "01\tD_00142430\t00142440\n"}
        table = build(files)
        name = table.text("D_00142430", US_FILE)
        self.assertEqual(table.table["level_data"]["1"][name], "0x00142440")


class LevelSlots(unittest.TestCase):
    """A $gp slot's name (D_001D8058_sda) is NTSC-U's slot in src/us/levels and PAL's in src/levels."""

    def setUp(self):
        self.release = build(FILES)
        self.data = self.release.table["level_data"]

    def test_the_two_trees_name_two_slots(self):
        self.assertIn("return D_U_001D8058_sda + D_001D52FC_sda;", self.release.text(FILES[US_FILE], US_FILE))
        self.assertNotIn("D_U_", self.release.text(FILES[PAL_FILE], PAL_FILE))

    def test_each_level_has_the_slot_from_its_own_gp(self):
        self.assertEqual(self.data["1"]["D_U_001D8058_sda"], "0x001D8058")
        self.assertEqual(self.data["39"]["D_U_001D8058_sda"], "0x002438E8")
        self.assertNotIn("D_001D52FC_sda", self.data["1"])  # the story levels have it at its number
        self.assertEqual(self.data["39"]["D_001D52FC_sda"], "0x00240B8C")

    def test_pals_slot_keeps_the_builds_value(self):
        name = release.NAME.sub(lambda m: self.release.name(m.group(0)), "D_001D8058") + "_sda"
        self.assertEqual(self.data["2"][name], "0x001D7F18")

    def test_a_file_that_wrote_pals_name_reads_the_slot_its_level_built(self):
        names = FILES["config/us/levels/names.tsv"].replace("01\tD_001D8058_sda\t001D8058", "01\tD_001D8058_sda\t001D81D8")
        data = build({**FILES, "config/us/levels/names.tsv": names}).table["level_data"]
        self.assertEqual(data["1"]["D_U_001D8058_sda"], "0x001D81D8")
        self.assertEqual(data["39"]["D_U_001D8058_sda"], "0x002438E8")


if __name__ == "__main__":
    unittest.main()
