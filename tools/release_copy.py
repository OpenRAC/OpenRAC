#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
The games a dev release's installer carries, kept as one archive so that a stable release can put
the very same files into its launcher instead of building the games again
(.github/workflows/launcher.yml, .github/workflows/stable-release.yml).

  python3 tools/release_copy.py pack OUT.tar --commit SHA --system NAME PATH...
  python3 tools/release_copy.py unpack ARCHIVE --commit SHA --system NAME
  python3 tools/release_copy.py verify ARCHIVE

pack puts each PATH (a file or a folder, relative to the repository) in a tar with copy.json: the
commit, the system and every file's SHA-256. A tar, not the artifact's own zip: it keeps the
programs' executable bits and macOS's symbolic links. unpack checks the commit and the system,
puts the files back in place of what the checkout has there and checks every hash. verify checks the files on disk
against the archive again, after the launcher's build. Standard library only.
"""

import argparse
import hashlib
import io
import json
import shutil
import sys
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MANIFEST = "copy.json"
# Tauri puts the launcher's own Android library beside the games: it is the launcher's, not theirs.
LEFT_OUT = {"libopenrac_launcher_lib.so"}


def file_hash(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def walk(root: Path, paths: list[str]) -> list[Path]:
    """Every file and link under PATHS, sorted, without the ones LEFT_OUT."""
    found = []
    for name in paths:
        path = root / name
        if not path.exists() and not path.is_symlink():
            raise SystemExit(f"{name} does not exist")
        if path.is_dir() and not path.is_symlink():
            found += [p for p in path.rglob("*") if p.is_symlink() or p.is_file()]
        else:
            found.append(path)
    return sorted(p for p in found if p.name not in LEFT_OUT)


def hashes(root: Path, files: list[Path]) -> dict[str, str]:
    """Each file's SHA-256 by its path from ROOT; a link's is its target, as "link:TARGET"."""
    out = {}
    for path in files:
        key = path.relative_to(root).as_posix()
        out[key] = f"link:{path.readlink().as_posix()}" if path.is_symlink() else file_hash(path)
    return out


def pack(out: Path, commit: str, system: str, paths: list[str], root: Path = ROOT) -> dict:
    files = walk(root, paths)
    manifest = {"commit": commit, "system": system, "paths": paths, "files": hashes(root, files)}
    data = json.dumps(manifest, indent=1, sort_keys=True).encode()
    with tarfile.open(out, "w") as tar:
        info = tarfile.TarInfo(MANIFEST)
        info.size = len(data)
        tar.addfile(info, io.BytesIO(data))
        for path in files:
            tar.add(path, arcname=path.relative_to(root).as_posix(), recursive=False)
    print(f"{out}: {len(files)} files of {system} at {commit}")
    return manifest


def read_manifest(archive: Path) -> dict:
    with tarfile.open(archive) as tar:
        member = tar.extractfile(MANIFEST)
        if member is None:
            raise SystemExit(f"{archive} has no {MANIFEST}")
        return json.load(member)


def check(manifest: dict, root: Path) -> list[str]:
    """The files on disk that differ from the manifest."""
    files = walk(root, manifest["paths"])
    found = hashes(root, files)
    wrong = [name for name, value in manifest["files"].items() if found.get(name) != value]
    wrong += [name for name in found if name not in manifest["files"]]
    return sorted(set(wrong))


def unpack(archive: Path, commit: str, system: str, root: Path = ROOT) -> dict:
    manifest = read_manifest(archive)
    if manifest["commit"] != commit:
        raise SystemExit(f"{archive} holds the games of {manifest['commit']}, not of {commit}")
    if manifest["system"] != system:
        raise SystemExit(f"{archive} holds the games of {manifest['system']}, not of {system}")
    with tarfile.open(archive) as tar:
        members = [m for m in tar.getmembers() if m.name != MANIFEST]
        for member in members:
            if member.name not in manifest["files"]:
                raise SystemExit(f"{archive}: {member.name} is not in its {MANIFEST}")
        # What the checkout has there goes first, so the folders hold the archive's files alone.
        for name in manifest["paths"]:
            path = (root / name).resolve()
            if not path.is_relative_to(root.resolve()) or path == root.resolve():
                raise SystemExit(f"{archive}: {name} is not a folder of the repository")
            if path.is_dir() and not path.is_symlink():
                shutil.rmtree(path)
            elif path.exists() or path.is_symlink():
                path.unlink()
        # "tar" keeps the modes and links as packed, and refuses paths that leave ROOT.
        tar.extractall(root, members=members, filter="tar")
    wrong = check(manifest, root)
    if wrong:
        raise SystemExit("files that differ from the dev release's:\n  " + "\n  ".join(wrong))
    print(f"{archive}: {len(manifest['files'])} files of {system} at {commit}, every hash the same")
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("pack")
    p.add_argument("out", type=Path)
    p.add_argument("paths", nargs="+")
    for p in (p, sub.add_parser("unpack")):
        p.add_argument("--commit", required=True)
        p.add_argument("--system", required=True)
    sub.choices["unpack"].add_argument("archive", type=Path)
    sub.add_parser("verify").add_argument("archive", type=Path)
    args = parser.parse_args()
    if args.command == "pack":
        pack(args.out, args.commit, args.system, args.paths)
    elif args.command == "unpack":
        unpack(args.archive, args.commit, args.system)
    else:
        wrong = check(read_manifest(args.archive), ROOT)
        if wrong:
            raise SystemExit("files that changed during the launcher's build:\n  " + "\n  ".join(wrong))
        print(f"{args.archive}: the files are still the dev release's")
    return 0


if __name__ == "__main__":
    sys.exit(main())
