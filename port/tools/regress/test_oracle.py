# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests of oracle.py with pictures made here (no game data)."""

import json
import tempfile
import unittest
from pathlib import Path

import oracle

try:
    from PIL import Image, ImageDraw
except ImportError:  # pragma: no cover
    Image = None


@unittest.skipIf(Image is None, "needs Pillow")
class Compare(unittest.TestCase):
    def pictures(self, folder: Path, port_box, gs_box, gs_colour=(40, 80, 200)):
        port = Image.new("RGB", (64, 48))  # an oracle run clears to black (OPENRAC_BLACK_CLEAR)
        ImageDraw.Draw(port).rectangle(port_box, fill=(40, 80, 200))
        gs = Image.new("RGB", (32, 24))
        ImageDraw.Draw(gs).rectangle(gs_box, fill=gs_colour)
        port.save(folder / "port_10.png")
        gs.save(folder / "gs_10.ppm")
        return folder / "port_10.png", folder / "gs_10.ppm"

    def test_the_same_drawing_overlaps(self):
        with tempfile.TemporaryDirectory() as d:
            port, gs = self.pictures(Path(d), (8, 8, 39, 39), (4, 4, 19, 19))
            r, row = oracle.compare(port, gs, sheet_row=True)
        self.assertGreater(r["overlap"], 0.85)  # a scaled edge differs by a pixel
        self.assertEqual(r["colour_off"], 0)
        self.assertEqual(row.size, (64 * 3, 48))

    def test_a_missing_drawing_is_counted(self):
        with tempfile.TemporaryDirectory() as d:
            port, gs = self.pictures(Path(d), (8, 8, 39, 39), (24, 2, 30, 6))
            r, _ = oracle.compare(port, gs)
        self.assertGreater(r["port_only"], 500)
        self.assertGreater(r["model_only"], 50)
        self.assertLess(r["overlap"], 0.2)

    def test_a_wrong_colour_is_counted(self):
        with tempfile.TemporaryDirectory() as d:
            port, gs = self.pictures(Path(d), (8, 8, 39, 39), (4, 4, 19, 19), gs_colour=(200, 80, 40))
            r, _ = oracle.compare(port, gs)
        self.assertGreater(r["colour_off"], 500)

    def test_a_route_without_a_model_picture_says_so(self):
        with tempfile.TemporaryDirectory() as d:
            route = Path(d)
            self.pictures(route, (8, 8, 39, 39), (4, 4, 19, 19))
            (route / oracle.STREAM).write_bytes(b"ORLSTRM1")
            (route / "gs").mkdir()
            # The port's shot 10 goes with the model's tick 10 or 11.
            model_tick = 11
            (route / "gs" / "gs_11.ppm").write_bytes((route / "gs_10.ppm").read_bytes())
            (route / "gs" / "ticks.jsonl").write_text(json.dumps(
                {"tick": model_tick, "level": 1, "primitives": 3, "ms": 1.0, "picture": "gs_11.ppm"}) + "\n")
            results = oracle.compare_route(route, None)
            self.assertEqual(results[0]["tick"], 10)
            self.assertIsNotNone(results[0]["model"])
            self.assertTrue((route / "oracle.png").exists())
            (route / "gs" / "ticks.jsonl").write_text("")
            self.assertIsNone(oracle.compare_route(route, None)[0]["model"])
            self.assertIn("no model picture", oracle.table("r", oracle.compare_route(route, None)))


class Run(unittest.TestCase):
    def test_every_and_from(self):
        self.assertEqual(oracle.parse_every("50"), (50, 0))
        self.assertEqual(oracle.parse_every("25:1800"), (25, 1800))

    def test_the_run_writes_lists_and_shots(self):
        env = oracle.run_env(50, 1800)
        self.assertEqual(env["OPENRAC_SHOT"], "50:port_")
        self.assertEqual(env["OPENRAC_SHOT_FROM"], "1800")
        self.assertIn("terrain", env["OPENRAC_HIDE_PASSES"])
        self.assertNotIn("effects", env["OPENRAC_HIDE_PASSES"])

    def test_shots_by_tick(self):
        with tempfile.TemporaryDirectory() as d:
            for name in ("port_7.png", "port_12.png", "port_x.png", "other_3.png"):
                (Path(d) / name).write_bytes(b"")
            self.assertEqual(sorted(oracle.shots(Path(d))), [7, 12])


if __name__ == "__main__":
    unittest.main()
