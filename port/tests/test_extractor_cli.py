# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Run openrac-extractor on command lines and check its exit statuses and what it prints.

Usage: python test_extractor_cli.py EXTRACTOR_EXE

Pins extract/main.cpp's command line for the extractor's refactor: the expected values were read
from a run of the program before it, odd ones included (an option with no value after it is an
unknown argument, -h ends the program even after other arguments). Every accepted line names an
image that does not exist, so the run stops at once with error 4040; no disc is needed.
"""

import subprocess
import sys
import tempfile
from pathlib import Path

# The program's exit statuses (extract/main.cpp): success, a failed run, a wrong command line.
OK = 0
FAILED = 1
USAGE = 2

USAGE_TEXT = (
    'usage: openrac-extractor IMAGE --game GAME [--proj-path DIR] [--extract] [--validate]\n'
    '                         [--decompile] [--compile] [--json]\n'
    '\n'
    'Sets a game up from the image (.iso) of your own disc. With no step named, runs\n'
    'them all. GAME is rac1, rac2, rac3 or rac4; DIR defaults to the current folder.\n'
)

# Command lines main() refuses, and the problem it names before the help text.
REFUSED = [
    ([], 'no image named'),
    (['missing.iso'], '--game must be rac1, rac2, rac3 or rac4'),
    (['missing.iso', '--game', 'rac5'], '--game must be rac1, rac2, rac3 or rac4'),
    (['missing.iso', '--game', 'RAC1'], '--game must be rac1, rac2, rac3 or rac4'),
    (['missing.iso', '--game'], 'unknown argument --game'),
    (['missing.iso', '--game='], '--game must be rac1, rac2, rac3 or rac4'),
    (['missing.iso', '--proj-path'], 'unknown argument --proj-path'),
    (['missing.iso', '--bogus', '--game', 'rac1'], 'unknown argument --bogus'),
    (['missing.iso', 'other.iso', '--game', 'rac1'], 'unknown argument other.iso'),
    (['missing.iso', '--gamerac1'], 'unknown argument --gamerac1'),
    (['missing.iso', '-x', '--game', 'rac1'], 'unknown argument -x'),
    (['--game', 'rac1'], 'no image named'),
    (['missing.iso', '--bogus', '-h'], 'unknown argument --bogus'),
]

# Command lines main() accepts, after the image name; each runs and fails with 4040.
ACCEPTED = [
    ['--game', 'rac1'],
    ['--game=rac2'],
    ['-g', 'rac3'],
    ['-g=rac4'],
    ['--game', 'rac1', '--game', 'rac2'],
    ['--game', 'rac1', '--proj-path', 'somewhere'],
    ['--game', 'rac1', '--proj-path=somewhere'],
    ['--game', 'rac1', '-e', '-v', '-d', '-c'],
    ['--game', 'rac1', '--extract', '--validate', '--decompile', '--compile'],
    ['--game', '--json'],  # --json is --game's value, refused later as a game
]


def run(extractor, args, cwd):
    """Runs the extractor with `args` in `cwd` and returns its status, stdout and stderr."""
    result = subprocess.run([str(extractor), *args], capture_output=True, text=True,
                            errors='replace', timeout=60, cwd=cwd)
    return result.returncode, result.stdout, result.stderr


def check_help(extractor, cwd):
    """Checks -h and --help: the help text on stdout and success, even after other arguments."""
    for args in (['-h'], ['--help'], ['-h', '--bogus'], ['missing.iso', '--help']):
        status, out, err = run(extractor, args, cwd)
        assert status == OK, f'{args}: {status}'
        assert out == USAGE_TEXT and err == '', f'{args}: {out!r} {err!r}'


def check_refused(extractor, cwd):
    """Checks each refused command line: status 2, the problem and the help text on stderr."""
    for args, problem in REFUSED:
        status, out, err = run(extractor, args, cwd)
        assert status == USAGE, f'{args}: {status}\n{err}'
        assert out == '' and err == f'openrac-extractor: {problem}\n{USAGE_TEXT}', f'{args}: {err!r}'


def check_accepted(extractor, cwd):
    """Checks each accepted command line: it runs and fails on the missing image with 4040."""
    expected = 'error 4040: the file is not a disc image (.iso) (missing.iso)\n'

    for args in ACCEPTED:
        status, out, err = run(extractor, ['missing.iso', *args], cwd)

        # --json as --game's value leaves no game the extractor knows.
        if args == ['--game', '--json']:
            assert status == USAGE, f'{args}: {status}'
            continue

        assert status == FAILED, f'{args}: {status}\n{out}{err}'
        assert out == '' and err == expected, f'{args}: {out!r} {err!r}'

    status, out, err = run(extractor, ['missing.iso', '--game', 'rac1', '--json'], cwd)
    assert status == FAILED, status
    assert err == '' and out == ('{"type":"error","code":4040,"message":"the file is not a disc '
                                 'image (.iso) (missing.iso)"}\n'), out


def main(extractor):
    extractor = Path(extractor).resolve()

    with tempfile.TemporaryDirectory(prefix='openrac_extractor_cli') as folder:
        check_help(extractor, folder)
        check_refused(extractor, folder)
        check_accepted(extractor, folder)
        assert list(Path(folder).iterdir()) == [], 'a refused or failed run wrote files'

    print('command lines: passed')


if __name__ == '__main__':
    main(*sys.argv[1:])
