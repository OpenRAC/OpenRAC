#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The functions without C that nothing this program runs can reach, which are not translated from the disc.

    python3 port/trespasser/translator/checks/never_run.py --game port/game/rac3-pal/hostgen.json \\
        --gen port/build/release/games/rac3-pal/gen --image <the PAL disc image> \\
        --entries <rac3-decomp>/baserom [--check]

hostgen translates every function it knows of and has no C for from the disc's code, whether or not
anything runs it. Up Your Arsenal's boot program has many that nothing does: copies the levels carry
and never call, what only a function the port replaces called (libraries.tsv's host rows), the
libraries' exception and frame code, a name another program's C gives an address (the multiplayer
levels', which the other executable runs), and the pieces the decompilation names inside a function.
This writes them to hostgen.json's "asm" "never_run" table; hostgen then leaves each as its stub, which
says so if it is ever called (asmc.py, as an "asm" "leave" row).

What runs is what can be reached, from the entry, the level programs' entries (the headers of the
files under --entries: the loader jumps there), hostgen.json's roots, every function the port's own C
names, and every function whose address a word of data holds in any program (the moby class tables,
callbacks, menus):

- from C, through hostgen's call graph (report.json) and, but where the C is the port's own (hand/, and
  the multiplayer program's copies of the main game's),
  through the calls and the addresses the disc's code of it has in every level: a folded function's
  copies call their level's own callees;
- from a function without C, through its disc code's calls, jumps, branches, the addresses it forms,
  and on into the function after it when it does not end in a jump;
- not from a function the host replaces: what the port's version calls is among the names above.

It errs towards running: a word that only looks like an address keeps its function. The words that
describe a function to the exception unwinder (.eh_frame) are not references. Two kinds of
reference may be real or not: an address of a `lui` and a lower half that retail.py does not pair, and a
word of a code section. A function that only such a reference in code that runs would make run is left
out of the table and named on stdout, for a look by hand. What that finds goes into the
table as a row whose reason starts with "by hand:"; those rows are kept, and their functions do not run.

The table's rows: the function, why, and the functions with C that call it and do not run themselves.
hostgen stops when any other function calls one of them (never_run_guard): run this again then.
"""
from __future__ import annotations

import argparse
import bisect
import collections
import json
import re
import struct
import sys
from collections.abc import Iterable
from pathlib import Path

sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import tables  # noqa: E402


sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.checks import no_c  # noqa: E402
from translator.disc import retail  # noqa: E402
from translator.match.frontbin_copies_rac3 import release_names  # noqa: E402

PORT = Path(__file__).resolve().parents[3]
OWN_C = ("hand", "overrides", "own_units")  # hostgen.json's tables of the port's own C
Place = tuple[int, int]     # a program (-1 the executable, else a level or a group's overlay) and an address
HEAD = """\
# Functions without C that nothing this program runs can reach (port/trespasser/translator/checks/never_run.py; never by
# hand, but for the rows that say so): hostgen leaves each as its stub, which says so if it is called, instead of translating it from the
# disc (hostgen.json "asm" "never_run"). callers: the functions with C that call it and never run themselves.
# name	why	callers
"""


def leaves(word: int) -> bool:
    """Whether an instruction goes elsewhere for good: j, jr, b."""
    return word >> 26 == 2 or (word >> 26 == 0 and word & 0x3F == 8) or (word >> 26 == 4 and (word >> 16) & 0x3FF == 0)


class Reach:
    """The programs' references between functions, and what they reach."""

    def __init__(self, cfg: dict, report: dict, progs: dict[int, dict[int, str]], memory: retail.Retail, left: list[re.Pattern]):
        self.cfg, self.report, self.memory, self.low = cfg, report, memory, memory.low
        self.places = report["without_c_places"]
        self.calls = report["call_graph"]
        self.other = {n: p["other_spelling"] for n, p in self.places.items() if p.get("other_spelling")}
        self.names: dict[Place, set[str]] = collections.defaultdict(set)
        self.left = left

        for level, functions in progs.items():
            for address, name in functions.items():
                if level < 0 or level in memory.levels:
                    self.names[level, address].add(name)

        for name, p in self.places.items():
            for level, address in p["places"]:
                if level < 0 or level in memory.levels:
                    self.names[level, int(address, 16)].add(name)

        self.at: dict[str, set[Place]] = collections.defaultdict(set)

        for place, names in self.names.items():
            for name in names:
                self.at[name].add(place)

        self.starts = {level: sorted(a for home, a in self.names if home == level and (level < 0 or a >= self.low))
                       for level in (*memory.levels, -1)}
        self.edges: dict[Place, set[tuple[str, Place]]] = collections.defaultdict(set)
        self.data: set[Place] = set()       # held by a word of data
        starts = {level: {a: min(self.names[level, a]) for a in found} for level, found in self.starts.items()}
        code = retail.RetailCode(memory, starts, self.low)

        for level in self.starts:
            for part in memory.exe if level < 0 else memory.levels[level]:
                words = struct.unpack_from(f"<{len(part.data) // 4}I", part.data)
                if part.code:
                    self.read_code(level, part.base, words, code)
                else:
                    self.read_data(level, part.base, words)

    def owner(self, level: int, address: int) -> Place | None:
        """The function of a program that holds an address."""
        i = bisect.bisect_right(self.starts[level], address) - 1
        return (level, self.starts[level][i]) if i >= 0 else None

    def targets(self, level: int, at: int, address: int) -> list[Place]:
        """Where an address of a program's word at AT can be: below `low` the executable's; above it the
        level's own, or any level's from the executable's code that stays loaded."""
        if level >= 0:
            return [(level if address >= self.low else -1, address)]
        if address >= self.low and at < self.low:
            return [(home, address) for home in self.starts]
        return [(-1, address)]

    def link(self, level: int, at: int, address: int, how: str) -> None:
        """A reference from the function that holds AT to an address."""
        source = self.owner(level, at)

        for place in self.targets(level, at, address) if source else ():
            if place in self.names:
                if place != source or how == "call":
                    self.edges[source].add((how, place))
            elif how not in ("address", "maybe") and (inside := self.owner(*place)) and inside != source:
                self.edges[source].add(("flow", inside))    # into the middle of one

    def read_data(self, level: int, base: int, words: tuple[int, ...]) -> None:
        """The functions whose addresses a data section holds."""
        for k, x in enumerate(words):
            if x & 3 or x < 0x100000:
                continue
            # A frame description of .eh_frame: its length, its way back, the function and its size.
            if (2 <= k < len(words) - 1 and 0 < words[k - 2] < 0x1000 and words[k - 2] % 4 == 0
                    and 0 < words[k - 1] < 0x4000 and 0 < words[k + 1] < 0x4000 and words[k + 1] % 4 == 0 and level < 0):
                continue
            self.data.update(p for p in self.targets(level, base + 4 * k, x) if p in self.names)

    def read_code(self, level: int, base: int, words: tuple[int, ...], code: retail.RetailCode) -> None:
        """The calls, jumps, branches and formed addresses of a code section."""
        halves: dict[int, tuple[int, int]] = {}     # register -> the last lui to it: where, what

        for k, x in enumerate(words):
            at, op = base + 4 * k, x >> 26

            if (level, at) in self.names and x:
                j = k - 1
                while j >= 2 and words[j] == 0:
                    j -= 1
                if j >= 1 and not leaves(words[j]) and not leaves(words[j - 1]) and (before := self.owner(level, at - 4)):
                    self.edges[before].add(("flow", (level, at)))
            if not x & 3 and 0x100000 < x < 0x800000 and x & 0x7FF != 0x18:   # (mult has three operands here)
                self.link(level, at, x, "maybe")

            if op in (2, 3):
                self.link(level, at, (x & 0x3FFFFFF) << 2, "call" if op == 3 else "jump")
            elif op in no_c.BRANCH_OPS or (op == 1 and ((x >> 16) & 31) in no_c.REGIMM_BRANCHES) or (
                    op == 0x11 and ((x >> 21) & 31) == 8):
                offset = (x & 0xFFFF) - ((x & 0x8000) << 1)
                linked = op == 1 and ((x >> 16) & 31) >= 0x10
                self.link(level, at, (at + 4 + 4 * offset) & 0xFFFFFFFF, "call" if linked else "flow")
            elif op == 0x0F:
                halves[(x >> 16) & 31] = k, (x & 0xFFFF) << 16
            elif op in (0x09, 0x0D, 0x19) and k - halves.get((x >> 21) & 31, (-99, 0))[0] < 60:
                low = (x & 0xFFFF) - ((x & 0x8000) << 1 if op != 0x0D else 0)
                self.link(level, at, (halves[(x >> 21) & 31][1] + low) & 0xFFFFFFFF, "maybe")
                if (x >> 21) & 31 == (x >> 16) & 31:
                    del halves[(x >> 21) & 31]

        for at, (_kind, symbol, addend) in code.pairs(level, base, list(words))[0].items():
            for home, address in self.at.get(symbol, ()) if not addend else ():
                if home in (level, -1):
                    self.link(level, at, address, "address")

    def run(self, roots: set[str], places: set[Place], host: set[str], own: set[str], never: set[str],
            maybe: bool = False) -> dict[str, str]:
        """What runs: name -> how it is reached. NEVER: what a look by hand says does not. MAYBE: with the
        references that may not be ones."""
        reached: dict[str, str] = {}
        todo: collections.deque[str] = collections.deque()

        def add(name: str, why: str) -> None:
            name = self.other.get(name, name)
            if name not in reached and name not in never and not any(p.search(name) for p in self.left):
                reached[name] = why
                todo.append(name)

        for name in sorted(roots):
            add(name, "a root")

        for place in sorted(places):
            for name in sorted(self.names[place]):
                add(name, f"{place[0]}:{place[1]:08X}")

        while todo:
            name = todo.popleft()

            if name in host:
                continue

            for callee in self.calls.get(name, ()):
                add(callee, f"C of {name}")

            with_c = name not in self.places

            for place in self.at.get(name, ()):
                # The port's own C of one routine, or of a level's where that level has it: its calls are the call graph's.
                if with_c and name in own and (place[0] < 0 or place[0] >= 100 or name.startswith(f"func_L{place[0]:02d}_")):
                    continue

                for how, target in self.edges.get(place, ()):
                    if (how != "maybe" or maybe) and not (with_c and (how == "flow" or how == "jump" and name in self.calls)):
                        for other in sorted(self.names.get(target, ())):
                            add(other, f"{how} of {name}")

        return reached


def port_names(folders: Iterable[Path], prefix: str = "") -> set[str]:
    """The game's functions the port's own sources name, outside comments; NAME__game is NAME. PREFIX: what a
    second executable's names start with (hostgen.json "prefix": mp_func_0019C000)."""
    found: set[str] = set()

    for folder in folders:
        for path in folder.rglob("*"):
            if path.suffix in (".c", ".cpp", ".h", ".hpp", ".inc", ".mm") and "hand" not in path.parts:
                text = re.sub(r"//[^\n]*|/\*.*?\*/", " ", path.read_text(encoding="utf-8", errors="replace"), flags=re.S)
                found.update(n.removesuffix("__game").removeprefix(prefix) for n in re.findall(rf"\b{prefix}func_\w+", text))

    return found


def pasted_places(folder: Path) -> set[Place]:
    """The places the port's tables give macros that paste a function's name from its level and address:
    MP_MAP_HUD(40, 00468298, ...) (rac3-pal/mp/maps.py)."""
    found = set()

    for path in folder.glob("*.h"):
        for level, rest in re.findall(r"^\w+\((\d\d), (.*)", path.read_text(encoding="utf-8"), re.M):
            found |= {(int(level), int(at, 16)) for at in re.findall(r"\b[0-9A-F]{8}\b", rest)}

    return found


def entries(folder: Path, groups: dict[str, int]) -> set[Place]:
    """Where the loader enters the level programs and the groups': their files' headers."""
    found = set()

    for path in (*(folder / "levels").glob("*.elf"), *(folder / f"{name}.elf" for name in groups)):
        level = groups.get(path.stem) if path.stem in groups else int(path.name[:2])
        found.add((level, struct.unpack_from("<I", path.read_bytes(), 24)[0]))

    return found


def main(argv=None) -> int:
    """Write the table, or check that it is still this one."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--game", type=Path, required=True)
    ap.add_argument("--gen", type=Path, required=True, help="hostgen's output, translated with the disc")
    ap.add_argument("--image", type=Path, required=True, help="the disc image")
    ap.add_argument("--entries", type=Path, required=True, help="the programs as the decompilation's tools dump them")
    ap.add_argument("--source", type=Path, help="the decompilation, for a release that compiles its primary's host C (\"host_shared\")")
    ap.add_argument("--levels-below", type=int, default=39, help="the levels this executable loads, where hostgen.json's \"asm\" \"retail\" lists none (default: below 39)")
    ap.add_argument("--out", type=Path, help="default: the table hostgen.json names")
    ap.add_argument("--why", nargs="*", default=[], metavar="NAME", help="say how these functions are reached instead")
    ap.add_argument("--check", action="store_true", help="say what would change, and fail if anything does")
    args = ap.parse_args(argv)
    cfg = no_c.configure(args.game)
    asm = cfg.get("asm") or {}
    out = args.out or args.game.parent / asm["never_run"]
    disc = asm.get("retail") or {}
    groups = {k: int(v) for k, v in disc.get("programs", {}).items()}
    memory = retail.Retail.from_image(args.image, cfg["relocate"][0], disc.get("executable"))
    memory.place_named(groups)
    # The levels this executable loads: the ones hostgen.json lists (the multiplayer game's), else those below.
    loaded = set(disc.get("levels") or range(args.levels_below)) | set(groups.values())
    memory.levels = {n: p for n, p in memory.levels.items() if n in loaded}
    report = no_c.load_report(args.gen)
    before = {r[0]: r for r in tables.read_tsv(out)} if out.is_file() else {}
    left = [re.compile(p) for p in cfg.get("stub_callers_left_out", {})]
    reach = Reach(cfg, report, no_c.read_functions_c(args.gen / "functions.c"), memory, left)
    rows = [r for r in tables.read_tsv(args.game.parent / cfg["libraries"], strip=True) if len(r) >= 4]
    host = {r[0] for r in rows if r[3] == "host"} | set(cfg.get("host_functions", []))
    kept = {r[0] for r in rows if r[3] != "host"}
    own = set()

    for key in OWN_C:
        for r in tables.read_tsv(args.game.parent / cfg[key]) if cfg.get(key) else ():
            suffixes = [g["suffix"] for g in cfg.get("groups", []) if len(r) < 3 or g["path"] == r[2].strip()]
            own |= {f"{r[0]}__{s}" for s in suffixes} | ({r[0]} if len(r) < 3 or not suffixes else set())

    if cfg.get("frontbin_copies_of"):  # a second executable's copies of the main game's C, its own among it
        first_game = args.game.parent / cfg["frontbin_copies_of"]
        first = json.loads(first_game.read_text(encoding="utf-8"))
        theirs = {r[0].split("__")[0] for key in OWN_C if first.get(key)
                  for r in tables.read_tsv(first_game.parent / first[key])}
        own |= {r[0] for r in tables.read_tsv(args.game.parent / cfg["frontbin_copies"]) if r[1] in theirs}

    prefix = cfg.get("prefix", "")
    host_dir = args.game.parent / cfg.get("host_dir", "host")
    named = port_names([PORT / "runtime", PORT / "game/common", args.game.parent, host_dir, *PORT.glob("game/" + cfg["game"])], prefix)
    if cfg.get("host_shared"):      # the primary's C, in the primary's names
        shared = port_names((args.game.parent / d for d in cfg["host_shared"]), prefix)
        if prefix:
            table = {r[0]: r[1] for r in tables.read_tsv(host_dir / "rac3_names.tsv")}
            named |= {table.get(prefix + name, prefix + name).removeprefix(prefix) for name in shared}
        else:
            named |= set(map(release_names(args.source, args.game.parent, cfg), shared))
    known = set(reach.at)
    roots = (named & known) | (kept & known) | set(cfg.get("roots", [])) | {cfg["entry"]}
    pasted = pasted_places(host_dir) if prefix else set()
    places = {p for p in reach.data | entries(args.entries, groups) | pasted if p in reach.names}
    by_hand = {n: r[1] for n, r in before.items() if r[1].startswith("by hand:")}
    ran = reach.run(roots, places, host - kept, own, set(by_hand))

    for name in args.why:
        chain, at = [name], ran.get(name, "never")
        while " of " in at and len(chain) < 20:
            chain.append(at)
            at = ran.get(at.split(" of ")[1], "never")
        print(" <- ".join([*chain, at]))
    if args.why:
        return 0

    without = set(report["from_assembly"]) | set(before)
    dead = sorted(n for n in without if n not in ran and n not in host and n in report["without_c_places"])
    perhaps = reach.run(roots, places, host - kept, own, set(by_hand), maybe=True)
    unsure = [n for n in dead if n in perhaps]
    callers = collections.defaultdict(set)

    for name, callees in report["call_graph"].items():
        for callee in callees:
            callers[callee].add(name)

    lines = []

    for name in dead:
        if name in unsure:
            continue
        by = sorted(c for c in callers[name] if not any(p.search(c) for p in left) and c not in dead)
        if name in by_hand:
            why = by_hand[name]
        elif not reach.at[name]:
            why = "only the levels another executable runs have it"
        elif callers[name] and not by and not any(c in dead for c in callers[name]):
            why = "only the levels another executable runs call it"
        elif by or callers[name]:
            why = "what calls it never runs"
        else:
            why = "nothing calls it, and no data holds its address"
        lines.append("\t".join((name, why, ",".join(by))).rstrip("\t") + "\n")

    text = HEAD + "".join(lines)
    print(f"never_run: {len(without)} functions without C, {len(lines)} never run"
          + (f"; not in the table, for a look by hand: {', '.join(unsure)}" if unsure else ""))

    if args.check:
        if out.is_file() and out.read_text(encoding="utf-8") == text:
            return 0
        now = {line.split("\t")[0] for line in lines}
        print(f"never_run: {out} is not up to date: run now: {', '.join(sorted(set(before) - now)) or 'none'}; "
              f"no longer: {', '.join(sorted(now - set(before))) or 'none'}", file=sys.stderr)
        return 1

    out.write_text(text, encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
