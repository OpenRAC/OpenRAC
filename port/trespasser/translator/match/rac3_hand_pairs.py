#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""NTSC-U's place of each routine of rac3-pal's hand C, and its address of everything that C names.

rac3-pal's hand C (hand/hand.tsv, hand/overrides.tsv, hand/units.tsv) stands for routines that are assembly in the
decompilation. NTSC-U runs the same file where its disc has the same instructions. This compares
the two discs' code of each routine, word for word but for addresses, and pairs each function and
address its file (or its line of overrides.tsv) and its check's seed files name:

- the same instruction of the routine itself forms it on both discs (rac3_level_pairs.py), or
  else one of another function with the same code in that program;
- an address no instruction forms: between two that moved by as much;
- a seed's address inside a structure: as far into it as on PAL;
- a function: the routine's own call, else rac3-decomp's map (config/us/map.tsv).

A routine whose code is not the same but whose C still does what NTSC-U's does is given by hand, with
its evidence (release.json "hand_same"). A float PAL's own numbers table makes a 60 Hz one (tables/pal60_c.tsv) is
NTSC-U's by release.json's "hand_numbers".

The release's own name table is no evidence here: it leaves a global no C of the decompilation
names at PAL's address. Writes port/game/rac3-ntsc/release/hand_pairs.json for
release_carry_rac3.py, which needs no disc. Run it when a row is added to rac3-pal's hand tables:

    python3 port/trespasser/translator/match/rac3_hand_pairs.py --baserom <rac3-decomp>/baserom
"""
from __future__ import annotations

import argparse
import difflib
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import tables  # noqa: E402

from translator.csource import decomp_view  # noqa: E402
from translator.match import frontbin_copies_rac3 as copies  # noqa: E402
from translator.match import rac3_level_pairs as lp  # noqa: E402
from translator.match import release_carry_rac3 as carry  # noqa: E402
from translator.match.release_hand import MEMORY, WORD, long_name, number_of, strip_comments, words  # noqa: E402

PORT = Path(__file__).resolve().parents[3]
PRIMARY = PORT / "game/rac3-pal"
OUT = PORT / "game/rac3-ntsc/release/hand_pairs.json"
GP = 0x001DC8B0  # the boot program's and the front end's, on both discs


def included(folder: Path, name: str) -> str:
    """A seed file's text with the files beside it that it includes."""
    text = strip_comments((folder / name).read_text(encoding="utf-8"))
    return text + "".join(included(folder, m) for m in re.findall(r'#include "([\w.]+)"', text) if (folder / m).is_file())


def same_code(a: list[int], b: list[int], pal_gp: int, us_gp: int,
              flows: tuple[dict[int, int], dict[int, int]] = ({}, {})) -> bool:
    """Whether two routines are the same instructions but for the addresses they form and jump to. FLOWS:
    the addresses each forms along its paths (Discs.flow), besides those of the words in order."""
    if len(a) != len(b):
        return False

    forms = [{i for offsets in lp.formed(code, gp).values() for i in offsets} | flow.keys()
             for code, gp, flow in ((a, pal_gp, flows[0]), (b, us_gp, flows[1]))]

    for i, (x, y) in enumerate(zip(a, b)):
        if x == y or (x >> 26 in (2, 3) and x >> 26 == y >> 26):
            continue
        if x >> 16 != y >> 16 or not (x >> 26 == 0x0F or all(i in f for f in forms)):
            return False

    return True


def at_60_hz(code: list[int], patches: dict[int, tuple[int, int]]) -> list[int]:
    """PAL's instructions with the words its port changes (tables/pal60.tsv: offset -> PAL's word and
    NTSC-U's) as it runs them, and as its hand C does."""
    out = list(code)
    for offset, (old, new) in patches.items():
        if offset // 4 < len(out) and out[offset // 4] == old:
            out[offset // 4] = new
    return out


def alongside(a: list[int], b: list[int]) -> list[tuple[int, int]]:
    """The instructions of PAL's routine and NTSC-U's that are one, where one of them has more: a run of the
    same operations and registers, whatever they form or jump to (release.json "hand_same")."""
    def shape(code: list[int]) -> list[int]:
        return [w >> 26 if w >> 26 in (2, 3) else w >> 16 if w >> 26 >= 4 else w for w in code]

    runs = difflib.SequenceMatcher(None, shape(a), shape(b), autojunk=False).get_matching_blocks()
    return [(r.a + k, r.b + k) for r in runs if r.size >= 4 for k in range(r.size)]


def front_copies(catalogue: dict[str, tuple[int, dict[int, int]]]) -> dict[str, tuple[int, dict[int, int]]]:
    """The levels' copies of the front end's functions, whose rows have the front end's name: the same rows
    under the name of their first place, by which hostgen and the tables go (func_L01_00416DC8)."""
    return {f"func_L{level:02d}_{places[level]:08X}": (size, places)
            for name, (size, places) in catalogue.items() if "_L" not in name and places
            for level in [next(iter(places))]}


def with_variants(catalogue: dict[str, tuple[int, dict[int, int]]], split: Path) -> dict[str, tuple[int, dict[int, int]]]:
    """A catalogue and the variants a game's split_places.tsv names in it (func_L03_0047EFA0): the size of the
    function each is folded into, at the variant's own places."""
    more = {variant: (catalogue.get(name, (0, {}))[0], {int(level): int(at, 16) for level, at in (p.split(":") for p in places.split(","))})
            for name, variant, places, *_ in tables.read_tsv(split)}
    return {**more, **catalogue}


class Discs:
    """Both discs' programs, and which function of one is which of the other."""

    def __init__(self, source: Path, baserom: Path):
        self.source, self.folders = source, {"pal": baserom, "us": baserom / "us"}
        release = PORT / "game/rac3-ntsc/release"
        self.facts = json.loads((release / "release.json").read_text(encoding="utf-8"))
        self.table = json.loads((release / "release_names.json").read_text(encoding="utf-8"))
        self.names = carry.Names(source, self.table, self.facts)
        config = {"pal": source / "config", "us": source / "config/us"}
        self.sizes = {v: {(r[0], int(r[2], 16)): int(r[3]) & ~3 for r in tables.read_tsv(folder / "inventory.tsv")
                          if len(r) > 4 and r[3].isdigit()} for v, folder in config.items()}
        splits = {"pal": PRIMARY / "tables/split_places.tsv", "us": PORT / "game/rac3-ntsc/tables/split_places.tsv"}
        self.catalogues = {v: with_variants(lp.catalogue(folder / "levels/functions.tsv"), splits[v])
                           for v, folder in config.items()}
        self.patches: dict[tuple[str, str], dict[int, tuple[int, int]]] = {}
        for program, name, offset, old, new, *_ in tables.read_tsv(PRIMARY / "tables/pal60.tsv"):
            self.patches.setdefault((program, name), {})[int(offset, 16)] = (int(old, 16), int(new, 16))
        self.segments: dict[tuple[str, str, int], list[tuple[int, bytes]]] = {}
        self.us_at = {(level, address): name for name, (_, places) in self.catalogues["us"].items()
                      for level, address in places.items()}
        self.codes: dict[str, list[tuple[str, list[int], list[int]]]] = {}
        self.copies = {v: front_copies(rows) for v, rows in self.catalogues.items()}

    def gp(self, version: str, program: str, level: int) -> int:
        """A program's $gp."""
        return lp.level_gp(self.source, version, level) if program == "levels" else GP

    def code(self, version: str, program: str, level: int, address: int, size: int) -> list[int] | None:
        """A function's instructions."""
        key = (version, program, level)
        if key not in self.segments:
            folder = self.folders[version]
            path = lp.level_file(folder / "levels", level) if program == "levels" else folder / f"{program}.elf"
            self.segments[key] = lp.elf_segments(path)
        return lp.words(self.segments[key], address, size)

    def flow(self, version: str, program: str, level: int, address: int, code: list[int]) -> dict[int, int]:
        """The address each word of a function's CODE completes, a register followed along the code's paths."""
        sections, gp = self.segments[version, program, level], self.gp(version, program, level)
        switches = copies.switch_tables(sections, address, tuple(code), gp)
        return copies.formed_flow(tuple(code), gp, sorted({k for table in switches.values() for k in table}))

    def place(self, name: str, new: str) -> tuple[str, int, int, tuple[int, int], tuple[int, int]] | None:
        """Where a function is: its program, its level on each disc, and PAL's and NTSC-U's address and size.
        PAL's is the level its name gives, whose addresses its C and its seed files write; NTSC-U's can be
        another of its places, when its code there is another function's."""
        m, n = (re.match(r"func_(?:L(\d\d)_)?([0-9A-F]{8})", x) for x in (name, new))
        if m[1]:
            (size, places), (us_size, us_places) = (self.catalogues[v].get(x) or self.copies[v].get(x, (0, {}))
                                                  for v, x in (("pal", name), ("us", new)))
            home = int(m[1])
            level = home if home in us_places else next((x for x in sorted(places) if x in us_places), None)
            was = home if home in places else level
            return None if level is None else ("levels", was, level, (places[was], size & ~3), (us_places[level], us_size & ~3))
        program = "frontbin" if name.endswith("__frontbin") else "boot_elf"
        at, us_at = int(m[2], 16), int(n[2], 16)
        return program, 0, 0, (at, self.size("pal", program, at)), (us_at, self.size("us", program, us_at))

    def size(self, version: str, program: str, address: int) -> int:
        """A core program's function's size. An entry inside a function (one the levels call a few instructions in,
        func_0012FE98) runs to that function's end, as in discdiff.py; 0 where the inventory has no function."""
        sizes = self.sizes[version]
        return sizes.get((program, address)) or next(
            (start + size - address for (where, start), size in sizes.items()
             if where == program and start < address < start + size), 0)

    def program_codes(self, program: str) -> list[tuple[str, list[int], list[int]]]:
        """Every function the map says has the same code in the boot program or the front end."""
        if program not in self.codes:
            out = []
            for r in tables.read_tsv(self.source / "config/us/map.tsv"):
                if len(r) < 7 or r[1] != program or r[6] not in ("match", "asm") or "-" in (r[0], r[2]):
                    continue
                at, us_at = int(r[0][-8:], 16), int(r[2][-8:], 16)
                size = self.sizes["pal"].get((program, at), 0)
                if size < 8 or size != self.sizes["us"].get((program, us_at)):
                    continue
                a, b = self.code("pal", program, 0, at, size), self.code("us", program, 0, us_at, size)
                if a is not None and b is not None:
                    out.append((f"{r[0]} (NTSC-U {r[2]})", a, b))
            self.codes[program] = out
        return self.codes[program]


def checks() -> list[list[str]]:
    """The rows of rac3-pal's tables of checks: its hand C's alone, and as its whole translation has it."""
    return [r for name in ("checks.tsv", "c_checks.tsv") for r in tables.read_tsv(PRIMARY / "hand" / name)]


def seeds_of() -> dict[str, set[str]]:
    """Function -> the numbers its checks' seed files write. A level's copy of a front-end function can have the
    front end's file (front:FILE, discdiff.py), whose numbers are the front end's (front_seeds)."""
    out: dict[str, set[str]] = {}

    for r in checks():
        if len(r) > 3 and r[3]:
            text = included(PRIMARY / "hand/checks", r[3].removeprefix("front:"))
            out.setdefault(r[0], set()).update(number_of(m) for m in WORD.finditer(text) if m["number"])

    return out


def front_seeds() -> dict[str, str]:
    """A level's copy checked with its front-end function's seed file -> that function."""
    front = {copy: f"{name}__frontbin" for copy, name, *_ in tables.read_tsv(PRIMARY / "tables/frontbin_copies.tsv")}
    return {r[0]: front[r[0]] for r in checks() if len(r) > 3 and r[3].startswith("front:") and r[0] in front}


def helpers_of() -> dict[str, set[str]]:
    """Function -> the routines its check runs beside it that rac3-decomp has no function for (NAME:BYTES)."""
    return {r[0]: {n.partition(":")[0] for n in r[4].split(",") if ":" in n}
            for r in checks() if len(r) > 4}


def called(discs: Discs, word: str, program: str) -> tuple[str, str | None, int, str]:
    """A function the C of PROGRAM names: NTSC-U's name, map.tsv's status, its address in PAL's name, and the
    caller's place at that name's end (func_0038E548_00390D70), which names keep."""
    m = re.fullmatch(r"(func_(?:L\d\d_)?([0-9A-F]{8}))(_[0-9A-F]{8})?", word)
    name, address, caller = m[1], int(m[2], 16), m[3] or ""
    new, status = discs.names.function(name + ("__frontbin" if program == "frontbin" else ""))

    if program == "levels" and carry.absent(new, discs.names):
        # A level's copy of a function of the front end goes by the front end's name.
        front, front_status = discs.names.function(name + "__frontbin")
        new, status = (front, front_status) if not carry.absent(front, discs.names) else (new, status)

    return new.removesuffix("__frontbin") + caller, status, address, caller


def datum(word: str) -> tuple[str, str]:
    """A datum's name and what follows it (D_00222480_00388258, D_001D6410_sda), which names keep."""
    m = re.fullmatch(r"(D_(?:L\d\d_)?[0-9A-F]{8})(_\w+)", word)
    return (m[1], m[2]) if m else (word, "")


def front_copy(discs: Discs, word: str, level: int, calls: dict[int, tuple[int, str]]) -> dict:
    """The row of a level's copy of a front-end function (fe_func_003C2880), under that function's name: the
    copy at the place NTSC-U's code of the routine calls, where PAL's calls its own."""
    new, status, *_ = called(discs, word.removeprefix("fe_"), "frontbin")
    pal_row, us_row = (discs.catalogues[v].get(re.match(r"func_[0-9A-F]{8}", n)[0], (0, {}))[1]
                       for v, n in (("pal", word.removeprefix("fe_")), ("us", new.replace("func_PAL_", "func_"))))
    if carry.absent(new, discs.names):
        return {"is": None, "why": f"map.tsv: {status}"}
    call = calls.get(pal_row.get(level, 0))
    if call is not None and us_row.get(level) != call[0]:
        return {"is": None, "why": f"NTSC-U's code calls 0x{call[0]:08X} there, which is not {new}'s copy"}
    return {"is": f"fe_{new}", "why": call[1] if call else f"map.tsv: {status}"}


def pair_file(discs: Discs, file: str, text: str, functions: list[str], numbers: set[str], helpers: set[str],
              unit: bool = False, check: bool = False) -> dict:
    """The routines of one hand file (or of a line of overrides.tsv: TEXT is its C) and its names on NTSC-U,
    each with its evidence. UNIT: an override, which goes into the matched C's own file. CHECK: no C, but the
    seed file of a check of rac3-decomp's own (c_checks.tsv), whose code need not be the same on NTSC-U."""
    out: dict = {"functions": {}, "names": {}}
    calls: dict[int, tuple[int, str]] = {}
    own: list[tuple[str, list[int], list[int]]] = []
    followed: dict[int, tuple[int, str]] = {}
    where: tuple[str, int, int] | None = None

    for name in functions:
        new, status = discs.names.function(name)
        place = None if carry.absent(new, discs.names) else discs.place(name, new)
        if place is None or not place[3][1]:
            out["functions"][name] = {"is": None, "why": f"NTSC-U has no such function (map.tsv: {status})"}
            continue
        its_own = status == "differs" or status == "hand" and new in discs.names.own_c
        if unit and its_own and name not in discs.facts.get("hand_over", {}):
            out["functions"][name] = {"is": None, "why": f"NTSC-U's {new} has its own C (src/us), which needs no hand C"}
            continue
        program, was, level, (at, size), (us_at, us_size) = place
        where = where or (program, was, level)
        calls[at] = (us_at, "the routine's own address")  # a seed file for several asks which it is (ENTRY)
        a = discs.code("pal", program, was, at, size)
        b = discs.code("us", program, level, us_at, us_size) if us_size else None
        gps = [discs.gp("pal", program, was), discs.gp("us", program, level)]
        hand_same = discs.facts.get("hand_same", {})
        apart = check and a is not None and b is not None and not same_code(a, b, *gps)
        if b is not None and (name in hand_same or apart):
            out["functions"][name] = {"is": new, **hand_same.get(name, {"why": "beside the same instructions"})}
            if a is not None:
                there = discs.flow("pal", program, was, at, a), discs.flow("us", program, level, us_at, b)
                jumps = [[i for i, w in enumerate(code) if w >> 26 in (2, 3)] for code in (a, b)]
                both = alongside(a, b)
                if len(jumps[0]) == len(jumps[1]):
                    both += [pair for pair in zip(*jumps) if pair not in both]  # as many calls: the same, in order
                for i, j in both:
                    note = f"beside the same instructions: {name} +0x{4 * i:X}, NTSC-U's {new} +0x{4 * j:X}"
                    if a[i] >> 26 in (2, 3):
                        calls.setdefault((a[i] & 0x03FFFFFF) << 2, ((b[j] & 0x03FFFFFF) << 2, note))
                    if i in there[0] and j in there[1]:
                        followed.setdefault(there[0][i], (there[1][j], note))
            continue
        changed = discs.patches.get((program, name.removesuffix("__frontbin")), {})
        why = f"the same {len(a or [])} instructions"
        flows: tuple[dict[int, int], dict[int, int]] = ({}, {})
        if a is not None and b is not None and not same_code(a, b, *gps):
            flows = (discs.flow("pal", program, was, at, a), discs.flow("us", program, level, us_at, b))
            if changed and not same_code(a, b, *gps, flows):
                a = at_60_hz(a, changed)
                why += ", PAL's with its 60 Hz numbers (tables/pal60.tsv)"
        if a is None or b is None or not same_code(a, b, *gps, flows):
            out["functions"][name] = {"is": None, "why": f"NTSC-U's {new} has other code (map.tsv: {status})"}
            continue
        out["functions"][name] = {"is": new, "why": why}
        own.append((f"{name} (NTSC-U {new})", a, b))
        for i in sorted(flows[0].keys() & flows[1].keys()):
            pair = (flows[1][i], f"{name} (NTSC-U {new}) +0x{4 * i:X}")
            if followed.setdefault(flows[0][i], pair)[0] != pair[0]:
                raise SystemExit(f"{file}: 0x{flows[0][i]:08X} is 0x{pair[0]:08X} and 0x{followed[flows[0][i]][0]:08X}")
        for i, (x, y) in enumerate(zip(a, b)):
            if x >> 26 in (2, 3):
                calls[(x & 0x03FFFFFF) << 2] = ((y & 0x03FFFFFF) << 2, f"the same call: {name} +0x{4 * i:X}")

    if where is None:
        return out

    for name in sorted(helpers):
        at = re.search(r"[0-9A-F]{8}", name)[0]
        is_at, why = calls.get(int(at, 16), (None, "no call to it in the same code"))
        out.setdefault("run", {})[name] = {"is": is_at and name.replace(at, f"{is_at:08X}"), "why": why}

    program, was, level = where
    front = "__frontbin" if program == "frontbin" else ""
    # func_11B2E8 is func_0011B2E8: paired under its whole name, listed as the C writes it.
    brief = {n: long_name(n) for n in sorted(words(text)) if long_name(n) != n}
    named = words(text) - brief.keys() | set(brief.values())
    # rac3-decomp ends a function's own types with its address (D_00521DE8 *data): no datum is there.
    types = {n for n in named if re.fullmatch(r"D_[0-9A-F]{8}", n) and any(f.removesuffix("__frontbin")[-8:] == n[-8:] for f in functions)}
    if types:
        named -= types
        # The file they are in has the release table's spelling of them (D_PAL_00521DE8).
        out["names"] |= {n: {"is": discs.table["names"].get(n, n), "why": "a type of the matched C's file"} for n in sorted(types)}
    want = {int(datum(n)[0][-8:], 16) for n in named if "func_" not in n}
    gps = [discs.gp("pal", program, was), discs.gp("us", program, level)]
    formed = {address for _, a, _ in own for address in lp.formed(a, gps[0])} | followed.keys()
    # A seed's number is an address when the C names it or the routine forms it: else memory of its own.
    seeds = {n for n in numbers if int(n, 16) in formed | want}
    seeds |= {n for n in numbers if int(n, 16) in MEMORY and f"D_{int(n, 16):08X}" in discs.table["names"]}
    want |= {int(n, 16) for n in seeds}
    seeds |= {n for n in numbers if int(n, 16) in calls}  # a function called, by its address
    found = lp.pair_code(own, *gps, want)
    found |= {address: pair for address, pair in followed.items() if address in want and address not in found}
    left = want - set(found)
    if left and was == level:  # pair() reads one level of both discs
        found |= (lp.pair(discs.source, level, sorted(left), discs.folders["pal"]) if program == "levels"
                  else lp.pair_code(discs.program_codes(program), *gps, left))

    def declared(word: str) -> bool:
        """Whether the C declares the datum itself."""
        spelled = "|".join([word, *(n for n, whole in brief.items() if whole == word)])
        return re.search(rf"\bextern\b[^;]*\b(?:{spelled})\b", strip_comments(text)) is not None

    for word in sorted(named | seeds):
        if word.startswith("fe_"):
            out["names"][word] = front_copy(discs, word, level, calls)
            continue
        if word.startswith("func_"):
            if word + front in functions:
                # One NTSC-U does not run stays in the file under PAL's mark, which nothing calls.
                row = out["functions"][word + front]
                marked = word.replace("func_", "func_PAL_", 1)
                out["names"][word] = {"is": (row["is"] or marked).removesuffix("__frontbin"), "why": row["why"]}
                continue
            new, status, at, caller = called(discs, word, program)
            if at in calls and program != "levels":
                if status is not None and int(new[5:13], 16) != calls[at][0]:
                    raise SystemExit(f"{file}: {word} is {new} in map.tsv, but NTSC-U calls 0x{calls[at][0]:08X}")
                out["names"][word] = {"is": f"func_{calls[at][0]:08X}{caller}", "why": calls[at][1]}
                continue
            if status in (None, "none") and at in calls and word.startswith(f"func_L{level:02d}_"):
                # A level's copy under its own place, not the first one, which is the catalogues' name for it.
                out["names"][word] = {"is": f"func_L{level:02d}_{calls[at][0]:08X}{caller}", "why": calls[at][1]}
                continue
            if at in calls and new == f"func_L{level:02d}_{calls[at][0]:08X}{caller}":
                out["names"][word] = {"is": new, "why": calls[at][1]}
                continue
            if status is None and at in calls and program == "levels":
                # A multiplayer level's call of its own executable, which map.tsv does not have.
                out["names"][word] = {"is": f"func_{calls[at][0]:08X}{caller}", "why": calls[at][1]}
                continue
            here = discs.catalogues["pal"].get(word.removesuffix(caller), (0, {}))[1].get(was)
            if program == "levels" and (here in calls or here in followed):
                # The level's code calls it or forms its address: NTSC-U's is what its code has there. (So where
                # map.tsv has the name in the executable and in the front end, whose copy a level calls; and a
                # level's third empty function is not always the one map.tsv pairs with PAL's third.)
                us_address, where_from = calls[here] if here in calls else followed[here]
                if (level, us_address) in discs.us_at:
                    out["names"][word] = {"is": discs.us_at[level, us_address] + caller, "why": where_from}
                    continue
            good = status == "match" and not carry.absent(new, discs.names)
            out["names"][word] = {"is": new.removesuffix("__frontbin") if good else None, "why": f"map.tsv: {status}"}
            continue
        base, end = datum(word)
        address = int(base[-8:], 16)
        if word.startswith("0x") and address in calls:
            out["names"][word] = {"is": f"0x{calls[address][0]:08X}", "why": calls[address][1]}
            continue
        if word.startswith("0x") and address not in found:
            out.setdefault("constants", []).append(word)  # no code forms it as an address
            continue
        value, why = found.get(address, (None, "no instruction of the same code forms it"))
        if value is not None and word.startswith("D_") and not declared(word):
            out["names"][word] = unit_name(discs, base, end, program, level, value, why)
            continue
        out["names"][word] = {"is": None if value is None else name_of(discs, base, level, value) + end, "why": why}

    for n, whole in brief.items():
        out["names"][n] = out["names"][whole]
        # A datum the PAL file the C goes into declares, which keeps the short name: release_names.json "values"
        # has its address on NTSC-U. A function at the same address: another spelling of it, which hostgen calls
        # with the arguments the C passes, not all those the executable's own takes (sprintf's six).
        new, why = out["names"][whole]["is"], out["names"][whole]["why"]
        if new == whole if whole.startswith("func_") else new and not declared(whole):
            out["names"][n] = {"is": n, "why": why}
    for whole in set(brief.values()) - words(text):
        del out["names"][whole]

    for word, start in within(numbers - named - seeds, {a: us - a for a, (us, _) in found.items()}).items():
        out["names"][word] = {"is": f"0x{found[start][0] + int(word, 16) - start:08X}",
                              "why": f"a check's: 0x{int(word, 16) - start:X} into what is at 0x{start:08X}"}

    return out


def within(numbers: set[str], starts: dict[int, int]) -> dict[str, int]:
    """Number -> the last of STARTS (each with how far NTSC-U moved it) at or below it: a check's seed fills
    a structure whose start alone the routine forms. Less than 0x100 on, or 0x200 when the next one moved as far."""
    out = {}
    for n in sorted(numbers):
        at = int(n, 16)
        last = max((s for s in starts if s <= at), default=None)
        if last is None:
            continue
        after = min((s for s in starts if s > at), default=None)
        if at - last < (0x200 if after is not None and starts[after] == starts[last] else 0x100):
            out[n] = last
    return out


def unit_name(discs: Discs, word: str, end: str, program: str, level: int, value: int, why: str) -> dict:
    """The row of a global the hand C uses and does not declare: the release view's spelling of it, which is what
    the file it goes into declares, when its place is the VALUE the instructions form. END: what follows the
    global's name there (datum), a name of its own in the level's places."""
    new = discs.names.function(word)[0]
    here = f"{word[:-8]}{value:08X}"
    if any(rel.startswith(f"src/{program}/") and own.get(word) == here
           for rel, own in discs.table["units"].items()):
        return {"is": here + end, "why": why}  # the files of this program have its own place for it
    if new.startswith("D_PAL_"):
        return {"is": None, "why": f"names.tsv has no row for {word}, but NTSC-U's code has 0x{value:08X}"}
    placed = discs.table["level_data"].get(str(level), {})
    place = int(placed.get(new + end) or placed.get(new, new[-8:]), 16)
    return {"is": new + end, "why": why} if place == value else {
        "is": None, "why": f"{new + end} is at 0x{place:08X} in release_names.json, but NTSC-U's code has 0x{value:08X} ({why})"}


def name_of(discs: Discs, word: str, level: int, value: int) -> str:
    """NTSC-U's name for the datum at VALUE, PAL's WORD: one with that address in it. PAL's name with the
    release table's place for it (level_data) would do in a function the levels share only."""
    m = re.fullmatch(r"(D_|0x)(L\d\d_)?[0-9A-F]{8}", word)
    new = f"{m[1]}{m[2] or ''}{value:08X}"
    placed = discs.table["level_data"].get(str(level), {})
    if not m[2]:
        if word[0] != "D" or int(placed.get(new, f"{value:X}"), 16) == value:
            return new
        # The level has that name for another global (D_00241418 is 0x00241598 in level 39): the level's own name.
        new = f"D_L{level:02d}_{value:08X}"
    if int(placed.get(word, f"{value:X}"), 16) != value:
        raise SystemExit(f"{word} is 0x{value:08X} in NTSC-U's code, but {placed[word]} in release_names.json")
    # The table has the name for another global: a second name is the number's own.
    return new + "_1" if new in placed else new


def main(argv: list[str] | None = None) -> int:
    """Write hand_pairs.json (with --check, compare it); 1 when a name of a carried file has no pair."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--source", type=Path, default=PORT.parent / "games/rac3/decomp", help="rac3-decomp")
    ap.add_argument("--baserom", type=Path, required=True, help="both discs' programs: PAL's, NTSC-U's in us/")
    ap.add_argument("--check", action="store_true", help="write nothing: fail when the file would change")
    args = ap.parse_args(argv)
    with decomp_view.address_view(args.source.resolve(), "rac3") as source:
        return write(args, Discs(source, args.baserom.resolve()))


def write(args: argparse.Namespace, discs: Discs) -> int:
    """main's work with the discs read: hand_pairs.json."""
    files: dict[str, list[str]] = {}
    lines: dict[str, str] = {}
    overrides: set[str] = set()

    for table in ("hand.tsv", "overrides.tsv", "units.tsv"):
        for _, file, full in carry.hand_rows(PRIMARY / "hand" / table):
            if "{" in file:
                lines[full] = file
            else:
                files.setdefault(file, []).append(full)
                overrides |= {file} if table == "overrides.tsv" else set()

    seeds, helpers, front = seeds_of(), helpers_of(), front_seeds()

    def of(table: dict[str, set[str]], names: list[str]) -> set[str]:
        return set().union(*(table.get(n, set()) for n in names))

    out = {"about": "NTSC-U's place of each routine of rac3-pal's hand C and its address of each name in it, "
                    "read from both discs by port/trespasser/translator/match/rac3_hand_pairs.py; do not edit.",
           "files": {file: pair_file(discs, file, (PRIMARY / "hand" / file).read_text(encoding="utf-8"), names,
                                     of(seeds, names), of(helpers, names), file in overrides) for file, names in sorted(files.items())},
           "lines": {name: pair_file(discs, name, text, [name], of(seeds, [name]), of(helpers, [name]), True)
                     for name, text in sorted(lines.items())},
           "checks": {name: pair_file(discs, name, "", [front.get(name, name)], seeds[name], set(), check=True)
                      for name in sorted(seeds) if seeds[name] and name not in lines
                      and not any(name in names for names in files.values())}}
    for file, numbers in discs.facts.get("hand_numbers", {}).items():
        if file != "about":
            out["files"][file]["names"] |= numbers
    text = json.dumps(out, indent=1) + "\n"
    every = {**out["files"], **out["lines"], **out["checks"]}
    functions = [(n, r) for f in every.values() for n, r in f["functions"].items()]
    missing = [(file, n, r["why"]) for file, f in every.items() for n, r in f["names"].items()
               if r["is"] is None and any(x["is"] for x in f["functions"].values())]

    for name, row in functions:
        if row["is"] is None:
            print(f"{name}: not carried: {row['why']}")
    for file, name, why in missing:
        print(f"{file}: {name} has no pair: {why}")

    for file, f in every.items():
        if f.get("constants"):
            print(f"{file}: taken as plain numbers: {', '.join(f['constants'])}")
    print(f"rac3-ntsc: {sum(1 for _, r in functions if r['is'])} of {len(functions)} hand routines have the same code, "
          f"{sum(len(f['names']) for f in every.values())} names, {len(missing)} not paired")
    if args.check:
        if not OUT.is_file() or OUT.read_text(encoding="utf-8") != text:
            print(f"{OUT.name} is not what the discs give: run rac3_hand_pairs.py", file=sys.stderr)
            return 1
    else:
        OUT.write_text(text, encoding="utf-8", newline="\n")
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
