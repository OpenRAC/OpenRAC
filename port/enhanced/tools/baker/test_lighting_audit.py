# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Final-asset audits must not turn preliminary bounds or missing evidence into GI coverage."""
import gzip
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from lighting_audit import audit_bake
from lighting_review import compare_runs, load_run


class LightingAuditTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.result = dict(version=1, verified=True, game_version="rac2-ntsc", level=2,
                           scene_hash=123, sparse="sparse.orpg", regions=["region-000.orpg"],
                           probe_format_version=10, bake_version=5, environment="environment.orpe")
        self.write("bake-result.json", self.result)
        self.write("sparse.orpg.regions.json", {"regions": self.result["regions"]})
        # A rolled/pitched grid, described by real little-endian format-10 header bytes.
        header = struct.pack("<4I", 0x5047524f, 10, 5, 9) + b"rac2-ntsc"
        header += struct.pack("<IQQ3f6f3f4If", 2, 123, 456, 10, 20, 30,
                              0, 1, 0, 1, 0, 1, 4, 4, 2, 3, 4, 5, 8, 20)
        for name in ("sparse.orpg", "region-000.orpg"):
            (self.root / name).write_bytes(header)
        (self.root / "environment.orpe").write_bytes(b"reflection asset")
        self.write("spatial-watershed.json", dict(version=3, experimental=False,
                   placement_source="layered_watershed", basins=[{"id": 8}], portals=[]))
        self.write("placement-islands.json", dict(version=1, method="layered_watershed",
                   samples=[[1, 2, 3, 8, 4, False]], volumes={"region-000.orpg": [8]}))
        self.write("environment-placement-report.json", dict(version=2, validation_samples=5,
                   uncovered=[], uncovered_owners=[], placement_conflicts=[], tolerated_misses=[],
                   surface_coverage=dict(version=3, read_only=True, relevant_area=100,
                                         covered_area=30, weak_area=20, uncovered_area=50)))
        self.write("seed-plan.json", dict(game_version="rac2-ntsc", level=2,
                   placement_algorithm=5, regions=[], dense_resident_bytes=0, emission={}))
        self.write("interior-lights-report.json", {"lights": []})
        self.inference = dict(format=1, game="rac2-ntsc", level=2, source_sha256="same",
                              height=2, regions=[dict(id=4, labels=[1])],
                              cells=[[0, 0, 0, 4, 0]])
        self.write("interior-inference.json", self.inference)

    def write(self, name, value):
        (self.root / name).write_text(json.dumps(value), encoding="utf-8")

    def test_final_registry_overrides_empty_plan_and_ignores_stale_files(self):
        (self.root / "region-999.orpg").write_bytes(b"stale")
        audit = audit_bake(self.root, Path("unused-for-uncompressed-files"))
        self.assertEqual(audit["gi"]["registered_dense_grids"], 1)
        self.assertIsNone(audit["gi"]["usable_support"])
        self.assertEqual(audit["gi"]["grids"][1]["basins"], [8])
        header = audit["gi"]["grids"][1]["header"]
        self.assertEqual(header["origin"], [10, 20, 30])
        self.assertEqual(header["dimensions"], [3, 4, 5])
        for key in ("orientation", "pitch", "roll"):
            self.assertEqual(header[key], [0, 1])
        self.assertFalse(audit["verification"]["payloads_reverified"])

    def test_scene_strategy_requires_explicit_disabled_dense_placement(self):
        self.write("openrac-bake.json", dict(profile=dict(strategy="scene"), regions=dict(enabled=False)))
        self.result["regions"] = []
        self.write("bake-result.json", self.result)
        self.write("sparse.orpg.regions.json", dict(regions=[]))
        (self.root/"spatial-watershed.json").unlink()
        (self.root/"placement-islands.json").unlink()
        audit = audit_bake(self.root)
        self.assertEqual(audit["gi"]["expected_support"], "sparse")
        self.assertTrue(any("not applicable" in warning for warning in audit["warnings"]))
        self.write("openrac-bake.json", dict(profile=dict(strategy="gameplay"), regions=dict(enabled=False)))
        self.assertEqual(audit_bake(self.root)["gi"]["expected_support"], "dense")

    def test_compressed_headers_use_existing_native_reader(self):
        path = self.root / "region-000.orpg"
        header = path.read_bytes()
        path.write_bytes(b"\x04\x22\x4d\x18compressed")
        with patch("seed_regions.subprocess.check_output", return_value=header.hex()) as native:
            audit_bake(self.root, Path("native-baker"))
        self.assertEqual(native.call_args.args[0][1:], ["--probe-header-bytes", str(path.resolve())])

    def test_scene_audit_keeps_registered_dense_structure_coverage(self):
        self.write("openrac-bake.json", dict(profile=dict(strategy="scene"), regions=dict(enabled=False)))
        (self.root/"spatial-watershed.json").unlink()
        (self.root/"placement-islands.json").unlink()
        self.result["structure_placement"] = "structure-placement.json"
        self.write("bake-result.json", self.result)
        coverage = [dict(group=0, side="interior", covered=2, samples=3, misses=[[1, 2, 3]])]
        grid = dict(group=0, side="interior", asset="region-000.orpg", valid=5, planned=5)
        report = dict(version=1, method="spatial_watershed", coverage=coverage, baked_grids=[grid])
        self.write("structure-placement.json", report)
        gi = audit_bake(self.root)["gi"]
        self.assertEqual(gi["expected_support"], "sparse")
        self.assertEqual(gi["registered_dense_grids"], 1)
        self.assertEqual(gi["structure_placement"]["coverage"], coverage)
        grid["asset"] = "region-999.orpg"
        self.write("structure-placement.json", report)
        with self.assertRaisesRegex(ValueError, "final region registry"):
            audit_bake(self.root)

    def test_reflection_receiver_success_does_not_hide_surface_misses(self):
        reflection = audit_bake(self.root)["reflections"]
        self.assertEqual(reflection["receivers"]["uncovered"], 0)
        self.assertEqual(reflection["surfaces"]["uncovered_area"], 50)
        (self.root / "environment-placement-report.json").unlink()
        reflection = audit_bake(self.root)["reflections"]
        self.assertIsNone(reflection["receivers"])
        self.assertIsNone(reflection["surfaces"])

    def test_compare_suppresses_false_coverage_and_reports_changed_sample_set(self):
        before = load_run(self.root)
        self.assertEqual(before["regions"], 1)
        self.assertIsNone(before["samples"][0, 0, 0][2])
        self.inference["cells"].append([1, 0, 0, 4, 0])
        self.write("interior-inference.json", self.inference)
        compared = compare_runs(before, load_run(self.root))
        self.assertIsNone(compared["dense_bounds"])
        self.assertEqual(compared["matched_cells"], 1)
        self.assertEqual(compared["unmatched_cells"]["candidate_only"], [(1, 0, 0)])

    def test_compressed_diagnostics_preserve_the_audit(self):
        expected = audit_bake(self.root)
        for name in ("spatial-watershed.json", "environment-placement-report.json"):
            path = self.root / name
            path.with_suffix(".json.gz").write_bytes(gzip.compress(path.read_bytes()))
            path.unlink()
        self.assertEqual(audit_bake(self.root), expected)

    def test_runtime_brick_audit_does_not_report_fallback_as_live_support(self):
        self.result["brick_lookup"] = "probe-bricks-standalone.orpb"
        self.write("bake-result.json", self.result)
        (self.root / self.result["brick_lookup"]).write_bytes(b"registered brick lookup")
        audit = audit_bake(self.root)
        self.assertEqual(audit["gi"]["expected_support"], "bricks")
        self.assertIsNone(audit["gi"]["usable_support"])
        self.assertTrue(any("fallback" in warning for warning in audit["warnings"]))
        with self.assertRaisesRegex(ValueError, "cannot sample the packaged brick lookup"):
            audit_bake(self.root, gi_receivers=self.root / "receivers.json")

    def test_rejects_inconsistent_or_unverified_registration(self):
        self.write("sparse.orpg.regions.json", {"regions": []})
        with self.assertRaisesRegex(ValueError, "registry disagrees"):
            audit_bake(self.root)
        self.result["verified"] = False
        self.write("bake-result.json", self.result)
        with self.assertRaisesRegex(ValueError, "verified"):
            audit_bake(self.root)

    def test_rejects_missing_or_unsafe_registered_assets(self):
        (self.root / "region-000.orpg").unlink()
        with self.assertRaisesRegex(ValueError, "missing, empty"):
            audit_bake(self.root)
        for name in ("../outside.orpg", "/absolute.orpg", "C:\\outside.orpg"):
            self.result["regions"] = [name]
            self.write("bake-result.json", self.result)
            self.write("sparse.orpg.regions.json", {"regions": [name]})
            with self.assertRaisesRegex(ValueError, "invalid registered"):
                audit_bake(self.root)

    def test_rejects_grid_from_another_level(self):
        self.result["level"] = 3
        self.write("bake-result.json", self.result)
        with self.assertRaisesRegex(ValueError, "identity disagrees"):
            audit_bake(self.root, Path("baker"))

    def test_rejects_prototypes_and_unknown_versions(self):
        for change in ({"experimental": True}, {"version": 99}):
            self.write("spatial-watershed.json", dict(version=3, experimental=False,
                       placement_source="layered_watershed") | change)
            with self.assertRaises(ValueError):
                audit_bake(self.root)

    def test_cli_writes_utf8_and_preserves_existing_report(self):
        output = self.root / "audit.json"
        command = [sys.executable, str(Path(__file__).with_name("lighting_review.py")),
                   "audit", str(self.root), "--output", str(output)]
        created = subprocess.run(command, capture_output=True, text=True)
        self.assertEqual(created.returncode, 0, created.stderr)
        original = output.read_bytes()
        self.assertEqual(json.loads(original.decode("utf-8"))["gi"]["registered_dense_grids"], 1)
        refused = subprocess.run(command, capture_output=True, text=True)
        self.assertNotEqual(refused.returncode, 0)
        self.assertEqual(output.read_bytes(), original)

    def test_native_support_is_separate_from_reflection_evidence(self):
        receivers = self.root / 'receivers.json'
        with self.assertRaisesRegex(ValueError, 'requires --baker'):
            audit_bake(self.root, gi_receivers=receivers)
        report = dict(version=1, game_version='rac2-ntsc', level=2, scene_hash='123',
                      counts=dict(missing=3, sparse=2, dense=0, mixed=0))
        with patch('lighting_audit.subprocess.run', return_value=subprocess.CompletedProcess(
            [], 0, stdout=json.dumps(report))) as native:
            audit = audit_bake(self.root, Path('baker'), receivers)
        self.assertEqual(audit['gi']['usable_support']['counts']['missing'], 3)
        self.assertEqual(audit['reflections']['receivers']['uncovered'], 0)
        self.assertIn('--audit-gi', native.call_args.args[0])
        self.assertEqual(native.call_args.args[0][-1], str(receivers.resolve()))


if __name__ == "__main__":
    unittest.main()
