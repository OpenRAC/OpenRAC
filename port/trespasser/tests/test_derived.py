# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests for derived.py: where the names a decompilation's build derives come from.

    python3 -m unittest port/trespasser/tests/test_derived.py      (no Clang needed)
"""
from __future__ import annotations

import io
import json
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import paths  # noqa: E402


sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.catalogue import derived  # noqa: E402
from translator import hostgen  # noqa: E402

REPO = paths.repo_root(__file__)
CFG = {"id": "test", "sources": ["src"], "includes": ["include", "src"],
       "derived": {"build": "build/boot/placed.json", "table": "derived_names.json"}}


class LevelData(unittest.TestCase):
    def write_level(self, root: Path, name: str, values: dict) -> None:
        (root / "build" / name).mkdir(parents=True)
        (root / "build" / name / "placed.json").write_text(json.dumps({"values": values}))

    def test_a_name_that_spells_its_address_is_only_kept_where_it_moved(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.write_level(root, "02_x", {"D_001FEAC0": "0x001FF1C0", "D_00200000": "0x00200000"})
            self.write_level(root, "03_y", {"D_00200000": "0x00200000"})
            self.assertEqual(derived.level_data(root), {"2": {"D_001FEAC0": "0x001FF1C0"}})

    def test_other_spellings_are_measured_against_the_executable(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.write_level(root, "06_z", {"r1_D_0019E7D8": "0x001B2688", "D_001B19C8_1": "0x001B2688",
                                            "r1_D_00100000": "0x00100000", "r1_D_00110000": "0x00110010"})
            boot = {"r1_D_0019E7D8": "0x0019E7D8", "D_001B19C8_1": "0x001B19C8", "r1_D_00100000": "0x00100000"}
            self.assertEqual(derived.level_data(root, boot),
                             {"6": {"D_001B19C8_1": "0x001B2688", "r1_D_0019E7D8": "0x001B2688"}})


class Fixture:
    def __init__(self, d: Path):
        self.source = d / "decomp"
        self.config_dir = d / "game"
        (self.source / "src").mkdir(parents=True)
        (self.source / "include").mkdir()
        self.config_dir.mkdir()
        (self.source / "src" / "a.c").write_text(
            "extern int r1_func_0011DB98(void);\n"
            "int f(void) { return r1_func_0011DB98() + F0123abcd_FUN_00200000(); }\n")
        (self.source / "include" / "a.h").write_text("extern int r1_D_00130420;\n")

    def write_build(self, values: dict) -> Path:
        p = self.source / "build" / "boot" / "placed.json"
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps({"program": "boot", "functions": {}, "values": values}))
        return p


class Resolve(unittest.TestCase):
    def test_none_without_derived(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertIsNone(derived.resolve(Path(d), Path(d), {"id": "rac1-pal"}))

    def test_build_first_then_the_copy(self):
        with tempfile.TemporaryDirectory() as d:
            fx = Fixture(Path(d))
            table = fx.config_dir / "derived_names.json"
            table.write_text(json.dumps({"values": {}}))
            self.assertEqual(derived.resolve(fx.source, fx.config_dir, CFG), table)
            build = fx.write_build({})
            self.assertEqual(derived.resolve(fx.source, fx.config_dir, CFG), build)

    def test_neither_is_an_error(self):
        with tempfile.TemporaryDirectory() as d:
            fx = Fixture(Path(d))
            with self.assertRaises(derived.Missing) as e:
                derived.resolve(fx.source, fx.config_dir, CFG)
            self.assertIn("derived.py", str(e.exception))

    def test_hostgen_stops_without_a_table(self):
        with tempfile.TemporaryDirectory() as d:
            fx = Fixture(Path(d))
            config = fx.config_dir / "hostgen.json"
            config.write_text(json.dumps(CFG))
            err = io.StringIO()
            with redirect_stderr(err), redirect_stdout(io.StringIO()):
                status = hostgen.main(["--game", str(config), "--source", str(fx.source),
                                       "--out", str(Path(d) / "out"), "--list"])
            self.assertEqual(status, 1)
            self.assertIn("no table of the names", err.getvalue())


class Table(unittest.TestCase):
    def test_make_and_cover(self):
        with tempfile.TemporaryDirectory() as d:
            fx = Fixture(Path(d))
            build = {"program": "boot", "values": {"r1_func_0011DB98": "0x0011f818", "D_00130000": "0x00130000"}}
            table = derived.make_table(fx.source, CFG, build, "abc")
            self.assertEqual(table["source"], {"commit": "abc", "program": "boot", "table": "build/boot/placed.json"})
            self.assertEqual(table["values"]["r1_func_0011DB98"], "0x0011f818")
            # Used, but the build derived nothing for them (their functions stay assembly there).
            self.assertEqual(table["unresolved"], ["F0123abcd_FUN_00200000", "r1_D_00130420"])
            self.assertEqual(derived.uncovered(fx.source, CFG, table), [])
            # A name the C starts to use after the table was written.
            (fx.source / "src" / "b.c").write_text("int g(void) { return r1_func_00120000(); }\n")
            self.assertEqual(derived.uncovered(fx.source, CFG, table), ["r1_func_00120000"])

    def test_a_matched_functions_references_are_derived_names_too(self):
        # rac2-decomp matched func_002F5FB8 with ref_L00_002F5FB8_* externs after the port's table
        # was written: their function was a stub and nothing said so.
        with tempfile.TemporaryDirectory() as d:
            fx = Fixture(Path(d))
            build = {"program": "boot", "values": {"r1_func_0011DB98": "0x0011f818"}}
            table = derived.make_table(fx.source, CFG, build, "abc")
            (fx.source / "src" / "c.c").write_text(
                "extern int ref_L00_002F5FB8_04[];\n"
                "extern int ref_002B6658_00;\n"
                "extern float ref_L00_00424F98_03 SDATA(ref_L00_00424F98_03);\n"
                "int h(void) { return ref_L00_002F5FB8_04[ref_002B6658_00]; }\n"
                "int ref_count_00000000_xyz;\n")
            self.assertEqual(derived.uncovered(fx.source, CFG, table),
                             ["ref_002B6658_00", "ref_L00_002F5FB8_04", "ref_L00_00424F98_03"])
            build["values"].update({"ref_L00_002F5FB8_04": "0x001ad4b8", "ref_002B6658_00": "0x001b0000",
                                    "ref_L00_00424F98_03": "0x001b14c4"})
            self.assertEqual(derived.uncovered(fx.source, CFG, derived.make_table(fx.source, CFG, build, "abc")), [])

    def test_write_and_check(self):
        with tempfile.TemporaryDirectory() as d:
            fx = Fixture(Path(d))
            config = fx.config_dir / "hostgen.json"
            config.write_text(json.dumps(CFG))
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                self.assertEqual(derived.main(["--game", str(config), "--source", str(fx.source)]), 1)
                fx.write_build({"r1_func_0011DB98": "0x0011f818"})
                self.assertEqual(derived.main(["--game", str(config), "--source", str(fx.source)]), 0)
                self.assertEqual(derived.main(["--game", str(config), "--source", str(fx.source), "--check"]), 0)
                (fx.source / "src" / "b.c").write_text("int g(void) { return r1_D_00150000; }\n")
                self.assertEqual(derived.main(["--game", str(config), "--source", str(fx.source), "--check"]), 1)
            values = json.loads((fx.config_dir / "derived_names.json").read_text())["values"]
            self.assertEqual(values, {"r1_func_0011DB98": "0x0011f818"})


class Committed(unittest.TestCase):
    """Going Commando's copy covers the C OpenRAC carries (a sync that adds derived names needs
    the copy written again from a build of that commit)."""

    def test_rac2_covers_its_c(self):
        # v1.01's table, and each other release's (its release table, release.py, in its names).
        for game in ("rac2-ntsc", "rac2-pal", "rac2-ntsc2"):
            config = REPO / "port" / "game" / game / "hostgen.json"
            cfg = json.loads(config.read_text())
            source = REPO / cfg["source"]
            if not (source / "src").is_dir():
                self.skipTest("no games/rac2/decomp")
            table = json.loads((config.parent / cfg["derived"]["table"]).read_text())
            with self.subTest(game=game):
                self.assertEqual(derived.uncovered(source, cfg, table), [])

    def test_only_rac2_and_rac3_have_one(self):
        # rac3-ntsc's is its release table (release_rac3.py): the values of rac3-decomp's names
        # that state no address of their own.
        games = sorted(p.parent.name for p in (REPO / "port" / "game").glob("*/hostgen.json")
                       if "derived" in json.loads(p.read_text()))
        self.assertEqual(games, ["rac2-ntsc", "rac2-ntsc2", "rac2-pal", "rac3-ntsc"])


class SuffixedRac1Names(unittest.TestCase):
    def test_a_rac1_name_with_its_place_is_derived(self):
        # rac2-decomp writes one rac1 routine's calls as r1_func_0011CC38_002FC5C8: the name and the
        # place it is called from. The whole name is the derived one, not its first part.
        text = "int f(void) { return r1_func_0011CC38_002FC5C8() + r1_func_0011CC38(); }"
        self.assertEqual(derived.DERIVED_NAME.findall(text), ["r1_func_0011CC38_002FC5C8", "r1_func_0011CC38"])


if __name__ == "__main__":
    unittest.main()
