# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Find a CI agent's disc images for the disc runs (.crow/README.md, Disc runs).

Each image has one name: the port program's id with .iso (rac1-pal.iso, rac2-ntsc2.iso). The
folders searched are OPENRAC_DISCS (a path list, os.pathsep between folders), then the folders
given on the command line. An image counts only when its size and the program its disc boots
match games/<game>/game.json, so a wrong file falls back to the build without a disc.

  ci_discs.py find ID [--hash] [--stamps DIR] [DIR...]
                                 print the image of ID, or say why there is none (exit 1)
  ci_discs.py list [DIR...]      one line per program: its image or why there is none

--hash also checks the whole image's SHA-1 against game.json, so a damaged copy is passed over
too. --stamps DIR remembers images already hashed (path, size, change time), so an unchanged
image is read once.
"""

import hashlib
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from openrac_common import games, iso9660  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent


def programs() -> dict[str, dict]:
    """Program id (rac1-pal) -> its version's entry in game.json, for each port program."""
    ported = {p.parent.name for p in (ROOT / "port" / "game").glob("*/hostgen.json")}
    out = {}
    for game, name, version in games.versions():
        program = f"{game['id']}-{name}"
        if program in ported and version.get("disc", {}).get("size"):
            out[program] = version
    return out


def search_dirs(extra: list[str]) -> list[Path]:
    dirs = [d for d in os.environ.get("OPENRAC_DISCS", "").split(os.pathsep) if d]
    seen, out = set(), []
    for d in [*dirs, *extra]:
        path = Path(d).expanduser()
        if path not in seen:
            seen.add(path)
            out.append(path)
    return out


def stamp_file(stamps: Path, image: Path) -> Path:
    return stamps / (hashlib.sha256(str(image.resolve()).encode()).hexdigest()[:16] + ".ok")


def hash_matches(image: Path, sha1: str, stamps: Path | None) -> bool:
    info = image.stat()
    mark = f"{image.resolve()} {info.st_size} {info.st_mtime_ns} {sha1}\n"
    if stamps is not None:
        try:
            if stamp_file(stamps, image).read_text() == mark:
                return True
        except OSError:
            pass
    digest = hashlib.sha1()
    with open(image, "rb") as f:
        while chunk := f.read(1 << 22):
            digest.update(chunk)
    if digest.hexdigest() != sha1:
        return False
    if stamps is not None:
        try:
            stamps.mkdir(parents=True, exist_ok=True)
            stamp_file(stamps, image).write_text(mark)
        except OSError:
            pass  # hashed again next time
    return True


def check(image: Path, version: dict, hashed: bool = False, stamps: Path | None = None) -> str | None:
    """Why IMAGE is not this version's disc, or None when it is. HASHED also checks the whole
    image's SHA-1."""
    size = image.stat().st_size
    if size != version["disc"]["size"]:
        return f"{image}: {size} bytes, not {version['disc']['size']}"
    try:
        serial = iso9660.boot_serial(image)
    except (OSError, iso9660.IsoError) as e:
        return f"{image}: not readable as a disc ({e})"
    if serial != version["serial"]:
        return f"{image}: boots {serial or 'nothing'}, not {version['serial']}"
    sha1 = version["disc"].get("sha1")
    if hashed and sha1 and not hash_matches(image, sha1, stamps):
        return f"{image}: damaged (its SHA-1 is not {sha1})"
    return None


def find(program: str, dirs: list[Path], hashed: bool = False,
         stamps: Path | None = None) -> tuple[Path | None, list[str]]:
    """The image of PROGRAM in DIRS, and why each other candidate was passed over."""
    version = programs().get(program)
    if version is None:
        return None, [f"{program}: no such program"]
    reasons = []
    for d in dirs:
        image = d / f"{program}.iso"
        try:
            if not image.is_file():
                continue
            reason = check(image, version, hashed, stamps)
        except OSError as e:
            reason = f"{image}: {e.strerror or e}"
        if reason is None:
            return image.resolve(), reasons
        reasons.append(reason)
    if not reasons:
        reasons.append(f"no {program}.iso in " + (", ".join(str(d) for d in dirs) or "any folder"))
    return None, reasons


def main(argv: list[str]) -> int:
    if not argv or argv[0] not in ("find", "list") or (argv[0] == "find" and len(argv) < 2):
        print("usage: ci_discs.py find ID [--hash] [--stamps DIR] [DIR...] | list [DIR...]",
              file=sys.stderr)
        return 2
    if argv[0] == "find":
        rest, hashed, stamps = argv[2:], False, None
        while rest and rest[0] in ("--hash", "--stamps"):
            if rest[0] == "--hash":
                hashed, rest = True, rest[1:]
            elif len(rest) > 1:
                stamps, rest = Path(rest[1]), rest[2:]
            else:
                print("usage: --stamps DIR", file=sys.stderr)
                return 2
        dirs = search_dirs(rest)
        image, reasons = find(argv[1], dirs, hashed, stamps)
        for reason in reasons:
            print(reason, file=sys.stderr)
        if image is None:
            return 1
        print(image)
        return 0
    dirs = search_dirs(argv[1:])
    print("disc folders: " + (", ".join(str(d) for d in dirs) or "none"))
    for program in sorted(programs()):
        image, reasons = find(program, dirs)
        print(f"  {program}: {image if image else reasons[-1]}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
