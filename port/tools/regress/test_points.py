# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""points.py on a made-up level: the start, a vendor's point and the path from the start.

    python3 -m unittest discover -s port/tools/regress -p test_points.py
"""
import json
import math
import tempfile
import unittest
from pathlib import Path

import points


def moby(cls: int, x: float, y: float, z: float, yaw: float = 0.0) -> dict:
    matrix = [0.0] * 16
    matrix[12:15] = [x, y, z]
    return {"class": cls, "matrix": matrix, "rotation": [0.0, 0.0, yaw]}


class LevelPointsTest(unittest.TestCase):
    def test_the_path_goes_nearest_first_from_the_start_and_one_point_stands_for_a_cluster(self):
        mobys = [
            moby(points.HERO, 0, 0, 0),
            moby(points.GOLD_BOLT, 50, 0, 0),
            moby(points.SPAWN, 20, 0, 0),
            moby(points.SPAWN, 23, 0, 0),  # within 8 of the one before: the same place
            moby(points.VENDOR, 10, 10, 0, yaw=math.pi / 2),
        ]
        with tempfile.TemporaryDirectory() as temp:
            (Path(temp) / "level_04").mkdir()
            (Path(temp) / "level_04/placements.json").write_text(json.dumps({"mobys": mobys}))
            result = points.level_points(4, Path(temp))
        self.assertEqual(result["start"], [0.0, 0.0, 0.0])
        self.assertEqual(result["vendors"], [[10.0, 13.0, 0.3, -1.571]])
        self.assertEqual(result["path"], [[10.0, 13.0, 0.8], [20.0, 0.0, 0.5], [50.0, 0.0, 0.5]])

    def test_most_limits_the_path(self):
        mobys = [moby(points.HERO, 0, 0, 0)] + [moby(points.GOLD_BOLT, 10 * k, 0, 0) for k in range(1, 6)]
        with tempfile.TemporaryDirectory() as temp:
            (Path(temp) / "level_01").mkdir()
            (Path(temp) / "level_01/placements.json").write_text(json.dumps({"mobys": mobys}))
            result = points.level_points(1, Path(temp), most=2)
        self.assertEqual(result["path"], [[10.0, 0.0, 0.5], [20.0, 0.0, 0.5]])


if __name__ == "__main__":
    unittest.main()
