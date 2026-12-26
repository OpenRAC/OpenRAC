# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""rac3_mp_pairs.py's host inputs and instruction mask (no disc needed).

    python3 -m unittest discover -s port/trespasser/tests -p test_rac3_mp_pairs.py
"""
import json
import os
from pathlib import Path
import unittest

import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.match import rac3_mp_pairs


class HostAddresses(unittest.TestCase):
    def test_split_network_globals_keep_their_disc_addresses(self):
        targets = rac3_mp_pairs.host_addresses(rac3_mp_pairs.PRIMARY / "host")
        pairs = json.loads(rac3_mp_pairs.OUT.read_text(encoding="utf-8"))["addresses"]
        # NET_TRANSPORT_UP and NET_LOBBY_HANDLE moved to mp_net_internal.h.
        for pal, us in ((0x001A2A58, "0x001A2BD8"), (0x001A30DC, "0x001A325C")):
            self.assertIn(pal, targets)
            self.assertEqual(pairs[f"0x{pal:08X}"]["is"], us)

    def test_multiplayer_entries_without_direct_twins(self):
        functions = json.loads(rac3_mp_pairs.OUT.read_text(encoding="utf-8"))["functions"]
        # One is an interior entry in 13D568.c. The front end starts with a different
        # function on NTSC-U. Neither has a direct twin in the c022e47 catalogue.
        self.assertEqual(functions["func_0013D5C0"]["is"], "func_0013D5C0")
        self.assertEqual(functions["func_0027B1C0"]["is"], "func_0027B200")

    def test_mp_core_catalogue_agrees_with_the_disc_pairs(self):
        """The boot catalogue overlaps MP addresses. Only mp_core supplies independent pairs."""
        default = rac3_mp_pairs.PORT.parent / "games/rac3/decomp"
        path = Path(os.environ.get("OPENRAC_RAC3_PAL_SOURCE", default)) / "config/us/map.tsv"
        if not path.is_file():
            self.skipTest("rac3-decomp is not checked out")
        core = {cols[0]: cols[2] for row in path.read_text(encoding="utf-8").splitlines()
                if len(cols := row.split("\t")) >= 3 and cols[1] == "mp_core" and cols[2] != "-"}
        if not core:
            self.skipTest("rac3-decomp predates the mp_core catalogue")
        functions = json.loads(rac3_mp_pairs.OUT.read_text(encoding="utf-8"))["functions"]
        self.assertEqual(core["func_001959F8"], "func_00195AE8")
        for name in core.keys() & functions.keys():
            self.assertEqual(functions[name]["is"], core[name], name)


class MaskTest(unittest.TestCase):
    def test_jumps_keep_only_their_operation(self):
        self.assertEqual(rac3_mp_pairs.mask(0x0C012345), 0x0C000000)  # jal
        self.assertEqual(rac3_mp_pairs.mask(0x08012345), 0x08000000)  # j

    def test_immediates_are_cleared(self):
        self.assertEqual(rac3_mp_pairs.mask(0x3C041234), 0x3C040000)  # lui a0
        self.assertEqual(rac3_mp_pairs.mask(0x8C850010), 0x8C850000)  # lw a1, 0x10(a0)
        self.assertEqual(rac3_mp_pairs.mask(0x24840008), 0x24840000)  # addiu a0, a0, 8

    def test_register_operations_are_kept_whole(self):
        self.assertEqual(rac3_mp_pairs.mask(0x00851021), 0x00851021)  # addu v0, a0, a1


if __name__ == "__main__":
    unittest.main()
