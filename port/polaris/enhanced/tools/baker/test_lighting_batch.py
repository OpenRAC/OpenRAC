# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Batch failures and incomplete coverage must remain visible across level boundaries."""
import hashlib
import json
from pathlib import Path
import tempfile
import subprocess
import sys
import unittest
from unittest.mock import patch

from lighting_batch import audit_batch, audit_level, discover


class LightingBatchTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.levels, self.bakes = self.root/"levels", self.root/"bakes"
        self.levels.mkdir()
        self.bakes.mkdir()
        self.output = self.root/"review"
        self.baker = self.root/"baker"
        self.baker.write_bytes(b"native identity fixture")

    def run_batch(self, **kwargs):
        return audit_batch(self.levels, self.bakes, self.output, self.baker, progress=lambda _: None, **kwargs)

    def write(self, path, value):
        path.write_text(json.dumps(value), encoding="utf-8")

    def scene(self, number, empty=False):
        level, bake = self.levels/f"level_{number:02}", self.bakes/f"level_{number:02}"
        level.mkdir()
        bake.mkdir()
        self.write(level/"manifest.json", dict(level=number, stats=dict(triangles=0 if empty else 1)))
        self.write(bake/"bake-result.json", dict(version=1, verified=True, empty=empty))
        self.write(bake/"openrac-bake.json", dict(
            manifest_sha256=hashlib.sha256((level/"manifest.json").read_bytes()).hexdigest()))
        return level, bake

    def test_discovery_includes_missing_scheduled_and_export_only_levels(self):
        self.scene(1)
        (self.levels/"level_02").mkdir()
        self.write(self.bakes/"bake-all-result.json", dict(version=1, levels=[dict(level="level_03")]))
        self.assertEqual(discover(self.levels, self.bakes, None), ["level_01", "level_02", "level_03"])
        summary = self.run_batch(selected=[3])
        self.assertEqual(summary["statuses"], {"failed": 1})
        self.assertTrue(summary["complete"])

    def test_failure_continues_and_checkpoint_retains_pending_work(self):
        self.scene(1)
        self.scene(2)
        observed = []

        def audit(level, *args):
            snapshot = json.loads((self.output/"summary.json").read_text())
            observed.append([row["status"] for row in snapshot["levels"]])
            if level.name == "level_01":
                raise ValueError("stale input")
            return dict(status="audited", expected_gi_support="dense",
                        gi_counts=dict(missing=2, sparse=3, dense=5, mixed=0))

        with patch("lighting_batch.audit_level", side_effect=audit):
            summary = self.run_batch()
        self.assertEqual(observed, [["pending", "pending"], ["failed", "pending"]])
        self.assertEqual(summary["statuses"], {"failed": 1, "audited": 1})
        self.assertEqual(summary["gi_counts"]["missing"], 2)
        self.assertEqual(summary["gi_counts_by_expected_support"]["dense"]["sparse"], 3)
        self.assertEqual(summary["levels"][0]["error"], "stale input")
        self.assertEqual(json.loads((self.output/"summary.json").read_text()), summary)

    def test_existing_output_and_input_overlap_are_rejected(self):
        self.scene(1)
        self.output.mkdir()
        sentinel = self.output/"keep.txt"
        sentinel.write_text("preserve")
        with self.assertRaises(FileExistsError):
            self.run_batch()
        self.assertEqual(sentinel.read_text(), "preserve")
        with self.assertRaisesRegex(ValueError, "separate"):
            audit_batch(self.levels, self.bakes, self.levels/"review", self.baker)

    def test_empty_requires_verified_matching_zero_geometry_export(self):
        level, bake = self.scene(95, empty=True)
        row = audit_level(level, bake, self.output, self.baker, 32)
        self.assertEqual(row["status"], "empty")
        self.write(level/"manifest.json", dict(level=95, stats=dict(triangles=1)))
        with self.assertRaisesRegex(ValueError, "zero-geometry"):
            audit_level(level, bake, self.output, self.baker, 32)

    def test_findings_preserve_receiver_geometry_and_separate_reflections(self):
        level, bake = self.scene(1)
        receiver = dict(position=[1, 2, 3], normal=[-1, 0, 0], basin=4)
        request = dict(receivers=[receiver], selection=dict(total_basins=6, basins_with_receivers=1,
                                                          unvisited_basins=[0, 1, 2, 3, 5]))
        audit = dict(identity=dict(game_version="rac2-ntsc", level=1), warnings=[],
                     reflections=dict(surfaces=dict(uncovered_area=123)),
                     gi=dict(usable_support=dict(counts=dict(missing=0, sparse=1, dense=0, mixed=0),
                                                samples=[dict(index=0, views=[dict(support="sparse")])])))
        with patch("lighting_batch.make_receivers", return_value=request), \
                patch("lighting_batch.audit_bake", return_value=audit):
            row = audit_level(level, bake, self.output, self.baker, 32)
        self.assertEqual(row["status"], "audited")
        self.assertEqual(row["gi_review_receivers"], 1)
        findings = json.loads((self.output/"findings.json").read_text())
        self.assertEqual(findings["issues"][0]["position"], receiver["position"])
        self.assertEqual(findings["issues"][0]["normal"], receiver["normal"])
        self.assertEqual(findings["unvisited_basins"], [0, 1, 2, 3, 5])
        self.assertEqual(findings["reflections"]["surfaces"]["uncovered_area"], 123)

    def test_rejects_unverified_bake_and_unsafe_schedule(self):
        level, bake = self.scene(1)
        self.write(bake/"bake-result.json", dict(version=1, verified=False))
        with self.assertRaisesRegex(ValueError, "verified"):
            audit_level(level, bake, self.output, self.baker, 32)
        self.write(self.bakes/"bake-all-result.json", dict(version=1, levels=[dict(level="../other")]))
        with self.assertRaisesRegex(ValueError, "invalid batch"):
            self.run_batch()
        self.assertFalse(self.output.exists())

    def test_cli_exit_status_distinguishes_completed_empty_and_missing_scene(self):
        self.scene(95, empty=True)
        for number, expected in ((95, 0), (3, 1)):
            output = self.root/f"review-{number}"
            run = subprocess.run([sys.executable, str(Path(__file__).with_name("lighting_review.py")),
                                  "batch", str(self.levels), str(self.bakes), str(output),
                                  "--baker", str(self.baker), "--level", str(number)],
                                 capture_output=True, text=True)
            self.assertEqual(run.returncode, expected, run.stderr)
            self.assertTrue(json.loads((output/"summary.json").read_text())["complete"])

    def test_scene_sparse_support_is_expected_but_missing_support_remains_a_finding(self):
        level, bake = self.scene(5)
        receivers = [dict(position=[i, 2, 3], normal=[1, 0, 0]) for i in range(2)]
        request = dict(receivers=receivers, selection=dict(total_basins=None, basins_with_receivers=None,
                                                         unvisited_basins=None, method="scene"))
        support = dict(counts=dict(sparse=1, missing=1), samples=[
            dict(index=i, views=[dict(support=kind)]) for i, kind in enumerate(("sparse", "missing"))])
        coverage = [dict(group=0, side="interior", covered=4, samples=5, misses=[[7, 8, 9]])]
        audit = dict(identity=dict(level=5), warnings=[], reflections={},
                     gi=dict(expected_support="sparse", usable_support=support,
                             structure_placement=dict(coverage=coverage)))
        with patch("lighting_batch.make_receivers", return_value=request), \
                patch("lighting_batch.audit_bake", return_value=audit):
            row = audit_level(level, bake, self.output, self.baker, 32)
        self.assertEqual(row["gi_review_receivers"], 1)
        findings = json.loads((self.output/"findings.json").read_text())
        self.assertEqual([i["receiver_index"] for i in findings["issues"]], [1])
        self.assertEqual(findings["structure_coverage"], coverage)


if __name__ == "__main__":
    unittest.main()
