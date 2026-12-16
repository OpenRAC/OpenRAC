# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""release_rac3.py's table, on a small decompilation."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import release  # noqa: E402
import release_rac3  # noqa: E402

FRONT_ROW = "func_003C2880\tfrontbin\tfunc_003BD360\t003BD360\t200\tC\tmatch\n"
US_FILE = "src/us/levels/func_L01_00400000.c"
PAL_FILE = "src/levels/shared/L01_00500000.c"
FILES = {
    "config/us/map.tsv": "func_L01_00500000\tlevels\tfunc_L01_004F0000\t01:004F0000\t16\tC\tmatch\n" + FRONT_ROW,
    "config/us/names.tsv": "",
    "config/us/levels/names.tsv": "01\tD_001D8058_sda\t001D7F18\n39\tD_001D8058_sda\t002437A8\n",
    "config/us/levels/functions.tsv": "func_L01_00400000\tlevel\t16\tx\t2\t-\t01:00400000,39:00410000\n",
    "config/gp.tsv": "us\tlevel_01\t0x001DC8B0\t-\nus\tlevel_02\t0x001DC8B0\t-\nus\tlevel_39\t0x00248140\t-\n",
    US_FILE: "extern int D_001D8058_sda;\nextern int D_001D52FC_sda;\n"
             "int func_L01_00400000(void) {\n    return D_001D8058_sda + D_001D52FC_sda;\n}\n",
    PAL_FILE: "extern int D_001D8058_sda;\nint func_L01_00500000(void) {\n    return D_001D8058_sda;\n}\n",
}


def build(files: dict[str, str], twins: dict[str, str] | None = None) -> release.Release:
    """The release table of a decompilation with FILES."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for name, text in files.items():
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
        return release.Release(release_rac3.build(root, {"sources": ["src"], "includes": []}, twins=twins))


class FrontCalls(unittest.TestCase):
    """A level's C names a front-end function by PAL's address, in src/us/levels too."""

    def test_an_fe_name_is_the_ntsc_u_function(self):
        text = "void fe_func_003C2880_00350750(int);\nvoid f(void) {\n    fe_func_003C2880();\n}\n"
        table = build({**FILES, US_FILE: text, PAL_FILE: text})
        for unit in (US_FILE, PAL_FILE):
            self.assertEqual(table.text(text, unit), text.replace("003C2880", "003BD360"))


class LevelCalls(unittest.TestCase):
    """src/us/levels' C calls some functions by PAL's name: a name only PAL's levels have."""

    files = {**FILES, "config/levels/functions.tsv": "func_L01_00500000\tlevel\t16\tx\t2\t-\t01:00500000\n",
             "config/us/levels/functions.tsv": FILES["config/us/levels/functions.tsv"]
             + "func_L01_004F0000\tlevel\t16\tx\t1\t-\t01:004F0000\n"}

    def test_pals_name_is_the_twins(self):
        text = "void func_L01_00500000(void);\nvoid f(void) {\n    func_L01_00500000();\n}\n"
        self.assertEqual(build({**self.files, US_FILE: text}).text(text, US_FILE),
                         text.replace("00500000", "004F0000"))

    def test_a_comment_renames_nothing(self):
        text = "/* NTSC-U counterpart of func_L01_00500000. */\nvoid f(void) {}\n"
        self.assertNotIn(US_FILE, build({**self.files, US_FILE: text}).table["units"])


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
        self.assertEqual(self.data["1"][name], "0x001D7F18")


if __name__ == "__main__":
    unittest.main()
