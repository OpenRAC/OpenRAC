# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Check the generated multiplayer gameplay hooks and their translated signatures.

    python3 port/tests/test_rac3_mp_fixes.py [--source games/rac3/decomp]
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys
import unittest

PORT = Path(__file__).resolve().parents[1]
SOURCE = PORT.parent / "games/rac3/decomp"
sys.path[:0] = [str(PORT / "game/rac3-pal/mp"), str(PORT / "tools/hostgen")]
import fixes  # noqa: E402
import release_carry_rac3 as carry  # noqa: E402


def interface(folder: Path) -> dict:
    """Read translated functions, including the map-only callbacks."""
    return json.loads((folder / "mp/asm_interface.json").read_text())["functions"]


def signature(functions: dict, name: str) -> str:
    """All the network hooks have scalar arguments and results."""
    sig = functions[name]["sig"]
    args = ", ".join(p["b"] for p in sig["ps"]) or "void"
    return f"{sig['f']['b']} ({args})"


class GameplayHooks(unittest.TestCase):
    def test_pal_addresses_and_wrappers(self):
        """No disc needed. Each macro argument must be one map function in FIXED + NETWORK."""
        pal = interface(carry.PRIMARY)
        library = (fixes.HERE / "libraries.tsv").read_text().split(fixes.BEGIN)[1].split(fixes.END)[0]
        symbols = [line.split("\t")[0] for line in library.splitlines() if line]
        header = (fixes.HERE.parent / "host/mp_fixes.h").read_text()
        seen, wraps = [], []
        for line in header.splitlines():
            if not line.startswith("MP_FIX("):
                continue
            level, *places = line[7:-1].split(", ")
            seen.append(int(level))
            columns = fixes.FIXED + fixes.NETWORK
            if int(level) in fixes.NO_DROIDS:
                columns = columns[:-1]
            self.assertEqual(len(columns), len(places))
            self.assertEqual(len(set(places)), len(places))
            for row, address in zip(columns, places):
                name = f"func_L{level}_{address}"
                self.assertIn(name, pal)
                if row[3] == "wrap":
                    wraps.append(name)
                if len(row) == 6:
                    self.assertEqual(signature(pal, name), row[5], name)
        self.assertEqual(seen, list(fixes.MAPS))
        self.assertEqual(wraps, symbols)

    def test_network_roots_on_both_discs(self):
        """Each typed root carries to the same signature, including NTSC-U maps 54 and 55."""
        if not (SOURCE / "config/us/levels/functions.tsv").exists():
            self.skipTest("use --source to check the NTSC-U catalogue")
        pairs = carry.MpNames(SOURCE, carry.Names(SOURCE, {"names": {}}, {}))
        us = interface(carry.RELEASE)
        cfg = {"asm": {}, "roots": []}
        fixes.add_network_references(cfg, SOURCE)
        fixes.add_network_references(cfg, SOURCE)
        typed = cfg["asm"]["copy_signatures"]
        self.assertEqual(cfg["roots"], list(typed))
        self.assertEqual(len(typed), len(fixes.MAPS) * len(fixes.NETWORK) - len(fixes.NO_DROIDS))
        for name, sig in typed.items():
            self.assertEqual(signature(us, pairs.function(name)), sig, name)
            for extra, level in carry.MP_OWN_MAPS.items():
                if name.startswith(f"func_L{level}_"):
                    self.assertEqual(signature(us, pairs.own_map(name, extra)), sig, (name, extra))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--source", type=Path, default=SOURCE)
    options, remaining = parser.parse_known_args()
    SOURCE = options.source
    unittest.main(argv=[sys.argv[0], *remaining])
