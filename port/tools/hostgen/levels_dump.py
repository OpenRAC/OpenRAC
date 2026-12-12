# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The level dumps hostgen reads retail code from, made from the player's own disc.

retail.py translates a function no decompiled C covers from the retail program's bytes, and for a
level's own code (the functions only that level loads) from a level dump: a folder `level_NN` with
a manifest.json and one .bin per loaded section (the layout rac1-decomp's dumps have). Deadlocked's
decompilation covers only the executable and levels 0 and 1; for every other level, a function
with no C was a do-nothing stub ("has no C in the port yet"). On Sarathos that was 15 functions,
one of them an update function run 40000 times in 6800 frames.

The decompilation's `tools/levels.py dump` reads each level's program from the disc into
baserom/<version>/levels/<directory>.elf, and config/<version>/levels.tsv lists its sections.
This writes the dump folders from those, the way the decompilation's own level_00 and level_01
are, for the levels that have none:

    python3 levels_dump.py DECOMP_DIR [--dump DIR] [--iso ISO] [--version us] [--level N ...]

Nothing is committed: the dump is disc data, under the decompilation's ignored baserom/. A build
with no disc leaves the levels without a dump, as before (their functions with no C are stubs).
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

# The sections a dump leaves out, as the decompilation's dumps do: the zeroed memory and the
# network code that is loaded on demand.
SKIPPED_SECTIONS = (".bss", "net.text")


def elf_segments(data: bytes) -> list[tuple[int, bytes]]:
    """The (address, bytes) of an ELF32's loaded segments that have contents."""
    phoff, = struct.unpack_from("<I", data, 0x1C)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x2A)
    out = []
    for i in range(phnum):
        kind, off, vaddr, _paddr, filesz, _memsz, _flags, _align = struct.unpack_from("<8I", data, phoff + i * phentsize)
        if kind == 1 and filesz:
            out.append((vaddr, data[off:off + filesz]))
    return out


def read_segments(segments: list[tuple[int, bytes]], address: int, size: int) -> bytes:
    for vaddr, data in segments:
        if vaddr <= address and address + size <= vaddr + len(data):
            return data[address - vaddr:address - vaddr + size]
    raise ValueError(f"{address:#x}+{size:#x} is in none of the program's segments")


def level_rows(tsv: Path) -> dict[int, list[str]]:
    """levels.tsv's rows by level: number, directory, title, SHA-1s, entry, sections, ..."""
    rows = {}
    for line in tsv.read_text().splitlines():
        if line.startswith("#") or not line.strip():
            continue
        cols = line.split("\t")
        rows[int(cols[0])] = cols
    return rows


def write_level(out: Path, number: int, row: list[str], elf: Path) -> None:
    """LEVEL's dump folder at OUT/level_NN (written beside it and renamed, so a build that reads
    the dump while another writes it sees a whole folder or none)."""
    segments = elf_segments(elf.read_bytes())
    records = []
    final = out / f"level_{number:02d}"
    out.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix=f".level_{number:02d}.", dir=out))
    try:
        for section in row[6].split(","):
            name, address, size, kind = section.split(":")
            if name in SKIPPED_SECTIONS or kind != "1":
                continue
            address, size = int(address, 16), int(size, 16)
            clean = name.lstrip(".").replace(".", "_")
            (tmp / f"{clean}.bin").write_bytes(read_segments(segments, address, size))
            records.append({"name": clean, "address": address, "size": size, "type": 1})
        (tmp / "manifest.json").write_text(json.dumps({"level": number, "source": elf.name, "records": records}, indent=1))
        try:
            os.replace(tmp, final)
        except OSError:
            # Another build wrote it first: theirs is the same bytes.
            shutil.rmtree(tmp, ignore_errors=True)
    except BaseException:
        shutil.rmtree(tmp, ignore_errors=True)
        raise


def dump_programs(decomp: Path, iso: Path | None, version: str) -> bool:
    """Run the decompilation's `tools/levels.py dump` (the programs, from the disc image) when the
    level programs are not there and the image and the tool are. True if it ran and succeeded."""
    tool = decomp / "tools" / "levels.py"
    if iso is None or not iso.is_file() or not tool.is_file():
        return False
    result = subprocess.run([sys.executable, str(tool), "--version", version, "--iso", str(iso), "dump"],
                            cwd=decomp, capture_output=True, text=True)
    if result.returncode != 0:
        print(f"levels_dump: {tool.name} dump failed: {result.stderr.strip()[-300:]}", file=sys.stderr)
    return result.returncode == 0


def ensure_levels_dump(decomp: Path, dump: Path, iso: Path | None = None, version: str = "us",
                       levels: list[int] | None = None) -> list[int]:
    """Write the dump folder of every level in config/<version>/levels.tsv (or only LEVELS) that has
    none, from the level programs in baserom/<version>/levels (read from ISO first if they are
    missing). Returns the levels written; a missing table or program is skipped (that level keeps
    its stubs)."""
    tsv = decomp / "config" / version / "levels.tsv"
    if not tsv.is_file():
        return []
    rows = level_rows(tsv)
    wanted = sorted(rows) if levels is None else [n for n in sorted(levels) if n in rows]
    missing = [n for n in wanted if not (dump / f"level_{n:02d}" / "manifest.json").is_file()]
    if not missing:
        return []
    programs = decomp / "baserom" / version / "levels"
    if not any(programs.glob("*.elf")):
        dump_programs(decomp, iso, version)
    written = []
    for n in missing:
        elf = programs / f"{rows[n][1]}.elf"
        if not elf.is_file():
            continue
        write_level(dump, n, rows[n], elf)
        written.append(n)
    return written


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("decomp", type=Path, help="the decompilation (config/<version>/levels.tsv, baserom/<version>/levels)")
    ap.add_argument("--dump", type=Path, help="where the dump goes (default DECOMP/baserom/levels_dump)")
    ap.add_argument("--iso", type=Path, help="the disc image, to read the level programs from if they are missing")
    ap.add_argument("--version", default="us")
    ap.add_argument("--level", type=int, action="append", help="only this level (repeat for more; default all)")
    args = ap.parse_args()
    written = ensure_levels_dump(args.decomp, args.dump or args.decomp / "baserom" / "levels_dump", args.iso, args.version,
                                 args.level)
    print("levels written:", " ".join(str(n) for n in written) or "none")


if __name__ == "__main__":
    main()
