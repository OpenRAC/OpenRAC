# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""report.py on made-up tables and levels; no disc data."""
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import report  # noqa: E402

TABLE = """# game\tfeature\tsource\tstatus\twhere
rac1\tmoby_glow\tdata\tdrawn\tmesh.frag
rac1\tmoby_metal\tdata\tpartial\tchrome_geometry.cpp
rac1\ttie_sway\tproc\tunknown\t-
all\tdisc_mips\tgs\tmissing\ttexture_pool.cpp
"""


def level(root: Path, game: str, number: int, counts: dict) -> Path:
    """A level folder whose manifest has the given feature counts."""
    folder = root / f"{game}_{number}"
    folder.mkdir()
    manifest = {"game": game, "level": number, "stats": {"render_features": counts}}
    (folder / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
    return folder


class ReportTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.table_path = self.root / "features.tsv"
        self.table_path.write_text(TABLE, encoding="utf-8")
        self.table = report.read_table(self.table_path)

    def tearDown(self):
        self.temp.cleanup()

    def test_open_features_listed_by_level(self):
        levels = [level(self.root, "rac1", 1, {"moby_glow": 3, "moby_metal": 2}),
                  level(self.root, "rac1", 4, {"moby_metal": 1})]
        lines, unlisted = report.report(self.table, levels)
        self.assertEqual(unlisted, [])
        self.assertEqual(lines[0], "rac1: 3 features not drawn as the PS2 does, or not checked")
        self.assertIn("  moby_metal: partial (levels 1, 4; chrome_geometry.cpp)", lines)
        self.assertIn("  tie_sway: unknown (-)", lines)
        self.assertIn("  disc_mips: missing (texture_pool.cpp)", lines)
        self.assertFalse(any("moby_glow" in line for line in lines))  # drawn: not listed

    def test_unlisted_feature_fails_the_check(self):
        folder = level(self.root, "rac1", 2, {"tie_multipass": 1})
        self.assertEqual(report.report(self.table, [folder])[1], ["rac1 tie_multipass"])
        self.assertEqual(report.main(["--check", "--table", str(self.table_path), str(folder)]), 1)
        self.assertEqual(report.main(["--table", str(self.table_path), str(folder)]), 0)

    def test_wrong_table(self):
        bad = self.root / "bad.tsv"
        bad.write_text("rac1\tmoby_glow\tdata\tmaybe\tx\n", encoding="utf-8")
        with self.assertRaises(ValueError):
            report.read_table(bad)
        self.assertEqual(report.main(["--table", str(bad)]), 2)

    def test_real_table_reads(self):
        rows = report.read_table(report.HERE / "features.tsv")
        self.assertTrue(rows)
        self.assertEqual(len({(r.game, r.feature) for r in rows}), len(rows))  # no row twice


if __name__ == "__main__":
    unittest.main()
