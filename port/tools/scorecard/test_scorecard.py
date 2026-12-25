# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""scorecard.py on made-up runs: a stand-in game writes the files a real run writes."""
import json
import os
import stat
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import scorecard  # noqa: E402

try:
    import PIL
except ImportError:
    PIL = None

# A stand-in for the game: frames after a control at frame 100, a load line, a trace.
FAKE_GAME = textwrap.dedent("""\
    #!{python}
    import json, os, sys
    frames = int(os.environ["OPENRAC_CONTROL_FRAMES"]) + 100
    slow = float(os.environ.get("FAKE_SLOW", "1"))
    with open(os.environ["OPENRAC_DEBUG_DUMP"], "w") as f:
        for i in range(frames):
            made = min(i, 5)
            f.write(json.dumps({{"frame": i, "kind": "tick", "frame_ms": 4.0 * slow, "gpu_ms": 2.0,
                                "game_ms": 0.5, "draw_calls": 100, "triangles": 1000,
                                "sections": [{{"name": "render", "depth": 0, "cpu_ms": 3.0 * slow}}],
                                "gauges": {{"vk_pipelines_created": made, "vk_pipelines_linked": 0}}}}) + "\\n")
    with open(os.environ["OPENRAC_TRACE"], "w") as f:
        for i in range(100, frames):
            f.write(json.dumps({{"f": i, "c": i - 100}}) + "\\n")
    print("level 1: loaded in 250 ms (manifest and PVS 10 ms)")
""")


class ScorecardTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def frames(self, count, frame_ms=4.0):
        return [{"frame_ms": frame_ms, "gpu_ms": 2.0, "draw_calls": 10, "triangles": 20,
                 "sections": [{"name": "render", "cpu_ms": 3.0}, {"name": "render", "cpu_ms": 0.5}],
                 "gauges": {"vk_pipelines_created": i // 100, "vk_pipelines_linked": 1}}
                for i in range(count)]

    def test_frame_stats_use_the_frames_after_control(self):
        frames = self.frames(1000)
        frames[-1]["frame_ms"] = 90.0  # the game closing: not counted
        frames[-2]["frame_ms"] = 40.0
        stats = scorecard.frame_stats(frames, 800)
        self.assertEqual(stats["frames"], 800 - scorecard.WARM_FRAMES)
        self.assertEqual(stats["render_ms"], 3.5)  # both render sections of a frame
        self.assertEqual(stats["worst_ms"], 40.0)
        self.assertEqual(stats["pipelines_after_first_frame"], 9 - 2)
        self.assertEqual(stats["draw_calls"], 10)

    def test_frames_without_the_gauges_do_not_count_as_none_made(self):
        frames = self.frames(1000)
        frames[-1]["gauges"] = {}
        self.assertEqual(scorecard.frame_stats(frames, 800)["pipelines_after_first_frame"], 9 - 2)  # not -3

    def test_freezes_are_counted_from_the_level_s_first_drawn_frame(self):
        def frame(level, draws, ms):
            return {"frame_ms": ms, "draw_calls": draws, "gauges": {"level": level}}

        frames = [frame(0, 500, 900.0), frame(1, 3, 800.0),  # another level, a loading screen
                  frame(1, 500, 700.0), frame(1, 500, 101.0), frame(1, 500, 4.0),
                  {"frame_ms": 990.0, "gauges": {}}]  # the game closing, with no level
        self.assertEqual(scorecard.level_freezes(frames, 1), {"level_worst_ms": 700.0, "level_freezes": 2})
        self.assertEqual(scorecard.level_freezes([], 1), {"level_worst_ms": None, "level_freezes": 0})

    def shots(self, name, changed):
        from PIL import Image
        folder = self.root / name
        folder.mkdir()
        picture = Image.new("RGB", (10, 10))
        for x in range(changed):
            picture.putpixel((x, 0), (255, 0, 0))
        picture.save(folder / "s_0300.png")
        return str(folder)

    @unittest.skipIf(PIL is None, "needs Pillow")
    def test_pictures_pass_within_the_same_build_s_noise(self):
        base = {"pictures": [self.shots("a1", 0), self.shots("a2", 3)]}
        new = {"pictures": [self.shots("b1", 2), self.shots("b2", 2)]}
        text, same = scorecard.picture_row(base, new)
        self.assertTrue(same, text)
        self.assertIn("2 px differ", text)
        new = {"pictures": [self.shots("c1", 5), self.shots("c2", 5)]}
        self.assertFalse(scorecard.picture_row(base, new)[1])
        steady = {"pictures": [self.shots("d1", 0), self.shots("d2", 0)]}
        self.assertFalse(scorecard.picture_row(steady, {"pictures": [base["pictures"][1]]})[1])

    def test_load_line_of_the_route_s_level(self):
        log = "level 0: loaded in 90 ms\nlevel 1: loaded in 300 ms (x)\nlevel 1: loaded in 280 ms (x)\n"
        self.assertEqual(scorecard.load_ms(log, 1), 280.0)
        self.assertIsNone(scorecard.load_ms(log, 6))
        self.assertEqual(scorecard.load_ms(log + "level 1: uploaded in 90 ms\n", 1, scorecard.UPLOAD_LINE), 90.0)

    def test_the_first_warm_run_is_left_out(self):
        self.assertEqual(scorecard.summary([{"peak_bytes": 900}, {"peak_bytes": 500}, {"peak_bytes": 520}]),
                         {"peak_bytes": 510})
        self.assertEqual(scorecard.summary([{"peak_bytes": 900}]), {"peak_bytes": 900})

    def test_runs_that_did_not_end_the_route_are_counted(self):
        good = {"rc": 0, "frames": 1500}
        case = {"cold": good, "warm": [good, {"rc": -11, "frames": 1500}], "picture_runs": [{"rc": 0, "frames": 20}]}
        self.assertEqual(scorecard.failed_runs(case, 1800), 2)

    def test_the_noise_band(self):
        self.assertFalse(scorecard.worse(100.0, 101.9, 0.02))
        self.assertTrue(scorecard.worse(100.0, 102.1, 0.02))
        self.assertTrue(scorecard.worse(10, 11, 0.0))
        self.assertIsNone(scorecard.worse(None, 1.0, 0.0))
        self.assertFalse(scorecard.worse(11.4, 11.7, 0.02, 2.0))
        self.assertTrue(scorecard.worse(11.4, 14.0, 0.02, 2.0))

    def build(self, name):
        folder = self.root / name
        folder.mkdir()
        exe = folder / ("openrac-rac1-ntsc" + (".exe" if os.name == "nt" else ""))
        exe.write_text(FAKE_GAME.format(python=sys.executable))
        exe.chmod(exe.stat().st_mode | stat.S_IEXEC)
        return folder

    @unittest.skipIf(os.name == "nt", "the stand-in game is a script, which Windows does not run as a program")
    def test_two_builds_played_and_compared(self):
        builds = [("a", self.build("a")), ("b", self.build("b"))]
        route = next(r for r in scorecard.routes_mod.set_routes("scorecard", "rac1-ntsc") if r.key == "novalis")
        cases = [scorecard.Case("rac1-ntsc", route, "classic")]
        results = scorecard.run_cases(cases, builds, self.root / "out", 2, {}, False)
        a, b = results["a"], results["b"]
        case = a["cases"]["rac1-ntsc/novalis/classic"]
        self.assertEqual(len(case["warm"]), 2)
        self.assertEqual(case["summary"]["load_ms"], 250.0)
        self.assertEqual(case["cold"]["control_frame"], 100)
        self.assertEqual(case["cold"]["pipelines_after_first_frame"], 0)
        self.assertEqual(len(case["pictures"]), 2)
        self.assertTrue(json.dumps(a))
        self.assertEqual(case["failed"], 0)
        self.assertGreater(case["summary"]["peak_bytes"], 0)
        for result in (a, b):  # the stand-in takes no shots, and its real memory varies a little
            result["cases"]["rac1-ntsc/novalis/classic"]["pictures"] = []
            result["cases"]["rac1-ntsc/novalis/classic"]["summary"]["peak_bytes"] = 1 << 20
        rows, passed = scorecard.compare(a, b)
        self.assertTrue(passed, rows)
        new = b["cases"]["rac1-ntsc/novalis/classic"]
        new["failed"] = 1
        self.assertFalse(scorecard.compare(a, b)[1])  # a crashed run
        new["failed"] = 0
        load = new["summary"].pop("load_ms")
        self.assertFalse(scorecard.compare(a, b)[1])  # a number the new build lacks
        new["summary"]["load_ms"] = load
        b["cases"]["rac1-ntsc/novalis/classic"]["summary"]["render_ms"] = 3.1
        rows, passed = scorecard.compare(a, b)
        self.assertFalse(passed)
        self.assertIn(("rac1-ntsc/novalis/classic: CPU: render thread ms", "3", "3.1", "WORSE"), rows)

    def test_code_rows_of_one_revision_match(self):
        rows = scorecard.code_rows("HEAD", "HEAD")
        self.assertTrue(all(a == b for _, a, b in rows))
        self.assertGreater(rows[0][1], 0)


if __name__ == "__main__":
    unittest.main()
