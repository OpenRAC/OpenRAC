# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Headless native launcher-flow regressions using synthetic exported rooms, never retail data."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import struct
import sys
import tempfile
import unittest
import zlib

import bake_level
import diagnostics
import seed_regions
from lighting_audit import report_bytes
from test_baker_cli import emission_mesh, exported_room

BAKER = Path(sys.argv.pop(1)).resolve() if __name__ == '__main__' and len(sys.argv) > 1 else None
ROOT = Path(__file__).resolve().parents[5]


@unittest.skipUnless(BAKER, 'requires the native enhanced baker')
class NativePipeline(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='native pipeline ')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.exports = self.root/'exports'
        self.exports.mkdir()
        self.cache = self.root/'cache'
        self.levels = []
        for index in range(2):
            parent = self.root/str(index)
            parent.mkdir()
            level, _, _ = exported_room(parent, level=self.exports/f'level_{index:02}')
            manifest = json.loads((level/'manifest.json').read_text())
            manifest['level'] = 8  # A gameplay level without shipped emission or water recipes.
            manifest['collision'] = 'collision.glb'  # Normal levels explicitly declare floor geometry.
            (level/'manifest.json').write_text(json.dumps(manifest))
            (level/'probe-bake.json').write_text(json.dumps(dict(version=1,
                regions=dict(enabled=False,interior_lighting=False))))
            self.levels.append(level)

    def command(self, *extra):
        return [str(BAKER),'--bake-all','--levels-dir',str(self.exports),'--output-dir',str(self.cache),
                '--update','--jobs','2','--threads','2','--rays','16','--bounces','0',
                '--profiles-dir',str(ROOT/'port/polaris/enhanced/lighting/profiles'),*map(str,extra)]

    def run_bake(self, *extra, success=True):
        result = subprocess.run(self.command(*extra),capture_output=True,text=True,timeout=40)
        if success:
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        else:
            self.assertNotEqual(result.returncode,0,result.stdout)
        return result

    def test_authored_ceiling_emitters_are_reported_without_inferred_lights(self):
        profile = self.levels[0]/'probe-bake.json'
        data = json.loads(profile.read_text())
        data['area_lights'] = [{'position': [0, 0, 4], 'axis_u': [1, 0, 0], 'axis_v': [0, -1, 0],
                                'radiance': [2, 4, 1], 'upward_scale': .5, 'downward_offset': 1}]
        profile.write_text(json.dumps(data))
        self.run_bake()
        report = json.loads((self.cache/'level_00'/'interior-lights-report.json').read_text())
        self.assertEqual(report['lights'], [])
        downward, upward = report['emitters']
        self.assertEqual(downward['position'], [0, 0, 3])
        self.assertEqual(upward['position'], downward['position'])
        self.assertEqual(upward['axis_v'], [0, 1, 0])
        self.assertEqual(upward['radiance'], [1, 2, .5])

    def test_placed_mobys_light_the_rooms_of_up_your_arsenal_only(self):
        """Its levels mostly have no lighting transition: a room without one baked black."""
        gameplay = bytearray(0x1a0)
        struct.pack_into('<I', gameplay, 0x4c, 0x100)
        struct.pack_into('<I', gameplay, 0x100, 1)
        struct.pack_into('<3f', gameplay, 0x110 + 0x40, 0, 0, 0)
        struct.pack_into('<4i', gameplay, 0x110 + 0x74, 74, 76, 81, 4)
        for level, game in zip(self.levels, ('rac3', 'rac2')):
            (level/'bake-inputs/gameplay.bin').write_bytes(gameplay)
            manifest = json.loads((level/'manifest.json').read_text())
            manifest.update(game=game, version='pal' if game == 'rac3' else 'ntsc')
            (level/'manifest.json').write_text(json.dumps(manifest))
            (level/'probe-bake.json').write_text(json.dumps(dict(version=1,
                regions=dict(enabled=False, interior_lighting=True))))
        self.run_bake()
        lit, dark = [json.loads((level/'probe-interiors.json').read_text())['samples'] for level in self.levels]
        self.assertTrue(lit)
        self.assertEqual({(s['light_set'], *s['ambient']) for s in lit}, {(4, 74, 76, 81)})
        self.assertEqual(dark, [])
        stamps = [json.loads((self.cache/level.name/'openrac-bake.json').read_text()) for level in self.levels]
        self.assertEqual(stamps[0]['placed_lighting_revision'], 1)
        self.assertNotIn('placed_lighting_revision', stamps[1])

    def test_log_build_identity_survives_packaging_and_appended_retries(self):
        """Main and per-level logs identify the compiled baker and each calling launcher."""
        prefix = 'Probe build context: '
        for version in ('0.9-test', '0.10-test'):
            env = dict(os.environ, OPENRAC_LAUNCHER_VERSION=version)
            result = subprocess.run(self.command(), capture_output=True, text=True, env=env, timeout=40)
            self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
            context = json.loads(next(s[len(prefix):] for s in result.stdout.splitlines() if s.startswith(prefix)))
            self.assertEqual(context['launcher_version'], version)
            self.assertTrue(context['baker_version'])
            self.assertTrue(context['baker_commit'])
        text = (self.cache/'probe-bake.log').read_text(encoding='utf-8')
        contexts = [json.loads(s[len(prefix):]) for s in text.splitlines() if s.startswith(prefix)]
        self.assertEqual([c['launcher_version'] for c in contexts], ['0.9-test', '0.10-test'])
        for index in range(2):
            log = (self.cache/f'level_{index:02}'/'batch.log').read_text(encoding='utf-8')
            self.assertIn(prefix, log)
            self.assertIn('0.9-test', log)

    def test_launcher_log_presents_level_milestones_and_keeps_diagnostics(self):
        env = dict(os.environ, OPENRAC_LAUNCHER_VERSION='test-launcher')
        result = subprocess.run(self.command(), capture_output=True, text=True, env=env, timeout=40)
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
        self.assertIn('Enhanced lighting | 2 levels', result.stdout)
        for index in range(2):
            label = f'level_{index:02}'
            self.assertIn(f'{label} | Preparing level data', result.stdout)
            self.assertIn(f'{label} | Scene ready', result.stdout)
            self.assertIn(f'{label} | Baking sparse GI', result.stdout)
            self.assertIn(f'{label}: baked', result.stdout)
            log = (self.cache/label/'batch.log').read_text(encoding='utf-8')
            self.assertIn('probe_format_version ', log)
            self.assertIn('Probes ', log)
        self.assertNotIn('probe_format_version ', result.stdout)
        self.assertNotIn('Terrain centroid coverage ', result.stdout)
        self.assertIn('Lighting ready | 2 baked | ', result.stdout)
        self.assertEqual(result.stdout.count('openrac-output: '), 1)
        progress = [float(line.removeprefix('Lighting ').removesuffix('%'))
                    for line in result.stdout.splitlines()
                    if line.startswith('Lighting ') and line.endswith('%')]
        self.assertEqual(progress[0], 0)
        self.assertEqual(progress[-1], 100)
        self.assertEqual(progress, sorted(progress))
        log = (self.cache/'probe-bake.log').read_text(encoding='utf-8')
        self.assertIn('probe_format_version ', log)
        self.assertIn('Terrain centroid coverage ', log)

    def test_native_flow_never_starts_python_for_normal_exports_and_reuses_cache(self):
        (self.levels[0]/'bake-inputs/gameplay.bin').unlink()
        self.run_bake()
        paths = [self.cache/f'level_{i:02}'/'sparse.orpg' for i in range(2)]
        before = [p.stat().st_mtime_ns for p in paths]
        result = self.run_bake()
        self.assertEqual(before,[p.stat().st_mtime_ns for p in paths])
        self.assertEqual(result.stdout.count('up to date'),2)
        records = json.loads((self.cache/'bake-all-result.json').read_text())['levels']
        self.assertTrue(all(row['verified'] and row['kept'] for row in records))

        # The launcher checks the digest of --print-profile to decide whether lighting is ready.
        profile = subprocess.check_output([
            str(BAKER), '--level-dir', str(self.levels[0]), '--print-profile',
            '--rays', '16', '--bounces', '0',
        ], text=True, timeout=20).strip()
        self.assertEqual(json.loads(profile)['playable_surface_coverage_version'], 1)
        stamp_path = paths[0].parent/'openrac-bake.json'
        stamp = json.loads(stamp_path.read_text())
        self.assertEqual(stamp['baker_profile_sha256'], hashlib.sha256(profile.encode()).hexdigest())
        old_profile = profile.replace(',"playable_surface_coverage_version":1', '')
        stamp['profile'] = json.loads(old_profile)
        stamp['baker_profile_sha256'] = hashlib.sha256(old_profile.encode()).hexdigest()
        stamp_path.write_text(json.dumps(stamp))
        self.assertIn('level_00: baked', self.run_bake().stdout)
        self.assertEqual(before[1], paths[1].stat().st_mtime_ns)
        before[0] = paths[0].stat().st_mtime_ns

        (self.levels[0]/'placements.json').write_text('{"ties":[],"shrubs":[],"mobys":[]}\n')
        self.run_bake()
        self.assertNotEqual(before[0],paths[0].stat().st_mtime_ns)
        self.assertEqual(before[1],paths[1].stat().st_mtime_ns)

    def test_directional_override_is_always_used_and_stamped(self):
        directional = self.levels[0]/'directional-lighting.json'
        profile = dict(version=1, fill_light=False, main=dict(intensity=1, colour=[1, 1, 1],
                                                              direction=[0, 0, -1]))
        self.run_bake()
        stamp_path = self.cache/'level_00/openrac-bake.json'
        self.assertNotIn('directional_lighting_sha256', json.loads(stamp_path.read_text()))

        for intensity in (1, 2):
            profile['main']['intensity'] = intensity
            if intensity == 2:
                profile['bake'] = False  # Legacy opt-outs no longer suppress the override.
            directional.write_text(json.dumps(profile))
            result = self.run_bake()
            self.assertIn('level_00: baked', result.stdout)
            self.assertIn('level_01: up to date', result.stdout)
            stamp = json.loads(stamp_path.read_text())
            self.assertEqual(stamp['directional_lighting_sha256'],
                             hashlib.sha256(directional.read_bytes()).hexdigest())
            self.assertIn(f'primary_directional_colour {intensity} {intensity} {intensity}',
                          (stamp_path.parent/'batch.log').read_text(encoding='utf-8'))

    def test_runtime_package_omits_diagnostics_by_default(self):
        self.run_bake()
        (self.cache/'level_00'/'extra-preview.txt').write_text('debug details')
        for keep_diagnostics in (False, True):
            output = self.root/f'runtime-{keep_diagnostics}'
            extra = ['--with-diagnostics'] if keep_diagnostics else []
            packed = subprocess.run(
                [str(BAKER), '--pack-runtime-bake', str(self.cache), str(output), *extra],
                capture_output=True, text=True, timeout=20)
            self.assertEqual(packed.returncode, 0, packed.stdout + packed.stderr)
            level = output/'level_00'
            self.assertTrue((level/'runtime-bake.json').is_file())
            self.assertEqual((level/'extra-preview.txt').exists(), keep_diagnostics)
            self.assertEqual((level/'sparse.orpg').read_bytes(),
                             (self.cache/'level_00'/'sparse.orpg').read_bytes())

    def test_runtime_package_keeps_verified_mod_destinations(self):
        mods = self.root/'mods'
        destination = mods/'destinations'/'test-ship'/'level_00'
        destination.mkdir(parents=True)
        shutil.copyfile(self.levels[0]/'probe-bake.json', destination/'probe-bake.json')
        campaign = mods/'level_01'
        campaign.mkdir()
        shutil.copyfile(self.levels[1]/'probe-bake.json', campaign/'probe-bake.json')
        (mods/'destinations.json').write_text(json.dumps({
            'destinations': [{'id': 'test-ship', 'level': 0}],
        }))
        self.run_bake('--mods-dir', mods)
        key = subprocess.check_output([str(BAKER), '--print-mod-key', str(destination)],
                                      text=True, timeout=20).strip()
        relative = Path('variants')/key/'level_00'
        campaign_key = subprocess.check_output([str(BAKER), '--print-mod-key', str(campaign)],
                                               text=True, timeout=20).strip()
        campaign_relative = Path('variants')/campaign_key/'level_01'
        report = self.cache/'bake-all-result.json'
        batch = json.loads(report.read_text())
        row = next(row for row in batch['levels'] if row['level'] == 'test-ship/level_00')
        self.assertEqual(row['variant'], key)
        for legacy in (False, True):
            output = self.root/f'runtime-mods-{legacy}'
            if legacy:
                for item in batch['levels']:
                    item.pop('variant', None)
                report.write_text(json.dumps(batch))
            packed = subprocess.run([str(BAKER), '--pack-runtime-bake', str(self.cache), str(output)],
                                    capture_output=True, text=True, timeout=20)
            self.assertEqual(packed.returncode, 0, packed.stdout + packed.stderr)
            self.assertEqual((output/relative/'sparse.orpg').read_bytes(),
                             (self.cache/relative/'sparse.orpg').read_bytes())
            self.assertTrue((output/relative/'runtime-bake.json').is_file())
            self.assertTrue((output/campaign_relative/'runtime-bake.json').is_file())

    def test_mod_directional_profile_overrides_baked_base_lights(self):
        level = self.levels[0]
        mods = self.root/'mods'
        override = mods/'level_00'
        override.mkdir(parents=True)
        name = 'directional-lighting.json'
        (level/name).write_text('{"version":1,"fill_light":false,"main":{"colour":[1,0,0]}}')
        self.run_bake('--mods-dir', mods)
        key = subprocess.check_output([str(BAKER), '--print-mod-key', str(override)], text=True).strip()
        asset = self.cache/'variants'/key/'level_00/sparse.orpg'
        verify = [str(BAKER), '--level-dir', str(level), '--level-overrides', str(override),
                  '--rays', '16', '--bounces', '0', '--verify', str(asset)]
        self.assertEqual(subprocess.run(verify, capture_output=True, timeout=20).returncode, 0)

        (override/name).write_text('{"version":1,"fill_light":false,"main":{"colour":[0,1,0]}}')
        stale = subprocess.run(verify, capture_output=True, text=True, timeout=20)
        self.assertIn('stale probe scene', stale.stderr)
        self.assertIn('level_00: baked', self.run_bake('--mods-dir', mods).stdout)
        updated_key = subprocess.check_output([str(BAKER), '--print-mod-key', str(override)],
                                              text=True).strip()
        self.assertNotEqual(updated_key, key)
        updated_asset = self.cache/'variants'/updated_key/'level_00/sparse.orpg'
        stamp = json.loads((updated_asset.parent/'openrac-bake.json').read_text())
        self.assertEqual(stamp['mod_directional_lighting_sha256'],
                         hashlib.sha256((override/name).read_bytes()).hexdigest())
        self.assertEqual(subprocess.run([*verify[:-1], str(updated_asset)], capture_output=True,
                                        timeout=20).returncode, 0)
        (override/name).unlink()
        self.assertIn('level_00: up to date', self.run_bake('--mods-dir', mods).stdout)

    def test_cutscene_camera_changes_rebuild_bricks_and_preserve_views_across_a_wall(self):
        level = self.levels[0]
        room_root = self.root/'camera-room'
        room_root.mkdir()
        wall = [((2,-5,0),(2,5,0),(2,5,5)), ((2,-5,0),(2,5,5),(2,-5,5))]
        room, _, _ = exported_room(room_root, extra_triangles=wall)
        shutil.copyfile(room/'collision.glb', level/'collision.glb')
        matrix = [1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]
        (level/'placements.json').write_text(json.dumps(dict(ties=[],shrubs=[],mobys=[
            dict(index=0,**{'class':0},matrix=matrix)])))
        (level/'probe-bake.json').write_text(json.dumps(dict(version=1,
            regions=dict(enabled=False,interior_lighting=False),
            environment_probes=dict(resolution=4,filter_samples=1,maximum_probes=16))))
        cameras = level/'bake-inputs/cutscene-cameras.json'
        cameras.write_text('{"positions":[[1,1,2],[1,2,2],[3,1,2]]}')

        result = self.run_bake()
        self.assertIn('"cutscene_views":2', result.stdout)
        source = self.cache/'level_00'
        lookup = source/'probe-bricks-standalone.orpb'
        before = lookup.read_bytes()
        baked = json.loads((source/'bake-result.json').read_text())
        self.assertEqual(baked['brick_lookup'], lookup.name)
        stamp = json.loads((source/'openrac-bake.json').read_text())
        self.assertEqual(stamp['cutscene_cameras_sha256'], hashlib.sha256(cameras.read_bytes()).hexdigest())
        self.assertIn('level_00: up to date', self.run_bake().stdout)

        cameras.write_text('{"positions":[[3,1,2]]}')
        result = self.run_bake()
        self.assertIn('level_00: baked', result.stdout)
        self.assertIn('"cutscene_views":1', result.stdout)
        self.assertNotEqual(before, lookup.read_bytes())
        lookup.unlink()
        self.assertIn('level_00: baked', self.run_bake().stdout)
        self.assertTrue(lookup.is_file())

    def test_free_brick_package_inherits_base_settings_and_publishes_as_one_file(self):
        cameras = self.levels[0]/'bake-inputs/cutscene-cameras.json'
        cameras.write_text('{"positions":[[0,0,2]]}')
        self.run_bake('--no-lz4-assets')
        source = self.cache/'level_00'
        (source/'placement-islands.json').write_text(json.dumps({'samples': [[0, 0, 0, 0, 4, False]]}))
        output = self.root/'probe-bricks.orpb'
        command = [str(BAKER), '--bake-free-bricks', str(source), str(self.levels[0]), str(output), '1.25']
        result = subprocess.run(command, capture_output=True, text=True, timeout=40)
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report['cutscene_views'], 1)
        self.assertGreater(report['cutscene_surfaces']['samples'], 0)
        previous = output.read_bytes()
        magic, lookup_bytes = struct.unpack_from('<4sI', previous)
        self.assertEqual(magic, b'OPB1')
        self.assertGreater(lookup_bytes, 24 * 4)
        captures = self.root/'extracted.orpg'
        captures.write_bytes(previous[8 + lookup_bytes:])
        self.assertFalse(output.with_suffix('.orpg').exists())
        verify = [str(BAKER), '--level-dir', str(self.levels[0]), '--rays', '16', '--bounces', '0',
                  '--verify', str(captures)]
        result = subprocess.run(verify, capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
        if os.name == 'nt':
            # An open Windows file denies replacement of the complete package.
            with output.open('rb'):
                result = subprocess.run([*command[:-1], '1.6'], capture_output=True, text=True, timeout=40)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn('cannot move staged bake output', result.stderr)
                self.assertEqual(output.read_bytes(), previous)
                self.assertFalse(output.with_suffix('.orpg').exists())

        packed = self.root/'compact'
        subprocess.run([str(BAKER), '--pack-runtime-bake', str(self.cache), str(packed)],
                       check=True, capture_output=True, timeout=20)
        level = packed/'level_00'
        lookup = level/'probe-bricks-standalone.orpb'
        previous = lookup.read_bytes()
        receivers = self.root/'receivers.json'
        receivers.write_text(json.dumps(dict(version=1, game_version='rac1-ntsc', level=8,
            receivers=[dict(position=[0,0,1], normal=[0,0,1])])))
        audited = subprocess.run([str(BAKER), '--audit-gi', str(level), '--receivers', str(receivers)],
                                 capture_output=True, text=True, timeout=20)
        self.assertEqual(audited.returncode, 0, audited.stdout + audited.stderr)
        self.assertEqual(json.loads(audited.stdout)['dense_grids'], 0)

        self.cache = packed
        manifest = (packed/'bake-all-result.json').read_bytes()
        for legacy in (False, True):
            if legacy:
                (packed/'runtime-bake.json').unlink()
            rejected = self.run_bake(success=False)
            self.assertIn('Cannot rebake a runtime package in place', rejected.stdout)
            self.assertEqual((packed/'bake-all-result.json').read_bytes(), manifest)
            self.assertEqual(lookup.read_bytes(), previous)

    def test_radial_placement_migrates_only_legacy_defaults(self):
        profiles = self.root/'profiles'
        tracked = profiles/'rac2-ntsc/level_22'
        tracked.mkdir(parents=True)
        shipped = dict(version=1, regions=dict(enabled=False, interior_lighting=False),
                       environment_probes=dict(enabled=False))
        (tracked/'probe-bake.json').write_text(json.dumps(shipped))
        legacy = dict(version=1, strategy='scene')
        customized = dict(legacy, sparse_spacing=[8, 8, 8], environment_probes=dict(enabled=False))
        for level, profile in zip(self.levels, (legacy, customized)):
            manifest_path = level/'manifest.json'
            manifest = json.loads(manifest_path.read_text())
            manifest.update(game='rac2', version='ntsc', level=22)
            manifest_path.write_text(json.dumps(manifest))
            (level/'probe-bake.json').write_text(json.dumps(profile))

        args = ('--profiles-dir', profiles)
        self.run_bake(*args)
        self.assertEqual(json.loads((self.levels[0]/'probe-bake.json').read_text()), shipped)
        self.assertEqual(json.loads((self.levels[1]/'probe-bake.json').read_text()), customized)

        stamp_path = self.cache/'level_00/openrac-bake.json'
        stamp = json.loads(stamp_path.read_text())
        stamp['planner'] = 5
        stamp_path.write_text(json.dumps(stamp))
        result = self.run_bake(*args)
        self.assertIn('level_00: baked', result.stdout)
        self.assertIn('level_01: up to date', result.stdout)

    def test_dobbo_transport_versions_profile_and_requires_gameplay(self):
        level = self.levels[0]
        manifest_path = level/'manifest.json'
        manifest = json.loads(manifest_path.read_text())
        manifest.update(game='rac2', version='ntsc', level=22)
        manifest_path.write_text(json.dumps(manifest))
        profile_path = level/'probe-bake.json'
        profile = json.loads(profile_path.read_text())
        profile['environment_probes'] = dict(enabled=False)
        profile_path.write_text(json.dumps(profile))

        def command(*args):
            return subprocess.run([str(BAKER), '--level-dir', str(level), *args],
                                  capture_output=True, text=True, timeout=30)

        resolved = command('--print-profile', '--rays', '16', '--bounces', '0')
        self.assertEqual(resolved.returncode, 0, resolved.stderr)
        self.assertEqual(json.loads(resolved.stdout)['dobbo_building_transport_version'], 1)
        self.run_bake()
        stamp_path = self.cache/'level_00/openrac-bake.json'
        stamp = json.loads(stamp_path.read_text())
        self.assertEqual(stamp['baker_profile_sha256'],
                         hashlib.sha256(resolved.stdout.strip().encode()).hexdigest())
        unaffected = json.loads((self.cache/'level_01/openrac-bake.json').read_text())
        self.assertNotIn('dobbo_building_transport_version', unaffected['profile'])

        (level/'bake-inputs/gameplay.bin').unlink()
        inspected = command('--inspect')
        self.assertNotEqual(inspected.returncode, 0)
        self.assertIn('re-export the level before baking', inspected.stderr)

    def test_global_probe_default_migrates_existing_profiles(self):
        profiles = self.root/'profiles'
        shipped = profiles/'rac1-ntsc/level_08'
        shipped.mkdir(parents=True)
        tracked = shipped/'probe-bake.json'
        tracked.write_text('{"version":1,"environment_probes":{"global_probe":{}}}')
        profile, opt_out = [level/'probe-bake.json' for level in self.levels]
        local = {'version': 1, 'sky_intensity': 0.75,
                 'regions': {'enabled': False, 'interior_lighting': False},
                 'environment_probes': {'resolution': 4, 'filter_samples': 1}}
        profile.write_text(json.dumps(local))
        excluded = {**local, 'environment_probes': {'global_probe': None}}
        opt_out.write_text(json.dumps(excluded))
        args = ('--profiles-dir', profiles)
        self.run_bake(*args)
        local['environment_probes']['global_probe'] = {}
        self.assertEqual(json.loads(profile.read_text()), local)
        self.assertEqual(json.loads(opt_out.read_text()), excluded)
        baked = self.cache/'level_00'
        self.assertTrue((baked/'environment.orpe').is_file())
        ownership = profile.parent/'.global-reflection-probe'
        self.assertEqual(json.loads(ownership.read_text()), {})

        # A shipped update refreshes the imported field and preserves other local values.
        tracked.write_text('{"version":1,"environment_probes":{"global_probe":{"origin":[0,0,2]}}}')
        self.assertIn('level_00: baked', self.run_bake(*args).stdout)
        local['environment_probes']['global_probe'] = {'origin': [0, 0, 2]}
        self.assertEqual(json.loads(profile.read_text()), local)
        self.assertEqual(json.loads(ownership.read_text()), {'origin': [0, 0, 2]})
        captures = json.loads((baked/'environment-report.json').read_text())['probes']
        self.assertEqual([capture['position'] for capture in captures], [[0, 0, 2]])

        tracked.write_text('{"version":1,"environment_probes":{"global_probe":{"origin":[4,5,6]}}}')
        local['environment_probes']['global_probe'] = {'origin': [1, 2, 3]}
        profile.write_text(json.dumps(local))
        self.run_bake(*args)
        self.assertEqual(json.loads(profile.read_text()), local)
        captures = json.loads((baked/'environment-report.json').read_text())['probes']
        self.assertEqual([capture['position'] for capture in captures], [[1, 2, 3]])

        # Removing a shipped default removes only the owned field.
        local['environment_probes']['global_probe'] = {'origin': [0, 0, 2]}
        profile.write_text(json.dumps(local))
        tracked.write_text('{"version":1}')
        self.run_bake(*args)
        del local['environment_probes']['global_probe']
        self.assertEqual(json.loads(profile.read_text()), local)
        self.assertFalse(ownership.exists())

    def test_global_probe_bakes_without_static_geometry_and_replaces_empty_cache(self):
        level = self.levels[0]
        manifest = json.loads((level/'manifest.json').read_text())
        del manifest['terrain']
        (level/'manifest.json').write_text(json.dumps(manifest))
        (level/'probe-bake.json').write_text(json.dumps({
            'version': 1, 'strategy': 'scene',
            'environment_probes': {'global_probe': {}, 'resolution': 4, 'filter_samples': 1}}))
        self.run_bake()
        baked = self.cache/'level_00'
        reflection = baked/'environment.orpe'
        self.assertTrue(reflection.is_file())
        captures = json.loads((baked/'environment-report.json').read_text())['probes']
        self.assertEqual(len(captures), 1)
        reflection.unlink()
        (baked/'bake-result.json').write_text('{"verified":true,"empty":true}')
        self.assertIn('level_00: baked', self.run_bake().stdout)
        self.assertTrue(reflection.is_file())
        self.assertIn('level_00: up to date', self.run_bake().stdout)
        registry = baked/'bake-result.json'
        result = json.loads(registry.read_text())
        del result['environment']
        registry.write_text(json.dumps(result))
        self.assertTrue(reflection.is_file())
        self.assertIn('level_00: baked', self.run_bake().stdout)
        self.assertEqual(json.loads(registry.read_text())['environment'], reflection.name)

    def test_authored_reflection_boxes_bake_without_playable_floors(self):
        level = self.levels[0]
        manifest = json.loads((level/'manifest.json').read_text())
        del manifest['terrain']
        (level/'manifest.json').write_text(json.dumps(manifest))
        volumes = [
            {'minimum': [-8, -4, -2], 'maximum': [0, 4, 2], 'origin': [-3, 0, 1]},
            {'minimum': [0, -4, -2], 'maximum': [8, 4, 2]},
            {'bounds': 'level'},
        ]
        profile = {'version': 1, 'strategy': 'scene', 'environment_probes': {
            'authored_volumes': volumes, 'resolution': 4, 'filter_samples': 1}}
        path = level/'probe-bake.json'
        path.write_text(json.dumps(profile))
        self.run_bake()
        baked = self.cache/'level_00'
        self.assertTrue((baked/'environment.orpe').is_file())
        report = json.loads(report_bytes(baked, 'environment-placement-report.json'))
        self.assertEqual(report['placement_source'], 'authored_volumes')
        self.assertEqual(report['authored_volumes'], 3)
        self.assertEqual(report['global_capture'], 2)
        captures = json.loads((baked/'environment-report.json').read_text())['probes']
        self.assertEqual(len(captures), 3)
        self.assertEqual([c['position'] for c in captures[:2]], [[-3, 0, 1], [4, 0, 0]])
        for capture, volume in zip(captures[:2], volumes[:2]):
            self.assertEqual(capture['minimum'], volume['minimum'])
            self.assertEqual(capture['maximum'], volume['maximum'])
        self.assertIn('level_00: up to date', self.run_bake().stdout)
        volumes[0]['origin'] = [-2, 0, 0]
        path.write_text(json.dumps(profile))
        self.assertIn('level_00: baked', self.run_bake().stdout)
        volumes[0]['origin'] = [100, 0, 0]
        path.write_text(json.dumps(profile))
        invalid = subprocess.run([str(BAKER), '--level-dir', str(level), '--print-profile'],
                                 capture_output=True, text=True, timeout=20)
        self.assertNotEqual(invalid.returncode, 0)
        self.assertIn('origin must be inside', invalid.stderr)

    def test_legacy_whole_level_default_migrates_to_volume_list(self):
        level = self.levels[0]
        profiles = self.root/'profiles'
        shipped = profiles/'rac1-ntsc/level_08/probe-bake.json'
        shipped.parent.mkdir(parents=True)
        settings = {'global_probe': {}, 'resolution': 4, 'filter_samples': 1}
        path = level/'probe-bake.json'
        profile = {'version': 1, 'strategy': 'scene', 'environment_probes': settings}
        path.write_text(json.dumps(profile))
        replacement = {'authored_volumes': [{'bounds': 'level'}]}
        shipped.write_text(json.dumps({'version': 1, 'environment_probes': replacement}))
        self.run_bake('--profiles-dir', profiles)
        saved = json.loads(path.read_text())['environment_probes']
        self.assertNotIn('global_probe', saved)
        self.assertEqual(saved['authored_volumes'], replacement['authored_volumes'])
        self.assertEqual(saved['resolution'], 4)
        ownership = level/'.global-reflection-probe'
        self.assertEqual(json.loads(ownership.read_text()), replacement['authored_volumes'])
        self.assertIn('level_00: up to date', self.run_bake('--profiles-dir', profiles).stdout)
        replacement['authored_volumes'][0]['origin'] = [0, 0, 2]
        shipped.write_text(json.dumps({'version': 1, 'environment_probes': replacement}))
        self.assertIn('level_00: baked', self.run_bake('--profiles-dir', profiles).stdout)
        self.assertEqual(json.loads(ownership.read_text()), replacement['authored_volumes'])

    def test_modded_placement_bake_matches_runtime_and_invalidates_on_edit(self):
        level = self.levels[0]
        manifest = json.loads((level/'manifest.json').read_text())
        manifest['format'] = 25  # The mod stack requires the current export format.
        manifest['classes']['tie']['1'] = {'mesh': 'collision.glb'}
        (level/'manifest.json').write_text(json.dumps(manifest))
        mods = self.root/'mods'
        override = mods/'level_00'
        packed = self.root/'packed'
        packed_level = packed/'level_00'
        packed_level.mkdir(parents=True)
        (packed/'packed.json').write_text('{"version":"ntsc"}')
        matrix = [0.1,0,0,0, 0,0.1,0,0, 0,0,0.1,0, 1,0,1,1]
        placements = {'ties': [{'class': 1, 'matrix': matrix, 'colours': [0x80808080]*64}]}

        def save_edit():
            (packed_level/'placements.json').write_text(json.dumps(placements))
            stacked = subprocess.run(
                [sys.executable, str(ROOT/'extractor/overrides.py'), 'stack', '--into', str(self.root/'packs'),
                 '--levels', str(self.exports), '--packed', str(packed), '--out', str(mods)],
                capture_output=True, text=True, timeout=20)
            self.assertEqual(stacked.returncode, 0, stacked.stdout + stacked.stderr)

        original = self.cache/'level_00'/'sparse.orpg'

        def check(asset, *args):
            return subprocess.run(
                [str(BAKER), '--level-dir', str(level), '--verify', str(asset),
                 '--game-rounding', '--rays', '16', '--bounces', '0', '--compression', 'none',
                 *map(str, args)], capture_output=True, text=True, timeout=20)

        def variant(path):
            key = subprocess.check_output([str(BAKER), '--print-mod-key', str(path)], text=True).strip()
            return self.cache/'variants'/key/'level_00'

        self.run_bake('--compression', 'none')
        self.assertEqual(check(original).returncode, 0)
        untouched = original.read_bytes()
        save_edit()
        self.assertIn('stale probe scene', check(original, '--level-overrides', override).stderr)
        result = self.run_bake('--mods-dir', mods, '--compression', 'none')
        self.assertIn('level_00: baked', result.stdout)
        self.assertIn('level_01: up to date', result.stdout)
        baked = variant(override)
        edited_asset = baked/'sparse.orpg'
        edited = check(edited_asset, '--level-overrides', override)
        self.assertEqual(edited.returncode, 0, edited.stdout + edited.stderr)
        self.assertEqual(original.read_bytes(), untouched)
        self.assertIn('stale probe scene', check(edited_asset).stderr)
        stamp = json.loads((baked/'openrac-bake.json').read_text())
        self.assertTrue(stamp['modded'])
        source = [str(BAKER), '--print-modded-source', str(level), str(override)]
        self.assertEqual(subprocess.check_output(source, text=True).strip(), stamp['source'])
        self.assertEqual(self.run_bake('--mods-dir', mods, '--compression', 'none')
                         .stdout.count('up to date'), 2)
        matrix[12] = 2
        save_edit()
        self.assertNotEqual(subprocess.check_output(source, text=True).strip(), stamp['source'])
        self.assertIn('stale probe scene', check(edited_asset, '--level-overrides', override).stderr)
        self.assertNotEqual(variant(override), baked)
        self.assertEqual(self.run_bake('--compression', 'none').stdout.count('up to date'), 2)

        destination = mods/'destinations'/'test-ship'/'level_00'
        shutil.copytree(override, destination)
        (mods/'destinations.json').write_text(json.dumps({'destinations': [{'id': 'test-ship', 'level': 0}]}))
        result = self.run_bake('--mods-dir', mods, '--compression', 'none')
        self.assertIn('test-ship/level_00: baked', result.stdout)
        asset = variant(destination)/'sparse.orpg'
        self.assertNotEqual(asset, variant(override)/'sparse.orpg')
        verified = check(asset, '--level-overrides', destination)
        self.assertEqual(verified.returncode, 0, verified.stdout + verified.stderr)
        self.assertEqual(self.run_bake('--mods-dir', mods, '--compression', 'none')
                         .stdout.count('up to date'), 3)

    def test_packed_gameplay_changes_lighting_variant(self):
        level = self.levels[0]
        override = self.root/'mods'/'level_00'
        override.mkdir(parents=True)
        wad = override/'gameplay_ntsc.wad'
        wad.write_bytes(b'first gameplay')
        source = [str(BAKER), '--print-modded-source', str(level), str(override)]
        key = [str(BAKER), '--print-mod-key', str(override)]
        before = [subprocess.check_output(command) for command in (source, key)]
        wad.write_bytes(b'edited gameplay')
        self.assertTrue(all(subprocess.check_output(command) != value
                            for command, value in zip((source, key), before)))

    def test_bake_uses_prepared_gameplay_and_collision(self):
        level = self.levels[0]
        (level/'probe-bake.json').write_text(json.dumps({
            'version': 1, 'regions': {'enabled': False, 'interior_lighting': True},
        }))
        mods = self.root/'mods'
        override = mods/'level_00'
        inputs = override/'bake-inputs'
        inputs.mkdir(parents=True)
        gameplay = (level/'bake-inputs/gameplay.bin').read_bytes() + bytes(16)
        collision = bytearray((level/'collision.glb').read_bytes())
        json_length, = struct.unpack_from('<I', collision, 12)
        struct.pack_into('<f', collision, 28 + json_length, -7.5)
        (override/'gameplay_ntsc.wad').write_bytes(b'packed gameplay')
        (override/'data_ntsc.bin').write_bytes(b'packed collision')
        (inputs/'gameplay.bin').write_bytes(gameplay)
        (inputs/'collision.glb').write_bytes(collision)

        self.run_bake('--mods-dir', mods, '--compression', 'none')
        key = subprocess.check_output([str(BAKER), '--print-mod-key', str(override)], text=True).strip()
        report = self.cache/'variants'/key/'level_00'/'interior-input.json'
        self.assertEqual(json.loads(report.read_text())['source_sha256'],
                         hashlib.sha256(gameplay + collision).hexdigest())

    def test_structure_placement_uses_prepared_collision_and_rejects_stale_picks(self):
        level = self.levels[0]
        profile = dict(version=1, target=dict(game='rac1', version='ntsc', level=8),
                       hints=[dict(name='Room', spacing=4, exterior_band=4,
                                   picks=[dict(piece_id=0, triangle_index=0,
                                               triangle_vertices=[[-8,-8,0],[8,-8,0],[8,8,0]])],
                                   seeds=[dict(side='interior', position=[0,0,2.5])])])
        (level/'structure-hints.json').write_text(json.dumps(profile))
        mods = self.root/'mods'
        override = mods/'level_00'
        inputs = override/'bake-inputs'
        inputs.mkdir(parents=True)
        (override/'data_ntsc.bin').write_bytes(b'packed collision')
        prepared = inputs/'collision.glb'
        collision = bytearray((level/'collision.glb').read_bytes())
        json_length, = struct.unpack_from('<I', collision, 12)
        start = 28 + json_length
        for offset in range(start + 8, len(collision), 12):
            if struct.unpack_from('<f', collision, offset)[0] == 5:
                struct.pack_into('<f', collision, offset, 8)
        prepared.write_bytes(collision)

        args = ('--mods-dir', mods, '--compression', 'none')
        self.run_bake(*args)
        key = subprocess.check_output([str(BAKER), '--print-mod-key', str(override)], text=True).strip()
        variant = self.cache/'variants'/key
        report = variant/'level_00'/'structure-placement.json'
        published = report.read_bytes()
        group = json.loads(published)['groups'][0]
        self.assertEqual(group['bounds'][1][2], 8)
        self.assertNotIn('issue', group['seeds'][0])
        self.assertIn('level_00: up to date', self.run_bake(*args).stdout)

        # Changing only the prepared GLB must invalidate the bake cache, while keeping
        # the runtime variant key and retaining the last verified bake if the pick fails.
        struct.pack_into('<f', collision, start, -7.5)
        prepared.write_bytes(collision)
        self.run_bake(*args, success=False)
        failed_log = (variant/'.level_00.partial'/'batch.log').read_text(encoding='utf-8')
        self.assertIn('structure pick vertices changed; re-pick the piece', failed_log)
        self.assertEqual(report.read_bytes(), published)

    def test_structure_render_pick_places_free_probes_without_collision_or_cutscene_seeds(self):
        level = self.levels[0]
        manifest_path = level/'manifest.json'
        manifest = json.loads(manifest_path.read_text())
        manifest['terrain'] = 'panel.glb'
        del manifest['collision']
        manifest_path.write_text(json.dumps(manifest))
        (level/'collision.glb').unlink()
        emission_mesh(level, split_primitives=True)
        pick = dict(triangle_index=0, triangle_vertices=[[-2,-2,0],[2,-2,0],[2,2,0]],
                    barycentric=[.25,.25], view=[0,0,1])
        group = dict(name='Ceiling', colour='#43d9f3', exterior_band=12,
                     picks=[], seeds=[], render_picks=[pick])
        hints = dict(version=1, target=dict(game='rac1', version='ntsc', level=8), hints=[group])
        hint_path = level/'structure-hints.json'
        hint_path.write_text(json.dumps(hints))

        result = self.run_bake('--compression', 'none')
        report_line = next((line for line in result.stdout.splitlines()
                            if '"authored_surfaces"' in line), None)
        self.assertIsNotNone(report_line, result.stdout + result.stderr)
        report = json.loads(report_line[report_line.index('{"placement"'):])
        # One pick covers both edge-connected triangles across their primitive boundary.
        self.assertEqual(report['authored_surfaces']['samples'], 7)
        self.assertEqual(report['authored_surfaces']['missing_after'], 0)
        # A lighting-only mod leaves the picked render geometry intact.
        mods = self.root/'render-pick-mods'
        override = mods/'level_00'
        override.mkdir(parents=True)
        (override/'directional-lighting.json').write_text('{"version":1,"fill_light":false}')
        modified = self.run_bake('--mods-dir', mods, '--compression', 'none')
        modified_line = next(line for line in modified.stdout.splitlines() if '"authored_surfaces"' in line)
        modified_report = json.loads(modified_line[modified_line.index('{"placement"'):])
        self.assertEqual(modified_report['authored_surfaces'], report['authored_surfaces'])
        fingerprint = 2166136261
        for vertex in pick.pop('triangle_vertices'):
            for byte in struct.pack('<3f', *vertex):
                fingerprint = ((fingerprint ^ byte) * 16777619) & 0xffffffff
        pick['triangle_fingerprint'] = fingerprint
        hint_path.write_text(json.dumps(hints))
        compact = self.run_bake('--compression', 'none')
        compact_line = next(line for line in compact.stdout.splitlines() if '"authored_surfaces"' in line)
        compact_report = json.loads(compact_line[compact_line.index('{"placement"'):])
        self.assertEqual(compact_report['authored_surfaces'], report['authored_surfaces'])
        output = self.cache/'level_00'
        self.assertTrue((output/'probe-bricks-standalone.orpb').is_file())
        stamp = output/'openrac-bake.json'
        previous = json.loads(stamp.read_text())
        previous['structure_render_placement_version'] = 1
        stamp.write_text(json.dumps(previous))
        rebuilt = self.run_bake('--compression', 'none')
        self.assertIn('level_00: baked', rebuilt.stdout)
        self.assertIn('level_01: up to date', rebuilt.stdout)
        preview = subprocess.run([
            str(BAKER), '--debug-preview-from', str(output), '--level-dir', str(level),
            '--no-prototypes', '--render-geometry',
        ], capture_output=True, text=True, timeout=20)
        self.assertEqual(preview.returncode, 0, preview.stdout + preview.stderr)
        html = (output/'bake-preview.html').read_text(encoding='utf-8')
        self.assertIn('"render_primitive_ends":[1,2]', html)
        self.assertIn('"render_object_ranges":[[0,1],[1,2]]', html)
        self.assertIn('"render_components":[0,0]', html)

        original = (output/'probe-bricks-standalone.orpb').read_bytes()
        pick['triangle_fingerprint'] ^= 1
        hint_path.write_text(json.dumps(hints))
        failed = self.run_bake('--compression', 'none', success=False)
        self.assertIn('structure render pick changed', failed.stdout + failed.stderr)
        self.assertEqual((output/'probe-bricks-standalone.orpb').read_bytes(), original)

    def test_lz4_storage_defaults_on_and_is_part_of_the_cache_identity(self):
        check = subprocess.run(self.command('--lz4-assets', '--dry-run'),
                               capture_output=True, text=True, timeout=40)
        if '--lz4-assets requires a build with OPENRAC_BAKE_LZ4' in check.stdout + check.stderr:
            self.skipTest('baker was built without LZ4')
        self.assertEqual(check.returncode, 0, check.stdout + check.stderr)

        self.run_bake('--compression', 'none', '--no-lz4-assets')
        path = self.cache/'level_00'/'sparse.orpg'
        raw = path.read_bytes()
        self.assertEqual(raw[:4], b'ORGP')
        raw_header = seed_regions.coarse_header(path)

        self.run_bake('--compression', 'none')
        packed = path.read_bytes()
        self.assertEqual(packed[:4], bytes.fromhex('04 22 4d 18'))
        self.assertLess(len(packed), len(raw))
        self.assertEqual(seed_regions.coarse_header(path, BAKER), raw_header)
        self.assertEqual(self.run_bake('--compression', 'none')
                         .stdout.count('up to date'), 2)

        self.run_bake('--compression', 'none', '--no-lz4-assets')
        self.assertEqual(path.read_bytes(), raw)

    def test_refreshes_shipped_lighting_profiles_without_replacing_local_edits(self):
        profiles = self.root/'profiles'
        tracked = profiles/'rac1-ntsc/level_08'
        tracked.mkdir(parents=True)
        name = 'lighting-environments.json'
        profile = {'version': 1, 'barriers': [], 'sources': []}
        (tracked/name).write_text(json.dumps(profile))
        directional = 'directional-lighting.json'
        lighting = dict(version=1, fill_light=False, main=dict(intensity=2))
        (tracked/directional).write_text(json.dumps(lighting))
        self.run_bake('--profiles-dir', profiles)
        self.assertEqual((self.levels[0]/name).read_bytes(), (tracked/name).read_bytes())
        self.assertEqual((self.levels[0]/directional).read_bytes(), (tracked/directional).read_bytes())
        self.assertIn('up to date', self.run_bake('--profiles-dir', profiles).stdout)

        local_edit = json.dumps(profile, indent=3)
        (self.levels[1]/name).write_text(local_edit)
        (self.levels[1]/directional).write_text(json.dumps(lighting, indent=3))
        lighting['main']['intensity'] = 3
        (tracked/directional).write_text(json.dumps(lighting))
        (tracked/name).write_text(json.dumps(profile, indent=2))
        result = self.run_bake('--profiles-dir', profiles)
        self.assertIn('level_00: baked', result.stdout)
        self.assertEqual((self.levels[0]/name).read_bytes(), (tracked/name).read_bytes())
        self.assertEqual((self.levels[1]/name).read_text(), local_edit)
        self.assertEqual(json.loads((self.levels[0]/directional).read_text())['main']['intensity'], 3)
        self.assertEqual(json.loads((self.levels[1]/directional).read_text())['main']['intensity'], 2)
        self.assertEqual(self.run_bake('--profiles-dir', profiles).stdout.count('up to date'), 2)

    def test_interior_authoring_rejects_zero_area_barriers(self):
        level = self.levels[0]
        (level/'lighting-environments.json').write_text(json.dumps({
            'version': 1, 'barriers': [[[0, 0, 0], [1, 1, 1], [2, 2, 2]]], 'sources': [],
        }))
        output = self.root/'inference'
        output.mkdir()
        result = subprocess.run([str(BAKER), '--prepare-level-interiors', str(level),
            str(level/'bake-inputs/gameplay.bin'), str(output)], capture_output=True, text=True,
            timeout=20)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('barrier 0 has zero area', result.stderr)
        self.assertFalse((level/'probe-interiors.json').exists())

    def test_interior_authoring_preserves_ceiling_light_settings(self):
        level = self.levels[0]
        profile = level/'lighting-environments.json'
        output = self.root/'inference'
        script = Path(__file__).with_name('prepare_interior_lights.py')
        command = [sys.executable, str(script), '--level-dir', str(level),
                   '--baker', str(BAKER), '--output-dir', str(output)]
        authoring = {'version': 1, 'barriers': [], 'sources': [],
                     'settings': {'separation': 12, 'half_extent': 2, 'min_clearance': 1.25,
                                  'upward_scale': .15, 'downward_scale': 1.5}}
        profile.write_text(json.dumps(authoring))
        subprocess.run(command, capture_output=True, text=True, check=True, timeout=20)
        plan = json.loads((level/'probe-interiors.json').read_text())
        for setting, value in authoring['settings'].items():
            self.assertAlmostEqual(plan['settings'][setting], value)
        self.assertEqual(plan['settings']['max_lights'], 1024)
        authoring['settings']['separation'] = 16
        profile.write_text(json.dumps(authoring))
        subprocess.run(command, capture_output=True, text=True, check=True, timeout=20)
        updated = json.loads((level/'probe-interiors.json').read_text())
        self.assertEqual(updated['settings']['separation'], 16)
        self.assertNotEqual(updated['generation_sha256'], plan['generation_sha256'])

    def test_ceiling_options_follow_each_authored_source(self):
        level = self.levels[0]
        output = self.root/'inference'
        output.mkdir()
        authoring = {'version': 1, 'barriers': [],
                     'settings': {'half_extent': 2, 'intensity': 1.5, 'downward_offset': 1,
                                  'min_clearance': 1},
                     'sources': [
                         {'position': [-4, 0, 2], 'light': 0, 'ambient': [50, 50, 50],
                          'ceiling': {'colour': [.1, 1, .05], 'separation': 3,
                                      'upward_scale': .5, 'downward_offset': 2, 'min_clearance': 1.5}},
                         {'position': [4, 0, 2], 'light': 0, 'ambient': [50, 50, 50],
                          'ceiling': {'colour': [1, .1, .05], 'separation': 8}},
                     ]}
        (level/'lighting-environments.json').write_text(json.dumps(authoring))
        subprocess.run([str(BAKER), '--prepare-level-interiors', str(level),
                        str(level/'bake-inputs/gameplay.bin'), str(output)],
                       capture_output=True, text=True, check=True, timeout=20)
        plan = json.loads((level/'probe-interiors.json').read_text())
        options = [s['ceiling'] for s in plan['samples'] if 'ceiling' in s]
        self.assertEqual({x['separation'] for x in options}, {3, 8})
        self.assertTrue(all(x['half_extent'] == 2 and x['intensity'] == 1.5 for x in options))
        self.assertEqual({x['upward_scale'] for x in options}, {0, .5})
        self.assertEqual({x['separation']: x['downward_offset'] for x in options}, {3: 2, 8: 1})
        self.assertEqual({x['separation']: x['min_clearance'] for x in options}, {3: 1.5, 8: 1})
        self.assertEqual({tuple(x['colour']) for x in options}, {(.1, 1, .05), (1, .1, .05)})

    def test_direct_ceiling_seed_keeps_its_authored_search_origin(self):
        level = self.levels[0]
        authoring = {'version': 1, 'barriers': [], 'sources': [], 'ceiling_seeds': [
            {'position': [1, 2, 2.5], 'light': 0, 'ambient': [50, 50, 50],
             'ceiling': {'min_clearance': 1, 'upward_scale': .5, 'downward_scale': 1.5}},
        ]}
        (level/'lighting-environments.json').write_text(json.dumps(authoring))
        output = self.root/'inference'
        output.mkdir()
        subprocess.run([str(BAKER), '--prepare-level-interiors', str(level),
                        str(level/'bake-inputs/gameplay.bin'), str(output)],
                       capture_output=True, text=True, check=True, timeout=20)
        seed = json.loads((level/'probe-interiors.json').read_text())['samples'][0]
        self.assertEqual(seed['position'], [1, 2, 2.5])
        self.assertTrue(seed['authored_anchor'])
        self.assertEqual(seed['ceiling']['min_clearance'], 1)
        self.assertEqual(seed['ceiling']['upward_scale'], .5)
        self.assertEqual(seed['ceiling']['downward_scale'], 1.5)

    def test_parallel_emission_hashing_matches_serial_preparation(self):
        profiles = self.root/'profiles'
        shutil.copytree(ROOT/'port/polaris/enhanced/lighting/profiles', profiles)
        level = self.levels[0]
        manifest = json.loads((level/'manifest.json').read_text())
        directory = profiles/(manifest['game']+'-'+manifest['version'])
        # Hash matching needs no scene material, but the fixture PNG remains independently valid.
        def chunk(kind, data):
            return struct.pack('>I', len(data))+kind+data+struct.pack('>I', zlib.crc32(kind+data))
        source = level/'textures'/'emission-fixture.png'
        source.parent.mkdir(exist_ok=True)
        source.write_bytes(b'\x89PNG\r\n\x1a\n'
            +chunk(b'IHDR', struct.pack('>IIBBBBB', 1, 1, 8, 6, 0, 0, 0))
            +chunk(b'IDAT', zlib.compress(b'\x00\xff\xff\xff\xff'))+chunk(b'IEND', b''))
        for index in range(24):
            shutil.copyfile(source, level/'textures'/f'hash-{index:02}.png')
        catalog = directory/'material-overrides.json'
        catalog.write_text(json.dumps({'version':1,
            'presets':{'panel':{'emission':{'runtime_intensity':1,'bake_intensity':2}}},
            'overrides':[{'id':'panel','match':{'texture_file_sha256':hashlib.sha256(source.read_bytes()).hexdigest()},'preset':'panel'}]}))
        defaults = directory/f"level_{manifest['level']:02}"/'probe-emission.json'
        serial = self.root/'serial-emission'
        shutil.copytree(level, serial)
        result = subprocess.run([str(BAKER), '--prepare-level-emission', str(serial),
            str(catalog), str(defaults)], capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
        parallel = self.root/'parallel-emission'
        shutil.copytree(level, parallel)
        result = subprocess.run([str(BAKER), '--prepare-level-emission', str(parallel),
            str(catalog), str(defaults), '--threads', '2'], capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
        self.assertEqual((serial/'probe-emission.json').read_bytes(),
                         (parallel/'probe-emission.json').read_bytes())
        self.run_bake('--profiles-dir', profiles)
        self.assertEqual((serial/'probe-emission.json').read_bytes(),
                         (level/'probe-emission.json').read_bytes())
        generated = json.loads((level/'probe-emission.json').read_text())['_catalog_defaults']
        self.assertTrue(all(f'textures/hash-{index:02}.png' in generated for index in range(24)))

    def test_emission_recipe_composes_local_pixels_and_refreshes_the_cache(self):
        def chunk(kind, data):
            return struct.pack('>I', len(data))+kind+data+struct.pack('>I', zlib.crc32(kind+data))

        def write_row(path, width, colour_type, pixels):
            path.write_bytes(b'\x89PNG\r\n\x1a\n'
                +chunk(b'IHDR', struct.pack('>IIBBBBB', width, 1, 8, colour_type, 0, 0, 0))
                +chunk(b'IDAT', zlib.compress(b'\0'+bytes(pixels)))+chunk(b'IEND', b''))

        def read_rgb_row(path):
            png = path.read_bytes()
            chunks = []
            offset = 8
            while offset < len(png):
                length, kind = struct.unpack_from('>I4s', png, offset)
                if kind == b'IDAT':
                    chunks.append(png[offset+8:offset+8+length])
                offset += length+12
            method, *pixels = zlib.decompress(b''.join(chunks))
            # A single row has no above-neighbour values for the PNG filters.
            for i in range(3, len(pixels)):
                left = pixels[i-3]
                predictor = left if method in (1, 4) else left//2 if method == 3 else 0
                pixels[i] = (pixels[i]+predictor) & 255
            return pixels

        profiles = self.root/'recipe profiles'
        tracked = profiles/'rac1-ntsc/level_08'
        masks = tracked/'emission-masks'
        masks.mkdir(parents=True)
        mask = masks/'light-mask.png'
        write_row(mask, 3, 0, [0, 128, 255])
        (tracked/'material-overrides.json').write_text('{"version":1,"overrides":[]}')
        recipe_path = tracked/'emission-textures.json'
        recipes = {
            'version': 1, 'textures': [{
                'output': 'light-emission.png', 'mask': mask.name, 'mode': 'source',
                'source': 'textures/fixture.png',
            }, {
                'output': 'tinted-emission.png', 'mask': mask.name, 'mode': 'tint',
                'source': 'textures/fixture.png', 'colour': [255, 128, 0],
            }, {
                'output': 'cyan-emission.png', 'mode': 'source',
                'source': 'textures/fixture.png', 'cyan_range': [10, 50],
            }],
        }
        recipe_path.write_text(json.dumps(recipes))
        for level in self.levels:
            folder = level/'textures'
            folder.mkdir(exist_ok=True)
            write_row(folder/'fixture.png', 3, 2, [100, 160, 200]*3)
        self.run_bake('--profiles-dir', profiles)
        generated = self.levels[0]/'materials/level/textures/light-emission.png'
        fingerprint_cmd = [str(BAKER), '--print-emission-fingerprint', str(self.levels[0]), str(profiles)]
        fingerprint = subprocess.check_output(fingerprint_cmd, text=True).strip()
        stamp = json.loads((self.cache/'level_00/openrac-bake.json').read_text())
        self.assertEqual(stamp['emission_textures_sha256'], fingerprint)
        self.assertEqual(read_rgb_row(generated), [0, 0, 0, 50, 80, 100, 100, 160, 200])
        self.assertEqual(read_rgb_row(generated.with_name('tinted-emission.png')),
                         [0, 0, 0, 50, 40, 0, 100, 80, 0])
        self.assertEqual(read_rgb_row(generated.with_name('cyan-emission.png')), [100, 160, 200]*3)
        self.assertEqual(self.run_bake('--profiles-dir', profiles).stdout.count('up to date'), 2)
        previous = generated.read_bytes()
        generated.unlink()
        self.assertNotEqual(subprocess.run(fingerprint_cmd, capture_output=True).returncode, 0)
        self.assertEqual(self.run_bake('--profiles-dir', profiles).stdout.count('up to date'), 2)
        self.assertEqual(generated.read_bytes(), previous)
        write_row(mask, 3, 0, [255, 0, 255])
        self.assertNotEqual(subprocess.check_output(fingerprint_cmd, text=True).strip(), fingerprint)
        self.assertEqual(self.run_bake('--profiles-dir', profiles).stdout.count(': baked'), 2)
        self.assertEqual(read_rgb_row(generated), [100, 160, 200, 0, 0, 0, 100, 160, 200])
        write_row(self.levels[0]/'textures/fixture.png', 3, 2, [80, 120, 160]*3)
        result = self.run_bake('--profiles-dir', profiles)
        self.assertIn('level_00: baked', result.stdout)
        self.assertIn('level_01: up to date', result.stdout)
        self.assertEqual(read_rgb_row(generated), [80, 120, 160, 0, 0, 0, 80, 120, 160])
        self.assertEqual(read_rgb_row(generated.with_name('cyan-emission.png')), [74, 111, 148]*3)
        previous = generated.read_bytes()
        write_row(mask, 2, 0, [255, 0])
        self.run_bake('--profiles-dir', profiles, success=False)
        self.assertEqual(generated.read_bytes(), previous)
        write_row(mask, 3, 2, [255, 255, 255]*3)
        result = self.run_bake('--profiles-dir', profiles, success=False)
        self.assertIn('8-bit grayscale PNG', result.stdout)
        write_row(mask, 3, 0, [255, 0, 255])
        recipes['textures'][0]['gian'] = 2
        recipe_path.write_text(json.dumps(recipes))
        result = self.run_bake('--profiles-dir', profiles, success=False)
        self.assertIn('unknown emission recipe field: gian', result.stdout)
        self.assertEqual(generated.read_bytes(), previous)

    def test_compression_is_stored_and_format_changes_invalidate_cache(self):
        self.run_bake('--compression', 'bc6h', '--no-lz4-assets')
        path = self.cache/'level_00'/'sparse.orpg'
        compressed = path.read_bytes()
        self.assertEqual(struct.unpack_from('<I', compressed, 4)[0], 10)
        # Identity has a variable byte length; depth and colour tags follow the fixed grid header.
        identity_bytes = struct.unpack_from('<I', compressed, 12)[0]
        self.assertEqual(struct.unpack_from('<II', compressed, 112 + identity_bytes), (3, 1))
        self.run_bake('--compression', 'none', '--no-lz4-assets')
        raw = path.read_bytes()
        self.assertEqual(struct.unpack_from('<II', raw, 112 + identity_bytes), (3, 0))
        self.assertGreater(len(raw), len(compressed))
        self.assertNotEqual(compressed, raw)
        result = self.run_bake('--compression', 'none', '--no-lz4-assets')
        self.assertEqual(result.stdout.count('up to date'), 2)

    def test_astc_bake_verifies_under_runtime_rounding(self):
        self.run_bake('--compression', 'astc')
        for index in range(2):
            output = self.cache/f'level_{index:02}'
            self.assertTrue(json.loads((output/'bake-result.json').read_text())['verified'])
            self.assertGreater((output/'sparse.orpg').stat().st_size, 0)

    def test_missing_retained_gameplay_requires_reexport_without_running_python(self):
        level = self.levels[0]
        (level/'bake-inputs/gameplay.bin').unlink()
        (level/'probe-bake.json').write_text('{"version":1,"regions":{"enabled":false,"interior_lighting":true}}')
        result = self.run_bake(success=False)
        self.assertIn('re-export the level', result.stdout)
        self.assertNotIn('cannot start', result.stdout)

    def test_native_assets_and_reports_match_the_python_reference_flow(self):
        self.run_bake('--no-lz4-assets')
        for index, level in enumerate(self.levels):
            reference = self.root/f'reference-{index}'
            bake_level.bake_level(level,reference,BAKER,options=['--rays','16','--bounces','0','--threads','2'])
            actual = self.cache/level.name
            self.assertEqual((reference/'sparse.orpg').read_bytes(),(actual/'sparse.orpg').read_bytes())
            for name in ('seed-plan.json','regions.json','sparse.orpg.regions.json','bake-result.json'):
                self.assertEqual(json.loads((reference/name).read_text()),json.loads((actual/name).read_text()))

    def test_failed_rebuild_preserves_previous_lighting_and_continues_other_levels(self):
        self.run_bake()
        before = (self.cache/'level_00/sparse.orpg').read_bytes()
        (self.cache/'keep.txt').write_text('private')
        (self.levels[0]/'collision.glb').write_bytes(b'invalid geometry')
        result = self.run_bake(success=False)
        self.assertIn('openrac-bake-error:',result.stdout)
        self.assertEqual(before,(self.cache/'level_00/sparse.orpg').read_bytes())
        self.assertTrue((self.cache/'.level_00.partial/batch.log').is_file())
        self.assertEqual((self.cache/'keep.txt').read_text(),'private')
        records = json.loads((self.cache/'bake-all-result.json').read_text())['levels']
        self.assertFalse(records[0]['verified'])
        self.assertTrue(records[1]['verified'])

    def test_resume_and_interrupted_installation_retain_verified_grids(self):
        self.run_bake()
        final = self.cache/'level_00'
        before = (final/'sparse.orpg').read_bytes()
        partial = self.cache/'.level_00.partial'
        final.rename(partial)
        shutil.copyfile(partial/'openrac-bake.json',partial/'openrac-bake.partial.json')
        result = self.run_bake()
        self.assertIn('Kept sparse.orpg',result.stdout)
        self.assertEqual(before,(final/'sparse.orpg').read_bytes())
        modified = (final/'sparse.orpg').stat().st_mtime_ns
        final.rename(self.cache/'.level_00.previous')
        result = self.run_bake()
        self.assertEqual(result.stdout.count('up to date'),2)
        self.assertEqual(modified,(final/'sparse.orpg').stat().st_mtime_ns)

    def test_watershed_debug_export_failure_keeps_verified_bake(self):
        level = self.levels[0]
        matrix = [1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]
        (level/'placements.json').write_text(json.dumps(dict(ties=[],shrubs=[],mobys=[
            dict(index=0,**{'class':0},matrix=matrix)])))
        (level/'probe-bake.json').write_text(json.dumps(dict(version=1,
            regions=dict(enabled=False,interior_lighting=False),
            environment_probes=dict(resolution=4,filter_samples=1,maximum_probes=16))))
        self.run_bake()

        final = self.cache/level.name
        partial = self.cache/f'.{level.name}.partial'
        final.rename(partial)
        shutil.copyfile(partial/'openrac-bake.json',partial/'openrac-bake.partial.json')
        debug = partial/'spatial-watershed.json'
        debug.unlink()
        debug.mkdir()
        (debug/'blocked.txt').write_text('Force diagnostic publication to fail')

        result = self.run_bake()
        self.assertIn('could not save layered watershed debug data', result.stdout + result.stderr)
        self.assertTrue(json.loads((final/'bake-result.json').read_text())['verified'])
        self.assertTrue((final/'sparse.orpg').is_file())
        self.assertTrue((final/'environment.orpe').is_file())

    @unittest.skipUnless(os.name == 'nt', 'Windows sharing locks prevent directory moves')
    def test_persistent_installation_lock_restores_previous_lighting_then_retry_resumes(self):
        self.run_bake()
        final = self.cache/'level_00'
        previous = (final/'sparse.orpg').read_bytes()
        (self.levels[0]/'placements.json').write_text('{"ties":[],"shrubs":[],"mobys":[]}\n')
        (self.levels[0]/'probe-bake.json').write_text('{"version":1,"regions":{"enabled":false,"interior_lighting":true}}')
        process = subprocess.Popen(self.command('--jobs','1'),stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
        try:
            for line in process.stdout:
                if 'Probe batch ready' in line:
                    break
            partial = self.cache/'.level_00.partial'
            # The final directory can move; only the replacement remains locked during its install.
            with (partial/'emission-audit.json').open('rb'):
                remaining = process.communicate(timeout=30)[0]
            self.assertNotEqual(process.returncode,0,remaining)
        finally:
            if process.poll() is None: process.kill();process.wait()
            process.stdout.close()
        self.assertEqual(previous,(final/'sparse.orpg').read_bytes())
        self.assertFalse((self.cache/'.level_00.previous').exists())
        result = self.run_bake()
        self.assertIn('Kept sparse.orpg',result.stdout)

    def test_reflections_do_not_require_local_gi_or_generated_interior_lights(self):
        """Default captures use their own floor anchors even when local GI seeds are disabled."""
        level = self.levels[0]
        matrix = [1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]
        (level/'placements.json').write_text(json.dumps(dict(ties=[],shrubs=[],mobys=[
            dict(index=0,**{'class':0},matrix=matrix)])))
        settings = dict(version=1,regions=dict(enabled=False,interior_lighting=False),
            environment_probes=dict(resolution=4,filter_samples=1,maximum_probes=16))
        (level/'probe-bake.json').write_text(json.dumps(settings))
        for strategy, local_regions in (('gameplay', False), ('gameplay', True), ('scene', False)):
            with self.subTest(strategy=strategy, local_regions=local_regions):
                settings['strategy'] = strategy
                settings['regions'].update(enabled=local_regions,no_moby_seeds=True)
                settings['dense_spacing'] = [4,4,4] if local_regions else [256,256,256]
                (level/'probe-bake.json').write_text(json.dumps(settings))
                self.run_bake()
                output = self.cache/level.name
                self.assertTrue((output/'environment.orpe').is_file())
                self.assertEqual(
                    json.loads((output/'bake-result.json').read_text())['brick_lookup'],
                    'probe-bricks-standalone.orpb')
                self.assertTrue((output/'probe-bricks-standalone.orpb').is_file())
                self.assertFalse((level/'probe-interiors.json').exists())
                self.assertEqual(json.loads((output/'regions.json').read_text())['regions'], [])
                self.assertFalse(list(output.glob('region-*.orpg')))
                evidence = json.loads((output/'seed-plan.json').read_text())
                self.assertTrue(evidence.get('floor_anchors',evidence['moby_seeds']))
                shared = json.loads((output/'placement-islands.json').read_text())
                placement = json.loads(report_bytes(output, 'environment-placement-report.json'))
                ids = {sample[3] for sample in shared['samples']}
                self.assertTrue(ids)
                self.assertTrue(set(placement['owners']) <= ids)
                self.assertTrue({sample[3] for sample in placement['watershed']} <= ids)
                self.assertEqual(len(placement['spaces']), len(shared['islands']))
                registered = json.loads((output/'regions.json').read_text())['regions']
                self.assertEqual(set(registered), set(shared['volumes'])-{'sparse.orpg'})
                if local_regions:
                    self.assertTrue(all(set(shared['volumes'][name]) <= ids for name in registered))
                    self.assertEqual(evidence['regions'], [])
                    # A bake from before support-weighted selection must redo its reflections.
                    stamp_path = output/'openrac-bake.json'
                    stamp = json.loads(stamp_path.read_text())
                    stamp['profile']['free_probe_placement_version'] = 0
                    stamp_path.write_text(json.dumps(stamp))
                    result = self.run_bake()
                    self.assertIn('Verified environment probes', result.stdout)
                    self.assertIn(f'{level.name}: baked', result.stdout)
        self.assertIn('up to date', self.run_bake().stdout)
        (output/'environment.orpe').unlink()
        self.assertIn(f'{level.name}: baked', self.run_bake().stdout)
        self.assertTrue((output/'environment.orpe').is_file())

        settings['environment_probes']['enabled'] = False
        settings['regions']['enabled'] = False
        (level/'probe-bake.json').write_text(json.dumps(settings))
        self.run_bake()
        self.assertFalse((output/'environment.orpe').exists())

    def test_gi_coverage_hints_bridge_a_doorway_and_report_open_space(self):
        level = self.levels[0]
        fixture_root = self.root/'shaft-fixture'
        fixture_root.mkdir()
        fixture, _, _ = exported_room(fixture_root, wall_opening=True)
        shutil.copyfile(fixture/'collision.glb', level/'collision.glb')
        profile = level/'probe-bake.json'
        closed = dict(start=[0, 0, 1], end=[0, 0, 4], horizontal_spacing=4, vertical_spacing=1)
        outside = dict(closed, start=[20, 20, 1], end=[20, 20, 4])
        settings = dict(version=1, environment_probes=dict(enabled=False),
                        regions=dict(interior_lighting=False, no_moby_seeds=True,
                                     no_geometry_coverage=True, coverage_hints=[closed, outside]))
        profile.write_text(json.dumps(settings))
        self.run_bake()
        output = self.cache/level.name
        report_path = output/'gi-coverage-hints.json'
        fitted, rejected = json.loads(report_path.read_text())['hints']
        self.assertEqual(fitted['request'], closed)
        self.assertGreater(fitted['samples'], fitted['missed'])
        self.assertGreater(fitted['inferred_wall_samples'], 0)
        self.assertEqual(fitted['missed'], len(fitted['uncovered']))
        self.assertIn('wall', rejected['issue'])
        self.assertEqual(rejected['position'][:2], [20, 20])
        registry = json.loads((output/'regions.json').read_text())['regions']
        self.assertEqual(registry, [])
        self.assertEqual(fitted['asset'], 'probe-bricks-standalone.orpb')
        self.assertTrue((output/fitted['asset']).is_file())
        self.assertIn('level_00: up to date', self.run_bake().stdout)

        report_path.unlink()
        self.assertIn('level_00: baked', self.run_bake().stdout)
        self.assertTrue(report_path.is_file())

    def test_authored_probe_spacing_adds_free_captures_without_regional_grids(self):
        level = self.levels[0]
        matrix = [1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]
        (level/'placements.json').write_text(json.dumps(dict(ties=[],shrubs=[],mobys=[
            dict(index=0,**{'class':0},matrix=matrix)])))
        profile = level/'probe-bake.json'
        settings = dict(version=1, dense_spacing=[4,4,4],
            regions=dict(no_moby_seeds=True, interior_lighting=True),
            environment_probes=dict(resolution=4, filter_samples=1, maximum_probes=16))
        profile.write_text(json.dumps(settings))
        self.run_bake()
        output = self.cache/level.name
        registry = output/'regions.json'
        automatic = json.loads(registry.read_text())['regions']
        self.assertEqual(automatic, [])
        original = (output/'probe-bricks-standalone.orpb').read_bytes()

        settings['regions']['authored'] = [
            dict(bounds=[-4,-4,1,4,4,4], spacing=[2,2,1], fit_to_floor=True)]
        profile.write_text(json.dumps(settings))
        self.run_bake()
        regions = json.loads(registry.read_text())['regions']
        self.assertEqual(regions, [])
        self.assertFalse(list(output.glob('region-*.orpg')))
        self.assertNotEqual((output/'probe-bricks-standalone.orpb').read_bytes(), original)

    def test_background_scene_without_collision_skips_gameplay_floor_analysis(self):
        level = self.levels[0]
        (level/'collision.glb').rename(level/'terrain.glb')
        manifest = json.loads((level/'manifest.json').read_text())
        manifest.update(level=99,terrain='terrain.glb',collision=None)
        (level/'manifest.json').write_text(json.dumps(manifest))
        (level/'probe-bake.json').write_text('{"version":1}')
        # The synthetic title scene has none of the shipped title scene's render triangles.
        (level/'structure-hints.json').write_text(json.dumps(dict(version=1,
            target=dict(game='rac1', version='ntsc', level=99), hints=[])))
        self.run_bake()
        output = self.cache/level.name
        self.assertTrue((output/'sparse.orpg').is_file())
        self.assertFalse((output/'interior-inference.json').exists())
        self.assertEqual(json.loads((output/'seed-plan.json').read_text())['regions'],[])

    def test_scene_strategy_bakes_one_geometry_bounded_volume_without_gameplay(self):
        """Scene placement retains transport without collision floors, local GI or reflection anchors."""
        level = self.levels[0]
        (level/'bake-inputs/gameplay.bin').unlink()
        manifest = json.loads((level/'manifest.json').read_text())
        settings = dict(version=1,strategy='scene',sparse_spacing=[8,8,8],
            regions=dict(enabled=True,interior_lighting=True),environment_probes=dict(enabled=True))
        (level/'probe-bake.json').write_text(json.dumps(settings))
        for collision in (None, 'collision.glb'):
            with self.subTest(collision=collision):
                manifest['collision'] = collision
                (level/'manifest.json').write_text(json.dumps(manifest))
                self.run_bake()
                output = self.cache/level.name
                self.assertTrue((output/'sparse.orpg').is_file())
                self.assertFalse(list(output.glob('region-*.orpg')))
                self.assertFalse((output/'environment.orpe').exists())
                self.assertFalse((output/'interior-inference.json').exists())
                self.assertEqual(json.loads((output/'regions.json').read_text())['regions'],[])
                plan = json.loads((output/'seed-plan.json').read_text())
                self.assertEqual(plan['bake_profile']['strategy'],'scene')
                fields = dict(line.split(' ',1) for line in (output/'sparse.orpg.txt').read_text().splitlines() if ' ' in line)
                origin = list(map(float,fields['probe_origin'].split()))
                dimensions = list(map(int,fields['probe_dimensions'].split()))
                for axis in range(3):
                    self.assertLess(origin[axis],manifest['bounds'][0][axis])
                    self.assertGreater(origin[axis]+8*(dimensions[axis]-1),manifest['bounds'][1][axis])
        self.assertEqual(self.run_bake().stdout.count('up to date'),2)

    def test_invalid_strategy_is_rejected_before_publishing(self):
        """Misspelled or mistyped strategies cannot silently select a different bake path."""
        for strategy in ('background', False, 1):
            with self.subTest(strategy=strategy):
                (self.levels[0]/'probe-bake.json').write_text(json.dumps(dict(version=1,strategy=strategy)))
                result = self.run_bake(success=False)
                self.assertIn('strategy must be gameplay or scene',result.stdout)
                self.assertFalse((self.cache/'level_00').exists())

    def test_cache_lock_is_shared_with_the_legacy_python_flow(self):
        self.cache.mkdir()
        with diagnostics.cache_lock(self.cache):
            result = self.run_bake(success=False)
        self.assertIn('busy',result.stdout)
        self.run_bake()

    def test_invalid_controls_dry_run_and_recursive_outputs_do_not_modify_exports(self):
        command = self.command('--dry-run')
        result = subprocess.run(command,capture_output=True,text=True,timeout=10)
        self.assertEqual(result.returncode,0,result.stdout)
        self.assertFalse(self.cache.exists())
        for arguments in (('--jobs','257'),('--rays','0'),('--bounces','4294967295'),
                          ('--output-dir',self.exports/'bad'),('--python','removed')):
            self.run_bake(*arguments,success=False)
        self.assertFalse(self.cache.exists())
        self.assertFalse((self.exports/'bad').exists())

    def test_water_decoding_and_numerics_run_in_the_automatic_native_flow(self):
        sys.path.insert(0,str(ROOT/'port/polaris/enhanced/tools/water'))
        from test_prepare_water import overlay
        level = self.levels[0]
        manifest = json.loads((level/'manifest.json').read_text())
        manifest.update(level=1,bake_inputs=dict(gameplay='rac1-v1',water='profile-v1'))
        (level/'manifest.json').write_text(json.dumps(manifest))
        (level/'bake-inputs/overlay.bin').write_bytes(overlay())
        settings = json.loads((level/'probe-bake.json').read_text())
        settings['water_sources'] = json.loads((ROOT/'port/polaris/enhanced/lighting/profiles/rac1-ntsc/level_01/probe-bake.json').read_text())['water_sources']
        (level/'probe-bake.json').write_text(json.dumps(settings))
        profiles = self.root/'empty profiles'
        profiles.mkdir()
        self.run_bake('--profiles-dir',profiles)
        self.assertTrue((level/'water.bin').is_file())
        self.assertTrue((level/'water.mesh').is_file())
        self.assertEqual((level/'water.bin').read_bytes()[20:52],(level/'water.mesh').read_bytes()[16:48])
        before = [(level/name).stat().st_mtime_ns for name in ('water.bin','water.mesh')]
        self.run_bake('--profiles-dir',profiles)
        self.assertEqual(before,[(level/name).stat().st_mtime_ns for name in ('water.bin','water.mesh')])
        # Old Python stamps are never adopted, even if they claim the same native input hashes.
        path = level/'water-bake.json'
        old = json.loads(path.read_text())
        old['version'] = 1
        path.write_text(json.dumps(old))
        self.run_bake('--profiles-dir',profiles)
        self.assertEqual(json.loads(path.read_text())['version'],3)
        self.assertNotEqual(before,[(level/name).stat().st_mtime_ns for name in ('water.bin','water.mesh')])
        previous = [(level/name).read_bytes() for name in ('water.bin','water.mesh')]
        settings['water_sources']['tables'][1]['pointer_offset'] = 999
        (level/'probe-bake.json').write_text(json.dumps(settings))
        self.run_bake('--profiles-dir',profiles,success=False)
        self.assertEqual(previous,[(level/name).read_bytes() for name in ('water.bin','water.mesh')])



if __name__ == '__main__':
    unittest.main()
