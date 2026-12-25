#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Bake and verify sparse/dense probes for every exported level in one version.

Uses each level's settings. Outputs contain game data and must stay local.
--jobs bakes that many levels at once (0: one per four of the threads the bake
may use, as many as the estimated scene-memory budget holds). One native coordinator
shares tracing workers between levels instead of reserving threads per level.
The bake uses all but a few of the CPU's threads (openrac_common.background),
at below-normal priority: the computer stays usable while it runs, and the
largest levels start first. Without --update a new output root
is required and previous bakes are preserved. With --update (the launcher's
way) the root is a cache: a level whose export, levels format, baker profile
and options are those of its last verified bake is kept, any other is baked
again in a folder of its own and put in place only once it is verified. A bake
stopped part way keeps that folder: the next one goes on from the grids it
verified. While it runs it prints "Lighting N% (about M minutes left)" for the
launcher's progress bar, over every level, weighted by the size of its export.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sys
import threading
import time

sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import background, digest, files as file_ops  # noqa: E402

import bake_level  # noqa: E402
import diagnostics  # noqa: E402
import seed_regions as seeds  # noqa: E402
from native_coordinator import NativeCoordinator  # noqa: E402

# Each level's record of what its bake was made from (--update compares it).
STAMP = 'openrac-bake.json'
# The same record in a level's unfinished folder: a later run goes on from it only when it matches.
PARTIAL_STAMP = 'openrac-bake.partial.json'
# What a stamp is: 3 names the baker by its profile (baker_profile), 2 by its file's digest.
STAMP_VERSION = 3
# Options that change the bake's bytes; --threads does not (bake_level preserves output bytes).
BAKE_OPTIONS = ('--rays', '--bounces')
# Limits simultaneous scene preparation to roughly one level per four tracing threads.
THREADS_PER_LEVEL = 4


def discover_levels(levels_dir: Path):
    levels = sorted((path for path in levels_dir.iterdir()
                     if path.is_dir() and re.fullmatch(r'level_\d+', path.name)),
                    key=lambda path: (int(path.name[6:]), path.name))
    if not levels:
        raise ValueError(f'no exported level directories found in {levels_dir}')
    for level in levels:
        if not (level/'manifest.json').is_file():
            raise ValueError(f'missing export manifest: {level}/manifest.json')
    return levels


def bake_options(options) -> list[str]:
    """The options that change a bake, in order (for its stamp)."""
    options, out = list(options), []
    for i, option in enumerate(options):
        if option in BAKE_OPTIONS and i + 1 < len(options):
            out += [option, options[i + 1]]
    return out


def planner_hash() -> str:
    """The digest of what plans a level's regions: the planner's scripts and the moby whitelist.
    Not this file, which only runs the levels: a change to how they are run keeps every bake."""
    digest = hashlib.sha256()
    directory = Path(__file__).parent
    profiles = seeds.ROOT/'port/polaris/enhanced/lighting/profiles'
    paths = list(directory.glob('*.py'))+list(profiles.glob('*/moby-seeds.json'))
    for path in sorted(paths):
        if not path.name.startswith('test_') and path.name != Path(__file__).name:
            digest.update(path.name.encode())
            digest.update(path.read_bytes())
    return digest.hexdigest()


def baker_profile(baker: Path, level: Path, options) -> str:
    """What the baker makes of LEVEL with OPTIONS (--print-profile): its probe format and bake
    version and every value that decides a bake, the same text for the same baker however often
    it is built. Its digest stands for the baker in a level's stamp; the baker's file did until
    2026-10-24, and every build of a new commit changed it, so each one baked every level again."""
    return diagnostics.capture([str(baker), '--level-dir', str(level), *bake_options(options),
                                '--print-profile']).strip()


def level_stamp(level: Path, baker_hash: str, options, profile=None) -> dict:
    """What a level's bake is made from: its export's manifest (which carries the levels
    format), the native baker's profile (BAKER_HASH, the digest of baker_profile), planner,
    per-level settings and options that change the result."""
    manifest = level/'manifest.json'
    try:
        levels_format = json.loads(manifest.read_text()).get('format')
    except (ValueError, AttributeError):
        levels_format = None
    config = json.loads((level/'probe-bake.json').read_text()) if (level/'probe-bake.json').exists() else {}
    resolved = profile or {}
    environment = config.get('environment_probes', {})
    has_global_setting = isinstance(environment.get('global_probe'), dict)
    has_authored_volumes = bool(environment.get('authored_volumes'))
    explicit_reflections = environment.get('enabled', has_global_setting or has_authored_volumes)
    reflections = resolved.get(
        'reflections', explicit_reflections and (
            has_global_setting or has_authored_volumes or resolved.get('strategy') != 'scene'
        )
    )
    global_probe = reflections and isinstance(
        resolved.get('global_reflection_probe', environment.get('global_probe')), dict
    )
    structure_hints = level/'structure-hints.json'
    return {'version': STAMP_VERSION, 'planner_sha256': planner_hash(),
            'region_settings_sha256': digest.sha256(level/'probe-regions.json') if (level/'probe-regions.json').exists() else None,
            'profile_sha256': digest.sha256(level/'probe-bake.json') if (level/'probe-bake.json').exists() else None,
            'emission_sha256': digest.sha256(level/'probe-emission.json') if (level/'probe-emission.json').exists() else None,
            'interiors_sha256': digest.sha256(level/'probe-interiors.json') if (level/'probe-interiors.json').exists() else None,
            'manifest_sha256': digest.sha256(manifest), 'levels_format': levels_format,
            'baker_profile_sha256': baker_hash, 'options': bake_options(options),
            'water_mask_sha256': digest.sha256(level/'water.bin') if (level/'water.bin').exists() else None,
            **({'environment_probes': 20} if reflections else {}),
            **({'global_reflection_probe': True} if global_probe else {}),
            **({'structure_hints_sha256': digest.sha256(structure_hints)} if structure_hints.is_file() else {}),
            **({'authored_reflection_volumes': True} if reflections and has_authored_volumes else {})}


def up_to_date(output: Path, stamp: dict, profile: dict | None = None) -> bool:
    """Whether the bake in OUTPUT is the one STAMP describes. A stamp of version 2, which named the
    baker by its file's digest (and changed with every build), is kept when the export, levels
    format, settings and options agree and its bake has PROFILE's probe format and bake version:
    the bakes made before the stamp changed are not thrown away for it."""
    try:
        old = json.loads((output/STAMP).read_text())
    except (OSError, ValueError):
        return False
    try:
        result = json.loads((output/'bake-result.json').read_text())
        if not isinstance(result, dict) or result.get('verified') is not True:
            return False
        if stamp.get('global_reflection_probe') or stamp.get('authored_reflection_volumes'):
            environment = output/'environment.orpe'
            if (result.get('empty') or result.get('environment') != environment.name
                or not environment.is_file() or environment.stat().st_size == 0):
                return False
        if not empty_bake(output):
            regions = result.get('regions', [])
            if not isinstance(regions, list):
                return False
            names = ['sparse.orpg', *regions]
            if any(not isinstance(name, str) or Path(name).name != name or not name.endswith('.orpg')
                   or not (output/name).is_file() or (output/name).stat().st_size == 0 for name in names):
                return False
    except (OSError, ValueError, TypeError):
        return False
    if (stamp.get('environment_probes') and not result.get('empty')
        and result.get('environment_unavailable') is not True
        and not (output/'environment.orpe').is_file()):
        return False
    if old == stamp:
        return True
    if not isinstance(old, dict) or old.get('version') != 2 or profile is None:
        return False
    same = ('manifest_sha256', 'levels_format', 'region_settings_sha256', 'profile_sha256',
            'structure_hints_sha256', 'water_mask_sha256', 'options')
    if any(old.get(key) != stamp.get(key) for key in same):
        return False
    try:
        result = json.loads((output/'bake-result.json').read_text())
    except (OSError, ValueError):
        return False
    return (result.get('bake_version') == profile.get('bake_version')
            and result.get('probe_format_version') == profile.get('probe_format_version'))


def empty_bake(output: Path) -> bool:
    """Whether OUTPUT is a level with nothing to bake (bake_level's 'empty' result)."""
    try:
        return json.loads((output/'bake-result.json').read_text()).get('empty') is True
    except (OSError, ValueError, AttributeError):
        return False


def time_left(seconds: float) -> str:
    """'about 12 minutes left', in round words."""
    minutes = round(seconds / 60)
    if minutes >= 90:
        return f'about {round(minutes / 60)} hours left'
    if minutes >= 2:
        return f'about {minutes} minutes left'
    return 'about a minute left' if seconds > 45 else 'less than a minute left'


# A level's bake takes up to about 0.75 GB at once (a large level's scene, regions and planner).
LEVEL_MEMORY = 1 << 30


def physical_memory() -> int | None:
    """The machine's memory in bytes, or None when it cannot be told."""
    try:
        if os.name == 'nt':
            import ctypes

            class Status(ctypes.Structure):
                _fields_ = [('length', ctypes.c_ulong), ('load', ctypes.c_ulong),
                            ('total', ctypes.c_ulonglong), ('available', ctypes.c_ulonglong),
                            ('page_total', ctypes.c_ulonglong), ('page_available', ctypes.c_ulonglong),
                            ('virtual_total', ctypes.c_ulonglong), ('virtual_available', ctypes.c_ulonglong),
                            ('extended', ctypes.c_ulonglong)]
            status = Status()
            status.length = ctypes.sizeof(Status)
            return status.total if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)) else None
        return os.sysconf('SC_PAGE_SIZE') * os.sysconf('SC_PHYS_PAGES')
    except (AttributeError, OSError, ValueError):
        return None


def automatic_jobs() -> int:
    """One level per THREADS_PER_LEVEL of the threads the bake may use, as many as half the
    memory holds."""
    jobs = max(1, background.cpu_budget() // THREADS_PER_LEVEL)
    memory = physical_memory()
    if memory:
        jobs = min(jobs, max(1, memory // 2 // LEVEL_MEMORY))
    return jobs


def with_threads(options) -> list[str]:
    """Add the shared tracing budget unless the caller already supplied one."""
    options = list(options)
    if '--threads' not in options:
        options += ['--threads', str(background.cpu_budget())]
    return options


def level_size(level: Path) -> int:
    """The bytes of a level's export: roughly how long it takes to bake."""
    return sum(path.stat().st_size for path in level.rglob('*') if path.is_file())


def publish(work, final):
    previous = final.with_name('.'+final.name+'.previous')
    if previous.exists():
        if not final.exists():
            file_ops.rename(previous, final)
        else:
            shutil.rmtree(previous)
    moved = final.exists()
    if moved:
        file_ops.rename(final, previous)
    try:
        file_ops.rename(work, final)
    except Exception as error:
        error.bake_code = 'publish'
        if moved:
            try:
                file_ops.rename(previous, final)
            except Exception as rollback:
                raise RuntimeError(f'Installation failed: {error}; previous lighting remains at {previous}; restoration failed: {rollback}') from error
        raise
    if moved:
        try:
            shutil.rmtree(previous)
        except OSError as error:
            print(f'Lighting warning: new bake installed; old backup retained at {previous}: {error}', file=sys.stderr, flush=True)


def bake_all(levels_dir: Path, output_dir: Path, baker: Path, *, disc=None,
             options=(), dry_run=False, update=False, jobs=1, memory_limit=0):
    levels_dir, output_dir, baker = levels_dir.resolve(), output_dir.resolve(), baker.resolve()
    print(f'Bake inputs: {levels_dir}\nBake cache: {output_dir}\nNative baker: {baker}', flush=True)
    levels = discover_levels(levels_dir)
    # Check everything before starting the first potentially expensive bake.
    if output_dir.is_relative_to(levels_dir):
        raise ValueError('bake outputs must be outside the source levels directory')
    if output_dir.exists() and not update:
        raise ValueError('choose a new output directory; previous bakes are preserved')
    if not dry_run and not baker.is_file():
        raise ValueError(f'native baker not found: {baker}; build it or pass --baker')
    if jobs <= 0:
        jobs = automatic_jobs()
    jobs = max(1, min(jobs, len(levels)))
    if dry_run:
        for level in levels:
            print(f'{level} -> {output_dir/level.name}', flush=True)
        print(f'{len(levels)} levels, {jobs} at once; no probes baked.', flush=True)
        return True

    output_dir.mkdir(parents=True, exist_ok=update)
    # Every admitted scene shares one native pool instead of reserving a fixed slice per level.
    options = with_threads(options)
    thread_budget = int(options[options.index('--threads') + 1])
    memory_budget = memory_limit or max(LEVEL_MEMORY, (physical_memory() or LEVEL_MEMORY * jobs * 2) // 2)
    sizes = [level_size(level) for level in levels]
    reservations = [max(LEVEL_MEMORY, size * 4) for size in sizes]
    report = {'version': 1, 'levels_dir': str(levels_dir), 'levels': [
        {'level': level.name, 'verified': False} for level in levels]}
    lock = threading.RLock()
    done = [0]
    # How far each level is (0 to 1), weighted by the size of its export for the whole bake's share.
    weights = [max(1, size) for size in sizes]
    fractions = [0.0] * len(levels)
    clock = {'start': time.monotonic(), 'base': None, 'shown': -1.0, 'at': 0.0}

    def show_progress(force=False):
        """'Lighting 42.5% (about 12 minutes left)': read by the launcher's bar
        (launcher/src/lib/progress.ts), each half per cent or ten seconds at most."""
        with lock:
            part = sum(w * f for w, f in zip(weights, fractions)) / sum(weights)
            now = time.monotonic()
            if not force and part - clock['shown'] < 0.005 and now - clock['at'] < 10:
                return
            clock['shown'], clock['at'] = part, now
            # The time left from what this run has baked: levels kept from before do not count.
            if clock['base'] is None:
                clock['base'], clock['start'] = part, now
            made, spent = part - clock['base'], now - clock['start']
            left = f' ({time_left(spent * (1 - part) / made)})' if made > 0.01 and spent > 20 and part < 1 else ''
            print(f'Lighting {part * 100:.1f}%{left}', flush=True)

    def save_report():
        path = output_dir/'bake-all-result.json'
        part = path.with_name(path.name + '.part')
        part.write_text(json.dumps(report, indent=2, allow_nan=False)+'\n', encoding='utf-8')
        file_ops.replace(part, path)

    def finished(index, result, what):
        with lock:
            done[0] += 1
            fractions[index] = 1.0
            save_report()
            print(f'[{done[0]}/{len(levels)}] {result["level"]}: {what}', flush=True)
            # After the count, so that the newest line the launcher reads is the whole bake's share.
            show_progress(force=True)

    def level_progress(index):
        def heard(fraction):
            # A level is done once it is verified (finished), not when its last probe is traced.
            fractions[index] = min(fraction, 0.99)
            show_progress()
        return heard

    def bake_work(index):
        level = levels[index]
        result = report['levels'][index]
        final = output_dir/level.name
        stamp = profile = None
        diagnostics.stage('Prepare water', bake_level.prepare_water.prepare, level,
                          diagnostics.read_json(level/'manifest.json'), disc, baker=baker)
        diagnostics.stage('Prepare emission', bake_level.prepare_emission, level, baker)
        if update:
            text = diagnostics.stage('Read baker profile', baker_profile, baker, level, options)
            profile = diagnostics.parse_profile(text)
            stamp = level_stamp(level, hashlib.sha256(text.encode()).hexdigest(), options, profile)
        if update and up_to_date(final, stamp, profile):
            if json.loads((final/STAMP).read_text()) != stamp:
                (final/STAMP).write_text(json.dumps(stamp, indent=2)+'\n', encoding='utf-8')
            if empty_bake(final):
                result.update(verified=True, empty=True, kept=True)
            else:
                result.update(verified=True, sparse=f'{level.name}/sparse.orpg', kept=True)
            finished(index, result, 'up to date')
            return
        if final.exists():
            print(f'{level.name}: cached lighting is outdated or incomplete; rebuilding', flush=True)
        # A cache's level is baked beside the one in place, which it replaces once verified. What
        # a stopped bake left there is gone on from when it was made from the same inputs.
        work = output_dir/f'.{level.name}.partial' if update else final
        if update:
            try:
                same = json.loads((work/PARTIAL_STAMP).read_text()) == stamp
            except (OSError, ValueError):
                same = False
            if work.exists() and not same:
                print(f'{level.name}: unfinished cache inputs differ or cannot be read; rebuilding partial grids', flush=True)
                shutil.rmtree(work)
            work.mkdir(parents=True, exist_ok=True)
            (work/PARTIAL_STAMP).write_text(json.dumps(stamp, indent=2)+'\n', encoding='utf-8')
            if same:
                print(f'{level.name}: going on from the bake that was stopped', flush=True)
        sparse = diagnostics.stage('Bake and verify lighting', bake_level.bake_level, level, work, baker,
                                   disc=disc, options=options, resume=update, progress=level_progress(index),
                                   process_factory=coordinator.process_factory(index))
        # Preparation can refresh generated interior sources beside the export.
        stamp = level_stamp(level, hashlib.sha256(text.encode()).hexdigest(), options) if update else None
        if update:
            (work/STAMP).write_text(json.dumps(stamp, indent=2)+'\n', encoding='utf-8')
            diagnostics.stage('Install verified lighting', publish, work, final)
            (final/PARTIAL_STAMP).unlink(missing_ok=True)
            sparse = final/sparse.name if sparse is not None else None

        if sparse is None:
            result.update(verified=True, empty=True)
            finished(index, result, 'nothing to bake (it keeps its own lighting)')
            return
        result.update(verified=True, sparse=sparse.relative_to(output_dir).as_posix())
        finished(index, result, 'baked')

    def bake(index):
        level = levels[index]
        result = report['levels'][index]
        try:
            bake_work(index)
        except Exception as error:
            result['error'] = str(error)
            result['diagnostic'] = diagnostics.failed(error, level=level.name, log=output_dir/'probe-bake.log')
            print(f'{level.name}: partial grids and native logs retained for diagnosis and retry', file=sys.stderr, flush=True)
            finished(index, result, 'failed')

    save_report()
    show_progress(force=True)
    records = [dict(id=index, weight=size, memory=reservations[index]) for index, size in enumerate(sizes)]
    with NativeCoordinator(baker, output_dir, threads=thread_budget, jobs=jobs, memory=memory_budget) as coordinator:
        coordinator.run(records, bake)

    passed = sum(result['verified'] for result in report['levels'])
    print(f'Verified {passed}/{len(levels)} levels. Summary: '
          f'{output_dir/"bake-all-result.json"}', flush=True)
    print(f'openrac-output: {output_dir}', flush=True)
    failures = [item for item in report['levels'] if not item['verified']]
    if failures and failures[0].get('diagnostic'):
        print(diagnostics.PREFIX + json.dumps(dict(failures[0]['diagnostic'], failed_levels=len(failures))), file=sys.stderr, flush=True)
    return passed == len(levels)


def main():
    diagnostics.configure_streams()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--levels-dir', type=Path, required=True,
                        help='one exported version containing level_XX directories')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='new output root (or, with --update, the cache); each level gets its own directory')
    parser.add_argument('--baker', type=Path, default=seeds.ROOT/'port/build/release'/
                        ('openrac-enhanced-baker.exe' if os.name == 'nt' else 'openrac-enhanced-baker'))
    parser.add_argument('--disc', type=Path, help='fallback for older exports without gameplay')
    parser.add_argument('--rays', type=int, help='quality override for every level')
    parser.add_argument('--bounces', type=int, help='bounce override for every level')
    parser.add_argument('--threads', type=int, help='CPU bake threads; 0 uses all, 1 is serial')
    parser.add_argument('--jobs', type=int, default=1,
                        help='levels baked at once; 0 is one per four threads of the bake, as memory allows (default 1)')
    parser.add_argument('--memory-mib', type=int, default=0,
                        help='estimated resident scene budget in MiB; 0 uses half physical RAM')
    parser.add_argument('--update', action='store_true',
                        help='keep up-to-date levels of an existing output root and bake the others again')
    parser.add_argument('--dry-run', action='store_true', help='list levels without baking or writing')
    args = parser.parse_args()
    # Whatever the player does comes first; the bake has the rest of the CPU.
    background.lower_priority()
    options = []
    for key in ('rays', 'bounces', 'threads'):
        value = getattr(args, key)
        if value is not None:
            options.extend(('--'+key, str(value)))
    try:
        if args.dry_run:
            success = bake_all(args.levels_dir, args.output_dir, args.baker, disc=args.disc,
                               options=options, dry_run=True, update=args.update, jobs=args.jobs,
                               memory_limit=args.memory_mib * (1 << 20))
        else:
            if args.output_dir.resolve().is_relative_to(args.levels_dir.resolve()):
                raise ValueError('bake outputs must be outside the source levels directory')
            if args.output_dir.exists() and not args.update:
                raise ValueError('choose a new output directory; previous bakes are preserved')
            with diagnostics.transcript(args.output_dir, baker=args.baker) as log:
                try:
                    success = bake_all(args.levels_dir, args.output_dir, args.baker, disc=args.disc,
                                       options=options, update=True, jobs=args.jobs,
                                       memory_limit=args.memory_mib * (1 << 20))
                except Exception as error:
                    diagnostics.failed(error, log=log)
                    return 1
    except Exception as error:
        diagnostics.failed(error)
        return 1
    return 0 if success else 1


if __name__ == '__main__':
    sys.exit(main())
