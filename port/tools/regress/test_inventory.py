# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Tests of inventory.py and the routes' camera schedule, with data made here (no game data)."""

import json
import math
import tempfile
import unittest
from pathlib import Path

import inventory
import routes


def placement(cls, x, y, z):
    return {"class": cls, "matrix": [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1]}


class Inventory(unittest.TestCase):
    def level(self, folder: Path) -> Path:
        d = folder / "level_05"
        (d / "mobys").mkdir(parents=True)
        (d / "mobys" / "moby_500.glb").write_bytes(b"")
        data = {"mobys": [placement(500, 0, 0, 0), placement(500, 30, 0, 0), placement(7, 5, 5, 5)],
                "ties": [{"class": 1}, {"class": 1}, {"class": 2}], "shrubs": []}
        (d / "placements.json").write_text(json.dumps(data))
        return d

    def test_lists_classes_with_spread_places(self):
        with tempfile.TemporaryDirectory() as t:
            got = inventory.level_inventory(self.level(Path(t)), {500: "bolt_crate"})
        crates = next(m for m in got["mobys"] if m["class"] == 500)
        self.assertEqual(crates["name"], "bolt_crate")
        self.assertEqual(crates["count"], 2)
        self.assertTrue(crates["model"])
        self.assertEqual(crates["places"], [[0, 0, 0], [30, 0, 0]])
        self.assertFalse(next(m for m in got["mobys"] if m["class"] == 7)["model"])
        self.assertEqual(got["tie_classes"], 2)

    def test_looks_at_the_thing_from_its_distance(self):
        view = inventory.look_at([10, 20, 30], 15.0)
        eye, fwd = view[:3], view[3:]
        aim = [eye[i] + fwd[i] * 15.0 for i in range(3)]
        self.assertTrue(all(math.isclose(a, b, abs_tol=0.01) for a, b in zip(aim, [10, 20, 31])))

    def test_a_route_holds_each_view_for_a_slot(self):
        level = {"name": "Rilgar", "mobys": [{"class": 500, "name": "bolt_crate", "model": True, "places": [[1, 2, 3]]}]}
        r = inventory.route_of("5", level)
        self.assertEqual([v["view"] for v in r["views"]], list(inventory.DISTANCES))
        self.assertEqual([v["at"] for v in r["views"]], [60, 60 + inventory.SLOT, 60 + 2 * inventory.SLOT])
        self.assertEqual(r["length"], 60 + 4 * inventory.SLOT)

    def test_without_a_camera_the_hero_stands_turned_to_it(self):
        level = {"name": "Endako", "mobys": [{"class": 9, "name": "class 9", "model": True, "places": [[10, 20, 30]]}]}
        r = inventory.route_of("8", level, camera=False)
        self.assertFalse(any("camera" in s for s in r["steps"]))
        near = r["steps"][0]["teleport"]
        self.assertAlmostEqual(math.dist(near[:2], [10, 20]), inventory.DISTANCES["near"], places=1)
        # Facing the moby: one step along the yaw from where he stands goes toward it.
        ahead = [near[0] + math.cos(near[3]), near[1] + math.sin(near[3])]
        self.assertLess(math.dist(ahead, [10, 20]), math.dist(near[:2], [10, 20]))
        self.assertEqual(r["steps"][0]["hold_place"], inventory.SLOT)

    def test_an_item_by_a_menu_spot_goes_last(self):
        level = {"name": "Maktar", "mobys": [{"class": 1, "name": "class 1", "model": True, "places": [[100, 100, 10]]},
                                             {"class": 2, "name": "class 2", "model": True, "places": [[500, 500, 10]]}]}
        stand = inventory.stand_at([100, 100, 10], inventory.DISTANCES["near"])[:3]
        r = inventory.route_of("2", level, camera=False, menus=[tuple(stand)])
        self.assertEqual([v["item"] for v in r["views"]][::3], ["moby 2 class 2", "moby 1 class 1"])

    def test_report_pairs_shots_with_views(self):
        level = {"name": "Rilgar", "mobys": [{"class": 500, "name": "bolt_crate", "model": True, "places": [[1, 2, 3]]},
                                             {"class": 501, "name": "nanotech_crate", "model": True, "places": [[4, 5, 6]]}]}
        inv = {"levels": {"5": level}}
        route_file = {"sets": {"inventory": {"routes": {"05-mobys": inventory.route_of("5", level)}}}}
        with tempfile.TemporaryDirectory() as t:
            run = Path(t)
            (run / "05-mobys").mkdir()
            (run / "run.json").write_text(json.dumps({"levels": {"05-mobys": {"dir": "05-mobys", "control_frame": 1000}}}))
            shots = [{"tick": 1000 + 60 + inventory.SETTLE, "port": 900, "model": 900, "both": 900, "overlap": 1.0, "colour_off": 0},
                     {"tick": 1000 + 60 + inventory.SLOT + inventory.SETTLE, "port": 900, "model": 500, "both": 400, "overlap": 0.4, "colour_off": 0}]
            (run / "05-mobys" / "oracle.json").write_text(json.dumps(shots))
            rows = {r["item"]: r for r in inventory.report(inv, [run], route_file)}
        self.assertEqual(rows["moby 500 bolt_crate"]["status"], "differs")
        self.assertEqual([s["view"] for s in rows["moby 500 bolt_crate"]["shots"]], ["near", "middle"])
        self.assertEqual(rows["moby 501 nanotech_crate"]["status"], "hole")

    def test_liquids_get_views_into_them_and_death_floors_from_above(self):
        level = {"name": "Gaspar", "mobys": [], "surfaces": [
            {"kind": 0, "name": "water", "triangles": 4, "places": [[0, 0, 10]]},
            {"kind": 1, "name": "death floor", "triangles": 4, "places": [[5, 5, 0]]},
            {"kind": 31, "name": "ground", "triangles": 4, "places": [[9, 9, 9]]}]}
        r = inventory.surface_route("9", level)
        water = [v["view"] for v in r["views"] if v["item"] == "surface water"]
        floor = [v["view"] for v in r["views"] if v["item"] == "surface death floor"]
        self.assertEqual(water, [f"{n} 0" for n in inventory.LIQUID_VIEWS])
        self.assertEqual(floor, ["above 0", "skim 0"])
        under = next(s for s in r["steps"] if s["at"] == r["views"][3]["at"])
        self.assertLess(under["camera"][2], 10)
        self.assertIsNone(inventory.surface_route("9", {"name": "x", "mobys": [], "surfaces": []}))

    def test_water_has_the_extractors_colour(self):
        self.assertTrue(all(math.isclose(a, b ** 2.2) for a, b in zip(inventory.surface_colour(0), (0.2, 0.45, 1.0))))

    def test_a_tiny_drawing_passes(self):
        self.assertTrue(inventory.verdict({"port": 30, "model": 0, "both": 0, "overlap": 0.0, "colour_off": 0}))


class CameraSchedule(unittest.TestCase):
    def test_several_cameras_become_a_schedule(self):
        r = routes.Route(level=5, name="t", game="rac1-ntsc", steps=[{"at": 60, "camera": [1, 2, 3, 1, 0, 0]}, {"at": 90, "camera": [4, 5, 6, 0, 1, 0]}])
        self.assertEqual(r.env()["OPENRAC_CAMERA"], "c60@1,2,3,1,0,0;c90@4,5,6,0,1,0")

    def test_one_camera_holds_the_whole_run(self):
        r = routes.Route(level=5, name="t", game="rac1-ntsc", steps=[{"at": 60, "camera": [1, 2, 3, 1, 0, 0]}])
        self.assertEqual(r.env()["OPENRAC_CAMERA"], "1,2,3,1,0,0")


if __name__ == "__main__":
    unittest.main()
