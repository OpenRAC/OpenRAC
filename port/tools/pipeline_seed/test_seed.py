# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""seed.py on made-up manifests; the C++ side reads the same files (pipeline_cache_file_test)."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import seed  # noqa: E402


class SeedTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def manifest(self, name, entries, key_bytes=4):
        path = self.root / name
        seed.write(path, key_bytes, entries)
        return path

    def test_merge_keeps_each_key_once_at_age_zero(self):
        first = self.manifest("a", [(1, 3, b"aaaa"), (2, 0, b"bbbb")])
        second = self.manifest("b", [(2, 5, b"bbbb"), (2, 1, b"cccc")])
        key_bytes, entries = seed.merge([first, second])
        self.assertEqual(key_bytes, 4)
        self.assertEqual(entries, [(1, 0, b"aaaa"), (2, 0, b"bbbb"), (2, 0, b"cccc")])
        out = self.root / "seed"
        self.assertEqual(seed.main(["merge", str(out), str(first), str(second)]), 0)
        self.assertEqual(seed.read(out), (4, entries))

    def test_merge_leaves_out_what_no_run_drew(self):
        run = self.manifest("a", [(1, seed.SEED_MADE_AGE, b"aaaa"), (2, 0, b"bbbb")])
        self.assertEqual(seed.merge([run]), (4, [(2, 0, b"bbbb")]))

    def test_damaged_or_mixed_inputs_fail(self):
        good = self.manifest("good", [(1, 0, b"aaaa")])
        other = self.manifest("other", [(1, 0, b"aaaaaaaa")], key_bytes=8)
        with self.assertRaises(ValueError):
            seed.merge([good, other])
        bad = self.root / "bad"
        bad.write_bytes(good.read_bytes()[:-1])
        self.assertEqual(seed.main(["show", str(bad)]), 1)
        self.assertEqual(seed.main(["show", str(self.root / "missing")]), 1)

    def test_known_hash(self):
        # FNV-1a 64 of "a", the published test value.
        self.assertEqual(seed.fnv1a(b"a"), 0xAF63DC4C8601EC8C)


if __name__ == "__main__":
    unittest.main()
