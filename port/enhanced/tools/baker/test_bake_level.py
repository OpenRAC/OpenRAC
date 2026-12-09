# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
import json
import io
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import bake_level as batch
import seed_regions as seeds
from test_seed_regions import gameplay


INSPECTION = '''game_version rac1-ntsc
level 1
probe_origin 0 0 0
probe_spacing 32 32 32
probe_dimensions 5 5 5
emissive_triangles 20
automatic_liquid_triangles 0
point_emitters 2
scene_hash 42
'''


class LevelBake(unittest.TestCase):
    def test_adaptive_density_settings_are_explicit_and_bounded(self):
        self.assertFalse(batch.RegionSettings().adaptive_density)
        for fields in ({'adaptive_density': 1}, {'adaptive_relative_error': .3},
                       {'adaptive_absolute_error': -.1}, {'adaptive_absolute_error': .2}):
            (self.level/'probe-bake.json').write_text(json.dumps({'version': 1, 'regions': fields}))
            with self.assertRaises(ValueError):
                batch.RegionSettings.load(self.level)
        (self.level/'probe-bake.json').write_text(json.dumps({
            'version': 1, 'regions': {'adaptive_density': True, 'adaptive_relative_error': .08}}))
        self.assertTrue(batch.RegionSettings.load(self.level).adaptive_density)
        self.assertEqual(batch.RegionSettings.load(self.level).adaptive_relative_error, .08)

    def test_coarse_bounds_mode_and_padding_are_validated(self):
        for fields in ({'coarse_bounds': 'invalid'}, {'coarse_bounds': 1}, {'coarse_padding': -1}):
            (self.level/'probe-bake.json').write_text(json.dumps({'version': 1, 'regions': fields}))
            with self.assertRaises(ValueError):
                batch.RegionSettings.load(self.level)

    def test_planning_settings_share_the_transport_profile(self):
        (self.level/'probe-bake.json').write_text(json.dumps({
            'version': 1, 'sky_intensity': .5, 'regions': {'padding': 12, 'max_regions': 512}}))
        settings = batch.RegionSettings.load(self.level)
        self.assertEqual(settings.padding, 12)
        self.assertEqual(settings.max_regions, 512)
        self.assertEqual(settings.coarse_bounds, 'local_regions')
        self.assertEqual(settings.coarse_padding, 128)
        (self.level/'probe-bake.json').write_text('{"version":1,"regions":[]}')
        with self.assertRaises(ValueError):
            batch.RegionSettings.load(self.level)

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.level = self.root/'level'
        self.level.mkdir()
        self.manifest = {'game': 'rac1', 'version': 'ntsc', 'level': 1,
                         'bake_inputs': {'gameplay': 'rac1-v1'}}
        (self.level/'manifest.json').write_text(json.dumps(self.manifest))
        (self.level/'bake-inputs').mkdir()
        (self.level/'bake-inputs/gameplay.bin').write_bytes(gameplay([1]))
        (self.level/'collision.glb').write_bytes(b'synthetic collision placeholder')
        (self.level/'placements.json').write_text(json.dumps({'mobys': [
            {'index': 7, 'class': 500, 'matrix': [0]*12+[40, 40, 60, 1]}]}))
        self.profile = {'dense_spacing': [4, 4, 4], 'probe_format_version': 4, 'bake_version': 1}
        self.output = self.root/'bake'
        self.calls = []
        water = patch.object(batch.prepare_water, 'prepare')
        self.water_prepare = water.start()
        self.addCleanup(water.stop)
        self.failure = None
        self.changed = False

    def run_native(self, command, **kwargs):
        self.calls.append(command)
        owner = self

        class Input(io.StringIO):
            def close(self):
                if not self.closed and process.returncode is None:
                    owner.sent_plan = json.loads(self.getvalue())
                    output = Path(command[command.index('--batch-output')+1])
                    request = owner.sent_plan
                    regions = [{'bounds': [0, 0, 0, 4, 4, 4], 'spacing': [4, 4, 4]}] \
                        if request['region_settings']['enabled'] else []
                    plan = dict(regions=regions, region_settings=request['region_settings'])
                    batch.write_json(output/'seed-plan.json', plan)
                    names = ['sparse'] + [f'region-{i:03d}' for i in range(len(regions))]
                    for name in names:
                        (output/(name+'.orpg')).write_bytes(b'fake native output')
                    if not owner.failure and not owner.changed:
                        registry = {'regions': [name+'.orpg' for name in names[1:]]}
                        batch.write_json(output/'regions.json', registry)
                        batch.write_json(output/'sparse.orpg.regions.json', registry)
                        batch.write_json(output/'bake-result.json', dict(
                            verified=True, **registry, probe_format_version=4, bake_version=1))
                    process.returncode = int(bool(owner.failure or owner.changed))
                super().close()

        class Process:
            def __init__(self):
                self.returncode = None
                self.terminated = False
                result = ('source level changed\n' if owner.changed else 'verification failed\n') \
                    if owner.failure or owner.changed else 'Probe batch complete\n'
                self.stdout = io.StringIO(INSPECTION+'Probe batch ready\n'+result)
                self.stdin = Input()

            def wait(self, **kwargs):
                return self.returncode

            def poll(self):
                return self.returncode

            def terminate(self):
                self.terminated = True
                self.returncode = -15

            kill = terminate

        process = Process()
        self.native = process
        return process

    def bake(self):
        # Python forwards the request; native CLI tests cover planning and registration semantics.
        with patch.object(batch.diagnostics, 'capture', return_value=json.dumps(self.profile)), \
             patch.object(batch.automatic_interiors, 'native_options', wraps=batch.automatic_interiors.native_options) as interiors, \
             patch.object(batch.subprocess, 'Popen', side_effect=self.run_native):
            result = batch.bake_level(self.level, self.output, Path('fake-baker'), options=['--rays', '16'])
            self.interiors_called = interiors.called
            return result

    def test_complete_bake_forwards_settings_and_uses_native_registration(self):
        sparse = self.bake()
        self.water_prepare.assert_called_once_with(
            self.level.resolve(), self.manifest, None, baker=Path('fake-baker').resolve())
        self.assertTrue(self.interiors_called)
        plan = json.loads((self.output/'seed-plan.json').read_text())
        self.assertTrue(plan['regions'])
        result = json.loads((self.output/'bake-result.json').read_text())
        self.assertTrue(result['verified'])
        self.assertEqual(result['probe_format_version'], 4)
        self.assertEqual(result['bake_version'], 1)
        registry = json.loads(Path(str(sparse)+'.regions.json').read_text())
        self.assertEqual(registry['regions'], result['regions'])
        self.assertEqual(len(registry['regions']), len(plan['regions']))
        self.assertEqual(len(self.calls), 1)
        self.assertIn('--batch-output', self.calls[0])
        self.assertEqual(self.sent_plan['type'], 'bake_level')
        self.assertEqual(self.sent_plan['scene_hash'], '42')
        self.assertEqual(self.sent_plan['profile'], self.profile)
        expected_settings = batch.asdict(batch.RegionSettings())
        del expected_settings['coverage_hints']
        self.assertEqual(self.sent_plan['region_settings'], expected_settings)
        self.assertEqual(Path(self.sent_plan['gameplay']), self.level/'bake-inputs/gameplay.bin')
        self.assertNotIn('regions', self.sent_plan)
        self.assertTrue(all('--rays' in call for call in self.calls))
        self.assertTrue(self.native.stdin.closed and self.native.stdout.closed)

    def test_authored_coverage_hints_are_forwarded_to_native_planning(self):
        hints = [dict(start=[0, 0, 1], end=[0, 0, 5],
                      horizontal_spacing=2, vertical_spacing=3)]
        (self.level/'probe-bake.json').write_text(json.dumps({
            'version': 1, 'regions': {'coverage_hints': hints},
        }))
        self.bake()
        self.assertEqual(self.sent_plan['region_settings']['coverage_hints'], hints)

    def test_failed_dense_verification_never_registers_partial_batch(self):
        self.failure = True
        with self.assertRaises(subprocess.CalledProcessError):
            self.bake()
        self.assertTrue((self.output/'seed-plan.json').exists())
        self.assertFalse((self.output/'regions.json').exists())
        self.assertFalse((self.output/'sparse.orpg.regions.json').exists())
        self.assertFalse((self.output/'bake-result.json').exists())

    def test_missing_planning_source_fails_before_opening_the_native_process(self):
        (self.level/'bake-inputs/gameplay.bin').unlink()
        with self.assertRaises(OSError):
            self.bake()
        self.assertFalse(self.output.exists())

    def test_cli_forwards_thread_limit(self):
        with patch('sys.argv', ['bake_level.py', '--level-dir', str(self.level),
                               '--output-dir', str(self.output), '--threads', '2']), \
             patch.object(batch, 'bake_level') as bake:
            batch.main()
        self.assertEqual(bake.call_args.kwargs['options'], ['--threads', '2'])

    def test_source_change_never_registers(self):
        self.changed = True
        with self.assertRaises(subprocess.CalledProcessError):
            self.bake()
        self.assertFalse((self.output/'sparse.orpg.regions.json').exists())

    def test_sparse_only_level_does_not_require_gameplay(self):
        (self.level/'probe-bake.json').write_text(
            '{"version":1,"regions":{"enabled":false,"interior_lighting":false}}')
        (self.level/'bake-inputs/gameplay.bin').unlink()
        sparse = self.bake()
        self.assertEqual(json.loads(Path(str(sparse)+'.regions.json').read_text()), {'regions': []})
        self.assertFalse(self.sent_plan['region_settings']['enabled'])
        self.assertFalse(self.interiors_called)

    def test_sparse_only_can_still_generate_interior_lighting(self):
        (self.level/'probe-bake.json').write_text('{"version":1,"regions":{"enabled":false}}')
        self.bake()
        self.assertTrue(self.interiors_called)
        self.assertFalse(self.sent_plan['region_settings']['enabled'])

    def test_existing_outputs_and_recursive_sources_rejected(self):
        self.output.mkdir()
        (self.output/'keep').write_text('previous experiment')
        with self.assertRaisesRegex(ValueError, 'new output directory'):
            self.bake()
        self.assertEqual((self.output/'keep').read_text(), 'previous experiment')
        self.output = self.level/'recursive-output'
        with self.assertRaisesRegex(ValueError, 'outside the source'):
            self.bake()

    def test_missing_gameplay_fails_before_baking(self):
        manifest = {key: value for key, value in self.manifest.items() if key != 'bake_inputs'}
        with self.assertRaisesRegex(ValueError, 're-extract'):
            seeds.read_gameplay(self.level, manifest)
        manifest['bake_inputs'] = {'gameplay': 'unknown'}
        with self.assertRaisesRegex(ValueError, 'unsupported'):
            seeds.read_gameplay(self.level, manifest)

    def test_full_runtime_region_capacity(self):
        self.assertEqual(batch.RegionSettings.load(self.level).max_regions, 1024)
        (self.level/'probe-bake.json').write_text(json.dumps({'version': 1, 'regions': {'max_regions': 1024}}))
        self.assertEqual(batch.RegionSettings.load(self.level).max_regions, 1024)

    def test_invalid_level_planning_settings(self):
        for fields in ({'max_regions': 1025}, {'max_probes': 32}, {'enabled': 1},
                       {'geometry_max_rise': 0}, {'padding': float('nan')}, {'typo': 1}):
            (self.level/'probe-bake.json').write_text(json.dumps({'version': 1, 'regions': fields}))
            with self.assertRaises(ValueError):
                batch.RegionSettings.load(self.level)
