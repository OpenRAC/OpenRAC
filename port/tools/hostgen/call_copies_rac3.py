#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Up Your Arsenal's call_copies.tsv: the calls that differ between the copies of a folded function.

copycalls.py writes this table for Going Commando from its extracted levels. Up Your Arsenal's
catalogue (config/levels/functions.tsv) folds copies by a fingerprint that leaves address fields
out, so one name covers copies whose jal at the same word calls different functions:
func_L03_0034B248, an emitter's tick, makes its particle through func_L03_00461E88 in levels 3, 5,
8, 13, 22 and 24, while its copies in the vid-comics (30 to 36) call func_L30_00442950, whose
particle keeps its emitter at +0x30. Translated once, every vid-comic ran level 3's maker, whose
particle (its emitter at +0x20) the vid-comic's callback overwrites; the next tick called through
the overwritten words and faulted. hostgen calls such a jal through openrac_call_in_copy (the
running copy's own target), as for Going Commando (hostgen.json "call_copies"). One row per caller
and callee name, as copycalls.py's:

    caller  callee  home  canon  size  own  exe

home, canon: a level holding the caller and that call, and the caller's place there (the first such
level below the multiplayer ones); size: the caller's, in bytes; own: the callee's place in home;
exe 0; words: the indices of the jals where a copy calls it (comma-separated), for hostgen's check
that a call's other callees there read no more registers than the named one
(call_copies_same_shape). A front-end function (kind frontbin) has rows for its levels' copies,
named as hostgen names them, after their first place (hostgen.json "place_kinds_as_levels"); its
front-end C keeps its own name and no row, as it also runs where no level copy is loaded. The
levels' copies of func_003886B0, the frame's moby draw (func_L01_00402D28), call a hook before and
after the draw: empty in every level but Aquatos, whose hooks keep the Hacker Skidd holds (class
0x1ADF) out of it (func_L08_00407680, func_L08_004076E0). Translated once, every level ran Veldin's
empty hooks, and in Skidd's first scene that Hacker showed behind his scene double. Wrappers of 64
bytes or less are left out (variant_callees.py's): the fingerprint folds every wrapper of one
shape, so a level's place of the name is often another routine than the one the code calling it
by that name reaches there (func_L01_004127C0's copy in Annihilation Nation); the code written for
the name keeps its callee. Re-run after a catalogue change (a decomp pin bump):

    python3 port/tools/hostgen/call_copies_rac3.py --source games/rac3/decomp \\
        --split port/game/rac3-pal/tables/split_places.tsv --out port/game/rac3-pal/tables/call_copies.tsv \\
        --data port/game/rac3-pal/tables/data_copies.tsv --game port/game/rac3-pal/hostgen.json

NTSC-U's comes from its own level programs (baserom/us/levels), as each Going Commando release's
does: release_carry_rac3.py writes it (write_copy_tables), or by hand:

    python3 port/tools/hostgen/call_copies_rac3.py --source games/rac3/decomp --version us \\
        --split port/game/rac3-ntsc/tables/split_places.tsv --out port/game/rac3-ntsc/tables/call_copies.tsv \\
        --data port/game/rac3-ntsc/tables/data_copies.tsv --game port/game/rac3-ntsc/hostgen.json
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import json  # noqa: E402

from copycalls import formed, jal_target, words  # noqa: E402
from variant_callees import MAX_WRAPPER, apply_split, level_programs  # noqa: E402

HEADER = "# caller\tcallee\thome\tcanon\tsize\town\texe\twords -- port/tools/hostgen/call_copies_rac3.py\n"
MULTIPLAYER = 39  # the multiplayer menus and maps: another executable's levels


def catalogue(path: Path) -> tuple[list[tuple[str, int, list[tuple[int, int]]]], dict[str, str]]:
    """The catalogue's functions (name, size, places) and each function's kind."""
    table, kinds = [], {}
    for line in path.read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 7:
            continue
        places = [(int(p[:2]), int(p[3:], 16)) for p in cols[6].split(",") if p]
        table.append((cols[0], int(cols[2]), places))
        kinds[cols[0]] = cols[1]
    return table, kinds


def rows(source: Path, split: Path | None = None, version: str | None = None
         ) -> list[tuple[str, str, int, int, int, int, tuple[int, ...]]]:
    """The call_copies.tsv rows: each call that differs between the copies of a folded function."""
    # version: another release's catalogue and level programs (NTSC-U: config/us, baserom/us).
    config, baserom = (source / "config" / version, source / "baserom" / version) if version else \
        (source / "config", source / "baserom")
    base, kinds = catalogue(config / "levels/functions.tsv")
    table = apply_split(base, split)
    names = {place: name for name, _, places in table for place in places}
    programs = level_programs(baserom / "levels")
    out = []
    for caller, size, places in table:
        if kinds.get(caller) == "frontbin":
            # The levels' copies of a front-end function run as a function of the levels' own, named
            # after its first place (hostgen.json "place_kinds_as_levels", program.read_places); the
            # front end's C is another function, which this table leaves alone.
            if not places:
                continue
            caller = f"func_L{places[0][0]:02d}_{places[0][1]:08X}"
        size &= ~3
        copies = [(level, address, words(programs[level], address, size))
                  for level, address in sorted(places) if level in programs]
        copies = [c for c in copies if c[2] is not None]
        if len(copies) < 2 or size <= MAX_WRAPPER:
            continue
        found: dict[str, tuple[int, int, int]] = {}
        at: dict[str, list[int]] = {}
        for i in range(size // 4):
            targets = [(level, address, jal_target(w[i])) for level, address, w in copies]
            if any(t is None for _, _, t in targets):
                continue
            called: dict[str, tuple[int, int, int]] = {}
            for level, address, t in targets:
                name = names.get((level, t))
                if name is not None and (name not in called or called[name][0] >= MULTIPLAYER):
                    called[name] = (level, address, t)
            if len(set(names.get((level, t), f"?{t:X}") for level, _, t in targets)) < 2:
                continue
            for name, place in called.items():
                if place[0] < MULTIPLAYER:
                    found.setdefault(name, place)
                    at.setdefault(name, []).append(i)
        for name, (level, address, target) in sorted(found.items()):
            out.append((caller, name, level, address, size, target, tuple(at[name])))
    return out


def data_rows(source: Path, low: int, high: int, gp: int, split: Path | None = None,
              version: str | None = None) -> list[tuple[str, int]]:
    """data_copies.tsv, as copycalls.py's data_conflicts writes Going Commando's: the level functions
    and the level globals they form that do not pair with one address of another level (one field
    of a record in one level, two in another), and the globals small accessors form (another
    level's copy may read another field). hostgen reads those where the running copy forms them
    (openrac_data_in_copy). One row per function and global: name, address (in the name's level)."""
    config, baserom = (source / "config" / version, source / "baserom" / version) if version else \
        (source / "config", source / "baserom")
    base, _ = catalogue(config / "levels/functions.tsv")
    table = apply_split(base, split)
    programs = level_programs(baserom / "levels")
    pairs: dict[tuple[int, int, int], set[int]] = {}
    users: dict[tuple[int, int], set[str]] = {}
    out: set[tuple[str, int]] = set()
    for name, size, places in table:
        size &= ~3
        # The multiplayer menus and maps are another executable's levels (call_copies leaves them
        # out the same way): their copies pair with nothing here.
        places = [(level, address) for level, address in places if level < MULTIPLAYER]
        if not name.startswith("func_L") or len(places) < 2 or size < 8:
            continue  # the executable's and the front end's names: hostgen relocates those itself
        home = int(name[6:8])
        if home >= MULTIPLAYER:
            continue
        codes = {level: words(programs[level], address, size) for level, address in places if level in programs}
        if codes.get(home) is None:
            continue
        canon = formed(codes[home], gp)
        if size <= MAX_WRAPPER:
            out.update((name, a) for a in canon.values() if low <= a < high)
        for level, code in codes.items():
            if level == home or code is None:
                continue
            mine = formed(code, gp)
            for i, address in canon.items():
                if low <= address < high and i in mine:
                    pairs.setdefault((home, level, address), set()).add(mine[i])
                    users.setdefault((home, address), set()).add(name)
    for (home, _, address), seen in pairs.items():
        if len(seen) > 1:
            out |= {(user, address) for user in users[(home, address)]}
    return sorted(out)


def write_data(source: Path, out: Path, game: Path, split: Path | None = None, version: str | None = None) -> int:
    """data_rows' table, written to out, with the relocated range and $gp from the game's hostgen.json."""
    config = json.loads(game.read_text())
    low, high = config["relocate"][:2]
    names = data_rows(source, int(str(low), 0), int(str(high), 0), int(config["asm"]["gp"], 0), split, version)
    out.write_text("# Written by port/tools/hostgen/call_copies_rac3.py --data from the level programs; do not edit.\n"
                   + "".join(f"{n}\t{a:08X}\n" for n, a in names))
    print(f"data_copies: {len(names)} uses, by {len({n for n, _ in names})} functions, of globals that do not pair",
          file=sys.stderr)
    return len(names)


def write(source: Path, out: Path, split: Path | None = None, version: str | None = None) -> int:
    """The table, written to out; the count of its rows."""
    found = rows(source, split, version)
    out.write_text(HEADER + "".join(f"{c}\t{e}\t{lv}\t{pl:08X}\t{sz}\t{t:08X}\t00000000\t{','.join(map(str, w))}\n"
                                    for c, e, lv, pl, sz, t, w in found))
    print(f"call_copies: {len({r[0] for r in found})} callers, {len(found)} rows", file=sys.stderr)
    return len(found)


def main() -> int:
    """Write call_copies.tsv to --out (and data_copies.tsv to --data)."""
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--source", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--split", type=Path, help="the game's tables/split_places.tsv, applied to the catalogue")
    ap.add_argument("--version", help="another release's catalogue and programs (us: NTSC-U's)")
    ap.add_argument("--data", type=Path, help="also write data_copies.tsv (needs --game)")
    ap.add_argument("--game", type=Path, help="the game's hostgen.json: its relocated range and $gp")
    args = ap.parse_args()
    if args.data and not args.game:
        ap.error("--data needs --game")
    write(args.source, args.out, args.split, args.version)
    if args.data:
        write_data(args.source, args.data, args.game, args.split, args.version)
    return 0


if __name__ == "__main__":
    sys.exit(main())
