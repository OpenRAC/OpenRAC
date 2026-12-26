#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Up Your Arsenal's mp/game_copies.tsv: the multiplayer game's copies of the main game's functions that can run
their C.

The multiplayer game is another executable (I5BOOTN.ELF, mp_core) with levels of its own, 39 to 55. Most of what
they run is the main game's code linked again at other addresses: the engine's functions the catalogue
(config/levels/functions.tsv) files under a story level (func_L01_0041BFE8 is also in level 39, at 0x0059BD60)
or under the front end (the "frontbin" rows). That C is written with the story's addresses, so hostgen took every
map's copy from the disc. This is what frontbin_copies_rac3.py does for the levels' copies of the front end,
which see: the words of the function where its C has it (the front end, or its first level) and of its first
place in the multiplayer game are read side by side, they must be the same instruction for instruction but for
the addresses they call or form, and each address is a rename of the name the C has for it. Here the core's
functions and data move too, so every name of the C is renamed. The core has the main executable's libraries as
well: where the port has C of its own for one of their functions (the main game's "hand", "overrides" and "own_units"
tables: hand-written assembly, or C no host compiler can read), each function of the core with the same instructions
runs that. One row per copy, as in frontbin_copies.tsv:

    copy  name  file  renames  as

hostgen.json "frontbin_copies" of the multiplayer game reads it, with "frontbin_copies_of" the main game's
hostgen.json: hostgen prepares that game's C beside its own (OUT/first), and the units come from there. The other
maps' copies are the copy's places as before. Run it after a hostgen run of the multiplayer game with the disc
(its functions.c names what the copies call), and again after a catalogue change:

    python3 port/trespasser/translator/match/game_copies_rac3.py --source games/rac3/decomp --baserom <rac3-decomp>/baserom \\
        --game port/game/rac3-pal/mp/hostgen.json --gen <hostgen out>/mp
"""
from __future__ import annotations

import argparse
import bisect
import json
import re
import sys
from collections.abc import Callable, Iterable
from pathlib import Path

sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import tables  # noqa: E402
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))

from translator.csource import decomp_view  # noqa: E402
from translator.match import frontbin_copies_rac3 as copies  # noqa: E402
from translator.links.copycalls import elf_sections, formed, words  # noqa: E402
from translator import hostgen  # noqa: E402
from translator.checks.no_c import read_functions_c  # noqa: E402

FRONT = -100  # the front end, among the programs the C is written for
CORE = -1     # an executable's own program: boot_elf, and the multiplayer game's mp_core
SPELLED = re.compile(r"\b(?:fe_)?(?:func|D|ref)_\w+")
# A name with the calling function's address after it (once for each caller that shares it), or the hand C's own
# ending (func_003C4280_hc2).
CALLER = re.compile(r"(func_(?:PAL_)?(?:L\d\d_)?[0-9A-F]{8})(?:_[0-9A-F]{5,8})*(?:_[a-z]\w*)?")
# Functions of the main game (rac3-pal's names) whose C is void where hostgen.json's "asm" "signatures" (or
# "c_signatures", the types of functions with C) give the multiplayer game's copy a result, which no caller's code
# reads: 0 (copies.RESULT_UNREAD has the levels' copies).
RESULT_UNREAD = ("func_0038E150__frontbin", "func_00397638__frontbin", "func_003A9440__frontbin", "func_003A9500__frontbin",
                 "func_003B3158__frontbin")
Pairs = tuple[dict[int, set[int]], dict[int, set[int]]]
Place = tuple[int, int]


class Story:
    """What the main game's C means by its names, in the front end and in each level."""

    def __init__(self, source: Path, game: Path, cfg: dict):
        self.table = copies.catalogue(source / cfg["places"])
        self.placed = copies.level_places(game, cfg)
        self.values = copies.name_values(game, cfg)
        self.front = {name: dict(reversed(places)) for name, kind, _size, places in self.table if kind == "frontbin"}
        self.by_place: dict[Place, dict[int, int]] = {}
        self.sizes: dict[Place, int] = {}
        self.starts: dict[int, list[int]] = {}
        for name, kind, size, places in self.table:
            for place in places + [(FRONT, int(name[-8:], 16))] * (kind == "frontbin"):
                self.by_place.setdefault(place, dict(reversed(places)))
                self.sizes.setdefault(place, size)

    def start(self, home: int, address: int) -> int:
        """Where the function of HOME that has ADDRESS in it starts (hand-written code enters another past its first
        words); ADDRESS itself for none."""
        starts = self.starts.setdefault(home, sorted(a for h, a in self.sizes if h == home))
        at = starts[max(bisect.bisect_right(starts, address) - 1, 0)] if starts else address
        return at if at <= address < at + self.sizes.get((home, at), 0) else address

    def function(self, name: str, home: int) -> int | None:
        """The address of a function the C of HOME calls NAME."""
        bare = name.removeprefix("fe_")
        found = CALLER.fullmatch(bare)
        bare = found.group(1) if found else bare
        m = re.fullmatch(r"func_(PAL_)?(?:L(\d\d)_)?([0-9A-F]{8})", bare)
        if m is None:
            return None
        if m.group(1):
            return self.values.get(bare)
        address = int(m.group(3), 16)
        if m.group(2):
            level = int(m.group(2))
            return address if level == home else self.by_place.get((level, address), {}).get(home)
        # The front end's name, which in a level's C is the level's copy; else the executable's.
        return self.front.get(bare, {}).get(home, address) if home != FRONT else address

    def datum(self, name: str, home: int) -> int | None:
        """The address of a global the C of HOME calls NAME."""
        placed = self.placed.get(home, {}).get(name, self.values.get(name))
        m = re.match(r"D_(PAL_)?(?:U_)?(?:L(\d\d)_)?([0-9A-F]{6,8})(?![0-9A-F])", name)
        if placed is not None or m is None or m.group(1) or m.group(2) and int(m.group(2)) != home:
            return placed
        return int(m.group(3), 16)

    def names(self, body: str, home: int) -> dict[str, int | None]:
        """Every name BODY has -> its address, None for one this cannot tell."""
        found = {m.group(0) for m in copies.NAME.finditer(copies.COMMENT.sub(" ", body))}
        return {n: self.datum(n, home) if n.startswith("D_") else self.function(n, home) for n in found}


def by_other_levels(named: dict[str, int | None], places: dict[int, int],
                    pair: Callable[[int, int], Pairs | str]) -> dict[str, int]:
    """Of the C's NAMED globals that have no address in its own program, those named after their place in another level
    (level 1's C reads D_L39_00240300): the address its own code forms where that level's copy of the function, at its
    one of PLACES, forms that place (PAIR's data, of a level and an address)."""
    found = {}
    for name, address in named.items():
        m = re.match(r"D_L(\d\d)_([0-9A-F]{8})", name)
        level, there = (int(m.group(1)), int(m.group(2), 16)) if address is None and m else (None, None)
        paired = pair(level, places[level]) if level in places else ""
        if not isinstance(paired, str):
            found.update({name: f for f, cs in paired[1].items() if cs == {there}})
    return found


def variants(path: Path, table: list, levels: Iterable[int]) -> list:
    """Rows as TABLE's (Story.table) for the variants the main game splits off its functions (split_places.tsv: name,
    variant, places), those of LEVELS: each runs the C of the function it was split from, but its calls and globals."""
    of = {name: (kind, size) for name, kind, size, _places in table}
    out = []
    for name, _variant, places, *_ in tables.read_tsv(path):
        here = [(int(level), int(at, 16)) for level, _, at in (p.strip().partition(":") for p in places.split(","))]
        here = [p for p in here if p[0] in levels]
        if here and name in of:
            out.append((name, *of[name], here))
    return out


def with_inlined(paired: Pairs, story: Story, named: set[int], home: Place, copy: Place,
                 pair: Callable[[int, int, int], Pairs | str]) -> Pairs | str:
    """PAIRED (copies.pair's) without the functions the C does not name, NAMED being those it does: the port's own C of
    a hand-written routine has the pieces it calls in it. A piece must be the same function in the copy's program (one
    row of the catalogue), and its own addresses (PAIR, of two addresses and a size) join the routine's. An address
    of the routine's own code, a label, goes too. HOME, COPY: the two routines' places."""
    code, data = ({a: set(b) for a, b in part.items()} for part in paired)
    done: dict[int, int] = {}
    while left := [(part, f, next(iter(cs))) for part in (code, data) for f, cs in part.items()
                   if len(cs) == 1 and f not in named and f not in done]:
        part, f, c = left[0]
        done[f] = 0
        start = story.start(home[0], f)
        size = story.sizes.get((home[0], start), 0)
        if part is data and f - home[1] == c - copy[1] and 0 <= f - home[1] < copies.NEAR:
            del data[f]
        elif size and story.by_place[home[0], start].get(copy[0]) == start + c - f:
            inner = pair(start, start + c - f, size)
            if isinstance(inner, str):
                return f"has {start:08X} in it, {inner}"
            del part[f]
            done[f] = c
            for mine, theirs in zip((code, data), inner):
                for a, b in theirs.items():
                    if b != {done.get(a)}:  # (one already read, called again from another)
                        mine.setdefault(a, set()).update(b)
    return code, data


def itself(code: tuple[int, ...], entry: int, gp: int) -> Pairs:
    """What copies.pair gives for a routine and itself, the main game's C of one of the multiplayer game's levels: every
    address CODE calls or forms, which that C names as this program does."""
    inside = range(entry, entry + 4 * len(code))
    called = {w << 2 & 0x0FFFFFFC for w in code if w >> 26 in (2, 3)}
    return {a: {a} for a in called if a not in inside}, {a: {a} for a in copies.formed_now(code, gp).values()}


def shape(code: tuple[int, ...]) -> tuple[int, ...]:
    """CODE without what an address can be in: a jump's target and the immediate of a lui, an addiu, a load..."""
    return tuple(w & 0xFC000000 if w >> 26 in (2, 3) else w & 0xFFFF0000 if w >> 26 in (8, 9, 13, 15, 24, 25) or w >> 26 >= 26 else w
                 for w in code)


def core_rows(names: dict[int, tuple[str, int]], main: list, core: list, entries: Iterable[int]) -> list[tuple[str, str, int, list[Place]]]:
    """Rows as the catalogue's for the functions of the main executable NAMES has (address -> name, size): one for each
    function of the multiplayer game's core (ENTRIES) of the same shape. MAIN, CORE: the two programs' sections."""
    head = 4
    starts: dict[tuple[int, ...], list[int]] = {}
    for at in sorted(entries):
        if first := words(core, at, 4 * head):
            starts.setdefault(shape(first), []).append(at)
    out = []
    for address, (name, size) in sorted(names.items()):
        code = shape(words(main, address, size & ~3) or ())
        # (One shorter than HEAD words is compared with what follows it in both programs.)
        out += [(name, "core", size, [(CORE, at)]) for at in starts.get(shape(words(main, address, 4 * head) or ()), ())
                if code and shape(words(core, at, size & ~3) or ()) == code]
    return out


def odd_name(body: str) -> str | None:
    """A name of the decompilation's BODY declares and uses, in a spelling copies.NAME does not read. (The port's own C
    in a file of the decompilation's has the declarations there before it, of names it may not use.)"""
    bare = copies.TYPE.sub(" ", copies.COMMENT.sub(" ", body))
    used = re.sub(r"\bextern\b[^;]*;", " ", bare)
    return next((n for n in SPELLED.findall(used) if copies.NAME.fullmatch(n) is None
                 and re.search(rf"\bextern\b[^;]*\b{n}\b", bare)), None)


def namer(level: int, low: int, functions: dict[int, dict[int, str]], placed: dict[int, dict[str, int]],
          values: dict[str, int]) -> Callable[[str, int], str | None]:
    """What this program's LEVEL calls the function or the datum at an address: the executable's below LOW, else the
    level's own. None for a function FUNCTIONS (no_c.read_functions_c) does not have."""
    def name(kind: str, address: int) -> str | None:
        at = level if address >= low else CORE
        if kind == "func":
            return functions.get(at, {}).get(address)
        if at != CORE:
            return copies.global_name(level, address, placed.get(level, {}))
        plain = f"D_{address:08X}"
        n, found = 0, plain
        while values.get(found, address) != address:
            n += 1
            found = f"{plain}_{n}"
        return found

    return name


def rows(story: Story, c_of: dict[int, dict[str, tuple[str, str]]], programs: Callable[[int, bool], list],
         gps: Callable[[int, bool], int], levels: Iterable[int], low: int, functions: dict[int, dict[int, str]],
         placed: dict[int, dict[str, int]], values: dict[str, int], left_out: set[str], own_c: set[str] = frozenset(),
         by_hand: set[str] = frozenset(), by_number: set[str] = frozenset()) -> tuple[list, dict[str, int]]:
    """The table's rows, and a count of why the others are left out. C_OF: the C of the front end (FRONT), of the
    main executable (CORE) and of the levels (0), as copies.blocks reads it; PROGRAMS: a program's sections, by the
    level and whether it is the main game's; GPS: its $gp; LEVELS: the multiplayer game's; LOW: where they start;
    FUNCTIONS, PLACED, VALUES: namer's; LEFT_OUT: the copies that keep the disc's code, or are the port's; OWN_C: those
    the decompilation has C of, which run it, but where the main game's is the port's own (BY_HAND); BY_NUMBER:
    those with a definition of their own (copies.OWN)."""
    out: list[tuple[str, str, str, str]] = []
    why: dict[str, int] = {}
    levels = set(levels)

    def one(name: str, kind: str, size: int, places: list[Place]) -> tuple[str, str, str, str] | str | None:
        here = [p for p in places if p[0] in levels or kind == "core"]
        own = re.match(r"func_L(\d\d)_", name)
        if not here or own and int(own.group(1)) in levels and name not in by_hand and name in own_c:
            return None  # (the menus' own C is this program's, but where the main game's is the port's)
        level, address = min(here)
        copy = functions.get(level, {}).get(address)
        if copy is None or copy != (f"func_{address:08X}" if level == CORE else f"func_L{level:02d}_{address:08X}"):
            return None if copy else "not one of this program's functions"  # (a variant's: split_places.tsv)
        if copy in left_out:
            return "it has C of its own, or stays with the disc's code on purpose"
        if copy in own_c and name not in by_hand:
            return "it has C of its own here"
        home = {"frontbin": FRONT, "core": CORE}.get(kind, int(own.group(1)) if own else None)
        if home is None:
            return "no level in its name"
        if name not in c_of[min(home, 0)]:
            return "no C"
        file, body = c_of[min(home, 0)][name]
        if copy in by_number:
            return copy, name, file, f"{name}={copy}"
        entry = int(name[-8:], 16)
        theirs, mine = programs(home, True), programs(level, False)
        if odd := odd_name(body):
            return f"names {odd}, a spelling this does not read"
        gp, copy_gp = gps(home, True), gps(level, False)
        named = story.names(body, home)
        functions_named = {a for n, a in named.items() if a is not None and not n.startswith("D_")}
        renamed: dict[str, str] | str = ""

        def paired_by(way: int, at: int, copy_at: int, length: int, mine: list = mine, copy_gp: int = copy_gp) -> Pairs | str:
            """copies.pair of two functions, by one of the WAYs to follow what their code forms."""
            f, c = words(theirs, at, length & ~3), words(mine, copy_at, length & ~3)
            if f is None or c is None:
                return "code not found"
            if home == level != CORE:  # (each game has an executable of its own)
                return itself(f, at, gp)
            if way < 2:
                return copies.pair(f, c, gp, (formed, copies.formed_now)[way], (at, copy_at), copy_gp)
            tables_of = (copies.switch_tables(theirs, at, f, gp), copies.switch_tables(mine, copy_at, c, copy_gp))
            return copies.pair_flow(f, c, gp, *tables_of, (at, copy_at), copy_gp)

        for way in range(3):
            paired = paired_by(way, entry, address, size)
            if not isinstance(paired, str):
                paired = with_inlined(paired, story, functions_named, (home, entry), (level, address),
                                      lambda at, copy_at, length, way=way: paired_by(way, at, copy_at, length))
            renamed = paired if isinstance(paired, str) else copies.renames(
                body, *paired, level, {}, (0x00100000, 0x02000000), entry, values=named | by_other_levels(
                    named, story.by_place.get((home, entry), {}),
                    lambda of, at, way=way: paired_by(way, entry, at, size, programs(of, True), gps(of, True))),
                name_of=namer(level, low, functions, placed, values))
            if not isinstance(renamed, str):
                break
        if isinstance(renamed, str):
            return renamed
        renamed.update({s: copy for s in re.findall(rf"\b{name}\w*", body)})
        return copy, name, file, ",".join(f"{k}={v}" for k, v in sorted(renamed.items()))

    for row in story.table:
        got = one(*row)
        if isinstance(got, tuple):
            out.append(got)
        elif got is not None:
            key = re.sub(r"(?:\b|_)(?:L\d\d_)?[0-9A-F]{6,8}(?:_\w+)?\b|\b\d+\b", " N", got)
            why[key] = why.get(key, 0) + 1
    return out, why


def shared_names(first_game: Path, prefix: str) -> Callable[[str], str]:
    """A function of this program as the shared host C names it (the primary's) -> its name here: host/rac3_names.tsv,
    which the build renames that C by (release_carry_rac3.py; the primary has none)."""
    path = first_game / "host/rac3_names.tsv"
    names = {row[0]: row[1] for row in tables.read_tsv(path)} if path.is_file() else {}
    return lambda name: names.get(prefix + name, prefix + name).removeprefix(prefix)


def main() -> int:
    """Write the table."""
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--source", type=Path, required=True, help="rac3-decomp (its config and src)")
    ap.add_argument("--baserom", type=Path, required=True, help="its baserom (frontbin.elf, levels/)")
    ap.add_argument("--game", type=Path, required=True, help="the multiplayer game's hostgen.json")
    ap.add_argument("--gen", type=Path, required=True, help="a hostgen run's output for it, made with the disc")
    ap.add_argument("--out", type=Path, help="default: the table hostgen.json names")
    args = ap.parse_args()
    with decomp_view.address_view(args.source.resolve(), "rac3") as args.source:
        return write(args)


def write(args: argparse.Namespace) -> int:
    """main's work on the decompilation by address (decomp_view.address_view)."""
    cfg = json.loads(args.game.read_text(encoding="utf-8"))
    game = args.game.parent
    first_game = (game / cfg["frontbin_copies_of"]).resolve()
    first = json.loads(first_game.read_text(encoding="utf-8"))
    version = first.get("release", {}).get("version") or "pal"
    baserom = args.baserom / first.get("release", {}).get("version", "")
    story = Story(args.source, first_game.parent, first)
    gp_of = {row[1]: int(row[2], 16) for row in tables.read_tsv(args.source / "config/gp.tsv") if row[0] == version}
    story_gp = int(first["asm"]["gp"], 16)
    sections: dict[int, list] = {}

    def programs(level: int, main: bool) -> list:
        key = level if level != CORE or main else CORE - 1
        if key not in sections:
            whole = {FRONT: "frontbin.elf", CORE: "boot_elf.elf", CORE - 1: "mp_core.elf"}.get(key)
            found = [baserom / whole] if whole else sorted((baserom / "levels").glob(f"{level:02d}*.elf"))
            sections[key] = elf_sections(found[0]) if found else []
        return sections[key]

    def gps(level: int, main: bool) -> int:
        return gp_of.get(f"level_{level:02}", story_gp if main or level != CORE else int(cfg["asm"]["gp"], 16))

    prep = args.gen / "first"

    def c_in(kind: str) -> dict[str, tuple[str, str]]:
        folders = sorted({p.parent.relative_to(prep).as_posix() for s in first["sources"] if s.endswith(f"/{kind}")
                          for p in (prep / s).rglob("*.c")})
        return copies.blocks(prep, folders, {}, prep, first.get("skip", ()))

    c_of = {FRONT: c_in("frontbin"), CORE: c_in("boot_elf"), 0: c_in("levels")}
    by_hand = {row[0].split("__")[0] for key in ("hand", "overrides", "own_units") if first.get(key)
               for row in tables.read_tsv(first_game.parent / first[key])}
    # The C the decompilation has for this program: every definition at the start of a line of a prepared file it reads
    # (hostgen prepares the whole source: src/us/'s names are NTSC-U's, another function's on PAL).
    own_c = {name for folder in cfg["sources"] for path in (args.gen / "prep" / folder).rglob("*.c")
             if "frontbin_copies" not in path.parts
             and not hostgen.other_levels_unit(path.relative_to(args.gen / "prep").as_posix(), cfg)
             for name in re.findall(r"^[A-Za-z_][\w *]*?\b(func_\w+)\s*\([^;{}]*\)\s*\{",
                                    path.read_text(encoding="utf-8", errors="surrogateescape"), re.M)}
    files = [game / cfg["libraries"]]
    files += sorted((game / cfg.get("host_dir", "host")).glob("*.[ch]"))
    shared = sorted(p for d in cfg.get("host_shared", []) for p in (game / d).glob("*.[ch]"))
    renamed = copies.release_names(args.source, first_game.parent, first)
    port = copies.port_types(game, cfg, files, shared, shared_names(first_game.parent, cfg.get("prefix", "")))
    left_out = {row[0] for row in tables.read_tsv(files[0]) if len(row) > 3 and row[3] == "host"} | set(cfg.get("from_assembly", []))
    functions = read_functions_c(args.gen / "functions.c")
    inventory = args.source / "config" / first.get("release", {}).get("version", "") / "inventory.tsv"
    library = {int(row[2], 16): (f"func_{row[2]}", int(row[3])) for row in tables.read_tsv(inventory)
               if row[0] == "boot_elf" and row[3].isdigit() and f"func_{row[2]}" in by_hand}
    if first.get("split_places"):
        story.table += variants(first_game.parent / first["split_places"], story.table, set(cfg["place_levels"]))
    story.table += core_rows(library, programs(CORE, True), programs(CORE, False), functions.get(CORE, ()))
    by_number = {renamed(name): text.replace(name, renamed(name)) for name, text in copies.OWN.items()}
    table, why = rows(story, c_of, programs, gps, cfg["place_levels"], cfg["relocate"][0], functions, copies.level_places(game, cfg),
                      copies.name_values(game, cfg), left_out, own_c, by_hand, set(by_number))
    void = {renamed(name).removesuffix("__frontbin") for name in RESULT_UNREAD}
    given = {row[0] for row in table if row[1] in void}
    port.update({name: (text, False) for name, text in cfg["asm"].get("c_signatures", {}).items()
                 if name in given and not port.get(name, ("", False))[1]})  # the port's own C keeps its type
    unread = {renamed(name) for name in copies.RESULT_UNREAD} | given
    table = copies.readable_rows(table, args.gen / "prep", args.game, cfg, port, why, unread, prep, by_number)
    table = list({row[0]: row for row in reversed(table)}.values())[::-1]  # one of the library's twins is enough
    out = args.out or game / cfg["frontbin_copies"]
    out.write_text(copies.HEADER.replace("frontbin_copies_rac3", "game_copies_rac3").replace("front_end_name", "name")
                   + "".join("\t".join(r).rstrip("\t") + "\n" for r in table), encoding="utf-8", newline="\n")
    print(f"{len(table)} copies run the main game's C; left out:")
    for reason, n in sorted(why.items(), key=lambda kv: -kv[1]):
        print(f"  {n:5d}  {reason}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
