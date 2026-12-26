# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""sim_digest.py's digests on made-up records (no disc needed).

    python3 -m unittest discover -s port/trespasser/tests -p test_sim_digest.py
"""
import unittest

from pathlib import Path
import sys

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.match import sim_digest


class SimDigestTest(unittest.TestCase):
    def test_mix_is_32_bit_fnv_1a(self):
        self.assertEqual(sim_digest.mix(2166136261, b"a"), 0xE40C292C)
        self.assertEqual(sim_digest.mix(2166136261, b""), 2166136261)

    def test_the_digest_reads_only_the_keys_and_the_place(self):
        record = bytearray(sim_digest.RECORD)
        other = bytearray(record)
        other[sim_digest.KEYS[1]] = 1  # past the keys, before the place
        self.assertEqual(sim_digest.digest([record]), sim_digest.digest([other]))
        self.assertNotEqual(sim_digest.whole([record]), sim_digest.whole([other]))
        other[sim_digest.PLACE[0]] = 1
        self.assertNotEqual(sim_digest.digest([record]), sim_digest.digest([other]))

    def test_the_record_count_counts(self):
        record = bytes(sim_digest.RECORD)
        self.assertNotEqual(sim_digest.digest([record]), sim_digest.digest([record, record]))
        self.assertNotEqual(sim_digest.digest([]), 0)


if __name__ == "__main__":
    unittest.main()
