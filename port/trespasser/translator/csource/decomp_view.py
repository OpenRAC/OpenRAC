# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""A decompilation by address: its files and names as the port's tables spell them.

rac2-decomp and rac3-decomp give their files readable names and keep where each one's code is as its
key (config/file_names.tsv); rac3-decomp's functions and data have theirs in config/names.tsv (rac2's
are C macros, include/names.h, which hostgen reads as "aliases"). hostgen and the port's tables go by
the keys: a level file's says which level it is for, and they stay the same when a readable name
changes. address_view makes a copy of the checkout with them put back.

    python3 port/trespasser/translator/csource/decomp_view.py rac3 L01_0041BFE8.c   # the file an address names
    python3 port/trespasser/translator/csource/decomp_view.py rac3 src/levels/shared/ui/load_stashed_hud_banks.c   # its address
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
import tempfile
from collections.abc import Iterator
from contextlib import contextmanager
from pathlib import Path

sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import files  # noqa: E402

# The games whose decompilation names its files.
GAMES = ("rac2", "rac3")
# The generated folders, which hold no C of the decompilation: the copy points at them.
LINKED = ("asm", "baserom", "build")
# A file the levels share says which level its addresses are of by its key only.
SHARED = ("src/levels/shared", "src/us/levels/shared", "src/pal/levels/shared", "src/us2/levels/shared")
_LEVEL_FILE = re.compile(r"(?:func_)?L\d\d_[0-9A-F]{8}")
_FIRST_FUNCTION = re.compile(r"(?:localdecomp:start\s+|(?:INCLUDE_ASM|ASM_FUNC)\([^,]*,\s*)func_(L\d\d_[0-9A-F]{8})\b")


def address_paths(source: Path) -> dict[str, str]:
    """Each source file named for what it holds -> the path its address gives it. A checkout from
    before the files had names has none."""
    table = source / "config/file_names.tsv"
    if not table.is_file():
        return {}
    out = {}
    for line in table.read_text(encoding="utf-8").splitlines():
        # The path by address, then the path now (rac3-decomp writes the key before them).
        cols = line.split("\t")[-2:]
        if line.startswith("#") or len(cols) < 2:
            continue
        keyed, present = cols
        if (source / present).is_file() and not (source / keyed).exists():
            out[present] = keyed
    # A shared file added since under its name: its first function's address, as the table's are.
    taken = set(out.values())
    for folder in SHARED:
        for path in sorted((source / folder).rglob("*.c")):
            rel = path.relative_to(source).as_posix()
            if rel in out or _LEVEL_FILE.match(path.name):
                continue
            first = _FIRST_FUNCTION.search(path.read_text(encoding="utf-8", errors="replace"))
            keyed = f"{folder}/{first.group(1)}.c" if first else None
            if keyed and keyed not in taken and not (source / keyed).exists():
                out[rel] = keyed
                taken.add(keyed)
    return out


def _link_folder(folder: Path, link: Path) -> None:
    """LINK leads to FOLDER: a junction on Windows, where a symbolic link needs a privilege."""
    if sys.platform == "win32":
        import _winapi
        _winapi.CreateJunction(str(folder), str(link))
    else:
        link.symlink_to(folder, target_is_directory=True)


def _exporter(source: Path) -> Path:
    """The decompilation's own tool that puts its names back (rac3-decomp's)."""
    return source / "tools/rename.py"


def _export_names(source: Path, folder: Path) -> None:
    """Write the files whose names the decompilation can put back to addresses under FOLDER."""
    folder.mkdir()
    exporter = _exporter(source)
    if exporter.is_file():
        # The decompilation's own exporter: only it knows which spellings are a program's and which
        # keep a caller's suffix. (-B: the checkout is read-only, Python's bytecode cache included.)
        subprocess.run([sys.executable, "-B", str(exporter), "--address-view", str(folder)],
                       check=True, stdout=subprocess.DEVNULL)


def _point_at_commit(source: Path, view: Path) -> None:
    """The copy's HEAD is the checkout's: the tables say which commit they were made from."""
    found = subprocess.run(["git", "rev-parse", "--absolute-git-dir"], cwd=source, capture_output=True, text=True)
    if found.returncode == 0 and (source / ".git").exists():
        (view / ".git").write_text(f"gitdir: {found.stdout.strip()}\n", encoding="utf-8")


@contextmanager
def address_view(source: Path, game: str) -> Iterator[Path]:
    """A read-only copy of GAME's checkout with every file and name spelled by its address, for as
    long as the context lasts. The checkout itself for a game that has no names, and for a commit
    from before it had them."""
    named = _exporter(source).is_file() or (source / "config/file_names.tsv").is_file()
    if game not in GAMES or not named:
        yield source
        return
    with tempfile.TemporaryDirectory(prefix=f"{game}-addresses-") as directory:
        exported, view = Path(directory) / "exported", Path(directory) / "view"
        _export_names(source, exported)
        view.mkdir()
        _point_at_commit(source, view)
        moved = address_paths(source)
        for top in sorted(source.iterdir()):
            if top.name.startswith("."):
                continue
            if top.is_dir() and top.name in LINKED:
                _link_folder(top.resolve(), view / top.name)
                continue
            for path in sorted(top.rglob("*")) if top.is_dir() else [top]:
                if path.is_file():
                    rel = path.relative_to(source).as_posix()
                    changed, copy = exported / rel, view / moved.get(rel, rel)
                    copy.parent.mkdir(parents=True, exist_ok=True)
                    files.link_or_copy(changed if changed.is_file() else path, copy)
        yield view


def main() -> int:
    """Print the file each address path names, or the address path of each file."""
    ap = argparse.ArgumentParser(description="A decompilation's file by its address, or the address of a file.")
    ap.add_argument("game", choices=GAMES)
    ap.add_argument("path", nargs="+", help="L01_0041BFE8.c, with or without its folders, or the file it is now")
    ap.add_argument("--source", type=Path, help="the checkout (default: games/<game>/decomp)")
    args = ap.parse_args()
    source = args.source or Path(__file__).resolve().parents[4] / "games" / args.game / "decomp"
    moved = address_paths(source.resolve())
    present = {address: rel for rel, address in moved.items()}
    # The port's comments and documents often give the file's name alone.
    present |= {address.rpartition("/")[2]: rel for address, rel in present.items()}
    for path in args.path:
        print(present.get(path) or moved.get(path) or path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
