# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Characterisation tests for the native baker's commands, written before the refactor that splits
its long functions; run with the executable path, without game data.

Each test runs the baker on a made-up level and hashes what it printed and wrote. The expected
hashes were copied from a run of the code as it is today (CODING_CONVENTIONS.md 20.4 and 24.2):
they say what the code does, not what it should do. Numbers pass through the C library's maths, so
every number with a fraction is written with four significant digits before it is hashed, and the
probe and texture files are left out: their bytes are compared by the refactor's own byte check.
Timings and temporary paths are taken out too. Embree's ray kernels differ with the CPU (SSE2 to
AVX-512) and move hits in the last bits, which can change a floor height or a hash of the scene, so
the baker runs with Embree's SSE2 kernels, which every x86-64 CPU has.
"""
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

from test_baker_cli import emission_mesh, exported_room

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'water'))
from test_prepare_water import overlay  # noqa: E402

os.environ['OPENRAC_EMBREE_MAX_ISA'] = 'sse2'
BAKER = Path(sys.argv.pop(1)).resolve() if __name__ == '__main__' and len(sys.argv) > 1 else None
PROFILES = Path(__file__).resolve().parents[2]/'lighting'/'profiles'
FRACTION = re.compile(r'(?<![\w.])-?(?:\d+\.\d+(?:[eE][-+]?\d+)?|\d+[eE][-+]?\d+)(?![\w.])')
PROGRESS = re.compile(r'^(?:Lighting [0-9.]+%|(?:Probes|Free probes) \d+/\d+)$', re.MULTILINE)
DRIVER = re.compile(r'^(?:TU|MESA|ANV|RADV|NVK)\b.*\n?|^.*VK_ERROR.*\n?', re.MULTILINE)
LOADING = re.compile(r'^\[info\] level \d+: (?:loaded in|texture identities) ')  # Times and the cache's state.
BUILD = re.compile(r'"(baker_version|baker_commit)":"[^"]*"')
TIMING = re.compile(r'"?[a-z_]*(?:seconds|elapsed)[a-z_]*"?\s*[:=]?\s*-?[0-9.e+-]+|\d+(?:\.\d+)? ?(?:ms|s|seconds)\b')
BINARY = ('.orpg', '.orpe', '.orpb', '.lz4', '.bin', '.glb', '.png', '.wave', '.lock')


def rounded(text, root):
    """`text` with `root` and the profiles named, timings blanked and every fraction at four digits."""
    for folder, name in ((root, '<ROOT>'), (PROFILES, '<PROFILES>')):
        text = text.replace(str(folder), name).replace(folder.as_posix(), name)
        text = text.replace(json.dumps(str(folder), ensure_ascii=False)[1:-1], name)
    text = BUILD.sub(r'"\1":"B"', PROGRESS.sub('', DRIVER.sub('', TIMING.sub('T', text))))
    return FRACTION.sub(lambda match: f'{float(match.group()):.4g}', text)


def png(width, height, channels, pixels):
    """An 8-bit PNG of `pixels`, rows top first."""
    def chunk(kind, data):
        return struct.pack('>I', len(data))+kind+data+struct.pack('>I', zlib.crc32(kind+data))
    colour = {1: 0, 3: 2, 4: 6}[channels]
    stride = width*channels
    rows = b''.join(b'\0'+bytes(pixels[y*stride:(y+1)*stride]) for y in range(height))
    return (b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR', struct.pack('>2I5B', width, height, 8, colour, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(rows))+chunk(b'IEND', b''))


def png_pixels(data):
    """The size and raw bytes of an 8-bit, non-interlaced PNG, with its row filters undone."""
    width, height, _, colour = struct.unpack_from('>2I2B', data, 16)
    channels = {0: 1, 2: 3, 6: 4}[colour]
    at, packed = 8, b''
    while at < len(data):
        length, kind = struct.unpack_from('>I4s', data, at)
        if kind == b'IDAT':
            packed += data[at+8:at+8+length]
        at += 12+length
    raw, stride, pixels, previous = zlib.decompress(packed), width*channels, bytearray(), bytearray(width*channels)
    for y in range(height):
        kind, row = raw[y*(stride+1)], bytearray(raw[y*(stride+1)+1:(y+1)*(stride+1)])
        for x in range(stride):
            left = row[x-channels] if x >= channels else 0
            up, corner = previous[x], previous[x-channels] if x >= channels else 0
            guess = left+up-corner
            paeth = min((abs(guess-left), 0, left), (abs(guess-up), 1, up), (abs(guess-corner), 2, corner))[2]
            row[x] = (row[x]+(0, left, up, (left+up)//2, paeth)[kind]) & 0xff
        pixels += row
        previous = row
    return f'{width}x{height}x{channels} {hashlib.sha256(pixels).hexdigest()[:16]}'


class Record:
    """What one pin collects, hashed when it is checked."""

    def __init__(self, root):
        self.root = root
        self.lines = []

    def run(self, *arguments, threaded=False):
        """Runs the baker and adds its status, output and errors without blank lines; the lines of
        a `threaded` run, whose workers print in any order, are sorted."""
        result = subprocess.run([str(BAKER), *map(str, arguments)], capture_output=True, text=True,
                                timeout=600)
        self.lines.append(f'$ {rounded(" ".join(map(str, arguments)), self.root)} -> {result.returncode}')
        for stream in (result.stdout, result.stderr):
            lines = [line for line in rounded(stream, self.root).splitlines()
                     if line.strip() and not LOADING.match(line)]
            self.lines.extend(sorted(lines) if threaded else lines)
        return result

    def tree(self, folder):
        """Adds every file under `folder`: text rounded, PNG pixels decoded, other binaries named."""
        for path in sorted(p for p in Path(folder).rglob('*') if p.is_file()):
            name = path.relative_to(folder).as_posix()
            if path.suffix == '.log' or name.startswith('.bake-stage-'):
                continue
            if path.suffix == '.png':
                self.lines.append(f'{name} {png_pixels(path.read_bytes())}')
            elif path.suffix in BINARY:
                self.lines.append(name)
            else:
                self.lines.append(f'{name}\n{rounded(path.read_text(encoding="utf-8", errors="replace"), self.root)}')

    def portable_batch(self):
        """The batch reports pin actual coverage, without platform paths or CPU-dependent hashes."""
        paths = re.compile(r'<(?:ROOT|PROFILES)>(?:\\+[^\s"\\]+)+')
        self.lines = [re.sub(r'"coverage_hash":\s*"\d+"', '"coverage_hash": "HASH"',
                             paths.sub(lambda match: re.sub(r'\\+', '/', match.group()), line))
                      for line in self.lines]

    def digest(self):
        """The first 16 hex digits of the SHA-256 of the record."""
        return hashlib.sha256('\n'.join(self.lines).encode()).hexdigest()[:16]


def floats(data):
    """Every 4-byte word of `data` read as a float32 and written with four significant digits."""
    count = len(data)//4
    return ' '.join(f'{value:.4g}' for value in struct.unpack(f'<{count}f', data[:4*count]))


def pokitaru_level(root, height=2.5):
    """The made-up room as the NTSC Pokitaru export, its ocean at `height` and a sloped beach."""
    beach = (((-16, -16, 0), (16, -16, 0), (0, -9, 4)),)
    level, gameplay, _ = exported_room(root, wall_opening=True, extra_triangles=beach)
    manifest = json.loads((level/'manifest.json').read_text())
    manifest['level'] = 11
    (level/'manifest.json').write_text(json.dumps(manifest))
    (level/'placements.json').write_text(json.dumps(dict(ties=[], shrubs=[], mobys=[
        {'index': 0, 'class': 1111, 'fields': {'pvar_index': 0}}])))
    data = bytearray(0x100)
    table, block = 0x100, 0x110
    struct.pack_into('<I', data, 4*21, table)
    struct.pack_into('<I', data, 4*22, block)
    data += struct.pack('<2i', 0, 0x18)+bytes(8)
    data += bytes(0x14)+struct.pack('<f', height)
    gameplay.write_bytes(bytes(data))
    return level


def bake_settings(level, **settings):
    """Gives the made-up level number 8 and writes its probe-bake.json."""
    manifest = json.loads((level/'manifest.json').read_text())
    manifest['level'] = 8
    manifest['collision'] = 'collision.glb'
    (level/'manifest.json').write_text(json.dumps(manifest))
    (level/'probe-bake.json').write_text(json.dumps(dict(version=1, **settings)))
    matrix = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0.5, 1]
    (level/'placements.json').write_text(json.dumps(dict(ties=[], shrubs=[], mobys=[
        {'index': 0, 'class': 0, 'matrix': matrix}])))


@unittest.skipIf(BAKER is None, 'run with the native enhanced baker path')
class BakerPin(unittest.TestCase):
    maxDiff = None

    def pin(self, record, *expected):
        """Checks the record's hash against the known ones; prints the record on a mismatch.

        A bake can have more than one known hash: the float results of the ray kernels differ
        between CPU models even with Embree held to SSE2, so each CPU the CI runs on has its own.
        Embree starts its divisions from rcpps and rsqrtps, whose last bits are up to the CPU maker.
        """
        got = record.digest()
        if got not in expected:
            print('\n'.join(line for line in record.lines if line.startswith('$ ')), file=sys.stderr)
        if os.environ.get('OPENRAC_PIN_DUMP'):
            Path(os.environ['OPENRAC_PIN_DUMP'], self.id().rsplit('.', 1)[-1]).write_text('\n'.join(record.lines), encoding='utf-8')
        self.assertIn(got, expected)

    def test_messages_and_argument_errors(self):
        """Help, printed profiles and the errors of bad or missing arguments."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            record = Record(root)
            for arguments in (['--help'], ['--print-profile'], ['--print-interior-profile'],
                              ['--print-water-profile'], ['--bogus'], ['--level-dir'],
                              ['--level-dir', root/'missing', '--inspect'], ['--spacing', '0'],
                              ['--rays', 'x'], ['--bounds', '1,2,3'], ['--lattice-bounds', '1,2'],
                              ['--inspect-emissive-task', root], ['--infer-interiors'],
                              ['--audit-gi', root], ['--bake-all'], ['--bake-all', '--levels-dir', root],
                              ['--compression', 'bogus'], ['--probe-header-bytes', root/'missing'],
                              ['--structure-preview', root], ['--debug-preview-from', root],
                              ['--refresh-reflection-coverage', root], ['--sky', 'bogus'],
                              ['--threads', '-1'], ['--max-distance', 'x'], ['--light-set', '99']):
                record.run(*arguments)
            # The ASTC cache command adds one line to each of the four usage messages.
            texture_help = 'openrac-enhanced-baker --bake-original-textures LEVEL_DIR LEVEL_BAKE_DIR'
            self.assertEqual(record.lines.count(texture_help), 4)
            record.lines = [line for line in record.lines if line != texture_help]
            self.pin(record, '6d6fa1fa15b2996e', '78b40e58e73afd12')

    def test_single_level_bake_inspect_and_verify(self):
        """A whole-level bake to one file, then its inspection, verification and header bytes."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            level, _, _ = exported_room(root, wall_opening=True)
            record = Record(root)
            output = root/'bake.orpg'
            options = ['--spacing', '4', '--rays', '16', '--bounces', '1', '--threads', '2']
            record.run('--level-dir', level, '--inspect', *options)
            record.run('--level-dir', level, '--output', output, *options)
            record.run('--level-dir', level, '--output', output, *options)
            record.run('--level-dir', level, '--verify', output, *options)
            record.run('--level-dir', level, '--verify', output, '--compare-coarse', output, *options)
            record.run('--probe-header-bytes', output)
            bounded = root/'bounded.orpg'
            record.run('--level-dir', level, '--output', bounded, '--bounds', '-4,-4,0,4,4,4',
                       '--sky', 'uniform', '--environment', '0.25', '--resolution', '4', *options)
            record.run('--level-dir', level, '--verify', bounded, '--bounds', '-4,-4,0,4,4,4',
                       '--sky', 'uniform', '--environment', '0.25', '--resolution', '4', *options)
            record.tree(root/'level')
            self.pin(record, '3e7bdd725a624a56', '66da46e9ccf3a48b')

    def test_bake_all_with_hints_and_a_failed_level(self):
        """A bake of four levels: coverage hints, free probes, a level that fails and a coast."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            exports = root/'exports'
            exports.mkdir()
            regions = dict(enabled=True, interior_lighting=True)
            hints = dict(interior_lighting=False, no_moby_seeds=True, no_geometry_coverage=True,
                         coverage_hints=[dict(start=[0, 0, 1], end=[0, 0, 4], horizontal_spacing=4,
                                              vertical_spacing=1),
                                         dict(start=[-6, -6, 1], end=[6, 6, 3], horizontal_spacing=2,
                                              vertical_spacing=2)])
            settings = [dict(regions=hints, environment_probes=dict(enabled=False)),
                        dict(regions=regions, dense_spacing=[4, 4, 4]),
                        dict(regions=regions), dict(regions=regions)]
            for index, setting in enumerate(settings):
                (root/f'source_{index}').mkdir()
                level, _, _ = exported_room(root/f'source_{index}', wall_opening=index == 0)
                final = exports/f'level_{index:02}'
                shutil.move(level, final)
                bake_settings(final, **setting)
            (exports/'level_02'/'collision.glb').write_bytes(b'not a model')
            (exports/'level_03'/'ocean-profile.json').write_text(json.dumps(dict(
                coast=dict(origin=[0, 0], offshore_depth=10))))
            cache = root/'cache'
            record = Record(root)
            record.run('--bake-all', '--levels-dir', exports, '--output-dir', cache, '--update',
                       '--jobs', '1', '--threads', '2', '--rays', '16', '--bounces', '1',
                       '--profiles-dir', PROFILES, '--no-lz4-assets', threaded=True)
            record.tree(cache)
            record.tree(exports/'level_03')
            # The cache stamps include the ceiling placement revision. The scene and profile
            # fingerprints differ between the Linux and Windows math libraries.
            record.portable_batch()
            self.pin(record, '89627d4d09e82e9e')

    def test_batch_preview_audit_and_reflection_refresh(self):
        """A batch bake with its preview page, then a support audit and a reflection refresh."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            exports = root/'exports'
            exports.mkdir()
            (root/'source').mkdir()
            level, _, _ = exported_room(root/'source', wall_opening=True,
                                        extra_triangles=[((-2, -2, 4.9), (2, -2, 4.9), (2, 2, 4.9))],
                                        extra_colour=(8, 8, 8))
            final = exports/'level_00'
            shutil.move(level, final)
            bake_settings(final, regions=dict(enabled=True, interior_lighting=True),
                          dense_spacing=[2, 2, 2],
                          environment_probes=dict(resolution=4, filter_samples=2, maximum_probes=16))
            cache = root/'cache'
            record = Record(root)
            record.run('--bake-all', '--levels-dir', exports, '--output-dir', cache, '--update',
                       '--jobs', '1', '--threads', '2', '--rays', '16', '--bounces', '1',
                       '--profiles-dir', PROFILES, '--no-lz4-assets', threaded=True)
            bake = cache/'level_00'
            receivers = root/'receivers.json'
            receivers.write_text(json.dumps(dict(
                version=1, game_version='rac1-ntsc', level=8,
                receivers=[dict(position=[0, 0, 2], normal=[0, 0, 1]),
                           dict(position=[3, -3, 0.5], normal=[0, 1, 0]),
                           dict(position=[0, 8.5, 2.5], normal=[0, -1, 0]),
                           dict(position=[10000, 10000, 10000], normal=[0, 0, 1])])))
            record.run('--audit-gi', bake, '--receivers', receivers)
            record.run('--refresh-reflection-coverage', bake, '--level-dir', final)
            record.run('--debug-preview-from', bake, '--level-dir', final)
            record.run('--debug-preview-from', bake, '--level-dir', final, '--no-prototypes')
            record.tree(bake)
            # The preview now projects watershed columns along their local up vectors.
            record.portable_batch()
            self.pin(record, 'cd325074a95d8db6')

    def test_emission_commands(self):
        """Mesh emission measured and migrated, emission textures generated and fingerprinted."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            level, _, _ = exported_room(root)
            emission_mesh(level, pixel=b'\xff\x40\x80\xff')
            manifest = json.loads((level/'manifest.json').read_text())
            manifest['terrain'] = 'panel.glb'
            (level/'manifest.json').write_text(json.dumps(manifest))
            (level/'probe-emission.json').write_text('{"textures/panel.png":{"bake_intensity":2}}')
            gradient = [(x*37+y*91) % 256 for y in range(4) for x in range(4)]
            source = [value for x in range(16) for value in ((x*16) % 256, 255-x*8, 200-(x*11) % 200)]
            (level/'textures'/'source.png').write_bytes(png(4, 4, 3, source))
            profiles = root/'profiles'
            version = profiles/'rac1-ntsc'
            (version/'emission-masks').mkdir(parents=True)
            (profiles/'rac1'/'material-overrides.json').parent.mkdir(parents=True)
            (profiles/'rac1'/'material-overrides.json').write_text('{"version":1}')
            (version/'material-overrides.json').write_text('{"version":1}')
            (version/'emission-masks'/'ring.png').write_bytes(png(4, 4, 1, gradient))
            (version/'emission-textures.json').write_text(json.dumps(dict(version=1, textures=[
                dict(output='solid.png', mask='ring.png', mode='solid', colour=[245, 5, 3]),
                dict(output='tint.png', mask='ring.png', mode='tint', source='textures/source.png',
                     colour=[10, 200, 90], gain=1.5),
                dict(output='plain.png', mask='ring.png', mode='source', source='textures/source.png'),
                dict(output='cyan.png', cyan_range=[10, 120], mode='source', source='textures/source.png',
                     gain=2)])))
            catalog = version/'catalog.json'
            catalog.write_text(json.dumps(dict(version=1, materials=[])))
            defaults = version/'level_01'/'defaults.json'
            defaults.parent.mkdir()
            defaults.write_text('{"static_mobys":[42]}')
            record = Record(root)
            record.run('--calculate-mesh-emission', level)
            measured = root/'measured.json'
            measured.write_text(json.dumps(dict(version=1, presets={}, overrides=[])))
            record.run('--migrate-mesh-emission', level, measured)
            review = root/'review.json'
            review.write_text(json.dumps(dict(version=1, game='rac1-ntsc', tasks=[
                dict(id='lamp', level=1, camera=dict(position=[0, 0, 4], forward=[0, 0.2, -1])),
                dict(id='bad', level=1, camera=dict(position=[0, 0, 4], forward=[0, 0, 0]))])))
            shutil.copytree(level, root/'levels'/'level_01')
            for task in ('lamp', 'bad', 'missing'):
                record.run('--inspect-emissive-task', root/'levels', review, task)
            record.run('--prepare-level-emission', level, catalog, defaults)
            record.run('--prepare-level-emission', level, catalog, defaults)
            record.run('--print-emission-fingerprint', level, profiles)
            record.tree(level)
            record.tree(profiles)
            self.pin(record, '489f689bd45a4f89', '978e82bdb4356064')

    def test_interiors(self):
        """Interior inference from an input file and the level preparation of interiors."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            level, gameplay, output = exported_room(root, wall_opening=True)
            record = Record(root)
            record.run('--prepare-level-interiors', level, gameplay, output)
            record.run('--prepare-level-interiors', level, gameplay, output)
            inputs = sorted(output.rglob('interior-input.json'))
            if inputs:
                record.run('--infer-interiors', inputs[0], root/'inferred.json')
                record.run('--infer-interiors', inputs[0], root/'inferred-2.json', '2')
            record.tree(output)
            record.tree(level)
            for name in ('inferred.json', 'inferred-2.json'):
                if (root/name).is_file():
                    record.lines.append(rounded((root/name).read_text(), root))
            self.pin(record, '47e0f5e7a7dc3005', '5ae4567f5209647f')

    def test_water_coast_wave_and_spectrum(self):
        """The Pokitaru coast patch, its coastal wave and ocean spectrum, and their errors."""
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            level = pokitaru_level(root)
            record = Record(root)
            patch = record.run('--bake-pokitaru-coast', level, -16, -16, 64, .5)
            (root/'patch.json').write_text(patch.stdout)
            record.run('--bake-coastal-wave', root/'patch.json', 8, 30, 12)
            record.run('--bake-coastal-wave', root/'patch.json', 3.5, -120, 6)
            record.run('--bake-ocean-spectrum', root/'patch.json', 12)
            # The spectrum takes only the Pokitaru patch at its height of 223.
            runtime = json.loads(patch.stdout)
            runtime['mean_height'] = 223
            (root/'runtime.json').write_text(json.dumps(runtime))
            for depth in (12, 40, .1):
                record.run('--bake-ocean-spectrum', root/'runtime.json', depth)
            small = record.run('--bake-pokitaru-coast', level, -12, -12, 24, 1)
            (root/'small.json').write_text(small.stdout)
            record.run('--bake-coastal-wave', root/'small.json', 6, 90, 10)
            record.run('--bake-ocean-spectrum', root/'small.json', 12)
            for arguments in ((level, 0, 0, 0, 1), (level, 0, 0, 300, 1), (level, 0, 0, 8, 0),
                              (root/'missing', 0, 0, 8, 1)):
                record.run('--bake-pokitaru-coast', *arguments)
            for arguments in ((0, 30, 12), (8, 30, -1), (.1, 30, 12)):
                record.run('--bake-coastal-wave', root/'patch.json', *arguments)
            for depth in (-1, .01):
                record.run('--bake-ocean-spectrum', root/'patch.json', depth)
            record.run('--bake-coastal-wave', root/'missing.json', 8, 30, 12)
            record.run('--bake-pokitaru-coast', level, 0, 0)
            (root/'other').mkdir()
            other = pokitaru_level(root/'other')
            manifest = json.loads((other/'manifest.json').read_text())
            manifest['level'] = 1
            (other/'manifest.json').write_text(json.dumps(manifest))
            record.run('--bake-pokitaru-coast', other, 0, 0, 8, 1)
            (other/'placements.json').write_text('{"ties":[],"shrubs":[],"mobys":[]}')
            manifest['level'] = 11
            (other/'manifest.json').write_text(json.dumps(manifest))
            record.run('--bake-pokitaru-coast', other, 0, 0, 8, 1)
            self.pin(record, 'b2911516ee3dcae4', 'c731717b081b235c')

    def test_water_decode_and_bake(self):
        """The water sources of the NTSC and PAL test overlays, and the water bake of each."""
        profiles = Path(__file__).resolve().parents[2]/'lighting'/'profiles'
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            record = Record(root)
            for version in ('ntsc', 'pal'):
                (root/version).mkdir()
                level, _, output = exported_room(root/version)
                profile = (profiles/f'rac1-{version}'/'level_01'/'probe-bake.json').read_text()
                (level/'probe-bake.json').write_text(profile)
                manifest = json.loads((level/'manifest.json').read_text())
                manifest['version'] = version
                (level/'manifest.json').write_text(json.dumps(manifest))
                (level/'bake-inputs/overlay.bin').write_bytes(overlay(version))
                decoded = record.run('--decode-water', level)
                (root/'request.json').write_text(decoded.stdout)
                record.run('--bake-water', root/'request.json', output/'water.bin')
                for suffix in ('.bin', '.mesh'):
                    path = output/('water'+suffix)
                    record.lines.append(f'{path.name} {floats(path.read_bytes()) if path.is_file() else "-"}')
            self.pin(record, '917e0518865f1a53', 'e2529aa8d07897be')


if __name__ == '__main__':
    unittest.main()
