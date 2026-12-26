#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Writes tables/symbols.txt: the names Size Matters' boot C uses, with their addresses.

rac5-sm-decomp names its boot functions and globals by the executable's own symbols
(`MEMCARD_Update__Fv`), so a name states no address. The addresses are in three places there:
config/boot/symbols.tsv (the executable's symbol table), and tools/boot_c_campaign.py's accepted
bodies (REPLACEMENTS) and other names its link uses (LINKER_SYMBOLS). This puts the three into one
splat symbol file, which hostgen.trial.json's "derived" reads. Names and addresses only.

    python3 port/game/rac5-ntsc/symbols.py --source games/rac5/decomp          # write it again
    python3 port/game/rac5-ntsc/symbols.py --source games/rac5/decomp --check  # is it up to date?
    python3 port/game/rac5-ntsc/symbols.py --source games/rac5/decomp --sources  # hostgen.trial.json's
        # "sources": src/boot and the boot bodies whose C the decompilation keeps with the levels'
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

TABLE = Path(__file__).resolve().parent / "tables/symbols.txt"
RAM_END = 0x02000000


def campaign(source: Path):
    """The decompilation's own module that knows every accepted boot body, imported from it."""
    sys.dont_write_bytecode = True  # the decompilation is only read
    sys.path.insert(0, str(source / "tools"))
    import boot_c_campaign

    return boot_c_campaign


def symbols(source: Path) -> dict[str, int]:
    """Every name with one address. Raises ValueError for a name two tables place differently."""
    boot = campaign(source)
    out: dict[str, int] = {}

    def add(name: str, address: int) -> None:
        if out.setdefault(name, address) != address:
            raise ValueError(f"{name}: both 0x{out[name]:08X} and 0x{address:08X}")

    for line in (source / "config/boot/symbols.tsv").read_text(encoding="utf-8").splitlines():
        row = line.split("\t")
        # A symbol outside the program's memory (_heap_size, _code_size) is a number, kept as one.
        if len(row) == 4 and row[1].startswith("0x") and row[3] != "unresolved":
            add(row[0], int(row[1], 16))
    for body in boot.REPLACEMENTS:
        add(body.name, body.start)
    for assignment in boot.LINKER_SYMBOLS:
        name, value = assignment.rstrip(";").split(" = ")
        add(name, int(value, 16))
    return {name: address for name, address in out.items() if address < RAM_END}


def level_sources(source: Path) -> list[str]:
    """The accepted boot bodies whose C is outside src/boot (shared with the level programs)."""
    boot = campaign(source)
    paths = {boot.source_path(body.name).relative_to(boot.ROOT).as_posix() for body in boot.accepted_replacements()}
    return sorted(p for p in paths if not p.startswith("src/boot/") and p.endswith(".c"))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--source", type=Path, required=True, help="the decompilation's directory")
    ap.add_argument("--check", action="store_true", help="only say whether the table is up to date")
    ap.add_argument("--sources", action="store_true", help="print hostgen.trial.json's \"sources\" and stop")
    args = ap.parse_args()
    source = args.source.resolve()
    if args.sources:
        print("\n".join(["src/boot", *level_sources(source)]))
        return 0
    lines = ["// The names of SCUS_976.15's functions and data that rac5-sm-decomp's boot C uses, and their",
             "// addresses. Written by ../symbols.py from the decompilation's tables: do not edit."]
    lines += [f"{name} = 0x{address:08X};" for name, address in sorted(symbols(source).items(), key=lambda s: (s[1], s[0]))]
    text = "\n".join(lines) + "\n"
    if args.check:
        current = TABLE.read_text(encoding="utf-8") if TABLE.is_file() else ""
        print("up to date" if current == text else f"{TABLE} is behind: run this without --check")
        return 0 if current == text else 1
    TABLE.write_text(text, encoding="utf-8", newline="\n")
    print(f"{TABLE}: {len(lines) - 2} names")
    return 0


if __name__ == "__main__":
    sys.exit(main())
