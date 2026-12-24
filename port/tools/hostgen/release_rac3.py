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
- release/release.json "pairs" (by hand, with their evidence): functions map.tsv does not pair yet;
- release/release.json "twins" (by hand, with their evidence): functions both discs have whose code
  is not one, so that map.tsv pairs nothing; each disc's C is its own, and only the calls are renamed;
- config/us/names.tsv: the NTSC-U value of every other name the core programs' C uses (globals,
  their per-caller aliases `D_00142430_0039B470`, short names `D_142430`), one per program, as
  rac3-decomp's NTSC-U build read them from the disc's bytes;
- release/release.json "globals" and "front_globals" (by hand, with their evidence): globals the C
  of a `match` function reads that names.tsv gives no row for in its program, the executable's and
  the front end's.

From them this writes port/game/rac3-ntsc/release/release_names.json, the release table hostgen reads
("release" and "derived" in hostgen.json; release.py):

- every PAL function name renamed to its NTSC-U name; one NTSC-U does not have gets the `PAL`
  mark (`func_PAL_00123C20`: no address, so nothing reaches it); src/us/'s `func_U_`/`D_U_`
  names lose their mark;
- a PAL definition whose code is not NTSC-U's (status other than `match`) left out ("gone"),
  in its own program's files only ("gone_in": one PAL name can be a function of the executable
  and of the front end): NTSC-U's own C (src/us/) or its assembly takes its place;
- every plain global renamed to its NTSC-U address; the front end (frontbin, its own program
  over part of the executable) gets its own names per unit where its value differs from the
  executable's ("units");
- the names that state no address of their own (aliases, short names) as values;
- a name the C uses that neither table places (only C the NTSC-U build leaves as assembly
  uses it) gets the `PAL` mark, so what uses it becomes a stub instead of reading PAL's address;
- the levels: src/levels' functions by map.tsv's levels rows, frontbin's names in a level's file
  as frontbin's NTSC-U names (hostgen gives them the level's own copy), a level function with no
  row marked; src/us/levels keeps its own (NTSC-U) function names; each level's globals get the
  values config/us/levels/names.tsv gives ("level_data"), as the level's NTSC-U build links them;
- src/us/levels' $gp slots (`D_001D56C0_sda`, the slot's address under the story levels' $gp) get
  the `U` mark (`D_U_001D56C0_sda`) and each level's value from config/gp.tsv: the same name in
  src/levels is PAL's slot, another datum;
- a level tree's spelling of a front-end function (`fe_func_003C2880`, which src/us/levels too
  writes with PAL's frontbin name) as its NTSC-U twin (`fe_func_003BD360`), per unit.

    python3 port/tools/hostgen/release_rac3.py --game port/game/rac3-ntsc/hostgen.json \\
        --source games/rac3/decomp
"""
from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import decomp_view  # noqa: E402
import release  # noqa: E402

PROGRAMS = ("boot_elf", "i5bootn", "frontbin")  # the executable's names first; frontbin's per unit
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


def read_map(source: Path) -> list[list[str]]:
    """The rows of config/us/map.tsv for the programs this table covers."""
    rows = []
    for line in (source / "config/us/map.tsv").read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 7 or cols[1] not in (*PROGRAMS, "levels"):
            continue
        rows.append(cols)
    return rows


def read_names(source: Path) -> dict[str, dict[str, int]]:
    """NTSC-U's names (config/us/names.tsv): address by name, per program."""
    out: dict[str, dict[str, int]] = {p: {} for p in PROGRAMS}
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


def key(name: str) -> str | None:
    """A name's core (release.core), or None when it is not a placed name."""
    m = release.NAME.fullmatch(name)
    if not m:
        return None
    return release.core(m.group(1), int(m.group(3)) if m.group(3) else None, int(m.group(4), 16), m.group(2))


def units_of(source: Path, roots: list[str], skip: list[str]) -> dict[str, str]:
    """Every C file and header hostgen reads -> its program (frontbin or the executable)."""
    out = {}
    for root in roots:
        for path in sorted((source / root).rglob("*")):
            if path.suffix not in (".c", ".h") or not path.is_file():
                continue
            rel = path.relative_to(source).as_posix()
            # The multiplayer executable has its own address space and release map.
            if rel.startswith(("src/mp_core/", "src/us/mp_core/", "nonmatching/mp_core/")):
                continue
            if any(rel == s or rel.startswith(s.rstrip("/") + "/") for s in skip):
                continue
            out[rel] = ("frontbin" if rel.startswith(tuple(f + "/" for f in FRONT))
                        else "us_levels" if rel.startswith(US_LEVELS)
                        else "levels" if rel.startswith(tuple(f + "/" for f in LEVELS)) else "boot_elf")
    return out


def build(source: Path, cfg: dict, pairs: dict[str, str] | None = None,
          hand_globals: dict[str, int] | None = None, front_globals: dict[str, int] | None = None,
          twins: dict[str, str] | None = None) -> dict:
    """rac3-ntsc's release table: the names, the units' names, the functions gone and the level
    data."""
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
    rows = read_map(source)
    # The pairs checked by hand (release/release.json "pairs", each with its evidence; frontbin's
    # with its __frontbin suffix): functions map.tsv does not pair yet, taken as `match`.
    pairs, twins = pairs or {}, twins or {}
    def paired(r: list[str]) -> str | None:
        return pairs.get(f"{r[0]}__frontbin" if r[1] == "frontbin" else r[0]) if r[1] in ("boot_elf", "frontbin", "levels") else None
    rows = [[*r[:2], paired(r), *r[3:6], "match", *r[7:]] if paired(r) else r for r in rows]
    for pal, program, us, _place, _size, state, status, *_ in rows:
        k = key(pal)
        if k is None:
            continue
        # (One with its own C on each disc: release/release.json "twins".)
        twin = twins.get(f"{pal}__frontbin" if program == "frontbin" else pal)
        new = us if us != "-" else twin or pal.replace("func_", "func_PAL_", 1)
        table = front if program == "frontbin" else names
        if k in table:
            # A second row of one name: a near miss beside its twin's row, or another program of
            # the executable (i5bootn); the first is the function's place.
            if table[k] != new:
                evidence["function: a second row of one name (the first kept)"] += 1
            if state == "C" and status != "match":
                leave_out(pal, program)
            continue
        table[k] = new
        evidence[f"function: {status}"] += 1
        if state == "C" and status != "match":
            leave_out(pal, program)
    values: dict[str, dict[str, int]] = read_names(source)
    # The executable's globals checked by hand (release/release.json "globals", each with its
    # evidence): names the C of a `match` function reads that names.tsv gives for the front end only
    # or not at all (func_003877A0's D_00225BC0, the clip view), which would otherwise be marked and
    # leave the function a stub.
    for name, value in (hand_globals or {}).items():
        if name not in values["boot_elf"]:
            values["boot_elf"][name] = value
            evidence["global: placed by hand (release.json)"] += 1
    # The front end's globals checked by hand (release/release.json "front_globals"): names a `match`
    # function of frontbin reads that names.tsv gives for the executable only. frontbin is a program
    # of its own, whose .text starts at 0x0037D100 on NTSC-U (PAL's at 0x00381080, as the
    # executable's), so the executable's address can be frontbin's code: func_003BD030's scene
    # tables (D_0037FBE0, D_0037FCB8) read at the boot program's 0x0037FC70 and 0x0037FD48 gave New
    # Game from frontbin instruction words for its callbacks, and the level never started.
    for name, value in (front_globals or {}).items():
        if name not in values["frontbin"]:
            values["frontbin"][name] = value
            evidence["global: the front end's, placed by hand (release.json)"] += 1

    def plain_value(program: str, name: str) -> int | None:
        return values[program].get(name)

    data_names: dict[str, str] = {}
    data_front: dict[str, str] = {}
    for program in PROGRAMS:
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
        if path.is_relative_to(source / "src/us/mp_core"):
            continue
        for m in release.NAME.finditer(path.read_text(errors="replace")):
            if m.group(2) == "U":
                us_own.add(m.group(0))
    for name in sorted(us_own):
        k = key(name)
        if k not in names:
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
    units = units_of(source, roots, cfg.get("skip", []))
    used: dict[str, set[str]] = {"boot_elf": set(), "frontbin": set(), "levels": set(), "us_levels": set()}
    level_values = read_level_names(source)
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
                if twin in us_first:
                    names[k] = us_first[twin]
                    evidence["level copy of a frontbin function: NTSC-U's copy"] += 1
                else:
                    names[k] = word.replace("_", "_PAL_", 1)
                    evidence["level function with no NTSC-U row (marked)"] += 1
                continue
            if m.group(2) or m.group(3) or int(m.group(4), 16) < RESIDENT:
                continue  # a tag or a level of its own, or the resident core: the same on both discs
            names[k] = word.replace("_", "_PAL_", 1)
            evidence["no NTSC-U place (marked)"] += 1

    table = release.Release({"names": names})
    unit_names = {}
    # src/us/levels' $gp slots: level -> {name in the release's names: the slot's number}.
    slots: dict[int, dict[str, int]] = {}
    front_calls: set[str] = set()  # the front-end functions the levels' C calls by an fe_ name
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
        for word in sorted({m.group(0) for m in release.NAME.finditer(read)}):
            k = key(word)
            if program == "us_levels":
                if us_level_own(word) is not None:
                    own[word] = us_level_own(word)
                elif word in own_slots:
                    own[word] = word.replace("_", "_U_", 1)
            elif k in mine:
                own[word] = mine[k]
        for m in FRONT_CALL.finditer(text) if program in ("levels", "us_levels") else ():
            twin = level_front.get(key(m.group(1)))
            if twin is not None:
                own[m.group(0)] = f"fe_{twin}{m.group(2)}"
                front_calls.add(m.group(1))
        if program == "us_levels":
            levels_of = set().union(*(us_places.get(name.replace("_U_", "_", 1), ()) for name in release.DEFINED.findall(text)))
            for m in SLOT.finditer(text):
                name = m.group(0)
                name = name.replace("_", "_U_", 1) if f"D_{m.group(1)}" in own_slots else name
                for level in levels_of:
                    slots.setdefault(level, {})[name] = int(m.group(1), 16)
        if own:
            unit_names[rel] = own
    table.units = unit_names
    evidence["front-end function a level calls by its fe_ name"] += len(front_calls)

    # Names with no address of their own (aliases, short names): their values, in the release's names.
    derived: dict[str, str] = {}
    for program in PROGRAMS:
        unit = next((u for u, p in units.items() if p == ("frontbin" if program == "frontbin" else "boot_elf")), None)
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
        moved = {}
        for name, number in slots.get(level, {}).items() if level in level_gps else ():
            if name not in vals and (number >= RESIDENT or level_gps[level] != STORY_GP):
                moved[name] = f"0x{level_gps[level] + number - STORY_GP:08X}"
                evidence["level datum: a $gp slot of src/us/levels"] += 1
        for name, value in vals.items():
            renamed = table.text(name)
            m = release.NAME.fullmatch(renamed)
            if m is not None and m.group(1) != "D":
                continue
            if m is None or int(m.group(4), 16) != value:
                moved[renamed] = f"0x{value:08X}"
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
    hand = args.game.parent / "release/release.json"
    pairs = {}
    if hand.is_file():
        pairs = {k: v["is"].removesuffix("__frontbin") for k, v in json.loads(hand.read_text()).get("pairs", {}).items()
                 if isinstance(v, dict)}
    hand_globals, front_globals, twins = {}, {}, {}
    if hand.is_file():
        facts = json.loads(hand.read_text())
        hand_globals = {k: int(v["is"], 16) for k, v in facts.get("globals", {}).items() if isinstance(v, dict)}
        front_globals = {k: int(v["is"], 16) for k, v in facts.get("front_globals", {}).items()
                         if isinstance(v, dict)}
        twins = {k: v["is"] for k, v in facts.get("twins", {}).items() if isinstance(v, dict)}
    with decomp_view.address_view(source, "rac3") as view:
        parts = build(view, cfg, pairs, hand_globals, front_globals, twins)
    try:
        commit = subprocess.run(["git", "rev-parse", "HEAD"], cwd=source, capture_output=True, text=True,
                                timeout=15).stdout.strip() or None
    except (OSError, subprocess.TimeoutExpired):
        commit = None
    out = {
        "about": "The NTSC-U view of rac3-decomp: each PAL address name and NTSC-U's name for it, the PAL "
                 "definitions NTSC-U has other code for, and the values of the names with no address of "
                 "their own. Written by port/tools/hostgen/release_rac3.py from config/us/map.tsv and "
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
