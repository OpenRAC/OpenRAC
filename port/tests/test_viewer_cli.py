# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Run openrac-viewer on command lines and on viewer_test's level, and check what it does.

Usage: python test_viewer_cli.py VIEWER_EXE LEVEL_DIR

Pins the program's behaviour for the viewer's refactor: the expected values were read from a run
of the program before it, odd ones included (an option with no value reads as empty, --frames and
--size ignore text after their numbers). LEVEL_DIR is the level tests/viewer_test.cpp writes (the
viewer test is this test's fixture). The command line checks need no display: a level that does
not exist fails to load (exit 1) only after the options were accepted, and a refused line exits 2
first. The drawing checks exit 77 (skipped) when no window or GL context opens.
"""

import struct
import subprocess
import sys
import tempfile
from pathlib import Path

# The program's exit statuses (viewer/main.cpp): run()'s failure and the usage.
FAILED = 1
USAGE = 2
# ctest's SKIP_RETURN_CODE for the viewer tests.
SKIPPED = 77

# Command lines parse() accepts; each is run with a level directory that does not exist.
ACCEPTED = [
    [],
    ['--frames', '3'],
    ['--frames', '3x'],  # from_chars stops at the x
    ['--size', '640x480'],
    ['--size', '16x16'],
    ['--size', '640x480junk'],  # from_chars stops at the j
    ['--camera', '1,2,3,4,5'],
    ['--camera', '-1.5,2e1,0,90,-45'],
    ['--texture-filter', 'normal'],
    ['--texture-filter', 'edge-aware'],
    ['--fullscreen'],
    ['--borderless'],
    ['--no-vsync'],
    ['--no-lighting'],
    ['--medial-axis'],
    ['--reflection-probes'],
    ['--state'],  # no value: an empty path, so no memory picture
    ['--screenshot'],  # no value: an empty name, so a window
    ['--state', 'picture.bin'],
]

# Command lines parse() refuses, after the level directory.
REFUSED = [
    ['--frames', '0'],
    ['--frames', '-1'],
    ['--frames', 'x'],
    ['--frames'],
    ['--size', '15x480'],
    ['--size', '640x15'],
    ['--size', '640'],
    ['--size', 'x480'],
    ['--size', '640x'],
    ['--camera', '1,2,3,4'],
    ['--camera', '1,2,3,4,5,6'],
    ['--camera', '1,,3,4,5'],
    ['--camera', '1,2,3,4,5x'],
    ['--camera'],
    ['--texture-filter', 'linear'],
    ['--texture-filter'],
    ['--unknown'],
    ['second_level'],
    ['-'],
    [''],
]

# What run() logs about viewer_test's level before it opens a window (tests/viewer_test.cpp).
LEVEL_LINES = [
    'sky: 0 placed',
    'terrain: 1 placed',
    'ties: 1 placed',
    'shrubs: 0 placed',
    'mobys: 1 placed',
    'animated props: 0 placed',
    'level 3: 3 models, 32 vertices, 16 triangles, 2 textures (0 missing), 3 placed',
]


def run(viewer, args):
    """Runs the viewer with `args` and returns its exit status and its output, both streams."""
    result = subprocess.run([str(viewer), *args], capture_output=True, text=True,
                            errors='replace', timeout=120)
    return result.returncode, result.stdout + result.stderr


def png_size(path):
    """Returns the width and height in a PNG's header."""
    data = Path(path).read_bytes()
    assert data[:8] == b'\x89PNG\r\n\x1a\n', f'{path} is not a PNG'
    return struct.unpack('>II', data[16:24])


def check_command_lines(viewer, missing):
    """Checks the exit status and the usage of each command line."""
    status, output = run(viewer, [])
    assert status == USAGE, f'no arguments: {status}'
    assert output.startswith('usage: openrac-viewer LEVEL_DIR [options]\n'), output
    status, _ = run(viewer, ['--no-lighting'])
    assert status == USAGE, f'no level: {status}'
    status, _ = run(viewer, ['--frames', '2', missing])
    assert status == FAILED, f'option before the level: {status}'

    manifest = Path(missing) / 'manifest.json'

    for args in ACCEPTED:
        status, output = run(viewer, [missing, *args])
        assert status == FAILED, f'{args}: {status}\n{output}'
        assert f'cannot read {manifest}' in output, f'{args}: {output}'

    for args in REFUSED:
        status, output = run(viewer, [missing, *args])
        assert status == USAGE, f'{args}: {status}\n{output}'
        assert output.startswith('usage: '), f'{args}: {output}'

    print('command lines: passed')


def check_drawing(viewer, level, folder):
    """Checks the level's log lines, a headless screenshot, and a memory picture too small to use.

    Returns False when no window or GL context opens, so nothing was drawn."""
    shot = Path(folder) / 'shot.png'
    status, output = run(viewer, [level, '--screenshot', str(shot), '--frames', '2',
                                  '--size', '64x48'])

    for line in LEVEL_LINES:
        assert line in output, f'{line!r} not in\n{output}'

    if status == FAILED and not shot.exists() and 'draw calls' not in output:
        print(f'no window or GL context; drawing skipped\n{output}')
        return False

    assert status == 0, f'screenshot: {status}\n{output}'
    assert png_size(shot) == (64, 48), png_size(shot)
    assert f'{shot}: ' in output and ' draw calls, ' in output, output
    picture = Path(folder) / 'small.bin'
    picture.write_bytes(bytes(16))
    status, output = run(viewer, [level, '--screenshot', str(Path(folder) / 'state.png'),
                                  '--state', str(picture)])
    assert status == FAILED, f'small memory picture: {status}\n{output}'
    assert not (Path(folder) / 'state.png').exists()
    print('drawing: passed')
    return True


def main(viewer, level):
    viewer = Path(viewer).resolve()

    with tempfile.TemporaryDirectory(prefix='openrac_viewer_cli') as folder:
        check_command_lines(viewer, str(Path(folder) / 'no_level'))
        drawn = check_drawing(viewer, level, folder)

    sys.exit(0 if drawn else SKIPPED)


if __name__ == '__main__':
    main(*sys.argv[1:])
