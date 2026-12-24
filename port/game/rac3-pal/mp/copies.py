#!/usr/bin/env python3
"""Up Your Arsenal's multiplayer: which of a map's identical routines is which of level 39's.

    copies.py --programs DIR --catalogue FILE --table FILE [--write | --check]

The catalogue (rac3-decomp's config/levels/functions.tsv) folds routines whose instructions are the
same but for the addresses they use: the widgets' by-id setters, say, which differ only in the table
of handlers each one names. It pairs a level's copies of such a routine by their order. A map leaves
out the ones it never calls, so from the first one missing on every partner is off by one, and a
global of level 39 is looked up in the wrong routine: "set the anchor" read the anchor's getter's
table on the maps, and the HUD's texts and bars stood at their middles.

This tool pairs them by what they name instead: the globals and the calls of the routines that have
one copy only say where each of level 39's addresses is on the map, and a folded routine's partner is
the one that names the same places. The table (rac3-pal/mp/copies.tsv, rac3-ntsc/mp/copies.tsv) has a
row for each partner that differs from the catalogue's (`-` for the address: the map has none; `-` for
the catalogue's partner: the catalogue gives none); hostgen.json's "level_copies" reads it for the
globals' places and for whose C runs at each place (hostgen.py, read_level_copies, correct_places). DIR has the version's level programs
(NN_name.elf, from rac3-decomp's `tools/levels.py dump`). For both versions, with rac3-decomp's folder
as D:

    copies.py --programs D/baserom/levels --catalogue D/config/levels/functions.tsv \\
        --table port/game/rac3-pal/mp/copies.tsv --write
    copies.py --programs D/baserom/us/levels --catalogue D/config/us/levels/functions.tsv \\
        --table port/game/rac3-ntsc/mp/copies.tsv --write"""
import argparse
import collections
import struct
import sys
from pathlib import Path

FROM = 39
MAPS = range(40, 56)
HEADER = "# level\taddress in the level\tlevel 39's\tthe catalogue's partner there\n"


class Code:
    """A level program's loaded words."""

    def __init__(self, path: Path) -> None:
        data = path.read_bytes()
        phoff, = struct.unpack_from("<I", data, 0x1C)
        phsize, phnum = struct.unpack_from("<HH", data, 0x2A)
        self.parts = []
        for i in range(phnum):
            kind, offset, address, _, size = struct.unpack_from("<5I", data, phoff + i * phsize)
            if kind == 1 and size:
                self.parts.append((address, data[offset:offset + size]))

    def words(self, at: int, size: int) -> tuple[int, ...]:
        for base, data in self.parts:
            if base <= at and at + size <= base + len(data):
                return struct.unpack_from(f"<{size // 4}I", data, at - base)
        return ()


def names(words: tuple[int, ...]) -> list[tuple[int, int]]:
    """(word index, address) of each global and each call the code names, in its own order."""
    upper: dict[int, int] = {}
    out = []
    for i, w in enumerate(words):
        op, rs, rt, low = w >> 26, w >> 21 & 31, w >> 16 & 31, w & 0xFFFF
        signed = low - 0x10000 if low & 0x8000 else low
        if op == 0x0F:
            upper[rt] = low << 16
        elif op in (2, 3):
            out.append((i, (w & 0x3FFFFFF) << 2))
        elif (op == 0x09 or 0x20 <= op <= 0x3F) and rs in upper:
            out.append((i, upper[rs] + signed))
            if op == 0x09 or op < 0x28:
                upper.pop(rt, None)
        elif op == 0x0D and rs in upper:
            out.append((i, upper[rs] | low))
            upper.pop(rt, None)
    return out


def read_rows(catalogue: Path) -> list[tuple[int, str, dict[int, int]]]:
    """(size, fingerprint, level -> address) of each catalogue row."""
    rows = []
    for line in catalogue.read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 7:
            continue
        places: dict[int, int] = {}
        for item in cols[6].split(","):
            level, _, address = item.partition(":")
            if level.isdigit():
                places.setdefault(int(level), int(address, 16))
        rows.append((int(cols[2]), cols[3], places))
    return rows


def corrections(rows: list, home: Code, code: Code, level: int) -> list[tuple[int, int | None, int | None]]:
    """(level 39's address, its partner in the level or None, the catalogue's or None) where they
    differ. A routine that names nothing needs no row."""
    groups = collections.defaultdict(list)
    for size, mark, places in rows:
        if FROM in places or level in places:
            groups[size, mark].append((places.get(FROM), places.get(level)))
    votes: dict[int, collections.Counter] = collections.defaultdict(collections.Counter)

    def vote(a: int, b: int, size: int) -> None:
        for (i, x), (j, y) in zip(names(home.words(a, size)), names(code.words(b, size)), strict=False):
            if i == j:
                votes[x][y] += 1

    folded = []
    for (size, _), group in groups.items():
        ours, theirs = [a for a, _ in group if a], [b for _, b in group if b]
        if len(ours) == len(theirs) == 1:
            votes[ours[0]][theirs[0]] += 4
            vote(ours[0], theirs[0], size)
        elif ours and theirs:
            folded.append((size, ours, theirs, {a: b for a, b in group if a}))
    out = {}

    def pairs(size: int, ours: list, theirs: list, where: dict) -> dict[int, int | None]:
        """Who is whose, of the copies that name something: the partner alone in naming, at each
        instruction, the place level 39's name has on the map. Two that fit one place settle nothing."""
        named = {b: names(code.words(b, size)) for b in theirs}
        settled: dict[int, int | None] = {}
        for a in ours:
            known = [(k, i, where[x]) for k, (i, x) in enumerate(names(home.words(a, size))) if x in where]
            fits = [b for b, y in named.items() if all(k < len(y) and y[k] == (i, z) for k, i, z in known)]
            if known and len(fits) < 2:
                settled[a] = fits[0] if fits else None
        used = collections.Counter(b for b in settled.values() if b is not None)
        return {a: b for a, b in settled.items() if b is None or used[b] == 1}

    pending = folded
    # A pair settled in one round names more places for the next.
    while pending:
        left = []
        where = {x: c.most_common(1)[0][0] for x, c in votes.items()}
        for size, ours, theirs, before in pending:
            settled = pairs(size, ours, theirs, where)
            for a, b in settled.items():
                if b is not None:
                    votes[a][b] += 1
                    vote(a, b, size)
                if b != before[a]:
                    out[a] = (b, before[a])
            rest = [a for a in ours if a not in settled]
            taken = {b for b in settled.values() if b is not None}
            free = [b for b in theirs if b not in taken]
            if settled and rest and free:
                left.append((size, rest, free, before))
        pending = left
    return [(a, b, was) for a, (b, was) in sorted(out.items())]


def table(programs: Path, catalogue: Path) -> str:
    """The table's text."""
    rows = read_rows(catalogue)

    def program(level: int) -> Code:
        return Code(next(programs.glob(f"{level}_*.elf")))

    home = program(FROM)
    out = [HEADER]
    for level in MAPS:
        if not any(programs.glob(f"{level}_*.elf")) or not any(level in places for _, _, places in rows):
            continue
        for a, b, was in corrections(rows, home, program(level), level):
            there, before = ("-" if x is None else f"{x:08X}" for x in (b, was))
            out.append(f"{level}\t{there}\t{a:08X}\t{before}\n")
    return "".join(out)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--programs", type=Path, required=True)
    parser.add_argument("--catalogue", type=Path, required=True)
    parser.add_argument("--table", type=Path, required=True)
    parser.add_argument("--write", action="store_true")
    parser.add_argument("--check", action="store_true")
    a = parser.parse_args(argv)
    text = table(a.programs, a.catalogue)
    if a.write:
        a.table.write_text(text)
    elif a.check and a.table.read_text() != text:
        print(f"{a.table} is out of date: run copies.py --write")
        return 1
    elif not a.check:
        print(text, end="")
    print(f"{text.count(chr(10)) - 1} partners differ from the catalogue's", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
