# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Receiver selection must retain geometric provenance and expose unsampled domains."""
import copy
import gzip
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from lighting_receivers import make_receivers, select_receivers


class LightingReceiversTest(unittest.TestCase):
    def setUp(self):
        self.triangles = [[[0, 0, 0], [0, 2, 0], [2, 0, 0]],
                          [[0, 0, 10], [2, 0, 10], [0, 2, 10]]]
        self.islands = dict(version=1, method="layered_watershed", samples=[[.5, .5, 0, 0]])
        self.watershed = dict(version=3, experimental=False, placement_source="layered_watershed",
                              basins=[{}, {}, {}], cells=[[.5, .5, 15, 0, 1, 1, 0]],
                              spans=[dict(floor=[.5, .5, 10])])

    def select(self, **kwargs):
        return select_receivers(self.triangles, self.islands, self.watershed, **kwargs)

    def test_supplement_uses_span_floor_not_air_cell_or_lower_storey(self):
        receivers, selection = self.select()
        self.assertEqual(len(receivers), 2)
        self.assertEqual(receivers[0]["normal"], [0, 0, 1])
        self.assertEqual(receivers[1]["position"], [.5, .5, 10])
        self.assertEqual(receivers[1]["normal"], [0, 0, 1])
        self.assertEqual(selection["unvisited_basins"], [2])
        self.assertEqual(selection["basins_with_receivers"], 2)

    def test_wall_normal_faces_nearby_floor_independent_of_winding(self):
        self.triangles = [[[1, 0, 0], [1, 2, 0], [1, 0, 3]]]
        first, _ = self.select()
        self.triangles[0].reverse()
        second, _ = self.select()
        self.assertEqual(first[0]["normal"], [-1, 0, 0])
        self.assertEqual(first[0]["normal"], second[0]["normal"])

    def test_budget_is_deterministic_and_per_basin(self):
        self.triangles *= 8
        first, _ = self.select(per_basin=2)
        second, _ = self.select(per_basin=2)
        self.assertEqual(first, second)
        self.assertEqual([r["basin"] for r in first], [0, 0, 1])

    def test_no_collision_match_stays_unvisited(self):
        self.watershed["spans"][0]["floor"][2] = 100
        receivers, selection = self.select()
        self.assertEqual(len(receivers), 1)
        self.assertEqual(selection["unvisited_basins"], [1, 2])
        self.assertEqual(selection["supplemental"][0]["collision_floor_matches"], 0)

    def test_rejects_preview_invalid_span_and_empty_selection(self):
        original = copy.deepcopy(self.watershed)
        self.watershed["experimental"] = True
        with self.assertRaisesRegex(ValueError, "production watershed"):
            self.select()
        self.watershed = original
        self.watershed["cells"][0][3] = -1
        with self.assertRaisesRegex(ValueError, "invalid watershed cell"):
            self.select()
        self.watershed["cells"] = []
        self.triangles = []
        with self.assertRaisesRegex(ValueError, "unmeasured"):
            self.select()

    def test_native_budget_does_not_silently_truncate_basins(self):
        self.triangles = [self.triangles[0]] * 16385
        with self.assertRaisesRegex(ValueError, "reduce --per-basin"):
            select_receivers(
                self.triangles + [[[0, 0, 10], [2, 0, 10], [0, 2, 10]]],
                self.islands, self.watershed, per_basin=16384)
        with self.assertRaisesRegex(ValueError, "between"):
            self.select(per_basin=0)

    def fixture(self, root):
        level, bake = root/"level", root/"bake"
        level.mkdir()
        bake.mkdir()
        manifest = dict(game="rac2", version="ntsc", level=1, collision="collision.glb")
        (level/"manifest.json").write_text(json.dumps(manifest))
        (level/"collision.glb").write_bytes(b"collision fixture")
        stamp = dict(manifest_sha256=hashlib.sha256((level/"manifest.json").read_bytes()).hexdigest())
        for name, value in (("openrac-bake.json", stamp),
                            ("bake-result.json", dict(version=1, verified=True, game_version="rac2-ntsc",
                                                      level=1, scene_hash="123")),
                            ("placement-islands.json", self.islands), ("spatial-watershed.json", self.watershed)):
            (bake/name).write_text(json.dumps(value))
        return level, bake

    def test_export_binding_and_hash_provenance(self):
        with tempfile.TemporaryDirectory() as temp:
            level, bake = self.fixture(Path(temp))
            with patch("lighting_receivers.Ground.read_triangles", return_value=self.triangles):
                result = make_receivers(level, bake)
                self.assertEqual(result["selection"]["scene_hash"], "123")
                self.assertEqual(result["selection"]["collision_sha256"],
                                 hashlib.sha256(b"collision fixture").hexdigest())
                watershed = bake / "spatial-watershed.json"
                watershed.with_suffix(".json.gz").write_bytes(gzip.compress(watershed.read_bytes()))
                watershed.unlink()
                self.assertEqual(make_receivers(level, bake), result)
                (level/"manifest.json").write_text((level/"manifest.json").read_text()+"\n")
                with self.assertRaisesRegex(ValueError, "matching"):
                    make_receivers(level, bake)

    def test_cli_failure_preserves_existing_output(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            level, bake = self.fixture(root)
            output = root/"receivers.json"
            output.write_text("keep this file")
            run = subprocess.run([sys.executable, str(Path(__file__).with_name("lighting_review.py")),
                                  "receivers", str(level), str(bake), str(output)],
                                 capture_output=True, text=True)
            self.assertNotEqual(run.returncode, 0)
            self.assertIn("exists", run.stderr)
            self.assertEqual(output.read_text(), "keep this file")

    def test_missing_watershed_does_not_silently_select_scene_sampling(self):
        with tempfile.TemporaryDirectory() as temporary:
            level, bake = self.fixture(Path(temporary))
            (bake/"placement-islands.json").unlink()
            with patch("lighting_receivers.Ground.read_triangles", return_value=self.triangles), \
                    patch("lighting_receivers.static_surfaces") as scene:
                with self.assertRaises(FileNotFoundError):
                    make_receivers(level, bake)
                scene.assert_not_called()

    def test_scene_sampling_accepts_dense_registration_without_floor_watershed(self):
        with tempfile.TemporaryDirectory() as temporary:
            level, bake = self.fixture(Path(temporary))
            for name in ("placement-islands.json", "spatial-watershed.json"):
                (bake/name).unlink()
            stamp = json.loads((bake/"openrac-bake.json").read_text())
            stamp.update(profile=dict(strategy="scene"), regions=dict(enabled=False))
            (bake/"openrac-bake.json").write_text(json.dumps(stamp))
            result = json.loads((bake/"bake-result.json").read_text())
            result["regions"] = ["region-000.orpg"]
            (bake/"bake-result.json").write_text(json.dumps(result))
            surfaces = [(dict(source="terrain"), self.triangles[0])]
            with patch("lighting_receivers.static_surfaces", return_value=surfaces):
                request = make_receivers(level, bake, scene_samples=2)
            self.assertEqual(request["selection"]["expected_support"], "sparse")
            self.assertEqual(len(request["receivers"]), 2)

    def test_scene_sampling_needs_no_collision_export(self):
        with tempfile.TemporaryDirectory() as temporary:
            level, bake = self.fixture(Path(temporary))
            manifest_path = level/"manifest.json"
            manifest = json.loads(manifest_path.read_text())
            manifest["collision"] = None
            manifest_path.write_text(json.dumps(manifest))
            (level/"collision.glb").unlink()
            (bake/"openrac-bake.json").write_text(json.dumps(dict(
                manifest_sha256=hashlib.sha256(manifest_path.read_bytes()).hexdigest(),
                profile=dict(strategy="scene"), regions=dict(enabled=False))))
            with patch("lighting_receivers.static_surfaces",
                       return_value=[(dict(source="terrain"), self.triangles[0])]):
                request = make_receivers(level, bake, scene_samples=2)
            self.assertNotIn("collision_sha256", request["selection"])


if __name__ == "__main__":
    unittest.main()
