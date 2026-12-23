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
import os
from pathlib import Path
import re
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

import asmc
import hostgen
import program
from rac3_level_pairs import catalogue
from rac3_source import address_view

GAMES = Path(__file__).resolve().parents[2] / "game"
WRAPPERS = (("mp_maps", "MP_MAP"), ("mp_fixes", "MP_FIX"))
DECOMP = Path(os.environ.get("OPENRAC_RAC3_PAL_SOURCE", GAMES.parents[1] / "games/rac3/decomp"))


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
        if parameters[-1] == "...":
            # MP_FIX expands DROID_WRAP only on maps with Shock Droids.
            has_droid = int(arguments[0]) not in range(46, 50)
            arguments_expected = len(parameters) - int(not has_droid)
            if len(arguments) != arguments_expected:
                raise ValueError(f"wrong {macro} arity on map {arguments[0]}")
            if has_droid:
                exports.append(f"mp_func_L{arguments[0]}_{arguments[-1]}")
            arguments = arguments[:len(parameters) - 1]
            values = dict(zip(parameters[:-1], arguments, strict=True))
        else:
            values = dict(zip(parameters, arguments, strict=True))
        exports.extend(f"mp_func_L{values['m']}_{values[field]}" for field in fields)
    if not exports:
        raise ValueError(f"no rows of {macro}")
    return exports


class Rac3WideSites(unittest.TestCase):
    """Keep both the producer and consumer in every affected overlay."""

    @classmethod
    def setUpClass(cls):
        folder = GAMES / "rac3-pal/mp"
        spec = util.spec_from_file_location("rac3_wide", folder / "wide.py")
        cls.checker = util.module_from_spec(spec)
        spec.loader.exec_module(cls.checker)
        cls.table = json.loads((folder / "wide.json").read_text())
        cls.sites = cls.table["sites"]

    def test_match_host_and_reject_missing_shared_copy(self):
        self.assertEqual(self.checker.problems(), [])
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "functions.tsv"
            path.write_text("test\tshared\t12\t0\t0\t2\t39:00001000,40:00002000\n")
            sites = {"39": {"00001004": "bound"}, "40": {"00002004": "bound"}}
            self.assertEqual(self.checker.shared_sites(sites, path), [])
            sites["40"].clear()
            errors = self.checker.shared_sites(sites, path)
            self.assertEqual(len(errors), 1)
            self.assertIn("test+0x4", errors[0])

    def test_leave_profile_and_release_pairings(self):
        core = self.sites["core"]
        self.assertEqual(core["0019908C"], "bound")
        self.assertEqual(core["00199094"], "span")
        self.assertEqual(core["00199098"], "ea NET_PLAYERS")
        self.assertEqual(core["0019A248"], "ea PLY_MODE")
        for pc in ("0019A26C", "0019A274", "0019A27C"):
            self.assertTrue(core[pc].startswith("rowptr "))
        self.assertEqual(core["0019CA80"], "ea GS_CLIENT")
        self.assertEqual(core["0019CA90"], "ea GS_TEAM")
        lobby = self.sites["39"]
        self.assertEqual(lobby["006C18CC"], "ea GS_STATE")
        # func_L39_006C30A0 scans staging rows, then scans the eight physical pads.
        # Only the outer bound grows. Both Ready and the picker pass high-slot strings.
        self.assertEqual(lobby["006C3630"], "bound")
        self.assertNotIn("006C3494", lobby)
        for pc in ("006C33B4", "006C3530", "006C3584", "006C35FC", "006C3A7C"):
            self.assertEqual(lobby[pc], "arg GS_NAME r6; arg GS_CLAN r10")
        self.assertEqual(lobby["006C36F8"], "ea GS_VALUE_A")
        self.assertEqual(lobby["006A85E4"], "arg WINNER_NAME r5")
        self.assertEqual(list(lobby.values()).count("ea RELEASE_TARGET"), 4)
        self.assertEqual(list(lobby.values()).count("arg RELEASE_REPLY r9"), 4)

    def test_every_overlay_keeps_the_correct_arrays(self):
        self.assertFalse(any(t.startswith("MREC_") for t in self.table["tables"]))
        # A game moby, a spawn point and a weapon option do not gain entries per hero.
        self.assertNotIn("00671BF8", self.sites["39"])
        self.assertNotIn("004229BC", self.sites["40"])
        parsed = asmc.parse_wide(self.table)["sites"]
        for level in range(39, 54):
            with self.subTest(level=level):
                counts = Counter(
                    self.table["tables"][op["table"]]
                    for (home, _), ops in parsed.items() if home == level
                    for op in ops if "table" in op
                )
                for key in ("OWNER_NEXT", "EVENT_LOCAL", "EVENT_SENDER", "EVENT_RECEIVE",
                            "EVENT_DISPATCH", "DEPARTURE_COUNT", "HUD_GROUPS", "HUD_MEMBERS"):
                    self.assertEqual(counts[key], 1, key)
                self.assertEqual(counts["SYNC_START"], int(level != 39))
                self.assertEqual(counts["PRESENCE_START"], 1 + int(level != 39))
                push = level in (40, 41, 44, 47, 49, 50, 51)
                for key in ("PUSH_CREATE", "PUSH_VARS", "PUSH_BANK", "PUSH_INDEX"):
                    self.assertEqual(counts[key], int(push), key)
                siege = level in (40, 41, 42, 43, 44, 45, 50, 51, 52, 53)
                self.assertEqual(counts["DAMAGE_CLEAR"], 2 * siege)
                self.assertEqual(counts["DAMAGE_MERGE"], 2 * siege)
                self.assertEqual(counts["DAMAGE_WRITE"], 6 * siege)
                self.assertEqual(counts["DAMAGE_APPLY"], 4 * siege)

    def test_only_the_sender_widens_the_damage_copy(self):
        # The guest receiver always reads the original eight-byte stack buffer.
        for level, rows in self.sites.items():
            for pc, op in rows.items():
                if op in ("arg DAMAGE_APPLY r4", "arg DAMAGE_MERGE r4", "arg DAMAGE_WRITE r5"):
                    with self.subTest(level=level, pc=pc):
                        delay = f"{int(pc, 16) + 4:08X}"
                        self.assertEqual(rows.get(delay) == "bound", "WRITE" in op)


def definitions_in_c(decomp: Path, folders: list[str]) -> dict[str, tuple[str, str]]:
    """Return type and parameters of definitions, excluding forward declarations."""
    out = {}
    rx = re.compile(r"^([A-Za-z_][^;\n=]*?)\b(func_\w+)\s*\(([^;]*?)\)\s*\{", re.M)
    with address_view(decomp) as files:
        for folder in folders:
            for f in (decomp / folder).rglob("*.c"):
                path = files.get(f.relative_to(decomp).as_posix(), f)
                for result, name, params in rx.findall(path.read_text(errors="replace")):
                    out[name] = result.strip(), params
    return out


class Rac3MultiplayerBuildConfig(unittest.TestCase):
    def test_protocol_password_error_keeps_its_wire_value_without_a_windows_name(self):
        # winsock2.h defines ERROR_WRONG_PASSWORD as 1323, but the server sends reason 9.
        source = (GAMES / "rac3-pal/host/mp_protocol.h").read_text(encoding="utf-8")
        block = re.search(r"enum rac3_mp_error\s*\{\s*(ERROR_PARTY_NOT_FOUND.*?)\};", source, re.DOTALL)
        names = [name.strip() for name in block[1].split(",") if name.strip()]
        self.assertEqual(names[9], "HUB_ERROR_WRONG_PASSWORD")
        self.assertNotIn("ERROR_WRONG_PASSWORD", names)
        self.assertEqual(names[14:17], ["ERROR_MATCH_STARTED", "ERROR_INCOMPATIBLE", "ERROR_ALREADY_PLAYING"])

    def test_both_regions_load_their_multiplayer_configuration(self):
        # Loading resolves asm.wide relative to this file, not the PAL program's directory.
        self.addCleanup(program.set_name_prefix, program.NAME_PREFIX)
        for region in ("pal", "ntsc"):
            with self.subTest(region=region):
                config = hostgen.load_config(GAMES / f"rac3-{region}/mp/hostgen.json")
                self.assertEqual(config["prefix"], "mp_")
                asmc.parse_wide(config["asm"].get("wide"))

    def test_the_multiplayer_pairs_addresses_as_its_story_does(self):
        # The maps' code keeps a lui's half in a saved register and completes a copy of it after a
        # move (PAL func_L39_005C5428: `lui $s2, %hi(func_005CDFD8)`, `daddu $t0, $s2, $zero`,
        # `addiu $t0, $t0, %lo(...)`). Without asm.pair_through_moves the address stayed level 39's
        # in every map, and level 40 called 0x005CDFD8 and 0x005C46D0, where it has no code.
        for region in ("pal", "ntsc"):
            with self.subTest(region=region):
                story = json.loads((GAMES / f"rac3-{region}/hostgen.json").read_text())["asm"]
                mp = json.loads((GAMES / f"rac3-{region}/mp/hostgen.json").read_text())["asm"]
                for key in ("pair_through_moves", "follow_saved_registers"):
                    self.assertEqual(mp.get(key), story.get(key), key)

    def test_the_multiplayer_reads_only_its_own_levels_c(self):
        # rac3-decomp names the engine code the multiplayer maps share with the story after level 1.
        # That C is written with the story's addresses: bound at the menus' places, it wrote level
        # 1's globals (0x001DFD00) into the multiplayer core's data, and PAL's menus crashed (#1408).
        # A program that reads the levels' C names the levels it loads ("place_levels"), and none of
        # its tables names another level's function.
        other = re.compile(r"(?:func|FUN)_L(\d\d)_|levels/(?:shared/L)?(\d\d)_")
        for region in ("pal", "ntsc"):
            with self.subTest(region=region):
                config = hostgen.load_config(GAMES / f"rac3-{region}/mp/hostgen.json")
                if not any("levels" in s for s in config["sources"]):
                    self.assertIsNone(config.get("places"))
                    continue
                levels = config["asm"]["retail"]["levels"]
                self.assertEqual(config.get("place_levels"), levels)
                # Its $gp slots (D_XXXXXXXX_sda) are at its own $gp, not the story's.
                story = hostgen.load_config(GAMES / f"rac3-{region}/hostgen.json")
                self.assertEqual(config["sda"], {"story_gp": story["asm"]["gp"], "gp": config["asm"]["gp"]})
                # Its levels' copies of front-end functions keep the levels' names, as the story's do:
                # named func_0038E7E8 at level 39's 0x00592238, the menus' C called that copy and not
                # the FontPrintMenus row there, and the menus drew nothing.
                self.assertEqual(config.get("place_kinds_as_levels"), story["place_kinds_as_levels"])
                names = [*config["skip"], *config.get("from_assembly", []), *config.get("roots", []),
                         *config.get("more_places", {}), *config["asm"].get("signatures", {})]
                stray = [n for n in names for m in [other.search(n)]
                         if m and int(m.group(1) or m.group(2)) not in levels]
                self.assertEqual(stray, [])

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
                        if not (DECOMP / config["sources"][0]).is_dir():
                            self.skipTest(f"{config['source']} is not checked out: its C is not read")
                        missing -= definitions_in_c(DECOMP, config["sources"]).keys()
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
                               for name in ("delete_light", "gadget_equip", "profile_reset", "in_session",
                                            "find_unit", "find_class", "release_node")]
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


class TranslatedContracts(unittest.TestCase):
    """Check the inputs to asmc and the disc-generated interface used by packaged games."""

    @classmethod
    def setUpClass(cls):
        cls.configs = {}
        cls.functions = {}
        for region in ("pal", "ntsc"):
            folder = GAMES / f"rac3-{region}/mp"
            cls.configs[region] = json.loads((folder / "hostgen.json").read_text())
            cls.functions[region] = json.loads((folder / "asm_interface.json").read_text())["functions"]
        cls.pal_c = definitions_in_c(DECOMP, cls.configs["pal"]["sources"])
        if cls.pal_c:
            game = GAMES / "rac3-pal/mp/hostgen.json"
            cls.pal = program.Program()
            hostgen.configure_program(cls.pal, SimpleNamespace(game=game), hostgen.load_config(game), DECOMP)

    def test_named_map_hooks_retain_their_own_entry_and_original(self):
        if not self.pal_c:
            self.skipTest("rac3-decomp is not checked out")
        by_place = {place: owner for owner, places in self.pal.places.items() for place in places}
        for name in self.pal.wrap | self.pal.host:
            if not name.startswith("func_L"):
                continue
            _, level, address = name.split("_")
            self.assertEqual(by_place[int(level[1:]), int(address, 16)], name)
            if name in self.pal.wrap and level != "L39":
                self.assertTrue(self.functions["pal"][name]["asm"], name)

    def test_matched_c_keeps_the_wide_room_instructions(self):
        if not self.pal_c:
            self.skipTest("rac3-decomp is not checked out")
        # Cover the core, staging and a loader which also runs on the maps.
        wide = self.pal.wide_functions
        self.assertTrue({"func_001998C0", "func_L39_006C30A0", "func_L39_005A12B8"} <= wide)
        for name in wide:
            self.assertTrue(self.functions["pal"][name]["asm"], name)

    def test_shared_callers_reach_the_running_maps_wrappers(self):
        if not self.pal_c:
            self.skipTest("rac3-decomp is not checked out")
        unit = "src/levels/shared/L01_003068B8.c"
        for name in ("func_0038AF30_003FF9F0", "func_L01_0040E548_00367080"):
            # place_levels names each such function after its first multiplayer place
            # (kind_renames: func_0038AF30 is func_L39_0058B2C8 here), the name its split copies
            # are under.
            bare = name.rsplit("_", 1)[0]
            found = self.pal.level_copy_named(unit, name)
            self.assertEqual(found, self.pal.kind_renames.get(bare, bare))
            self.assertIn(found, self.pal.splits)
        self.assertIsNone(self.pal.level_copy_named(unit, "func_0038AF30_extra"))
        # func_L39_00588CE0 draws the reticle in each local view. Its direct C call
        # must select the map's wrapper, including the split-screen copies.
        rows = catalogue(DECOMP / self.configs["pal"]["places"])
        parent = "func_L39_0057C4D8"
        for level in self.configs["pal"]["level_copies"]["levels"]:
            name = f"func_L{level}_{rows[parent][1][level]:08X}"
            self.assertIn(name, self.pal.wrap)
            self.assertEqual(self.pal.split_parent[name], parent)

    def check_signature(self, region, name, result, *params):
        with self.subTest(region=region, name=name):
            asm = self.configs[region]["asm"]
            if name in asm.get("c_signatures", {}):
                # The secondary release needs a register signature. Check the primary's
                # actual C as well, including pointer arguments and the $f0 result.
                self.assertEqual(asm["c_signatures"][name], f"{result} ({', '.join(params)})")
                if not self.pal_c:
                    self.skipTest("rac3-decomp is not checked out")
                self.assertNotIn(name, self.configs[region]["from_assembly"])
                ret, args = self.pal_c[name]

                def register_type(decl):
                    if "*" in decl:
                        return "int"
                    return {"s32": "int", "f32": "float"}.get(decl.split()[0], decl.split()[0])

                self.assertEqual(register_type(ret), result)
                self.assertEqual(tuple(register_type(p) for p in args.split(",")), params)
                return
            table = asm["copy_signatures"] if name.startswith(("func_L4", "func_L5")) else asm["signatures"]
            self.assertEqual(table[name], f"{result} ({', '.join(params)})")
            if region == "pal" and name not in self.functions[region] and self.pal_c:
                # A map can call level 39's C at the map's own address. Check both the
                # mapping and the actual body in that case.
                _, level, address = name.split("_")
                place = int(level[1:]), int(address, 16)
                owner, = [key for key, places in self.pal.places.items() if place in places]
                self.assertIn(owner, asm["c_signatures"])
                self.check_signature(region, owner, result, *params)
                return
            function = self.functions[region][name]
            self.assertTrue(function["asm"])
            self.assertEqual(function["sig"]["f"]["b"], result)
            self.assertEqual(tuple(p["b"] for p in function["sig"]["ps"]), params)

    def test_account_and_lobby_fields_reach_the_translated_bodies(self):
        # func_001974E0 forwards the account. The constructors store the remaining
        # arguments in their requests, including a4 and a5 in func_L39_006DB450.
        for region, names in (
            ("pal", ("001974E0", "L39_006D2030", "L39_006D6750", "L39_006D6CF8", "L39_006DB450")),
            ("ntsc", ("001975D0", "L39_006CF8A8", "L39_006D3FC0", "L39_006D4568", "L39_006D88F8")),
        ):
            for name, arity in zip(names, (1, 4, 4, 4, 6)):
                self.check_signature(region, f"func_{name}", "int", *(("int",) * arity))

    def test_heading_and_steering_return_in_f0_in_every_overlay(self):
        for region, folder, heading, steering in (
            ("pal", "config", "006326C8", "00558508"),
            ("ntsc", "config/us", "0062FE80", "00557A90"),
        ):
            path = DECOMP / folder / "levels/functions.tsv"
            if not path.is_file():
                self.skipTest("rac3-decomp is not checked out")
            rows = catalogue(path)
            for address, params in ((heading, ("int",)), (steering, ("int", "int", "float"))):
                places = rows[f"func_L39_{address}"][1]
                self.assertEqual(set(places), set(self.configs[region]["asm"]["discover_levels"]))
                for level, place in places.items():
                    self.check_signature(region, f"func_L{level}_{place:08X}", "float", *params)

    def test_ps2_float_has_68_distinct_functions_per_overlay(self):
        for region, end in (("pal", 54), ("ntsc", 56)):
            selected = self.configs[region]["ps2_float"]
            self.assertEqual(Counter(name.split("_")[1] for name in set(selected)),
                             {f"L{level}": 68 for level in range(39, end)})
            self.assertEqual(len(selected), len(set(selected)))
            # The menu has unused library code. The maps have catalogue extents
            # and every selected map function should be in the translation.
            maps = {name for name in selected if not name.startswith("func_L39_")}
            bodies = self.functions[region].keys()
            if self.configs[region]["sources"]:
                if not self.pal_c:
                    self.skipTest("rac3-decomp is not checked out")
                bodies = bodies | (self.pal_c.keys() - set(self.configs[region]["from_assembly"]))
            self.assertFalse(maps - bodies)

    def test_ps2_float_follows_the_catalogue_and_reviewed_twins(self):
        if not (DECOMP / "config/us/map.tsv").is_file():
            self.skipTest("rac3-decomp is not checked out")
        pal = catalogue(DECOMP / "config/levels/functions.tsv")
        us = catalogue(DECOMP / "config/us/levels/functions.tsv")
        menu = set(self.configs["pal"]["ps2_float"])
        rows = {name for name, (_, places) in pal.items()
                if 39 in places and f"func_L39_{places[39]:08X}" in menu}
        self.assertEqual(len(rows), 68)
        pairs = {}
        for line in (DECOMP / "config/us/map.tsv").read_text().splitlines():
            cols = line.split("\t")
            if len(cols) >= 3 and cols[1] in ("frontbin", "levels") and cols[2] != "-":
                pairs[cols[0]] = cols[2]
        hand = json.loads((GAMES / "rac3-ntsc/release/release.json").read_text())
        for name in rows - pairs.keys():
            pairs[name] = hand["twins"][name]["is"]
        # Every map, including 54 and 55, needs its own copy of each selected row.
        for region, table, names in (("pal", pal, rows), ("ntsc", us, [pairs[name] for name in rows])):
            expected = {f"func_L{level}_{place:08X}" for name in names
                        for level, place in table[name][1].items() if level >= 39}
            self.assertSetEqual(set(self.configs[region]["ps2_float"]), expected)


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
            ("CARRIED_VU0", [("cos", "native"), ("grid", "")]), ("CARRIED_CLASSES", []),
            ("CARRIED_DRAW", []), ("CARRIED_LISTS", []),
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

    def test_copy_signatures_are_what_maps_py_writes(self):
        if not (DECOMP / "config/levels/functions.tsv").is_file():
            self.skipTest("rac3-decomp is not checked out")
        spec = util.spec_from_file_location("rac3_mp_maps", GAMES / "rac3-pal/mp/maps.py")
        maps = util.module_from_spec(spec)
        with mock.patch("sys.path", [str(GAMES / "rac3-pal/mp"), *sys.path]):
            spec.loader.exec_module(maps)
        committed = json.loads((GAMES / "rac3-pal/mp/hostgen.json").read_text(encoding="utf-8"))
        written = copy.deepcopy(committed)
        try:
            maps.write_signatures(DECOMP, written)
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
        if not (DECOMP / "config/levels/functions.tsv").is_file():
            self.skipTest("rac3-decomp is not checked out")
        # Veldin's copy calls func_L01_0047E4B8 (void); the maps' call func_L39_00584568's (float).
        self.assertIn("func_L01_0047E548", self.maps.folded_rows(DECOMP))
        _, by_name = self.maps.all_places(DECOMP)
        copies = {f"func_L{m}_{place}" for m, place in by_name["func_L01_0047E548"].items() if m in self.maps.MAPS}
        self.assertEqual(len(copies), 14)
        config = json.loads((GAMES / "rac3-pal/mp/hostgen.json").read_text(encoding="utf-8"))
        self.assertEqual(sorted(copies & set(self.maps.map_signatures(DECOMP, config))), [])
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
