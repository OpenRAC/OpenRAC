# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Check the map programs and the initial moby order used by multiplayer on both discs.

Run with python3 -m unittest discover -s port/trespasser/tests -p test_rac3_mp_discs.py.
Set OPENRAC_RAC3_PAL_SOURCE to the decompilation, or the two OPENRAC_RAC3_*_RETAIL_IMAGE
variables to the ISO paths for the disc checks.
"""
import json
import os
from pathlib import Path
import struct
import unittest

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.match.rac3_level_pairs import catalogue
from translator.disc import retail
from test_rac3_mp_config import definitions_in_c

GAMES = Path(__file__).resolve().parents[2] / "game"
SOURCE = Path(os.environ.get("OPENRAC_RAC3_PAL_SOURCE", GAMES.parents[1] / "games/rac3/decomp"))


def moby_sections(gameplay):
    """The file-order records, groups, references and PVar directory read by func_L39_005A12B8."""
    offsets = struct.unpack_from("<40I", gameplay)
    for part in (0x4C, 0x50, 0x58, 0x5C):
        start = offsets[part // 4]
        end = min((at for at in offsets if at > start), default=len(gameplay))
        yield part, gameplay[start:end] if start else b""


def retained_indices(instances):
    """File ordinals kept by func_L39_005A12B8 and NTSC-U's func_L39_0059F650, in slot order."""
    count = struct.unpack_from("<I", instances)[0]
    pos = 0x10
    for i in range(count):
        size, group, _, flags = struct.unpack_from("<4i", instances, pos)
        w9, kind = struct.unpack_from("<2i", instances, pos + 0x24)
        pos += size & ~3
        if group >= 0 and w9 > 0 and kind not in (0x1F5, 0x200):
            continue
        if (flags & 3) == 2 or kind == 0x7D0:
            continue
        yield i


def maps(image):
    """Read the WADs through the port's extractor, independently of the level catalogue."""
    retail.editor_modules()
    from disc import Disc, SECTOR
    from level import decoded
    import wads

    result = {}
    with Disc(image) as disc:
        version = wads.identify(disc)
        for entry in wads.WadDisc(disc, version).levels():
            level = entry["id"]
            if not 40 <= level <= 55:
                continue
            part = entry[wads.LEVEL]
            ranges = wads.level_ranges(part["header"], version)
            data = part["lba"] + ranges["data"]["sector"]
            program, _, index, size = struct.unpack_from("<4I", disc.sectors(data, 1))
            start = struct.unpack("<I", disc.read(data * SECTOR + program + 12, 4))[0]
            core = decoded(disc.read(data * SECTOR + index, size))
            # func_L39_005A4290 registers the classes in this order. func_00399D68
            # uses separate counters for entries with and without class data.
            count, first = struct.unpack_from("<II", core, 0x18)
            classes = []
            for i in range(count):
                offset, kind = struct.unpack_from("<II", core, first + 0x20 * i)
                classes.append((kind, offset != 0))
            gp = ranges["gameplay"]
            gameplay = decoded(disc.sectors(part["lba"] + gp["sector"], gp["sectors"]))
            result[level] = start, classes, dict(moby_sections(gameplay))
    return result


class MapLoaders(unittest.TestCase):
    def test_port_translates_each_class_and_instance_loader(self):
        for region, folder, routines in (
            ("pal", "config", ("L39_005A4290", "00399D68", "L39_005A12B8", "003C25D8")),
            ("ntsc", "config/us", ("L39_005A2628", "00394F78", "L39_0059F650", "003BD0D8")),
        ):
            path = SOURCE / folder / "levels/functions.tsv"
            if not path.is_file():
                self.skipTest("rac3-decomp is not checked out")
            rows = catalogue(path)
            mp = GAMES / f"rac3-{region}/mp"
            cfg = json.loads((mp / "hostgen.json").read_text())
            levels = cfg["asm"]["retail"]["levels"]
            translated = definitions_in_c(SOURCE, cfg["sources"]).keys() - set(cfg.get("from_assembly", []))
            # (Two of the four run the main game's C.)
            copies = (mp / "game_copies.tsv").read_text(encoding="utf-8").splitlines()
            translated |= {row.split("\t")[1] for row in copies if row.startswith("func_")}
            functions = json.loads((mp / "asm_interface.json").read_text())["functions"]
            native = {row.split("\t")[0] for row in (mp / "libraries.tsv").read_text().splitlines()}
            for routine in routines:
                places = rows["func_" + routine][1]
                for level in levels:
                    name = f"func_L{level}_{places[level]:08X}"
                    with self.subTest(region=region, name=name):
                        self.assertNotIn(name, native)
                        # The maps run level 39's C, the instance loader with its edits for the wide rooms.
                        self.assertIn("func_" + routine, translated)
                        self.assertNotIn("func_" + routine, native)
                        self.assertFalse(functions.get(name, {}).get("asm"))


class MapDiscs(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        images = {}
        for region, serial in (("pal", "SCES_524.56"), ("ntsc", "SCUS_973.53")):
            default = SOURCE / "baserom" / (serial + ".iso")
            image = Path(os.environ.get(f"OPENRAC_RAC3_{region.upper()}_RETAIL_IMAGE", default))
            if not image.is_file():
                raise unittest.SkipTest("both RAC3 retail discs are needed")
            images[region] = image
        cls.discs = {region: maps(image) for region, image in images.items()}

    def test_disc_entries_and_split_screen_programs(self):
        for region, levels in self.discs.items():
            self.assertEqual(set(levels), set(range(40, 56)))
            cfg = json.loads((GAMES / f"rac3-{region}/mp/hostgen.json").read_text())
            for level in cfg["level_copies"]["levels"]:
                entry = levels[level][0]
                self.assertIn(f"func_L{level}_{entry:08X}", cfg["roots"])
            for level in range(50, 56):
                self.assertNotEqual(levels[level][0], levels[level - 10][0])

    def test_initial_moby_order_matches_on_both_discs_and_in_split_screen(self):
        # Compare the entire instance section, including every field that controls
        # retention and the file order that becomes the network index.
        pal = self.discs["pal"]
        for region, levels in self.discs.items():
            for level, (_, classes, sections) in levels.items():
                with self.subTest(region=region, level=level):
                    _, expected, files = pal[level - 10 if level >= 50 else level]
                    self.assertTrue(classes)
                    self.assertEqual(classes, expected)
                    instances = sections[0x4C]
                    count = struct.unpack_from("<I", instances)[0]
                    self.assertGreater(count, 0)
                    self.assertEqual(list(retained_indices(instances)), list(range(count)))
                    for part, data in sections.items():
                        self.assertTrue(data == files[part], f"gameplay section 0x{part:02X} differs")


if __name__ == "__main__":
    unittest.main()
