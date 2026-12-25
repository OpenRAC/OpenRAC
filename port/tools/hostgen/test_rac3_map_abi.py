#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Checks the generated map wrapper contract without reading disc data.

Run with python -m unittest discover -s port/tools/hostgen -p test_rac3_map_abi.py.
The layout's four-int host ABI must survive alongside the collision wrapper when tables merge.
"""
from collections import Counter
import importlib.util
import json
from pathlib import Path
import re
import unittest

GAME = Path(__file__).resolve().parents[2] / "game"
SPEC = importlib.util.spec_from_file_location("rac3_maps", GAME / "rac3-pal/mp/maps.py")
MAPS = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MAPS)


# Bakisi Isles, Hoven Gorge, Outpost X12, Korgon Outpost, Blackwater City and Docks, and the
# split-screen copies (NTSC-U's 55 is Blackwater City's).
WATER_MAPS = {40, 41, 42, 43, 45, 47, 50, 51, 52, 53, 55}


def translated(root):
    """What a version's multiplayer program tells of its functions: its interface's records and the
    names its disc part takes from the host, or its configuration's signatures and None once every
    function that runs has C (nothing of it is in the part)."""
    exports = root / "mp/asm_part_exports.def"
    if exports.is_file():
        functions = json.loads((root / "mp/asm_interface.json").read_text())["functions"]
        return functions, set(exports.read_text().split())
    asm = json.loads((root / "mp/hostgen.json").read_text())["asm"]
    return asm["signatures"] | asm.get("copy_signatures", {}), None


class MapAbi(unittest.TestCase):
    def check(self, functions, name, result, params):
        """`name` returns `result` and takes `params`, in an interface's record or a signature."""
        sig = functions[name]
        if isinstance(sig, str):
            self.assertEqual(sig, f"{result} ({', '.join(params)})")
            return
        self.assertEqual(sig["sig"]["f"]["b"], result)
        self.assertEqual([p["b"] for p in sig["sig"]["ps"]], params)

    def test_all_maps_carry_the_same_host_replacements_and_wraps(self):
        """The split-screen maps, including NTSC-U 54 and 55, need the full set, once each."""
        reference = None
        for version, end in (("rac3-pal", 54), ("rac3-ntsc", 56)):
            rows = (GAME / version / "mp/libraries.tsv").read_text().splitlines()
            for level in range(40, end):
                with self.subTest(version=version, level=level):
                    names = [line.split("\t") for line in rows if line.startswith(f"func_L{level}_")]
                    contracts = [(cols[1], cols[2].removesuffix(str(level)), cols[3], *cols[5:])
                                 for cols in names]
                    self.assertEqual(len({cols[0] for cols in names}), len(names))
                    # Only PAL replaces the live HUD. Four maps have no Shock Droid.
                    hud = ("hud", "rac3LiveScoresMap", "host", "int (int, int)")
                    droid = ("gameplay", "rac3DroidMotionMap", "wrap")
                    self.assertEqual(contracts.count(hud), int(version == "rac3-pal"))
                    self.assertEqual(contracts.count(droid), int(level not in range(46, 50)))
                    # Only PAL runs the moby classes of other maps (host/mp_foreign_class.c).
                    classes = ("moby", "rac3ClassSizesMap", "wrap", "int (int, int, int)")
                    self.assertEqual(contracts.count(classes), int(version == "rac3-pal"))
                    # Only the maps with open water draw its plane.
                    water = ("render", "rac3WaterPlaneDrawMap", "host", "void (int)")
                    self.assertEqual(contracts.count(water), int(level in WATER_MAPS))
                    contracts = [row for row in contracts if row not in (hud, droid, classes, water)]
                    if reference is None:
                        self.assertEqual(Counter(row[2] for row in contracts), {"host": 38, "wrap": 73})
                        reference = contracts
                    self.assertCountEqual(contracts, reference)

    def test_team_ping_view_uses_the_retail_reticle_abi(self):
        """Every map must reach the local view wrapper, including the extra split copies."""
        for version in ("rac3-pal", "rac3-ntsc"):
            root = GAME / version
            functions, exports = translated(root)
            wraps = {cols[0] for line in (root / "mp/libraries.tsv").read_text().splitlines()
                     if len(cols := line.split("\t")) >= 4 and cols[3] == "wrap"}
            rows = re.findall(r"^MP_MAP_UI\((\d+), (.*)\)$",
                              (root / "host/mp_maps.h").read_text(), re.M)
            self.assertEqual(len(rows), 14 if version == "rac3-pal" else 16)
            for level, addresses in rows:
                with self.subTest(version=version, level=level):
                    view, icon, font = [f"func_L{level}_{a}" for a in addresses.split(", ")[:3]]
                    self.assertIn(view, wraps)
                    # PAL's func_L39_00588CE0 is shared C. It calls the map's reticle
                    # through the level table. Only NTSC-U calls it from the disc library.
                    if version == "rac3-ntsc" and exports is not None:
                        self.assertIn("mp_" + view, exports)
                    if exports is not None:
                        self.assertTrue(functions[view]["asm"])
                        self.assertFalse(functions[view]["new"])
                    for name, result, params in ((view, "void", ["int"]),
                                                 (icon, "void", ["int", "float", "float"]),
                                                 (font, "int", ["int"])):
                        self.check(functions, name, result, params)

    def test_map_speed_switch_is_wrapped_in_packaged_games(self):
        """The disc-built loader calls the host wrapper, which calls the map's own original."""
        for version, end in (("rac3-pal", 54), ("rac3-ntsc", 56)):
            root = GAME / version / "mp"
            functions, exports = translated(GAME / version)
            names = {cols[2]: cols[0] for row in (root / "libraries.tsv").read_text().splitlines()
                     if row.startswith("func_L") and (cols := row.split("\t"))[1] == "timing"}
            for level in range(40, end):
                with self.subTest(version=version, level=level):
                    name = names[f"rac3MpLevelSixtyHzMap{level}"]
                    if exports is not None:
                        self.assertIn("mp_" + name, exports)
                        self.assertFalse(functions[name]["new"])
                    self.check(functions, name, "void", ["int"])

    def test_layout_and_collision_keep_their_own_macro_slots(self):
        """Both PAL and carried NTSC macro rows have the generator's arity and library order."""
        for version in ("rac3-pal", "rac3-ntsc"):
            with self.subTest(version=version):
                root = GAME / version
                library = {
                    cols[0]: cols for line in (root / "mp/libraries.tsv").read_text().splitlines()
                    if line and not line.startswith("#") and len(cols := line.split("\t")) >= 6
                }
                rows = re.findall(r"^MP_MAP\((\d+), (.*)\)$",
                                  (root / "host/mp_maps.h").read_text(), re.M)
                expected = range(40, 54 if version == "rac3-pal" else 56)
                self.assertEqual({int(level) for level, _ in rows}, set(expected))
                for level, addresses in rows:
                    places = addresses.split(", ")
                    self.assertEqual(len(places), len(MAPS.CARRIED))
                    for place, (_, _, name, mode, _, signature) in zip(places, MAPS.CARRIED):
                        row = library[f"func_L{level}_{place}"]
                        self.assertEqual(row[2:4], [name + level, mode])
                        self.assertEqual(row[5], signature)

    def test_layout_wrappers_and_translated_callees_take_four_ints(self):
        """The library row and translated original agree on the draft's four-int layout ABI."""
        signature = "void (int, int, int, int)"
        carried = next(row for row in MAPS.CARRIED if row[2] == "rac3ViewLayoutMap")
        self.assertEqual(carried[3], "wrap")
        self.assertEqual(carried[5], signature)
        for version in ("rac3-pal", "rac3-ntsc"):
            root = GAME / version
            cfg = json.loads((root / "mp/hostgen.json").read_text())["asm"]
            signatures = cfg["signatures"] | cfg.get("copy_signatures", {})
            for line in (root / "mp/libraries.tsv").read_text().splitlines():
                cols = line.split("\t")
                if len(cols) < 6 or not re.fullmatch(r"rac3ViewLayoutMap\d+", cols[2]):
                    continue
                with self.subTest(version=version, function=cols[0]):
                    self.assertEqual(cols[5], signature)
                    self.assertEqual(signatures[cols[0]], signature)


if __name__ == "__main__":
    unittest.main()
