# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""rac3-decomp by address: its files and names as the port's tables spell them.

The decompilation gives its functions, data and files readable names, and keeps each one's address
as its key (config/names.tsv, config/file_names.tsv). hostgen and the port's tables go by the keys:
a level function's name and its file's say which level it is for, and they stay the same when a
readable name changes. address_view makes a copy of the checkout with both put back.

    python3 port/tools/hostgen/rac3_source.py L01_0041BFE8.c   # the file an address names
    python3 port/tools/hostgen/rac3_source.py src/levels/shared/ui/load_stashed_hud_banks.c   # its address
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

# The generated folders, which hold no C of the decompilation: the copy points at them.
LINKED = ("asm", "baserom", "build")
# A file the levels share says which level its addresses are of by its key only.
SHARED = ("src/levels/shared", "src/us/levels/shared")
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
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 3 or cols[0] == "key":
            continue
        if (source / cols[2]).is_file() and not (source / cols[1]).exists():
            out[cols[2]] = cols[1]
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


@contextmanager
def address_view(source: Path, game: str = "rac3") -> Iterator[Path]:
    """A read-only copy of the checkout with every file and name spelled by its address, for as long
    as the context lasts. The checkout itself for the other games, and for a decompilation from
    before it had names."""
    exporter = source / "tools/rename.py"
    if game != "rac3" or not exporter.is_file():
        yield source
        return
    with tempfile.TemporaryDirectory(prefix="rac3-addresses-") as directory:
        exported, view = Path(directory) / "exported", Path(directory) / "view"
        exported.mkdir()
        view.mkdir()
        # The decompilation's own exporter puts the names back: only it knows which spellings are a
        # program's and which keep a caller's suffix. It writes the files it changes. (-B: the
        # checkout is read-only, Python's bytecode cache included.)
        subprocess.run([sys.executable, "-B", str(exporter), "--address-view", str(exported)],
                       check=True, stdout=subprocess.DEVNULL)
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
    ap = argparse.ArgumentParser(description="A file of rac3-decomp by its address, or the address of a file.")
    ap.add_argument("path", nargs="+", help="L01_0041BFE8.c, with or without its folders, or the file it is now")
    ap.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[3] / "games/rac3/decomp")
    args = ap.parse_args()
    moved = address_paths(args.source.resolve())
    present = {address: rel for rel, address in moved.items()}
    # The port's comments and documents often give the file's name alone.
    present |= {address.rpartition("/")[2]: rel for address, rel in present.items()}
    for path in args.path:
        print(present.get(path) or moved.get(path) or path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
