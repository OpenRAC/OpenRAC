#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
The port's build preparation kept as tars on an HTTP server, for CI in throwaway VMs (Crow's
Windows check, .crow/scripts/ci.sh port-windows), under keys from tools/ci_cache.py:

  sources  the pinned dependency sources (port/build/<preset>/_deps/*-src)
  prep     CMake's configure results (CMakeCache.txt, CMakeFiles/<version>)
  hostgen  hostgen's output (games/*/gen); hostgen redoes only a game whose inputs changed

  python tools/tar_cache.py restore URL PART [--preset release]
  python tools/tar_cache.py save [--force]

URL is the server's base: GET URL/<zone>/<name> gives the latest copy (404: none), PUT stores one.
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
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.error
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ci_cache  # noqa: E402

STATE = Path(".crow-out/tar-cache.json")
NAME = re.compile(r"^[A-Za-z0-9._-]+$")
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


def keys(part, preset):
    system = f"{platform.system()}-{platform.machine()}".lower()
    found = {"sources": f"sources-v1-{preset}-{system}-{files_digest(SOURCE_INPUTS)}"}
    prep = identity(ci_cache.installed_identity)
    if prep:
        found["prep"] = f"prep-v1-{part}-{preset}-{prep}-{files_digest(PREP_INPUTS)}"
    hostgen = identity(ci_cache.hostgen_identity)
    if hostgen:
        found["hostgen"] = f"hostgen-v1-{part}-{preset}-{hostgen}"
    for name in found.values():
        assert NAME.match(name), name
    return found


def url_of(base, zone, name):
    return f"{base.rstrip('/')}/{zone}/{name}"


def restore(args):
    state = {"url": args.url, "preset": args.preset, "keys": keys(args.part, args.preset), "hits": {}}
    for zone, name in state["keys"].items():
        try:
            with urllib.request.urlopen(url_of(args.url, zone, name), timeout=60) as answer, \
                    tempfile.TemporaryFile() as stream:
                while chunk := answer.read(1 << 20):
                    stream.write(chunk)
                stream.seek(0)
                with tarfile.open(fileobj=stream, mode="r:*") as tar:
                    tar.extractall(".", filter="data")
            state["hits"][zone] = True
            print(f"{zone}=hit")
        except urllib.error.HTTPError as error:
            print(f"tar cache: {zone} {'missing' if error.code == 404 else f'HTTP {error.code}'}", file=sys.stderr)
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
            request = urllib.request.Request(url_of(state["url"], zone, name), method="PUT",
                                             data=archive.open("rb"),
                                             headers={"Content-Length": str(archive.stat().st_size),
                                                      "Content-Type": "application/octet-stream"})
            try:
                with urllib.request.urlopen(request, timeout=1800):
                    pass
                print(f"tar cache: saved {zone} ({archive.stat().st_size >> 20} MB)")
            except (OSError, urllib.error.HTTPError) as error:
                print(f"tar cache: {zone} not saved ({error})", file=sys.stderr)
            finally:
                request.data.close()
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    p = commands.add_parser("restore")
    p.add_argument("url")
    p.add_argument("part")
    p.add_argument("--preset", default="release")
    p = commands.add_parser("save")
    p.add_argument("--force", action="store_true")
    args = parser.parse_args()
    return restore(args) if args.command == "restore" else save(args)


if __name__ == "__main__":
    sys.exit(main())
