# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Hand a cache from a merge queue run to develop (.github/actions/cache-out).

pack OUT: put the files that KEY's PATHS name (as actions/cache would find them) in OUT/<name>/,
as one tar per root ("/", or each Windows drive) with names relative to it and manifest.json,
and print name= and dir= for $GITHUB_OUTPUT. The name starts with the runner's system and CPU
(cache-Linux-X64-...).
unpack DIR SLOTS: extract each artifact under DIR to where it came from and print key_N and path_N
(N from 1 to SLOTS) for $GITHUB_OUTPUT, for cache-handoff.yml's save steps.
plan NAME...: print the save matrix for cache-handoff.yml: each artifact with the runner that
saves it (a cache saved on another system has another version and is never found).
prune KEY: after KEY was saved, delete develop's older caches of the same family (gh api), so
each family keeps one copy in the repository's 10 GB.
"""

import glob
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile

# The runner that saves an artifact, by the system and CPU of the job that packed it. Every image
# of a system has the same workspace and home paths, which the cache's version depends on.
RUNNERS = {
    "Linux-X64": "ubuntu-26.04",
    "Linux-ARM64": "ubuntu-24.04-arm",
    "Windows-X64": "windows-latest",
    "macOS-ARM64": "macos-latest",
}

# Families whose keys change every run or every input change: only the newest copy is worth
# keeping. Other caches are keyed by exact inputs and are small.
FAMILIES = (
    re.compile(r"^(ccache-.+-success-)\d+-\d+$"),
    re.compile(r"^(hostgen-v2-.+-)[0-9a-f]+$"),
    re.compile(r"^(port-[a-z0-9]+(?:-[a-z0-9]+)*-h)[0-9a-f]+$"),
    re.compile(r"^(cargo-v1-.+-)[0-9a-f]+$"),
)


def expand(pattern):
    """The files PATTERN matches, as actions/cache's globbing would: a directory means its tree."""
    found = set()
    for match in glob.glob(os.path.expanduser(pattern), recursive=True):
        path = Path(match).absolute()
        if path.is_dir():
            found.update(p for p in path.rglob("*") if p.is_file() or p.is_symlink())
        elif path.exists() or path.is_symlink():
            found.add(path)
    return found


def matched(paths):
    """The files PATHS (one pattern per line, "!" to leave out) name."""
    included, excluded = set(), set()
    for line in paths.splitlines():
        line = line.strip()
        if line:
            (excluded if line.startswith("!") else included).update(expand(line.lstrip("!")))
    return sorted(included - excluded)


def output(lines):
    with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as stream:
        stream.write("".join(lines))


def multiline(name, value):
    delimiter = "EOF_" + hashlib.sha1(value.encode()).hexdigest()
    return f"{name}<<{delimiter}\n{value}\n{delimiter}\n"


def system():
    """The runner's system and CPU as Actions names them, for example Linux-X64."""
    return f"{os.environ.get('RUNNER_OS', 'Linux')}-{os.environ.get('RUNNER_ARCH', 'X64')}"


def pack(out):
    key, paths = os.environ["KEY"], os.environ["PATHS"]
    files = matched(paths)
    if not files:
        print(f"cache {key}: no files")
        return
    # One archive per root: "/" on Linux and macOS, each drive on Windows (Cargo's home is on C:,
    # the workspace on D:).
    roots = sorted({path.anchor for path in files})
    # Readable, and unique per key even when two long keys share their start.
    readable = re.sub(r"[^A-Za-z0-9._-]", "_", key)[:150]
    name = f"cache-{system()}-{readable}-{hashlib.sha1(key.encode()).hexdigest()[:10]}"
    folder = Path(out) / name
    folder.mkdir(parents=True, exist_ok=True)
    for number, root in enumerate(roots):
        with tarfile.open(folder / f"cache-{number}.tar", "w") as archive:
            for path in files:
                if path.anchor == root:
                    archive.add(path, arcname=path.relative_to(root).as_posix(), recursive=False)
    manifest = {"key": key, "path": paths, "roots": roots}
    (folder / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
    print(f"cache {key}: {len(files)} files")
    output([f"name={name}\n", f"dir={folder}\n"])


def unpack(root, slots):
    # One artifact downloaded by name lands in ROOT itself, several in a folder each.
    manifests = sorted([*Path(root).glob("manifest.json"), *Path(root).glob("*/manifest.json")])
    if len(manifests) > slots:
        print(f"::warning::{len(manifests)} caches, only the first {slots} are saved")
    lines = []
    for number, manifest in enumerate(manifests[:slots], 1):
        data = json.loads(manifest.read_text(encoding="utf-8"))
        # Artifacts packed before the roots were recorded hold one cache.tar relative to "/".
        archives = [(manifest.parent / f"cache-{index}.tar", base)
                    for index, base in enumerate(data.get("roots", []))]
        if not archives:
            archives = [(manifest.parent / "cache.tar", "/")]
        for archive_path, base in archives:
            with tarfile.open(archive_path) as archive:
                archive.extractall(base, filter="tar")
            archive_path.unlink()
        print(f"cache {data['key']}")
        lines += [multiline(f"key_{number}", data["key"]), multiline(f"path_{number}", data["path"])]
    output(lines)


def runner(name):
    """The runner that saves artifact NAME; one with no system in its name came from Linux."""
    for prefix, label in RUNNERS.items():
        if name.startswith(f"cache-{prefix}-"):
            return label
    return RUNNERS["Linux-X64"]


def plan(names):
    """The save matrix: one entry per artifact, with its runner."""
    return [{"artifact": name, "runner": runner(name)} for name in sorted(set(names))]


def family(key):
    """The part of KEY that every copy of the same cache shares, or None to keep every copy."""
    for pattern in FAMILIES:
        found = pattern.match(key)
        if found:
            return found.group(1)
    return None


def prune(key):
    """Delete develop's copies of KEY's family that are older than KEY; KEY itself stays. Older
    only: a hand-off that saved later from an older run must not delete a newer copy."""
    prefix = family(key)
    if prefix is None:
        return
    repo, ref = os.environ["GH_REPO"], os.environ.get("PRUNE_REF", "refs/heads/develop")
    listed = subprocess.run(
        ["gh", "api", "-X", "GET", f"repos/{repo}/actions/caches", "-f", f"key={prefix}",
         "-f", f"ref={ref}", "-f", "per_page=100", "-q", ".actions_caches"],
        capture_output=True, text=True, check=True).stdout
    for number in older(json.loads(listed or "[]"), key):
        print(f"deleting older cache {number}")
        subprocess.run(["gh", "api", "-X", "DELETE", f"repos/{repo}/actions/caches/{number}"],
                       check=False)


def older(caches, key):
    """The ids of CACHES (the API's entries) in KEY's family created before KEY's own entry."""
    mine = [cache["created_at"] for cache in caches if cache["key"] == key]
    if not mine:
        return []
    # The API matches by prefix only: check the family exactly.
    return [cache["id"] for cache in caches
            if cache["key"] != key and family(cache["key"]) == family(key)
            and cache["created_at"] < min(mine)]


if __name__ == "__main__":
    command = sys.argv[1]
    if command == "pack":
        pack(sys.argv[2])
    elif command == "unpack":
        unpack(sys.argv[2], int(sys.argv[3]))
    elif command == "plan":
        print(json.dumps(plan(sys.argv[2:])))
    elif command == "prune":
        prune(sys.argv[2])
    else:
        sys.exit(f"unknown command {command}")
