#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Finds a level's C that calls a function its own level does not have.

rac3-decomp's C names a function after the first level that has it, and its build links the name to
whatever the level's code calls there. When that is another row of the catalogue with the same
instructions, the translated C calls an address of the other level: Annihilation Nation's enemies
(func_L07_003AA4C0) called Starship Phoenix's func_L03_0032D348 when they gave up their attack slot,
where the disc calls func_L07_00333E48. discdiff.py sees it only in a trial that comes to the call;
this reads every call in the generated C, with no disc:

    python3 port/trespasser/translator/links/level_calls.py --gen OUT --game port/game/rac3-ntsc/hostgen.json \\
        --catalogue games/rac3/decomp/config/us/levels/functions.tsv --levels-below 39

--baserom LEVELS (the level programs' folder, NN_*.elf) also names the function the caller's own jal
reaches there. The remedy is a place of the called name in hostgen.json "more_places".
Only for the same code: for a look-alike (the decompilation's split_places.tsv), misnamed_calls.tsv.

--levels-below N leaves out callers whose first place is in level N or above: the multiplayer
levels, which another executable runs. Exit 1 when a call is found, 77 when the generated C is missing.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.links import copycalls  # noqa: E402

# A definition in generated C: its line starts at column 0 and its body opens on the next one.
DEFINITION = re.compile(r"^[A-Za-z][^;=\n]*?\bfunc_L(\d\d)_([0-9A-F]{8})\w*\([^;\n]*\)\n(?=\{)", re.M)
CALL = re.compile(r"OPENRAC_LCODE\((\d+), 0x([0-9A-F]{8})u\)|\bfunc_L(\d\d)_([0-9A-F]{8})(?=\()")
# These follow the running copy's own jal, whatever name they give.
IN_COPY = re.compile(r"openrac_(?:call_in_copy|folded_call)\([^;]*")
JAL = 3


class Catalogue:
    """The level catalogue (functions.tsv): each function's size and code, and its place in each level."""

    def __init__(self, path: Path, more: dict[str, str]) -> None:
        """Read PATH, with hostgen.json's "more_places" (MORE)."""
        self.at: dict[tuple[int, int], str] = {}
        self.code: dict[str, tuple[int, str]] = {}
        self.levels: dict[str, set[int]] = {}
        for line in path.read_text(encoding="utf-8").splitlines():
            if not line or line.startswith("#"):
                continue
            name, _, size, code, _, _, places = line.split("\t")[:7]
            self.code[name] = (int(size), code)
            for level, address in self.places(places):
                self.at[level, address] = name
                self.levels.setdefault(name, set()).add(level)
        for name, places in more.items():
            row = self.named(int(name[6:8]), int(name[9:17], 16)) if name.startswith("func_L") else name
            self.levels.setdefault(row, set()).update(level for level, _ in self.places(places))

    @staticmethod
    def places(text: str) -> list[tuple[int, int]]:
        """The (level, address) pairs of a places column."""
        return [(int(level), int(address, 16)) for level, address in (p.split(":") for p in text.split(",") if p)]

    def named(self, level: int, address: int) -> str:
        """The function at a place: its row's name, or the place's own."""
        return self.at.get((level, address), f"func_L{level:02d}_{address:08X}")


def found(gen: Path, catalogue: Catalogue, below: int, prefix: str = "") -> list[tuple[int, int, str, str, str]]:
    """The calls: the caller's level and address, its name, the function it names and the file. PREFIX: what the
    names of a second executable's C start with (hostgen.json "prefix": mp_func_L39_005A6F30)."""
    out = []
    for path in sorted(gen.rglob("*.c")):
        rel = path.relative_to(gen).as_posix()
        if rel.startswith(("prep/", "first/")):
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        text = re.sub(rf"\b{prefix}(?=func_)", "", text) if prefix else text
        for m in DEFINITION.finditer(text):
            level, address = int(m[1]), int(m[2], 16)
            caller = catalogue.named(level, address)
            if level >= below or level not in catalogue.levels.get(caller, ()):
                continue
            body = IN_COPY.sub("", text[m.end():text.find("\n}", m.end())])
            names = {catalogue.named(int(c[1] or c[3]), int(c[2] or c[4], 16)) for c in CALL.finditer(body)}
            out += [(level, address, caller, name, rel) for name in sorted(names)
                    if level not in catalogue.levels.get(name, {int(name[6:8])} if name[5] == "L" else {level})]
    return out


def reached(folder: Path, catalogue: Catalogue, level: int, address: int, caller: str, name: str) -> list[str]:
    """The functions with NAME's code that CALLER's jals reach in its LEVEL's program."""
    program = next(iter(sorted(folder.glob(f"{level:02d}_*.elf"))), None)
    words = copycalls.words(copycalls.elf_sections(program), address, catalogue.code[caller][0] & ~3) if program else None
    targets = sorted({(w & 0x3FFFFFF) << 2 for w in words or [] if w >> 26 == JAL})
    return [f"{catalogue.at[level, t]} at 0x{t:08X}" for t in targets
            if (level, t) in catalogue.at and catalogue.code[catalogue.at[level, t]] == catalogue.code.get(name)]


def main(argv: list[str] | None = None) -> int:
    """Print the calls; 1 when there is one, 77 when nothing was generated."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--gen", type=Path, required=True, help="hostgen's output folder")
    ap.add_argument("--game", type=Path, required=True, help="hostgen.json, for its more_places")
    ap.add_argument("--catalogue", type=Path, required=True, help="the decompilation's level functions.tsv")
    ap.add_argument("--baserom", type=Path, help="the level programs' folder: name what the disc calls")
    ap.add_argument("--levels-below", type=int, default=100, metavar="N", help="only callers of these levels")
    args = ap.parse_args(argv)
    if not (args.gen / "stubs.c").is_file():
        print(f"{args.gen}: no generated C (skipped)")
        return 77
    cfg = json.loads(args.game.read_text(encoding="utf-8"))
    catalogue = Catalogue(args.catalogue, cfg.get("more_places", {}))
    calls = found(args.gen, catalogue, args.levels_below, cfg.get("prefix", ""))
    for level, address, caller, name, rel in calls:
        there = reached(args.baserom, catalogue, level, address, caller, name) if args.baserom else []
        disc = f"; the disc calls {' or '.join(there)}" if there else ""
        print(f"{caller} calls {name}, which level {level} does not have{disc} ({rel})")
    print(f"{len(calls)} call(s) to a function the caller's level does not have")
    return 1 if calls else 0


if __name__ == "__main__":
    sys.exit(main())
