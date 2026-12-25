# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Scene sampling must honour instance transforms and intentional sparse-only GI."""
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from lighting_scene_receivers import select_scene_receivers, static_surfaces


class SceneReceiversTest(unittest.TestCase):
    def test_deterministic_budget_and_opposite_normals(self):
        surfaces = [(dict(triangle=i), [[i, 0, 0], [i+1, 0, 0], [i, 1, 0]]) for i in range(20)]
        first, selection = select_scene_receivers(iter(surfaces), 8)
        self.assertEqual(first, select_scene_receivers(iter(surfaces), 8)[0])
        self.assertEqual(len(first), 8)
        self.assertEqual(selection["expected_support"], "sparse")
        self.assertIsNone(selection["unvisited_basins"])
        for front, back in zip(first[::2], first[1::2]):
            self.assertEqual(front["position"], back["position"])
            self.assertEqual(front["normal"], [-x for x in back["normal"]])

    def test_area_weighting_avoids_equal_budget_for_tiny_triangles(self):
        surfaces = [(dict(name="tiny"), [[0, 0, 0], [.001, 0, 0], [0, .001, 0]]),
                    (dict(name="large"), [[0, 0, 0], [100, 0, 0], [0, 100, 0]])]
        receivers, _ = select_scene_receivers(surfaces, 2)
        self.assertEqual([r["name"] for r in receivers], ["large", "large"])

    def test_rejects_odd_budget_and_empty_or_nonfinite_geometry(self):
        with self.assertRaisesRegex(ValueError, "even number"):
            select_scene_receivers([], 3)
        with self.assertRaisesRegex(ValueError, "unmeasured"):
            select_scene_receivers([(dict(), [[0, 0, 0]]*3)])
        with self.assertRaisesRegex(ValueError, "nonfinite"):
            select_scene_receivers([(dict(), [[float("nan"), 0, 0]]*3)])

    def test_static_ties_use_world_transforms_cache_meshes_and_hash_inputs(self):
        with tempfile.TemporaryDirectory() as temporary:
            level = Path(temporary)
            for name in ("terrain.glb", "tie.glb"):
                (level/name).write_bytes(name.encode())
            matrix = [2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 4, 0, 10, 20, 30, 1]
            placements = dict(ties=[dict(matrix=matrix, **{"class": 5})]*2)
            (level/"placements.json").write_text(json.dumps(placements))
            manifest = dict(terrain="terrain.glb", classes=dict(tie={"5": dict(mesh="tie.glb")}))
            triangle = [[0, 0, 0], [1, 0, 0], [0, 1, 0]]
            hashes = {}
            with patch("lighting_scene_receivers.Ground.read_triangles", return_value=[triangle]) as reader:
                surfaces = list(static_surfaces(level, manifest, hashes))
            self.assertEqual(reader.call_count, 2)
            self.assertEqual(len(surfaces), 3)
            self.assertEqual(surfaces[1][1], [[10, 20, 30], [12, 20, 30], [10, 23, 30]])
            self.assertEqual(set(hashes), {"terrain.glb", "tie.glb", "placements.json"})

    def test_mesh_paths_cannot_escape_export(self):
        with tempfile.TemporaryDirectory() as temporary:
            with self.assertRaisesRegex(ValueError, "inside the export"):
                list(static_surfaces(Path(temporary), dict(terrain="../outside.glb"), {}))


if __name__ == "__main__":
    unittest.main()
