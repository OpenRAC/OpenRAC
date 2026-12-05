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
        self.assertEqual(r["overlap"], 1.0)  # a scaled edge moves by a pixel at most
        self.assertEqual(r["colour_off"], 0)
        self.assertEqual(row.size, (64 * 3, 48))

    def test_a_thin_scaled_line_keeps_its_colour(self):
        # A HUD frame: a one-pixel line over a box, scaled 1.2 times. Bilinear scaling dims it.
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            port = Image.new("RGB", (60, 48))
            ImageDraw.Draw(port).rectangle((0, 10, 59, 38), fill=(30, 60, 75))
            ImageDraw.Draw(port).line((0, 19, 59, 19), fill=(80, 140, 180))
            gs = Image.new("RGB", (48, 40))
            ImageDraw.Draw(gs).rectangle((0, 8, 47, 32), fill=(30, 60, 75))
            ImageDraw.Draw(gs).line((0, 16, 47, 16), fill=(80, 140, 180))
            port.save(folder / "port_10.png")
            gs.save(folder / "gs_10.ppm")
            r, _ = oracle.compare(folder / "port_10.png", folder / "gs_10.ppm")
        self.assertEqual(r["colour_off"], 0)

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

    def test_a_small_steady_error_shows_in_flat_diff(self):
        with tempfile.TemporaryDirectory() as d:
            port, gs = self.pictures(Path(d), (8, 8, 39, 39), (4, 4, 19, 19), gs_colour=(37, 77, 197))
            r, _ = oracle.compare(port, gs)
        self.assertEqual(r["colour_off"], 0)
        self.assertAlmostEqual(r["flat_diff"], 3.0, delta=0.2)

    def test_a_wide_picture_is_compared_in_its_middle(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            port = Image.new("RGB", (84, 48))  # 16:9 around the 4:3 middle 64 wide
            ImageDraw.Draw(port).rectangle((18, 8, 49, 39), fill=(40, 80, 200))
            port.save(folder / "port_10.png")
            gs = Image.new("RGB", (32, 24))
            ImageDraw.Draw(gs).rectangle((4, 4, 19, 19), fill=(40, 80, 200))
            gs.save(folder / "gs_10.ppm")
            r, _ = oracle.compare(folder / "port_10.png", folder / "gs_10.ppm")
        self.assertEqual(r["width"], 64)
        self.assertGreater(r["overlap"], 0.85)

    def test_hud_parts_are_found_where_they_moved(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d)
            port = Image.new("RGB", (224, 96))  # 4:3 middle 128 wide, from x 48
            ImageDraw.Draw(port).rectangle((4, 8, 27, 31), fill=(200, 100, 50))  # moved left
            ImageDraw.Draw(port).rectangle((104, 60, 144, 80), fill=(50, 100, 200))  # wrong colour
            port.save(folder / "port_10.png")
            gs = Image.new("RGB", (64, 48))
            ImageDraw.Draw(gs).rectangle((4, 4, 15, 15), fill=(200, 100, 50))
            ImageDraw.Draw(gs).rectangle((28, 30, 48, 40), fill=(50, 200, 50))
            gs.save(folder / "gs_10.ppm")
            parts = oracle.compare_edges(folder / "port_10.png", folder / "gs_10.ppm")
        self.assertEqual([p["found"] for p in parts], [True, False])
        self.assertEqual(parts[0]["moved"], -52)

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

    def test_a_tick_that_drew_nothing_is_black(self):
        with tempfile.TemporaryDirectory() as d:
            route = Path(d)
            Image.new("RGB", (64, 48)).save(route / "port_10.png")
            (route / oracle.STREAM).write_bytes(b"ORLSTRM1")
            (route / "gs").mkdir()
            Image.new("RGB", (64, 48), (90, 90, 90)).save(route / "gs" / "gs_11.ppm")
            (route / "gs" / "ticks.jsonl").write_text(
                json.dumps({"tick": 10, "level": 1, "primitives": 0, "ms": 1.0, "picture": ""}) + "\n"
                + json.dumps({"tick": 11, "level": 1, "primitives": 3, "ms": 1.0, "picture": "gs_11.ppm"}) + "\n")
            result = oracle.compare_route(route, None)[0]
            self.assertEqual((result["lag"], result["overlap"]), (0, 1.0))


@unittest.skipIf(Image is None, "needs Pillow")
class Native(unittest.TestCase):
    def test_a_moved_panel_is_found_and_sharper_text_is_not(self):
        with tempfile.TemporaryDirectory() as d:
            native, replay = Path(d) / "n", Path(d) / "r"
            native.mkdir(), replay.mkdir()
            for folder, x, text in ((native, 60, (255, 255, 255)), (replay, 40, (230, 230, 230))):
                for tick in (10, 20):
                    im = Image.new("RGB", (160, 96))
                    ImageDraw.Draw(im).rectangle((10, 10, 30, 14), fill=text)  # the same text
                    ImageDraw.Draw(im).rectangle((x if tick == 20 else 40, 50, (x if tick == 20 else 40) + 30, 80),
                                                 fill=(40, 80, 200))
                    im.save(folder / f"port_{tick}.png")
            results = oracle.compare_native(native, replay)
        self.assertEqual([r["tick"] for r in results], [10, 20])
        self.assertEqual(results[0]["parts"], [])
        self.assertTrue(results[1]["parts"])
        boxes = [p["box"] for p in results[1]["parts"]]  # where it was and where it is
        self.assertLess(min(b[0] for b in boxes), 45)
        self.assertGreater(max(b[2] for b in boxes), 85)
        self.assertIn("1 of 2 shots", oracle.native_table("r", results))


class Run(unittest.TestCase):
    def test_the_tick_that_agrees_wins_over_the_brighter_one(self):
        # A fading HUD: the next tick draws more pixels, but in the wrong colour.
        same = {"both": 3600, "colour_off": 0, "port_only": 0, "model_only": 0}
        brighter = {"both": 6000, "colour_off": 600, "port_only": 0, "model_only": 0}
        self.assertTrue(oracle._worse(brighter, same))
        self.assertFalse(oracle._worse(same, brighter))

    def test_every_and_from(self):
        self.assertEqual(oracle.parse_every("50"), (50, 0))
        self.assertEqual(oracle.parse_every("25:1800"), (25, 1800))

    def test_the_run_writes_lists_and_shots(self):
        env = oracle.run_env(50, 1800)
        self.assertEqual(env["OPENRAC_SHOT"], "50:port_")
        self.assertEqual(env["OPENRAC_SHOT_FROM"], "1800")
        self.assertIn("terrain", env["OPENRAC_HIDE_PASSES"])
        self.assertNotIn("effects", env["OPENRAC_HIDE_PASSES"])
        self.assertEqual(env["OPENRAC_UI_REPLAY"], "1")  # the model needs the game's 2D packets

    def test_quads_are_left_out_only_where_the_model_cannot_draw_them(self):
        self.assertEqual(oracle.run_env(50, 0, game="rac2-ntsc")["OPENRAC_EFFECT_QUADS_OFF"], "1")
        self.assertNotIn("OPENRAC_EFFECT_QUADS_OFF", oracle.run_env(50, 0, game="rac1-ntsc"))

    def test_the_program_comes_from_the_runs_data(self):
        with tempfile.TemporaryDirectory() as d:
            run = Path(d)
            disc = run / "data" / "iso_data" / "game"
            disc.mkdir(parents=True)
            (disc / "SYSTEM.CNF").write_text("BOOT2 = cdrom0:\\SCUS_123.45;1\nVER = 1.00\n")
            (disc / "SCUS_123.45").write_bytes(b"\x7fELF")
            (run / "run.json").write_text(json.dumps({"data": str(run / "data")}))
            (run / "route").mkdir()
            self.assertEqual(oracle.program(run / "route"), disc / "SCUS_123.45")
            self.assertIsNone(oracle.program(Path(d) / "nowhere" / "route"))

    def test_a_native_run_takes_shots_only(self):
        env = oracle.run_env(50, 1800, native_2d=True)
        self.assertNotIn("OPENRAC_UI_REPLAY", env)
        self.assertNotIn("OPENRAC_LIST_STREAM", env)
        self.assertEqual(env["OPENRAC_SHOT"], "50:port_")

    def test_shots_by_tick(self):
        with tempfile.TemporaryDirectory() as d:
            for name in ("port_7.png", "port_12.png", "port_x.png", "other_3.png"):
                (Path(d) / name).write_bytes(b"")
            self.assertEqual(sorted(oracle.shots(Path(d))), [7, 12])


if __name__ == "__main__":
    unittest.main()
