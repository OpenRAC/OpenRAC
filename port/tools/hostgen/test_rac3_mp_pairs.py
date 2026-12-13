# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""rac3_mp_pairs.py's instruction mask (no disc needed).

    python3 -m unittest discover -s port/tools/hostgen -p test_rac3_mp_pairs.py
"""
import unittest

import rac3_mp_pairs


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
