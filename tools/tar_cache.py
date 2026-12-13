#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
The port's build preparation kept as tars on an HTTP server, for CI in throwaway VMs (Crow's
Windows check, .crow/scripts/ci.sh port-windows), or in a folder on an agent that keeps one (the
Linux checks keep the sources there), under keys from tools/ci_cache.py:

  sources  the pinned dependency sources (port/build/<preset>/_deps/*-src)
  prep     CMake's configure results (CMakeCache.txt, CMakeFiles/<version>)
  hostgen  hostgen's output (games/*/gen); hostgen redoes only a game whose inputs changed

  python tools/tar_cache.py restore URL PART [--preset release] [--zones sources,prep,hostgen]
  python tools/tar_cache.py save [--force]

URL is the server's base: GET URL/<zone>/<name> gives the latest copy (404: none), PUT stores one.
A URL without "://" is a folder: URL/<zone>/<name> is the file, and a save there also removes that
zone's tars unused for two weeks.
restore prints `sources=hit` when the sources came back (build_port.py then skips their download)
and remembers what it found in .crow-out/tar-cache.json. save, after a passing build and tests,
uploads what was missing or changed. A cache that fails is skipped: it never fails a build. Only
checks use it, never release builds: a pull request's code could write a bad tar. Standard
library only.
"""

import argparse
import glob
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ci_cache  # noqa: E402

STATE = Path(".crow-out/tar-cache.json")
NAME = re.compile(r"^[A-Za-z0-9._-]+$")
ZONES = ("sources", "prep", "hostgen")
# A folder's tars unused this long go at the next save there.
UNUSED_DAYS = 14
# What decides each cache's contents (port-build-cache's hashFiles lists).
SOURCE_INPUTS = ["port/cmake/Android.cmake", "port/cmake/ArmAsr.cmake", "port/cmake/BakeLz4.cmake",
                 "port/cmake/Compressonator.cmake", "port/cmake/Dependencies.cmake", "port/cmake/Fsr3.cmake",
                 "port/cmake/Luau.cmake", "port/cmake/ProbeCompression.cmake", "port/cmake/Tracy.cmake"]
PREP_INPUTS = ["port/**/CMakeLists.txt", "port/cmake/**", "port/CMakePresets.json", "tools/build_port.py",
               "tools/ci_cache.py", "tools/tar_cache.py"]


def files_digest(patterns):
    digest = hashlib.sha256()
    for path in sorted({p for pattern in patterns for p in glob.glob(pattern, recursive=True) if Path(p).is_file()}):
        digest.update(path.replace("\\", "/").encode() + b"\0" + Path(path).read_bytes())
    return digest.hexdigest()[:16]


def identity(collect):
    """ci_cache's fingerprint: the compilers, the pixi environment's packages and the SDK paths
    (INCLUDE, LIB)."""
    try:
        return ci_cache.fingerprint(collect())[:16]
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        print(f"tar cache: no {collect.__name__} ({error})")
        return None


def paths(zone, preset):
    build = Path("port/build") / preset
    if zone == "sources":
        return [p for p in build.glob("_deps/*-src") if p.name != "openrac_compressonator-src"]
    if zone == "prep":
        return [build / "CMakeCache.txt", *build.glob("CMakeFiles/[0-9]*")]
    out = []
    for gen in build.glob("games/*/gen"):
        out += [p for p in gen.iterdir() if p.name not in ("prep", "hostgen.stamp")]
    return out


def hostgen_state(preset):
    """Each game's input digest: hostgen's output changed when one of these did."""
    found = sorted((Path("port/build") / preset).glob("games/*/gen/inputs.sha256"))
    return hashlib.sha256(b"".join(p.as_posix().encode() + p.read_bytes() for p in found)).hexdigest()


def keys(part, preset, zones=ZONES):
    system = f"{platform.system()}-{platform.machine()}".lower()
    found = {}
    if "sources" in zones:
        found["sources"] = f"sources-v1-{preset}-{system}-{files_digest(SOURCE_INPUTS)}"
    prep = identity(ci_cache.installed_identity) if "prep" in zones else None
    if prep:
        found["prep"] = f"prep-v1-{part}-{preset}-{prep}-{files_digest(PREP_INPUTS)}"
    hostgen = identity(ci_cache.hostgen_identity) if "hostgen" in zones else None
    if hostgen:
        found["hostgen"] = f"hostgen-v1-{part}-{preset}-{hostgen}"
    for name in found.values():
        assert NAME.match(name), name
    return found


def url_of(base, zone, name):
    return f"{base.rstrip('/')}/{zone}/{name}"


def folder_of(base):
    """The folder a URL names, or None for a server."""
    return None if "://" in base else Path(base)


def fetch(base, zone, name, stream):
    """Copies a tar into stream; False when there is none."""
    folder = folder_of(base)
    if folder:
        try:
            source = (folder / zone / name).open("rb")
        except FileNotFoundError:
            return False
        with source:
            shutil.copyfileobj(source, stream, 1 << 20)
        # Marks it used, for the cleanup in store().
        os.utime(folder / zone / name)
        return True
    try:
        with urllib.request.urlopen(url_of(base, zone, name), timeout=60) as answer:
            shutil.copyfileobj(answer, stream, 1 << 20)
    except urllib.error.HTTPError as error:
        if error.code == 404:
            return False
        raise
    return True


def store(base, zone, name, archive):
    folder = folder_of(base)
    if folder:
        target = folder / zone / name
        target.parent.mkdir(parents=True, exist_ok=True)
        # Another job may save the same tar at the same time: each writes its own file first.
        part = target.with_name(f".{name}.{os.getpid()}")
        shutil.copyfile(archive, part)
        os.replace(part, target)
        for old in target.parent.iterdir():
            if old != target and time.time() - old.stat().st_mtime > UNUSED_DAYS * 86400:
                old.unlink(missing_ok=True)
        return
    with archive.open("rb") as data:
        request = urllib.request.Request(url_of(base, zone, name), method="PUT", data=data,
                                         headers={"Content-Length": str(archive.stat().st_size),
                                                  "Content-Type": "application/octet-stream"})
        with urllib.request.urlopen(request, timeout=1800):
            pass


def restore(args):
    zones = getattr(args, "zones", ZONES)
    found = keys(args.part, args.preset, zones)
    state = {"url": args.url, "preset": args.preset, "hits": {},
             "keys": {zone: name for zone, name in found.items() if zone in zones}}
    for zone, name in state["keys"].items():
        try:
            with tempfile.TemporaryFile() as stream:
                if not fetch(args.url, zone, name, stream):
                    print(f"tar cache: {zone} missing", file=sys.stderr)
                    continue
                stream.seek(0)
                with tarfile.open(fileobj=stream, mode="r:*") as tar:
                    tar.extractall(".", filter="data")
            state["hits"][zone] = True
            print(f"{zone}=hit")
        except urllib.error.HTTPError as error:
            print(f"tar cache: {zone} HTTP {error.code}", file=sys.stderr)
        except (OSError, tarfile.TarError, ValueError, TypeError) as error:
            print(f"tar cache: {zone} not restored ({error})", file=sys.stderr)
            # Half a cache is worse than none: the build makes it all again.
            for path in paths(zone, args.preset):
                if path.is_dir():
                    shutil.rmtree(path, ignore_errors=True)
                else:
                    path.unlink(missing_ok=True)
    state["hostgen_state"] = hostgen_state(args.preset)
    STATE.parent.mkdir(exist_ok=True)
    STATE.write_text(json.dumps(state, indent=1), encoding="utf-8")
    return 0


def save(args):
    if not STATE.exists():
        print("tar cache: nothing restored, nothing to save")
        return 0
    state = json.loads(STATE.read_text(encoding="utf-8"))
    for zone, name in state["keys"].items():
        changed = zone == "hostgen" and hostgen_state(state["preset"]) != state["hostgen_state"]
        if state["hits"].get(zone) and not changed and not args.force:
            continue
        found = paths(zone, state["preset"])
        if not found or not all(p.exists() for p in found):
            print(f"tar cache: no {zone} to save")
            continue
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "cache.tar.gz"
            with tarfile.open(archive, "w:gz", compresslevel=1) as tar:
                for path in found:
                    tar.add(path.as_posix())
            try:
                store(state["url"], zone, name, archive)
                print(f"tar cache: saved {zone} ({archive.stat().st_size >> 20} MB)")
            except (OSError, urllib.error.HTTPError) as error:
                print(f"tar cache: {zone} not saved ({error})", file=sys.stderr)
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    p = commands.add_parser("restore")
    p.add_argument("url")
    p.add_argument("part")
    p.add_argument("--preset", default="release")
    p.add_argument("--zones", type=lambda text: tuple(text.split(",")), default=ZONES,
                   help="the zones to restore, comma separated (default: all)")
    p = commands.add_parser("save")
    p.add_argument("--force", action="store_true")
    args = parser.parse_args()
    return restore(args) if args.command == "restore" else save(args)


if __name__ == "__main__":
    sys.exit(main())
