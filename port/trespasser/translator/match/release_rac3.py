#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Up Your Arsenal's NTSC-U release view of rac3-decomp (release.py's table, for rac3-ntsc).

rac3-decomp holds both discs in one tree (games/rac3/decomp/docs/build/versions.md): its C in src/ is
named by PAL's addresses (`func_0039B470`, `D_001DBC58`), and NTSC-U's own C, where the code
differs, is in src/us/ with names of its own (`func_U_0037D1A8`, `D_U_00227600`, NTSC-U
addresses). Its tables say where every name is on NTSC-U, without building anything:

- config/us/map.tsv: each PAL function, its program, and its NTSC-U name and place; its status
  (`match`: the PAL C is NTSC-U's code; `differs`: NTSC-U's own code is there, its C in src/us/
  when written; `none`: NTSC-U has no such function; `asm`, `near`, `nomatch`);
- release/release.json "pairs" (by hand, with their evidence): functions map.tsv does not pair yet,
  as `match`, or as `differs` where NTSC-U's has C of its own (a map.tsv row with no PAL name);
- release/release.json "twins" (by hand, with their evidence): functions both discs have whose code
  is not one, so that map.tsv pairs nothing; each disc's C is its own, and only the calls are renamed
  ("mp_twins": the multiplayer programs' own);
- config/us/names.tsv: the NTSC-U value of every other name the core programs' C uses (globals,
  their per-caller aliases `D_00142430_0039B470`, short names `D_142430`), one per program, as
  rac3-decomp's NTSC-U build read them from the disc's bytes;
- release/release.json "globals" and "front_globals" (by hand, with their evidence): globals the C
  of a `match` function reads that names.tsv gives no row for in its program, the executable's and
  the front end's;
- release/release.json "level_globals" (by hand, with their evidence; Lnn:NAME): the same for a
  level's globals (config/us/levels/names.tsv). One whose name src/us/levels uses for NTSC-U's
  datum at that address gets its own place's name in src/levels' files ("units"). A pair of levels'
  functions whose C reads one that neither places stops this (check_pairs_data);
- release/release.json "unit_globals" (by hand, with their evidence): the same for the globals of
  one file, by the file: the name alone would place them for the levels' C too, whose $gp slots of
  those numbers are other data;
- release/release.json "unit_functions" (by hand, with their evidence): the function one file's calls
  mean where map.tsv pairs functions of the same code crosswise (four constructors that differ by the
  table they store): by the file, as each one's own C reads its own place's data either way.

From them this writes port/game/rac3-ntsc/release/release_names.json, the release table hostgen reads
("release" and "derived" in hostgen.json; release.py):

- every PAL function name renamed to its NTSC-U name; one NTSC-U does not have gets the `PAL`
  mark (`func_PAL_00123C20`: no address, so nothing reaches it); src/us/'s `func_U_`/`D_U_`
  names lose their mark;
- a PAL definition whose code is not NTSC-U's (status other than `match`) left out ("gone"),
  in its own program's files only ("gone_in": one PAL name can be a function of the executable
  and of the front end): NTSC-U's own C (src/us/) or its assembly takes its place. One rac3-pal's
  hand C stands for on both discs (release.json "hand_over") stays, for that C to replace;
- every plain global renamed to its NTSC-U address; the front end (frontbin, its own program
  over part of the executable) gets its own names per unit where its value differs from the
  executable's ("units");
- the names that state no address of their own (aliases, short names) as values;
- a name the C uses that neither table places (only C the NTSC-U build leaves as assembly
  uses it) gets the `PAL` mark, so what uses it becomes a stub instead of reading PAL's address;
- the levels: src/levels' functions by map.tsv's levels rows, frontbin's names in a level's file
  as frontbin's NTSC-U names (hostgen gives them the level's own copy), a level function with no
  row marked; src/us/levels keeps its own (NTSC-U) function names; each level's globals get the
  values config/us/levels/names.tsv gives ("level_data"), as the level's NTSC-U build links them. In
  the file of a function that is another level's on NTSC-U, the globals named after the file's level
  get that level's names, per unit (data_of_its_level);
- src/us/levels' $gp slots (`D_001D56C0_sda`, the slot's address under the story levels' $gp) get
  the `U` mark (`D_U_001D56C0_sda`) and each level's value from config/gp.tsv: the same name in
  src/levels is PAL's slot, another datum;
- a level tree's spelling of a front-end function (`fe_func_003C2880`, which src/us/levels too
  writes with PAL's frontbin name) as its NTSC-U twin (`fe_func_003BD360`), per unit.

    python3 port/trespasser/translator/match/release_rac3.py --game port/game/rac3-ntsc/hostgen.json \\
        --source games/rac3/decomp
"""
from __future__ import annotations

import argparse
import bisect
import json
import re
import subprocess
import sys
from collections import Counter
from collections.abc import Callable
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from translator.csource import decomp_view  # noqa: E402
from translator.catalogue import release  # noqa: E402
from openrac_common import tables  # noqa: E402
from translator.catalogue.program import UNIT_LEVEL, named_level  # noqa: E402

PROGRAMS = ("boot_elf", "i5bootn", "frontbin")  # the executable's names first; frontbin's per unit
# The multiplayer executable's (I5BOOTN.ELF, with the levels it loads): an address space of its own.
MP_PROGRAMS = ("mp_core",)
FRONT = ("src/frontbin", "src/us/frontbin", "nonmatching/frontbin")
LEVELS = ("src/levels", "nonmatching/levels")
# NTSC-U's own level C: its functions go by NTSC-U's names already (and its globals by PAL's, as the
# level's NTSC-U build links them), except the PAL front-end names some of it uses.
US_LEVELS = "src/us/levels/"
# The resident engine core: the same addresses on both discs (rac3-decomp docs/versions.md).
RESIDENT = 0x1D5680
# The $gp the number of a slot's name (D_001D56C0_sda) is written with, and such a name
# (rac3-decomp tools/gp.py STORY_GP, SDA_NAME; an alias has the caller's number or a letter after it).
STORY_GP = 0x1DC8B0
SLOT = re.compile(r"\bD_([0-9A-F]{8})_sda(?:_\w+)?\b")
# A front-end function in a level's C (rac3-decomp tools/level_tree.py), by PAL's frontbin name; the
# caller's address can follow it (hostgen's level_copy_named).
FRONT_CALL = re.compile(r"\bfe_(func_[0-9A-F]{8})((?:_[0-9A-F]{8})?)\b")
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
PLAIN = re.compile(r"^(func|D)_(?:([A-Z][A-Z0-9]{0,3})_)?([0-9A-F]{8})$")


def read_map(source: Path, programs: tuple[str, ...] = PROGRAMS) -> list[list[str]]:
    """The rows of config/us/map.tsv for the programs this table covers. (The front end's always: a level's
    C calls its copies of the front end's functions by their names there.)"""
    rows = []
    for line in (source / "config/us/map.tsv").read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 7 or cols[1] not in (*programs, "frontbin", "levels"):
            continue
        rows.append(cols)
    return rows


def read_names(source: Path, programs: tuple[str, ...] = PROGRAMS) -> dict[str, dict[str, int]]:
    """NTSC-U's names (config/us/names.tsv): address by name, per program."""
    out: dict[str, dict[str, int]] = {p: {} for p in programs}
    for line in (source / "config/us/names.tsv").read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 3 or cols[0] not in out:
            continue
        out[cols[0]][cols[1]] = int(cols[2], 16)
    return out


def read_level_names(source: Path) -> dict[int, dict[str, int]]:
    """config/us/levels/names.tsv: each level's NTSC-U value of every global its C uses, as
    rac3-decomp's NTSC-U build of that level read it from the disc (tools/us_names.py --levels)."""
    out: dict[int, dict[str, int]] = {}
    path = source / "config/us/levels/names.tsv"
    if not path.is_file():
        return out
    for line in path.read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 3:
            continue
        out.setdefault(int(cols[0]), {})[cols[1]] = int(cols[2], 16)
    return out


def read_level_gps(source: Path) -> dict[int, int]:
    """config/gp.tsv: each NTSC-U level's $gp."""
    out = {}
    path = source / "config/gp.tsv"
    for line in path.read_text(encoding="utf-8").splitlines() if path.is_file() else []:
        cols = line.split("\t")
        if len(cols) >= 3 and cols[0] == "us" and cols[1].startswith("level_"):
            out[int(cols[1].removeprefix("level_"))] = int(cols[2], 16)
    return out


def read_places(path: Path) -> dict[str, set[int]]:
    """A level catalogue's functions: the levels that carry each."""
    out = {}
    for line in path.read_text(encoding="utf-8").splitlines() if path.is_file() else []:
        cols = line.split("\t")
        if not line.startswith("#") and len(cols) >= 7:
            out[cols[0]] = {int(place.partition(":")[0]) for place in cols[6].split(",") if ":" in place}
    return out


def places_by_level(path: Path) -> dict[tuple[int, int], str]:
    """A level catalogue's functions by their place: (level, address) -> the function's name."""
    out = {}
    for line in path.read_text(encoding="utf-8").splitlines() if path.is_file() else []:
        cols = line.split("\t")
        if not line.startswith("#") and len(cols) >= 7:
            for level, _, address in (place.partition(":") for place in cols[6].split(",") if ":" in place):
                out[int(level), int(address, 16)] = cols[0]
    return out


def first_places(path: Path) -> dict[str, str]:
    """A level catalogue's "frontbin" rows: frontbin's name -> the levels' copy's name, after its
    first place (hostgen's place_kinds_as_levels)."""
    out = {}
    for line in path.read_text(encoding="utf-8").splitlines() if path.is_file() else []:
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 7 or cols[1] != "frontbin":
            continue
        level, _, address = cols[6].split(",")[0].partition(":")
        if address:
            out[cols[0]] = f"func_L{int(level):02d}_{int(address, 16):08X}"
    return out


def data_of_its_level(rel: str, text: str, us_of: dict[str, str], places: dict[str, set[int]],
                      values: dict[int, dict[str, int]], gone: set[str]) -> dict[str, str]:
    """In a level file's C, the data named after a level that the function is not in on NTSC-U -> the same data by
    the function's own level and address there. PAL's Aridia C is Veldin's on NTSC-U (func_L01_0037D7D8), whose names say
    D_L18_...: PAL's addresses in a level that has nothing to do with it, so nothing says where Veldin has them but its
    own row of config/us/levels/names.tsv. A name that functions of several levels read keeps it (those NTSC-U leaves
    out, GONE, do not count). One that is PAL's name of another datum, there or in the file's level (which lower.py
    looks in first), gets a "_1": the datum at its number."""
    file_level = release.UNIT_LEVEL.search(rel)
    homes: dict[str, set[int | None]] = {}
    for m in release.DEFINED.finditer(text):
        if m[1] in gone:
            continue
        us = us_of.get(key(m[1]) or "", m[1])
        levels = places.get(us, set())
        own = release.NAME.fullmatch(us)
        home = int(own[3]) if own and own[3] and int(own[3]) in levels else min(levels, default=None)
        body = text[m.end():(text.find("\n}", m.end()) + 1 or len(text) + 1) - 1]
        for word, level in re.findall(r"\b(D_L(\d\d)_[0-9A-F]{8}(?:_\w+)?)\b", body):
            homes.setdefault(word, set()).add(None if int(level) in levels else home)
    out: dict[str, str] = {}
    unlike = set()
    for word, of in sorted(homes.items()):
        name = release.NAME.match(word)[0]
        home = of.pop() if len(of) == 1 else None
        value = values.get(home, {}).get(word) if home is not None else None
        new = f"D_L{home:02}_{value:08X}" if value is not None else name
        if value is not None and any(values.get(level, {}).get(new, value) != value
                                     for level in (home, int(file_level[1]) if file_level else home)):
            new += "_1"
        if out.setdefault(name, new) != new:
            unlike.add(name)
    return {name: new for name, new in out.items() if new != name and name not in unlike}


def check_pairs_data(text: str, pairs: dict[str, str], values: dict[int, dict[str, int]]) -> None:
    """Stops when the C of a level function paired by hand reads a level's datum with no NTSC-U value: config/us/levels/names.tsv
    has rows for map.tsv's `match`es only, and without one the C would read PAL's address."""
    for m in release.DEFINED.finditer(text):
        us = release.NAME.fullmatch(pairs.get(m[1], ""))
        if us is None or us[3] is None:
            continue
        body = text[m.end():(text.find("\n}", m.end()) + 1 or len(text) + 1) - 1]
        words = set(re.findall(r"\bD_L\d\d_[0-9A-F]{8}(?:_\w+)?\b", body)) - set(values.get(int(us[3]), {}))
        if words:
            raise SystemExit(f"release.json pairs: {m[1]} reads {', '.join(sorted(words))}, which nothing places on "
                             f"NTSC-U: a \"level_globals\" row each, L{us[3]}:NAME")


def places_here(path: Path, levels: list[int]) -> dict[str, str]:
    """A level catalogue's functions named after a level that is not one of LEVELS -> their name in a
    program that loads those alone, after the first place there (program.keep_place_levels)."""
    out = {}
    for cols in tables.read_tsv(path):
        level = named_level(cols[0])
        if len(cols) < 7 or level is None or level in levels:
            continue
        places = [(int(place[:2]), int(place[3:], 16)) for place in cols[6].split(",") if ":" in place]
        own = [place for place in places if place[0] in levels]
        if own:
            out[cols[0]] = "func_L{:02d}_{:08X}".format(*min(own))
    return out


def called_here(source: Path, levels: list[int], names: dict[str, str], front: dict[str, str]) -> dict[str, str]:
    """The multiplayer's C can name what it calls by the place in the level it was read in, not by its
    catalogue name (func_L39_00590508 is frontbin's func_0038CE20 there): each such name in LEVELS -> the
    NTSC-U function's, by its first place in them. NAMES, FRONT: the names known so far."""
    first = {}
    for cols in tables.read_tsv(source / "config/us/levels/functions.tsv"):
        own = [(int(p[:2]), int(p[3:], 16)) for p in cols[6].split(",") if ":" in p and int(p[:2]) in levels] if len(cols) > 6 else []
        if own:
            first[cols[0]] = "func_L{:02d}_{:08X}".format(*min(own))
    out = {}
    for cols in tables.read_tsv(source / "config/levels/functions.tsv"):
        if len(cols) < 7:
            continue
        us = (front if cols[1] == "frontbin" else names).get(key(cols[0]) or "")
        # (A name of this program already, places_here, is not in NTSC-U's catalogue under it.)
        new = first.get(us) or (us if us in first.values() else None)
        if new:
            out |= {f"func_L{int(p[:2]):02d}_{int(p[3:], 16):08X}": new for p in cols[6].split(",") if ":" in p and int(p[:2]) in levels}
    return out


def entered_inside(rows: list[list[str]], program: str) -> Callable[[int], int | None]:
    """An address inside a function of PROGRAM both releases have the same code of -> the same place in
    NTSC-U's: the multiplayer's vector routines are called past their first stores (0x0013D528, in
    func_0013D508), and no row of map.tsv has those entries."""
    spans = sorted((int(r[0][-8:], 16), int(r[3], 16), int(r[4])) for r in rows
                   if r[1] == program and r[6] == "match" and re.fullmatch(r"func_[0-9A-F]{8}", r[0]) and r[4].isdigit())
    starts = [s[0] for s in spans]

    def place(address: int) -> int | None:
        i = bisect.bisect_right(starts, address) - 1
        if i < 0 or address >= spans[i][0] + spans[i][2]:
            return None
        return spans[i][1] + address - spans[i][0]
    return place


def shared_slots(values: dict[str, int]) -> dict[str, int]:
    """The $gp slots a level's table has only by the functions that read them (D_001D59B0_sda_005C0100), by the
    name their C has (D_001D59B0_sda), which a static function's C keeps: where all of them agree."""
    found: dict[str, set[int]] = {}
    for name, value in values.items():
        m = re.fullmatch(r"(D_[0-9A-F]{8}_sda)_[0-9A-F]{8}", name)
        if m and m.group(1) not in values:
            found.setdefault(m.group(1), set()).add(value)
    return {name: at.pop() for name, at in found.items() if len(at) == 1}


def key(name: str) -> str | None:
    """A name's core (release.core), or None when it is not a placed name."""
    m = release.NAME.fullmatch(name)
    if not m:
        return None
    return release.core(m.group(1), int(m.group(3)) if m.group(3) else None, int(m.group(4), 16), m.group(2))


def other_executables(rel: str, programs: tuple[str, ...]) -> bool:
    """Whether a file is another executable's C: the multiplayer's has its own address space and release map."""
    others = ("boot_elf", "i5bootn", "frontbin") if programs == MP_PROGRAMS else MP_PROGRAMS
    return rel.startswith(tuple(f"{root}/{program}/" for root in ("src", "src/us", "nonmatching") for program in others))


def units_of(source: Path, roots: list[str], skip: list[str], programs: tuple[str, ...] = PROGRAMS) -> dict[str, str]:
    """Every C file and header hostgen reads -> its program (frontbin, the levels or the executable)."""
    out = {}
    for root in roots:
        for path in sorted((source / root).rglob("*")):
            if path.suffix not in (".c", ".h") or not path.is_file():
                continue
            rel = path.relative_to(source).as_posix()
            if other_executables(rel, programs):
                continue
            if any(rel == s or rel.startswith(s.rstrip("/") + "/") for s in skip):
                continue
            out[rel] = ("frontbin" if rel.startswith(tuple(f + "/" for f in FRONT))
                        else "us_levels" if rel.startswith(US_LEVELS)
                        else "levels" if rel.startswith(tuple(f + "/" for f in LEVELS)) else programs[0])
    return out


def build(source: Path, cfg: dict, pairs: dict[str, str] | None = None,
          hand_globals: dict[str, int] | None = None, front_globals: dict[str, int] | None = None,
          level_globals: dict[str, int] | None = None, unit_globals: dict[str, dict[str, int]] | None = None,
          twins: dict[str, str] | None = None, hand_over: set[str] | None = None,
          programs: tuple[str, ...] = PROGRAMS, mp_twins: dict[str, str] | None = None,
          unit_functions: dict[str, dict[str, str]] | None = None) -> dict:
    """rac3-ntsc's release table: the names, the units' names, the functions gone and the level
    data. PROGRAMS: the main game's, or the multiplayer executable's (MP_PROGRAMS)."""
    multiplayer = programs == MP_PROGRAMS
    evidence: Counter = Counter()
    names: dict[str, str] = {}
    front: dict[str, str] = {}  # frontbin's own, where they differ from the executable's
    gone: list[str] = []
    gone_in: dict[str, list[str]] = {}

    def leave_out(pal: str, program: str) -> None:
        if pal not in gone:
            gone.append(pal)
        # (src/us/levels/ is NTSC-U's own names: a PAL level name there is another function.)
        roots = ("src", "nonmatching") if program == "levels" else ("src", "src/us", "nonmatching")
        gone_in.setdefault(pal, []).extend(f"{root}/{program}/" for root in roots)
    rows = read_map(source, programs)
    # The pairs checked by hand (release/release.json "pairs", each with its evidence; frontbin's
    # with its __frontbin suffix): functions map.tsv does not pair yet, taken as `match`.
    pairs, twins = pairs or {}, twins or {}
    if multiplayer:  # the other executable's functions are none of its
        pairs, twins = ({k: v for k, v in table.items() if k.startswith("func_L") or k.endswith("__frontbin")}
                        for table in (pairs, twins))
        twins |= mp_twins or {}
    def paired(r: list[str]) -> str | None:
        return pairs.get(f"{r[0]}__frontbin" if r[1] == "frontbin" else r[0]) if r[1] in ("boot_elf", "frontbin", "levels") else None
    # One NTSC-U has C of its own for (a row with no PAL name) keeps the pair's names and that C.
    own_c = {(r[1], r[2]) for r in rows if r[0] == "-" and r[5] == "C"}
    rows = [[*r[:2], us, *r[3:6], "differs" if (r[1], us) in own_c else "match", *r[7:]]
            if (us := paired(r)) else r for r in rows]
    for pal, program, us, _place, _size, state, status, *_ in rows:
        k = key(pal)
        if k is None:
            continue
        # (One with its own C on each disc: release/release.json "twins".)
        twin = twins.get(f"{pal}__frontbin" if program == "frontbin" else pal)
        new = us if us != "-" else twin or pal.replace("func_", "func_PAL_", 1)
        # (One the port's hand C stands for stays in PAL's file, which that C goes into: "hand_over".)
        ours = state == "C" and (status == "match" or (f"{pal}__frontbin" if program == "frontbin" else pal) in (hand_over or ()))
        table = front if program == "frontbin" else names
        if k in table:
            # A second row of one name: a near miss beside its twin's row, or another program of
            # the executable (i5bootn); the first is the function's place.
            if table[k] != new:
                evidence["function: a second row of one name (the first kept)"] += 1
            if state == "C" and not ours:
                leave_out(pal, program)
            continue
        table[k] = new
        evidence[f"function: {status}"] += 1
        if state == "C" and not ours:
            leave_out(pal, program)
    # The multiplayer's own level C whose code NTSC-U's catalogue folds with a story level's, and names after
    # it (PAL's func_L39_00501130 is NTSC-U's func_L01_003BAE10): by its first place in the levels this
    # executable loads (func_L39_004BB2B0), as every caller there names it.
    here = places_here(source / "config/us/levels/functions.tsv", cfg["place_levels"]) if multiplayer else {}
    if multiplayer:
        for pal, *_ in rows:
            if named_level(pal) in cfg["place_levels"] and names.get(key(pal)) in here:
                names[key(pal)] = here[names[key(pal)]]
                evidence["function: folded with a story level's, by its first place here"] += 1
    values: dict[str, dict[str, int]] = read_names(source, programs)
    # The executable's globals checked by hand (release/release.json "globals", each with its
    # evidence): names the C of a `match` function reads that names.tsv gives for the front end only
    # or not at all (func_003877A0's D_00225BC0, the clip view), which would otherwise be marked and
    # leave the function a stub.
    for name, value in (hand_globals or {}).items():
        if name not in values[programs[0]]:
            values[programs[0]][name] = value
            evidence["global: placed by hand (release.json)"] += 1
    # The front end's globals checked by hand (release/release.json "front_globals"): names a `match`
    # function of frontbin reads that names.tsv gives for the executable only. frontbin is a program
    # of its own, whose .text starts at 0x0037D100 on NTSC-U (PAL's at 0x00381080, as the
    # executable's), so the executable's address can be frontbin's code: func_003BD030's scene
    # tables (D_0037FBE0, D_0037FCB8) read at the boot program's 0x0037FC70 and 0x0037FD48 gave New
    # Game from frontbin instruction words for its callbacks, and the level never started.
    for name, value in (front_globals or {}).items():
        if not multiplayer and name not in values["frontbin"]:
            values["frontbin"][name] = value
            evidence["global: the front end's, placed by hand (release.json)"] += 1

    data_names: dict[str, str] = {}
    data_front: dict[str, str] = {}
    for program in programs:
        for name, value in values[program].items():
            m = PLAIN.match(name)
            if not m or m.group(1) != "D":
                continue
            new = f"D_{value:08X}"
            k = key(name)
            if program == "frontbin":
                data_front[k] = new
            elif k not in data_names:
                data_names[k] = new
            elif data_names[k] != new:
                evidence["global: two programs of the executable disagree (the first kept)"] += 1
    for k, new in data_names.items():
        if k not in names:
            names[k] = new
            evidence["global: renamed to its NTSC-U address"] += 1
    for k, new in data_front.items():
        if names.get(k) != new:
            front.setdefault(k, new)
            evidence["global: the front end's own address"] += 1
    # src/us/'s own names, with NTSC-U addresses already.
    us_own = set()
    for path in sorted((source / "src/us").rglob("*.c")):
        if other_executables(path.relative_to(source).as_posix(), programs):
            continue
        for m in release.NAME.finditer(path.read_text(errors="replace")):
            if m.group(2) == "U":
                us_own.add(m.group(0))
    for name in sorted(us_own):
        k = key(name)
        if k not in names and name in pairs:  # a level's copy, named by its address there
            names[k] = pairs[name]
            evidence["function: paired by hand (release.json)"] += 1
        elif k not in names:
            names[k] = name.replace("_U_", "_", 1)
            evidence["src/us: its own name, without the mark"] += 1

    # A hand pair map.tsv has no row for (a second entry, func_003D3154): its place, as paired.
    for pal, us in pairs.items():
        k = key(pal.removesuffix("__frontbin"))
        if k is not None and not pal.endswith("__frontbin") and k not in names:
            names[k] = us
            evidence["function: paired by hand (release.json)"] += 1

    # A twin map.tsv has no row for: a level's copy the C names by its own place.
    in_map = {r[0] for r in rows}
    for pal, us in twins.items():
        if pal.removesuffix("__frontbin") not in in_map and key(pal) is not None:
            names[key(pal)] = us
            evidence["function: a twin by its place in a level (release.json)"] += 1

    # The names the C reads, and what it reads that nothing places on NTSC-U.
    roots = sorted(set(cfg.get("sources", ["src"]) + cfg.get("includes", ["include"])) - {"."})
    if cfg.get("candidates"):
        roots += ["nonmatching/boot_elf", "nonmatching/frontbin"]  # the candidates' files
    units = units_of(source, roots, cfg.get("skip", []), programs)
    used: dict[str, set[str]] = {programs[0]: set(), "frontbin": set(), "levels": set(), "us_levels": set()}
    level_values = read_level_names(source)
    clashes: dict[str, str] = {}
    for place, value in (level_globals or {}).items():
        level, _, name = place.removeprefix("L").partition(":")
        mine = level_values.setdefault(int(level), {})
        if name in mine and mine[name] != value:
            clashes[name] = f"{name[:-8]}{value:08X}"
            name = clashes[name]
        if mine.setdefault(name, value) != value:
            raise SystemExit(f"release.json level_globals: {place}: {name} is 0x{mine[name]:08X} in names.tsv")
        evidence["level datum: placed by hand (release.json)"] += 1
    in_levels = {name for names_of in level_values.values() for name in names_of}
    gone_set = set(gone)  # (a name gone in one program only is still placed in the other)
    for rel, program in units.items():
        if not rel.endswith(".c"):
            continue  # a header's declarations are read only where a C file uses them
        for m in release.NAME.finditer((source / rel).read_text(errors="replace")):
            used[program].add(m.group(0))
    # A level's C calls the front end's functions by frontbin's names: the levels carry their own
    # copies (the catalogue's "frontbin" rows, hostgen's place_kinds_as_levels), named in NTSC-U's
    # catalogue after frontbin's NTSC-U twin. func_00382498 is the executable's func_003824B8 and
    # frontbin's func_0037E208, and the level's call means the second.
    pal_places = read_places(source / "config/levels/functions.tsv")
    us_places = read_places(source / "config/us/levels/functions.tsv")
    pal_front = {r[0] for r in rows if r[1] == "frontbin"}
    level_front = {k: v for k, v in front.items() if k.startswith("func_")}
    level_front |= {key(pal): us for pal, us in twins.items() if pal in pal_front}
    pal_first = {v: k for k, v in first_places(source / "config/levels/functions.tsv").items()}
    us_first = first_places(source / "config/us/levels/functions.tsv")
    us_at = {place: here.get(name, name) for place, name in places_by_level(source / "config/us/levels/functions.tsv").items()}
    here_names = called_here(source, cfg["place_levels"], names, level_front) if multiplayer else {}
    entry = entered_inside(rows, programs[0]) if multiplayer else lambda address: None

    def us_level_own(word: str) -> str | None:
        """src/us/levels' name for WORD: its own (an NTSC-U name), or frontbin's NTSC-U name for a
        PAL front-end name no NTSC-U level copy has; None for a global or a marked name. A level
        calls only level copies, so a PAL front-end name whose NTSC-U spelling has no copy in the
        levels is PAL's even where an NTSC-U front-end function has that spelling: func_0038CAD0
        there is PAL's (NTSC-U's func_00388398, the level copy at 01:0040BA90 the disc calls), not
        NTSC-U's func_0038CAD0, which no level has."""
        m = release.NAME.fullmatch(word)
        if m is None or m.group(1) != "func" or m.group(2):
            return None
        if word in pal_front and word not in us_first:
            return level_front.get(key(word))
        # A level function's name that no NTSC-U level function has is PAL's.
        if m.group(3) and word not in us_places and word in pal_places:
            new = names.get(key(word), word)
            return new if new in us_places else word
        return word
    for program, words in used.items():
        mine = front if program == "frontbin" else level_front if program == "levels" else {}
        for word in sorted(words):
            if program == "us_levels" and us_level_own(word) is not None:
                continue
            if word in gone_set and program != "us_levels":
                continue
            k = key(word)
            if k is None or k in mine or k in names:
                continue
            if program in ("levels", "us_levels") and word in in_levels:
                continue  # each level's own value (level_data below)
            m = release.NAME.fullmatch(word)
            if program in ("levels", "us_levels") and m.group(1) == "func" and m.group(3) and not m.group(2):
                # A level function map.tsv has no row for: a level's copy of a frontbin function
                # (named after its first place) takes the NTSC-U copy's name; any other is PAL's
                # alone and is marked, since its PAL name can be another NTSC-U function's
                # (func_L39_004F7690 is PAL's func_L39_004F7890 on NTSC-U).
                twin = front.get(key(pal_first.get(word, "")) or "")
                core = names.get(key(f"func_{m.group(4)}"), "") if multiplayer and word not in here_names else ""
                if word in here_names:
                    names[k] = here_names[word]
                    evidence["level function by a place of its own: NTSC-U's, by its first place here"] += 1
                elif core and "_PAL_" not in core:
                    # The executable's, which a level's C can name as the level's (func_L39_00194AF8). The level stays:
                    # one file can declare both spellings, each with its own types (L39_005C14A0.c).
                    names[k] = core.replace("func_", f"func_L{m.group(3)}_", 1)
                    evidence["the executable's function under a level's name"] += 1
                elif twin in us_first:
                    names[k] = us_first[twin]
                    evidence["level copy of a frontbin function: NTSC-U's copy"] += 1
                else:
                    names[k] = word.replace("_", "_PAL_", 1)
                    evidence["level function with no NTSC-U row (marked)"] += 1
                continue
            if m.group(2) or m.group(3) or (int(m.group(4), 16) < RESIDENT and not multiplayer):
                continue  # a tag or a level of its own, or the resident core: the same on both discs
            if m.group(1) == "func" and (inside := entry(int(m.group(4), 16))) is not None:
                names[k] = f"func_{inside:08X}"
                evidence["function: entered past its start, at the same place"] += 1
                continue
            names[k] = word.replace("_", "_PAL_", 1)
            evidence["no NTSC-U place (marked)"] += 1

    table = release.Release({"names": names})
    unit_names = {}
    # src/us/levels' $gp slots: level -> {name in the release's names: the slot's number}.
    slots: dict[int, dict[str, int]] = {}
    home_slots: set[tuple[int, str]] = set()  # (the level a file is named for, a slot it names)
    front_calls: set[str] = set()  # the front-end functions the levels' C calls by an fe_ name
    kept: set[str] = set()  # the plain globals src/us/levels names at their own number, which PAL's table renames
    for rel, program in units.items():
        if program not in ("frontbin", "levels", "us_levels"):
            continue
        mine = front if program == "frontbin" else level_front
        own = {}
        text = (source / rel).read_text(errors="replace")
        # (The resident core's slots are the same on both discs and keep their names.)
        own_slots = {f"D_{m.group(1)}" for m in SLOT.finditer(text) if int(m.group(1), 16) >= RESIDENT
                     } if program == "us_levels" else set()
        # (src/us/levels' comments name each function's PAL twin: no name the code reads.)
        read = COMMENT.sub("", text) if program == "us_levels" else text
        home = UNIT_LEVEL.search(rel) if program == "us_levels" else None
        home_level = UNIT_LEVEL.search(rel) if program == "levels" and multiplayer else None
        levels_of = (set().union(*(us_places.get(name.replace("_U_", "_", 1), ()) for name in release.DEFINED.findall(text)))
                     if program == "us_levels" else set())
        for word in sorted({m.group(0) for m in release.NAME.finditer(read)}):
            k = key(word)
            if program == "us_levels":
                # A marked name is the place in the file's own level (func_U_003AEEB8 in
                # func_U_L07_003AE498.c), also where the front end has a function there.
                m = release.NAME.fullmatch(word)
                there = us_at.get((int(home.group(1)), int(m.group(4), 16))) if home else None
                if there and m.group(1) == "func" and m.group(2) == "U" and not m.group(3) and word not in pairs:
                    own[word] = there
                elif us_level_own(word) is not None:
                    own[word] = us_level_own(word)
                elif word in own_slots:
                    own[word] = word.replace("_", "_U_", 1)
                elif (re.fullmatch(r"D_[0-9A-F]{8}", word) and names.get(k, word) != word
                      and not any(word in level_values.get(level, ()) for level in levels_of)):
                    # The number is NTSC-U's address, whatever PAL has there: the multiplayer's D_001A5990 was
                    # read as PAL's, 0x180 further, and D_001A5F78, which PAL's C does not name, was marked.
                    own[word] = word
                    kept.add(word)
                    evidence["src/us/levels: a global at its own number"] += 1
            elif k in mine:
                own[word] = mine[k]
            elif program == "levels" and word in clashes:
                own[word] = clashes[word]
            elif (program == "levels" and home_level and (m := PLAIN.match(word)) and m.group(1) == "func" and "_PAL_" in names.get(k, "")
                  and (there := here_names.get(f"func_L{home_level.group(1)}_{m.group(3)}"))):
                # A level's function by its address alone (func_004F7410), which hostgen reads as the file's level's.
                own[word] = there
                evidence["level function by its address alone: NTSC-U's"] += 1
        for m in release.SHORT.finditer(text) if program == "levels" and multiplayer else ():
            # The executable's functions by six digits (func_195008): as short, for the types the file gives it.
            new = names.get(key(f"func_00{m.group(2)}"), "")
            if m.group(1) is None and PLAIN.match(new) and "_PAL_" not in new and new[-6:] != m.group(2):
                own[m.group(0)] = f"func_{new[-6:]}"
        for m in FRONT_CALL.finditer(text) if program in ("levels", "us_levels") else ():
            # (Or a level's function by its own place, fe_func_00443948: "twins".)
            twin = level_front.get(key(m.group(1))) or twins.get(m.group(1))
            if twin is not None:
                own[m.group(0)] = f"fe_{twin}{m.group(2)}"
                front_calls.add(m.group(1))
        if program == "us_levels":
            for m in SLOT.finditer(text):
                name = m.group(0)
                name = name.replace("_", "_U_", 1) if f"D_{m.group(1)}" in own_slots else name
                for level in levels_of:
                    slots.setdefault(level, {})[name] = int(m.group(1), 16)
                if home:
                    home_slots.add((int(home.group(1)), name))
        if program == "levels":
            check_pairs_data(text, pairs, level_values)
            moved = data_of_its_level(rel, text, names, us_places, level_values, gone_set)
            own.update({name: new for name, new in moved.items() if name not in clashes})
            evidence["level datum: by the level NTSC-U has the function in"] += len(moved)
        if own:
            unit_names[rel] = own
    for rel, own in (unit_globals or {}).items():
        unit_names.setdefault(rel, {}).update({name: f"D_{value:08X}" for name, value in own.items()})
        evidence["global: one file's, placed by hand (release.json)"] += len(own)
    for rel, own in (unit_functions or {}).items():
        text = (source / rel).read_text(errors="replace") if (source / rel).is_file() else ""
        if stale := [name for name in own if not re.search(rf"(?<!\w){name}(?![0-9A-Za-z])", text)]:
            raise SystemExit(f"release.json unit_functions: {rel} does not name {', '.join(stale)}")
        unit_names.setdefault(rel, {}).update({name: here.get(us, us) for name, us in own.items()})
        evidence["function: one file's calls, by hand (release.json)"] += len(own)
    table.units = unit_names
    evidence["front-end function a level calls by its fe_ name"] += len(front_calls)

    # Names with no address of their own (aliases, short names): their values, in the release's names.
    derived: dict[str, str] = {}
    for program in programs:
        unit = next((u for u, p in units.items() if p == ("frontbin" if program == "frontbin" else programs[0])), None)
        for name, value in values[program].items():
            if PLAIN.match(name):
                continue
            renamed = table.text(name, unit if program == "frontbin" else None)
            text = f"0x{value:08X}"
            if renamed in derived and derived[renamed] != text:
                if program == "frontbin":
                    evidence["value: the executable's kept over the front end's"] += 1
                    continue
            derived[renamed] = text
            evidence["value: a name with no address of its own"] += 1
    # Each level's globals where NTSC-U's value is not the one the name states (the C's names are
    # PAL's places), as release.py writes a Going Commando release's: lower.py reads a level
    # function's datum there (level_data), in the release's names.
    level_data: dict[str, dict[str, str]] = {}
    level_gps = read_level_gps(source)
    for level, vals in sorted(level_values.items()):
        if level not in cfg.get("place_levels", [level]):
            continue
        vals |= shared_slots(vals) if multiplayer else {}
        moved = {}
        for name, number in slots.get(level, {}).items() if level in level_gps else ():
            if name not in vals and (number >= RESIDENT or level_gps[level] != STORY_GP):
                # In a file's own level the build's value wins: the file wrote PAL's name where that
                # is another slot (level 16's D_001D9388_sda is 0x001D9508).
                built = vals.get(name.replace("_U_", "_", 1)) if (level, name) in home_slots else None
                moved[name] = f"0x{level_gps[level] + number - STORY_GP if built is None else built:08X}"
                evidence["level datum: a $gp slot of src/us/levels"] += 1
        for name, value in vals.items():
            renamed = table.text(name)
            m = release.NAME.fullmatch(renamed)
            if m is not None and m.group(1) != "D":
                continue
            if m is None or int(m.group(4), 16) != value:
                moved[renamed] = f"0x{value:08X}"
                if m is None and renamed != name and name[:10] in kept:  # an alias of a global kept at its number
                    moved.setdefault(name, f"0x{value:08X}")
        if moved:
            level_data[str(level)] = dict(sorted(moved.items()))
            evidence["level datum: NTSC-U's own value"] += len(moved)
    return {"names": names, "units": unit_names, "gone": sorted(gone), "level_data": level_data,
            "gone_in": {k: sorted(set(v)) for k, v in sorted(gone_in.items())}, "values": derived,
            "evidence": dict(sorted(evidence.items()))}


def main(argv: list[str] | None = None) -> int:
    """Build rac3-ntsc's release table and write it."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--game", type=Path, required=True, help="port/game/rac3-ntsc/hostgen.json")
    ap.add_argument("--source", type=Path, required=True, help="rac3-decomp (games/rac3/decomp)")
    args = ap.parse_args(argv)
    cfg = json.loads(args.game.read_text())
    source = args.source.resolve()
    # (The multiplayer executable's folder is the game's mp/, its table beside its hostgen.json.)
    multiplayer = bool(cfg.get("prefix"))
    hand = (args.game.parent.parent if multiplayer else args.game.parent) / "release/release.json"
    pairs = {}
    if hand.is_file():
        pairs = {k: v["is"].removesuffix("__frontbin") for k, v in json.loads(hand.read_text()).get("pairs", {}).items()
                 if isinstance(v, dict)}
    hand_globals, front_globals, level_globals, unit_globals, twins, mp_twins, hand_over = {}, {}, {}, {}, {}, {}, set()
    unit_functions = {}
    if hand.is_file():
        facts = json.loads(hand.read_text())
        hand_globals = {k: int(v["is"], 16) for k, v in facts.get("globals", {}).items() if isinstance(v, dict)}
        front_globals = {k: int(v["is"], 16) for k, v in facts.get("front_globals", {}).items()
                         if isinstance(v, dict)}
        level_globals = {k: int(v["is"], 16) for k, v in facts.get("level_globals", {}).items()
                         if isinstance(v, dict)}
        twins = {k: v["is"] for k, v in facts.get("twins", {}).items() if isinstance(v, dict)}
        unit_globals = {file: {name: int(value, 16) for name, value in v["are"].items()}
                        for file, v in facts.get("unit_globals", {}).items() if isinstance(v, dict)}
        unit_functions = {file: v["are"] for file, v in facts.get("unit_functions", {}).items() if isinstance(v, dict)}
        hand_over = {k for k in facts.get("hand_over", {}) if k != "about"}
        mp_twins = {k: v["is"] for k, v in facts.get("mp_twins", {}).items() if isinstance(v, dict)}
    if multiplayer:  # what is by hand for the main game's executable, and PAL's hand C, which it does not read
        hand_globals = {k: int(v["is"], 16) for k, v in facts.get("mp_globals", {}).items() if isinstance(v, dict)}
        front_globals, hand_over = {}, set()
    with decomp_view.address_view(source, "rac3") as view:
        parts = build(view, cfg, pairs, hand_globals, front_globals, level_globals, unit_globals, twins, hand_over,
                      MP_PROGRAMS if multiplayer else PROGRAMS, mp_twins, unit_functions)
    try:
        commit = subprocess.run(["git", "rev-parse", "HEAD"], cwd=source, capture_output=True, text=True,
                                timeout=15).stdout.strip() or None
    except (OSError, subprocess.TimeoutExpired):
        commit = None
    out = {
        "about": "The NTSC-U view of rac3-decomp: each PAL address name and NTSC-U's name for it, the PAL "
                 "definitions NTSC-U has other code for, and the values of the names with no address of "
                 "their own. Written by port/trespasser/translator/match/release_rac3.py from config/us/map.tsv and "
                 "config/us/names.tsv; do not edit.",
        "source": {"commit": commit, "version": "us", "table": "config/us/map.tsv, config/us/names.tsv"},
        **{k: parts[k] for k in ("evidence", "names", "units", "gone", "gone_in", "values", "level_data")},
    }
    path = args.game.parent / cfg["release"]["table"]
    path.write_text(json.dumps(out, indent=1, sort_keys=False) + "\n")
    print(f"{path}: {len(parts['names'])} names, {len(parts['units'])} units, {len(parts['gone'])} gone, "
          f"{len(parts['values'])} values")
    for k, v in parts["evidence"].items():
        print(f"  {v:6d}  {k}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
