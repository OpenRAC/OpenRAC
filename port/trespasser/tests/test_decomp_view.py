# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Check the decompilations' address view with python3 -m unittest discover -s port/trespasser/tests."""
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock


sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.mips import asmext
from translator.csource import ctype
from translator.csource import decomp_view
from translator import hostgen
from translator.catalogue import release
from translator.catalogue.program import Function, Program, Signature


class AddressView(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.source = root / "pin"
        self.out = root / "out"
        self.game = root / "game/hostgen.json"
        self.game.parent.mkdir()
        self.game.write_text(json.dumps({"game": "rac3", "sources": ["src/mp_core"], "includes": ["src", "."]}))
        self.exporter = self.write("tools/rename.py", 'raise SystemExit("unexpected export")\n')
        self.unit = self.write("src/mp_core/100000.c", "int start(void) { return 1; }\n")

    def write(self, rel, text):
        path = self.source / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        return path

    def test_list_other_games_and_older_pins_need_no_export(self):
        listing = subprocess.check_output(
            [sys.executable, hostgen.__file__, "--list", "--game", self.game, "--source", self.source,
             "--out", self.out, "--jobs", "1"], text=True)
        self.assertIn("mp_core/100000.c", listing.splitlines())
        with decomp_view.address_view(self.source, "rac1") as view:
            self.assertEqual(view, self.source)
        self.exporter.unlink()
        with decomp_view.address_view(self.source, "rac3") as view:
            self.assertEqual(view, self.source)

    def name_files(self):
        """A checkout whose files have names: one in the table, one added since, one with no level."""
        self.write("config/file_names.tsv", "key\told_path\tnew_path\n"
                   "func_L01_0041BFE8\tsrc/levels/shared/L01_0041BFE8.c\tsrc/levels/shared/ui/hud_banks.c\n"
                   "func_00100020\tsrc/boot_elf/100020.c\tsrc/boot_elf/gone.c\n")
        self.write("src/levels/shared/ui/hud_banks.c", "/* localdecomp:start hud_banks */\nint hud_banks(void) { return 1; }\n")
        self.write("src/levels/shared/hero/hero_jump.c", 'INCLUDE_ASM("asm/levels", func_L39_00500000);\n')
        self.write("src/levels/shared/hero/hero_types.c", "typedef int HeroState;\n")

    def test_a_named_file_goes_by_its_address(self):
        self.name_files()
        self.assertEqual(decomp_view.address_paths(self.source), {
            "src/levels/shared/ui/hud_banks.c": "src/levels/shared/L01_0041BFE8.c",
            "src/levels/shared/hero/hero_jump.c": "src/levels/shared/L39_00500000.c"})
        # The build asks for the list before anything is exported, and gets the names it will write.
        cfg = {"game": "rac3", "sources": ["src/levels"], "skip": [], "place_levels": [39]}
        self.assertEqual(hostgen.units_of(self.source, cfg),
                         ["src/levels/shared/L39_00500000.c", "src/levels/shared/hero/hero_types.c"])

    def test_the_view_has_the_exported_names_at_the_addresses_paths(self):
        self.name_files()
        self.write("baserom/disc.bin", "disc")
        self.write(".git/config", "")
        self.exporter.write_text('''import sys
from pathlib import Path
out = Path(sys.argv[2], "src/levels/shared/ui/hud_banks.c")
out.parent.mkdir(parents=True)
out.write_text("int func_L01_0041BFE8(void) { return 1; }\\n")
''')
        with decomp_view.address_view(self.source, "rac3") as view:
            found = {p.relative_to(view).as_posix() for p in (view / "src").rglob("*.c")}
            self.assertEqual(found, {"src/mp_core/100000.c", "src/levels/shared/L01_0041BFE8.c",
                                     "src/levels/shared/L39_00500000.c", "src/levels/shared/hero/hero_types.c"})
            self.assertIn("func_L01_0041BFE8", (view / "src/levels/shared/L01_0041BFE8.c").read_text())
            self.assertEqual((view / "baserom/disc.bin").read_text(), "disc")
            self.assertFalse((view / ".git").exists())
        self.assertFalse(view.exists())
        self.assertEqual((self.source / "baserom/disc.bin").read_text(), "disc")
        self.assertIn("int hud_banks", (self.source / "src/levels/shared/ui/hud_banks.c").read_text())

    def test_rac2_gives_only_its_files_names(self):
        # Its table has no key of its own, and its names are C macros, which hostgen reads.
        self.exporter.unlink()
        self.write("config/file_names.tsv", "# Original source including release and address\tcurrent source\n"
                   "src/levels/shared/L00_00300618-g8.c\tsrc/levels/shared/level/load_level.c\n")
        self.write("src/levels/shared/level/load_level.c", "int LoadLevelData(void) { return 1; }\n")
        subprocess.run(["git", "init", "-q", str(self.source)], check=True)
        with decomp_view.address_view(self.source, "rac2") as view:
            self.assertEqual([p.name for p in (view / "src/levels").rglob("*.c")], ["L00_00300618-g8.c"])
            self.assertIn("LoadLevelData", (view / "src/levels/shared/L00_00300618-g8.c").read_text())
            # The tables made from it say its commit.
            found = subprocess.check_output(["git", "rev-parse", "--absolute-git-dir"], cwd=view, text=True).strip()
            self.assertEqual(Path(found).resolve(), (self.source / ".git").resolve())

    def test_sparse_export_precedes_release_and_overrides_in_workers(self):
        header = "include/structs/mp.h"
        symbols = "config/mp_core/symbol_addrs_resolved.txt"
        self.write(header, "extern int counter;\n")
        self.write(symbols, "counter = 0x00123450;\n")
        self.write("src/boot_elf/100000.c", "int start(void) { return 9; }\n")
        self.exporter.write_text('''import sys
from pathlib import Path
assert sys.argv[1] == "--address-view"
out = Path(sys.argv[2])
for path, text in {
    "src/mp_core/100000.c": 'int func_00100000(void) { return 1; }\\nINCLUDE_ASM("x", func_00100010);\\n',
    "include/structs/mp.h": 'extern int D_00123450_00100000;\\n',
    "config/mp_core/symbol_addrs_resolved.txt": 'D_00123450 = 0x00123450;\\n',
}.items():
    (out / path).parent.mkdir(parents=True, exist_ok=True)
    (out / path).write_text(text)
''')
        cfg = json.loads(self.game.read_text())
        cfg.update(symbols=[symbols], groups=[], names={})
        args = SimpleNamespace(game=self.game, jobs=2)
        replacements = {"overrides": {"func_00100080": "int func_00100080(void) { return 2; }"},
                        "candidates": {"func_00100010": "void func_00100010(void) {}"},
                        "aliases": {}, "long_long_128": set()}
        us = release.Release({"units": {"src/mp_core/100000.c": {"func_00100000": "func_00100080"}}})
        with mock.patch.object(hostgen, "RELEASE", us), decomp_view.address_view(self.source, "rac3") as view:
            used, overridden = hostgen.prepare_sources(args, cfg, view, self.out, replacements)
            program = hostgen.new_program(cfg, view, view != self.source)
        self.assertEqual(used, {"func_00100010"})
        self.assertEqual(overridden, {"func_00100080"})
        self.assertTrue(program.address_view)
        self.assertEqual(program.symbols["D_00123450"], 0x00123450)
        self.assertIn("D_00123450_00100000", (self.out / header).read_text())
        self.assertIn("return 2;", (self.out / "src/mp_core/100000.c").read_text())
        self.assertIn("int start", (self.out / "src/boot_elf/100000.c").read_text())
        self.assertIn("int start", self.unit.read_text())
        self.assertFalse(view.exists())

    def test_digest_tracks_the_exporter_even_without_the_checkout_as_an_include(self):
        cfg = {"game": "rac3", "sources": ["src"], "includes": ["include"], "symbols": []}
        for rel in ("config/names.tsv", "config/file_names.tsv", "config/mp_core/divs_nops.txt", "tools/rename.py", "tools/symbols.py"):
            with self.subTest(path=rel):
                before = hostgen.inputs_digest(self.source, self.game, cfg, [])
                self.write(rel, "changed")
                self.assertNotEqual(hostgen.inputs_digest(self.source, self.game, cfg, []), before)


class InterfaceNames(unittest.TestCase):
    def interface(self, text):
        sig = Signature.of(ctype.parse(text))
        program = Program()
        function = Function("func_00100000", sig, None)
        program.functions[function.symbol] = function
        before = asmext.snapshot(program)
        function.unit = "<asm>"
        program.statics["a.c", "helper"] = Function("helper", sig, "a.c")
        return asmext.interface(program, before), before

    def test_the_port_and_the_later_disc_build_get_the_same_type_names(self):
        old, before = self.interface("int (OldFile *)")
        new, named_before = self.interface("int (FormatFile *)")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "asm_interface.json"
            asmext.write(path, asmext.with_type_names(old, new))
            self.assertEqual(asmext.read(path), old)
            self.assertEqual(asmext.read(path, named=True), new)
            self.assertFalse(asmext.stale(asmext.read(path), before))
            self.assertTrue(asmext.stale(asmext.read(path), named_before))
            self.assertFalse(asmext.stale(asmext.read(path, named=True), named_before))
            asmext.write(path, new)
            self.assertEqual(asmext.read(path, named=True), new)

    def test_a_structs_tag_is_a_type_name(self):
        old, _ = self.interface("int (struct Self_0052AA00 *)")
        new, _ = self.interface("int (struct SwingshotMoby *)")
        self.assertIn("named_functions", asmext.with_type_names(old, new))
        for text in ("int (union SwingshotMoby *)", "int (SwingshotMoby *)"):
            with self.subTest(text=text), self.assertRaises(ValueError):
                asmext.with_type_names(old, self.interface(text)[0])

    def test_only_type_names_can_change(self):
        old, _ = self.interface("int (OldFile *)")
        for text in ("int (FormatFile **)", "void (OldFile *)", "int (const OldFile *)", "int (char *)"):
            with self.subTest(text=text), self.assertRaises(ValueError):
                changed, _ = self.interface(text)
                asmext.with_type_names(old, changed)
