# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""RAC3 multiplayer's build inputs, checked without a disc or compiler.

    python3 -m unittest discover -s port/tools/hostgen -p test_rac3_mp_config.py

The map wrappers are C macros expanded with each region's generated address
tables. Check their exported names together, before a full game link is needed.
"""
from collections import Counter
import copy
from importlib import util
import json
from pathlib import Path
import re
import sys
import tempfile
import unittest
from unittest import mock

import asmc
import hostgen
import program

GAMES = Path(__file__).resolve().parents[2] / "game"
WRAPPERS = (("mp_maps", "MP_MAP"), ("mp_fixes", "MP_FIX"))


def map_exports(source: str, header: str, macro: str) -> list[str]:
    """Expand only the public function names defined by one map macro."""
    logical_lines = source.replace("\\\n", "")
    definition = re.search(r"^#define " + macro + r"\(([^)]*)\)([^\n]*)", logical_lines, re.MULTILINE)
    if definition is None:
        raise ValueError(f"no definition of {macro}")
    parameters = [part.strip() for part in definition[1].split(",")]
    fields = re.findall(r"\bmp_func_L##m##_##(\w+)\([^;{}]*\)\s*\{", definition[2])
    if not fields:
        raise ValueError(f"{macro} defines no map wrappers")
    exports = []
    for row in re.finditer(r"^" + macro + r"\(([^)]*)\)", header, re.MULTILINE):
        arguments = [part.strip() for part in row[1].split(",")]
        values = dict(zip(parameters, arguments, strict=True))
        exports.extend(f"mp_func_L{values['m']}_{values[field]}" for field in fields)
    if not exports:
        raise ValueError(f"no rows of {macro}")
    return exports



def defined_in_c(decomp: Path, folders: list[str]) -> set[str]:
    """The function names the C files under FOLDERS define (a name, parameters, then a body)."""
    out: set[str] = set()
    rx = re.compile(r"^[A-Za-z_][^;\n=]*?\b(func_\w+)\s*\([^;]*?\)\s*\{", re.M)
    for folder in folders:
        for f in (decomp / folder).rglob("*.c"):
            out |= set(rx.findall(f.read_text(errors="replace")))
    return out

class Rac3MultiplayerBuildConfig(unittest.TestCase):
    def test_protocol_password_error_keeps_its_wire_value_without_a_windows_name(self):
        # winsock2.h defines ERROR_WRONG_PASSWORD as 1323, but the server sends reason 9.
        source = (GAMES / "rac3-pal/host/mp_net.c").read_text(encoding="utf-8")
        block = re.search(r"enum\s*\{\s*(ERROR_PARTY_NOT_FOUND.*?)\};", source, re.DOTALL)
        names = [name.strip() for name in block[1].split(",") if name.strip()]
        self.assertEqual(names[9], "HUB_ERROR_WRONG_PASSWORD")
        self.assertNotIn("ERROR_WRONG_PASSWORD", names)

    def test_both_regions_load_their_multiplayer_configuration(self):
        # Loading resolves asm.wide relative to this file, not the PAL program's directory.
        self.addCleanup(program.set_name_prefix, program.NAME_PREFIX)
        for region in ("pal", "ntsc"):
            with self.subTest(region=region):
                config = hostgen.load_config(GAMES / f"rac3-{region}/mp/hostgen.json")
                self.assertEqual(config["prefix"], "mp_")
                asmc.parse_wide(config["asm"].get("wide"))

    def test_multiplayer_wraps_exist_without_the_disc(self):
        # Its wrappers must also exist in a disc-less build: from the assembly's signatures, or
        # from C ("sources": the executable's and level 39's, since rac3-decomp has them whole).
        self.addCleanup(program.set_name_prefix, program.NAME_PREFIX)
        with tempfile.TemporaryDirectory() as temp:
            for region in ("pal", "ntsc"):
                with self.subTest(region=region):
                    folder = GAMES / f"rac3-{region}/mp"
                    config = hostgen.load_config(folder / "hostgen.json")
                    compiled = program.Program()
                    compiled.wrap = hostgen.wrapped(folder, config)
                    compiled.ps2_float = set(config.get("ps2_float", []))
                    compiled.spilled_locals = config.get("spilled_locals", {})
                    hostgen.settle_signatures(compiled, config, Path(temp), {})
                    self.assertTrue(compiled.wrap)
                    missing = compiled.wrap - compiled.functions.keys()
                    if config.get("sources") and missing:
                        decomp = GAMES.parents[1] / config["source"]
                        if not (decomp / config["sources"][0]).is_dir():
                            self.skipTest(f"{config['source']} is not checked out: its C is not read")
                        missing -= defined_in_c(decomp, config["sources"])
                    self.assertEqual(sorted(missing), [])

    def test_map_macro_references_exist_without_the_disc(self):
        # HUD's TEX0 getter and VU0's grid relink are calls, not host replacements.
        self.addCleanup(program.set_name_prefix, program.NAME_PREFIX)
        with tempfile.TemporaryDirectory() as temp:
            for region in ("pal", "ntsc"):
                with self.subTest(region=region):
                    folder = GAMES / f"rac3-{region}/mp"
                    config = hostgen.load_config(folder / "hostgen.json")
                    compiled = program.Program()
                    compiled.ps2_float = set()
                    compiled.spilled_locals = {}
                    hostgen.settle_signatures(compiled, config, Path(temp), {})
                    references = set()
                    header = (folder.parent / "host/mp_maps.h").read_text(encoding="utf-8")
                    for row in re.finditer(r"^MP_MAP_(?:HUD|VU0)\(([^)]*)\)", header, re.MULTILINE):
                        fields = [part.strip() for part in row[1].split(",")]
                        references.add(f"func_L{fields[0]}_{fields[-1]}")
                    source = (GAMES / "rac3-pal/host/mp_fixes.c").read_text(encoding="utf-8").replace("\\\n", "")
                    definition = re.search(r"^#define MP_FIX\(([^)]*)\)", source, re.MULTILINE)
                    parameters = [part.strip() for part in definition[1].split(",")]
                    columns = [parameters.index(name)
                               for name in ("delete_moby", "delete_light", "gadget_equip")]
                    header = (folder.parent / "host/mp_fixes.h").read_text(encoding="utf-8")
                    for row in re.finditer(r"^MP_FIX\(([^)]*)\)", header, re.MULTILINE):
                        fields = [part.strip() for part in row[1].split(",")]
                        references.update(f"func_L{fields[0]}_{fields[column]}" for column in columns)
                    self.assertTrue(references)
                    self.assertEqual(sorted(references - compiled.functions.keys()), [])

    def test_map_wrappers_have_one_owner_in_both_regions(self):
        # NTSC-U compiles PAL's host C with its own generated address headers.
        for region, maps in (("pal", range(40, 54)), ("ntsc", range(40, 56))):
            with self.subTest(region=region):
                exports = []
                for stem, macro in WRAPPERS:
                    source = (GAMES / f"rac3-pal/host/{stem}.c").read_text()
                    header = (GAMES / f"rac3-{region}/host/{stem}.h").read_text()
                    names = map_exports(source, header, macro)
                    self.assertEqual({int(name.split("_")[2][1:]) for name in names}, set(maps))
                    exports.extend(names)
                duplicates = {name: count for name, count in Counter(exports).items() if count > 1}
                self.assertEqual(duplicates, {})


class MapReferenceRoots(unittest.TestCase):
    def setUp(self):
        spec = util.spec_from_file_location("rac3_mp_maps", GAMES / "rac3-pal/mp/maps.py")
        self.maps = util.module_from_spec(spec)
        self.enterContext(mock.patch("sys.path", [str(GAMES / "rac3-pal/mp"), *sys.path]))
        spec.loader.exec_module(self.maps)
        self.signatures = {f"func_L{level}_{place}": signature
                           for level in (40, 41) for place, signature in
                           (("00100000", "unsigned long long (int)"), ("00100010", "void (int, int)"),
                            ("00100020", "int (int)"))}
        rows = {name: {level: place for level in (40, 41)} for name, place in
                (("tex0", "00100000"), ("grid", "00100010"), ("delete", "00100020"))}
        for name, value in (
            ("MAPS", (40, 41)), ("CARRIED", []),
            ("CARRIED_UI", [("tex0", "", "", "ref"), ("cos", "", "", "ref")]),
            ("CARRIED_HUD", [("tex0", "", "", "ref")]),
            ("CARRIED_VU0", [("cos", "native"), ("grid", "")]),
            ("FIXED", [("delete", "", "", "ref")]),
            ("catalogue", lambda source: rows),
            ("map_signatures", lambda source, cfg: self.signatures),
        ):
            self.enterContext(mock.patch.object(self.maps, name, value))

    def test_references_are_typed_roots_but_host_replacements_are_not(self):
        config = {"roots": ["entry"], "asm": {"copy_signatures": {}}}
        self.maps.refresh_references(config, Path("unused"))
        self.assertEqual(config["roots"], ["entry", *self.signatures])
        self.assertEqual(config["asm"]["copy_signatures"], self.signatures)
        self.maps.refresh_references(config, Path("unused"))
        self.assertEqual(config["roots"], ["entry", *self.signatures])

    def test_an_unverified_reference_does_not_change_the_config(self):
        self.signatures.clear()
        config = {"roots": ["entry"], "asm": {"copy_signatures": {}}}
        with self.assertRaisesRegex(SystemExit, "need verified signatures"):
            self.maps.refresh_references(config, Path("unused"))
        self.assertEqual(config, {"roots": ["entry"], "asm": {"copy_signatures": {}}})


class MapSignaturesFollowTheCatalogue(unittest.TestCase):
    """hostgen.json's signatures for the maps' copies are the ones mp/maps.py writes from the
    catalogue at the decomp's pin. A pin that files a map's copy under another row, as rac3-decomp's
    tiny functions were refiled by their call sites, otherwise leaves the copy typed as the row it
    no longer is, and hostgen takes such a signature as verified."""

    DECOMP = GAMES.parents[1] / "games/rac3/decomp"

    def test_copy_signatures_are_what_maps_py_writes(self):
        if not (self.DECOMP / "config/levels/functions.tsv").is_file():
            self.skipTest("rac3-decomp is not checked out")
        spec = util.spec_from_file_location("rac3_mp_maps", GAMES / "rac3-pal/mp/maps.py")
        maps = util.module_from_spec(spec)
        with mock.patch("sys.path", [str(GAMES / "rac3-pal/mp"), *sys.path]):
            spec.loader.exec_module(maps)
        committed = json.loads((GAMES / "rac3-pal/mp/hostgen.json").read_text(encoding="utf-8"))
        written = copy.deepcopy(committed)
        try:
            maps.write_signatures(self.DECOMP, written)
        except SystemExit as error:  # a reference with no signature: level 39's needs one in "asm"
            self.fail(str(error))
        for key in ("signatures", "copy_signatures"):
            with self.subTest(key=key):
                old, new = committed["asm"][key], written["asm"][key]
                stale = sorted(name for name in old.keys() | new.keys() if old.get(name) != new.get(name))
                self.assertEqual(stale, [], f"{len(stale)} entries differ: run port/game/rac3-pal/mp/maps.py, "
                                            "then release_carry_rac3.py (port/game/rac3-ntsc/README.md)")


class FoldedRowsTypeNoMapCopy(unittest.TestCase):
    """A small routine whose fingerprint other rows share is one row however its copies differ (a
    wrapper of one jal, whatever it calls): its signature is not its map copies'."""

    DECOMP = MapSignaturesFollowTheCatalogue.DECOMP

    def setUp(self):
        spec = util.spec_from_file_location("rac3_mp_maps", GAMES / "rac3-pal/mp/maps.py")
        self.maps = util.module_from_spec(spec)
        with mock.patch("sys.path", [str(GAMES / "rac3-pal/mp"), *sys.path]):
            spec.loader.exec_module(self.maps)

    def test_small_rows_sharing_a_fingerprint_are_folded(self):
        with tempfile.TemporaryDirectory() as tmp:
            table = Path(tmp) / "config/levels/functions.tsv"
            table.parent.mkdir(parents=True)
            table.write_text("# name\tkind\tsize\tfingerprint\t-\tcopies\tplaces\n"
                             "func_A\tshared\t28\taaaa\t0\t2\t01:00100000,40:00200000\n"
                             "func_B\tshared\t28\taaaa\t0\t2\t01:00100100,40:00200100\n"
                             "func_C\tshared\t28\tcccc\t0\t2\t01:00100200,40:00200200\n"
                             "func_D\tshared\t200\tdddd\t0\t2\t01:00100300,40:00200300\n"
                             "func_E\tshared\t200\tdddd\t0\t2\t01:00100400,40:00200400\n")
            self.assertEqual(self.maps.folded_rows(Path(tmp)), {"func_A", "func_B"})

    def test_a_folded_rows_map_copies_take_no_signature(self):
        if not (self.DECOMP / "config/levels/functions.tsv").is_file():
            self.skipTest("rac3-decomp is not checked out")
        # Veldin's copy calls func_L01_0047E4B8 (void); the maps' call func_L39_00584568's (float).
        self.assertIn("func_L01_0047E548", self.maps.folded_rows(self.DECOMP))
        _, by_name = self.maps.all_places(self.DECOMP)
        copies = {f"func_L{m}_{place}" for m, place in by_name["func_L01_0047E548"].items() if m in self.maps.MAPS}
        self.assertEqual(len(copies), 14)
        config = json.loads((GAMES / "rac3-pal/mp/hostgen.json").read_text(encoding="utf-8"))
        self.assertEqual(sorted(copies & set(self.maps.map_signatures(self.DECOMP, config))), [])
        self.assertEqual(sorted(copies & set(config["asm"]["copy_signatures"])), [])


class MapExports(unittest.TestCase):
    SOURCE = (
        "#define MP_FIX(m, coll, delete_moby) \\\n"
        "    int mp_func_L##m##_##coll##__game(int a0); \\\n"
        "    int mp_func_L##m##_##coll(int a0) { \\\n"
        "        return call(mp_func_L##m##_##coll##__game, mp_func_L##m##_##delete_moby); \\\n"
        "    }\n"
    )

    def test_only_definitions_are_exports(self):
        self.assertEqual(map_exports(self.SOURCE, "MP_FIX(48, 004429B8, 0046C1D0)\n", "MP_FIX"),
                         ["mp_func_L48_004429B8"])

    def test_stale_generated_macro_arguments_are_rejected(self):
        for row in ("MP_FIX(48, 004429B8)", "MP_FIX(48, 004429B8, 0046C1D0, 0050C348)"):
            with self.subTest(row=row), self.assertRaises(ValueError):
                map_exports(self.SOURCE, row, "MP_FIX")

    def test_missing_macro_or_rows_are_rejected(self):
        for source, header in (("", "MP_FIX(48, 004429B8, 0046C1D0)"), (self.SOURCE, "")):
            with self.subTest(source=source, header=header), self.assertRaises(ValueError):
                map_exports(source, header, "MP_FIX")


if __name__ == "__main__":
    unittest.main()
