#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Checks mp/wide.json (rooms past 8 players, host/mp_wide.c) against the host C.

mp/wide.json names every instruction of the multiplayer executable (PAL) that indexes one of the
game's 8-wide per-player tables, and hostgen writes the C of each through host/mp_wide.c (wide_c.py, with
mp/wide_c.tsv for what it cannot tell by itself). The table ids
are their places in wide.json's "tables", which must be the order of mp_wide.c's WIDE_TABLES; each
site's kind must be one hostgen knows (port/trespasser/translator/mips/asmc.py parse_wide).

This script reads wide.json. The sites come from tracing indexed addresses in the core,
lobby and maps 40 through 53, then reviewing pointer walks and loop bounds by hand.
See port/game/rac3-pal/docs/MP_ROOMS.md, sections 4 and 5 for the tables, matched
functions and instructions for repeating the audit.

    python3 port/game/rac3-pal/mp/wide.py [--check] [--catalogue PATH]

Pass rac3-decomp/config/levels/functions.tsv to check every shared function's
sites at the same relative offsets in all PAL multiplayer overlays.

Exit status 0 when the file agrees with the C, 1 with a message for each disagreement on stderr.
"""
from __future__ import annotations

import argparse
from bisect import bisect_left
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
HOST_C = HERE.parent / "host" / "mp_wide.c"

# A site is its kind and operands, words separated by spaces, and one instruction may carry several
# joined by ";". The number is how many words the site has, the kind included:
#   ea TABLE            a load or store's address, mapped through rac3_mp_wide_address
#   value TABLE rN      the element address the instruction forms into register N, mapped
#   arg TABLE rN        the element address handed to a call in register N, mapped
#   bound               a count of slots (8, or 7 counting down), rac3_mp_wide_bound
#   span                the end pointer of a loop over 8 entries, rac3_mp_wide_span
#   rowoff rSLOT rROW   an offset formed from slot * 4 and row * 32 of a [row][slot] table
#   rowptr rN           a slot's first entry of such a table, walked by rows from there
#   scratch rSLOT       an element of a byte array of 8 on a stack frame, indexed by slot
KINDS = {"ea": 2, "value": 3, "arg": 3, "bound": 1, "span": 1, "rowoff": 3, "rowptr": 2, "scratch": 2}


# The columns of the final results' team records (mp_wide.c team_address), whose addresses its C forms from
# RESULTS itself: their rows of WIDE_TABLES have no base. Name: offset in a record, stride, entries.
TEAM_COLUMNS = {"TEAM_IDS": (0x00, 4, 8), "TEAM_A": (0x20, 4, 8), "TEAM_B": (0x40, 4, 8), "TEAM_C": (0x60, 4, 8),
                "TEAM_STATS": (0x80, 4, 9)}


def storage() -> dict:
    """Where the game keeps each table, as mp_wide.c says it: what port/trespasser/translator/csource/wide_c.py tells the
    table of an address in the C by. "storage": the table's place ("at" an address, or an offset in the
    "settings" object, the program's "mode" struct or "players" array, or in a "program" table of its own),
    its stride and how many entries the game has; "rows": the [row][slot] tables of the sensitivities, where
    they are, a table's bytes and how many; "programs": those places' addresses in each program."""
    text = HOST_C.read_text(encoding="utf-8")
    number = {m[1]: int(m[2], 16) for m in re.finditer(
        r"^#define (\w+) (?:RAC3_MADDR\()?(0x[0-9A-F]+)u\)?$", text, re.M)}

    def value(expression: str) -> int:
        words = re.findall(r"0x[0-9A-Fa-f]+|\b\d+|[A-Z]\w+", expression.replace("RAC3_MADDR", ""))
        return sum(number[w] if w in number else int(w, 0) for w in words)

    where = {"AT": "at", "IN_GS": "settings", "IN_MODE": "mode", "IN_PLAYERS": "players", "IN_PROG": "program"}
    rows, own = {}, []
    for name, kind, base, stride in re.findall(r"^\s*X\((\w+), (\w+), (.+?), (\w+)\) *(?:/\*|\\|$)", text, re.M):
        if kind not in where:
            continue
        own += [name] if kind == "IN_PROG" else []
        offset = 0 if kind == "IN_PROG" else value(base)
        entries = value(re.search(r"^#define EFFECT_POOL_GAME (\w+)$", text, re.M)[1]) if name == "EFFECT_POOL" else 8
        rows[name] = f"{name if kind == 'IN_PROG' else where[kind]} {offset:08X} {int(stride, 0)} {entries}"
    teams = number["RESULTS"] + number["RES_TEAMS"]
    rows |= {name: f"at {teams + at:08X} {stride} {n}" for name, (at, stride, n) in TEAM_COLUMNS.items()}
    programs: dict = {}
    block = text[text.index("wide_program[PROGRAM_LAST"):]
    for level, address in re.findall(r"RAC3_LADDR\((\d+), 0x([0-9A-F]{8})u\)", block):
        programs.setdefault(level, []).append(address)
    return {"settings": f"{number['GS_POINTER']:08X}", "storage": rows,
            "rows": f"{number['SENS_TABLES']:08X} {number['SENS_BANK'] // 3} 3",
            "programs": {level: dict(zip(["players", "mode", *own], found)) for level, found in programs.items()}}


def shared_sites(sites: dict, catalogue: Path) -> list[str]:
    """Compare overlay copies of each function with at least one wide site."""
    addresses = {
        int(level): sorted(int(a, 16) for a in rows)
        for level, rows in sites.items() if level != "core"
    }
    covered = {level: set() for level in addresses}
    out = []
    with catalogue.open(encoding="utf-8") as stream:
        for line in stream:
            if line.startswith("#") or not line.strip():
                continue
            name, _, size, _, _, _, places = line.rstrip().split("\t")
            copies = []
            for entry in places.split(","):
                level, start = entry.split(":")
                level = int(level)
                if level not in addresses:
                    continue
                base = int(start, 16)
                pcs = addresses[level]
                first = bisect_left(pcs, base)
                last = bisect_left(pcs, base + int(size))
                covered[level].update(pcs[first:last])
                rows = sites[str(level)]
                copies.append((level, {a - base: rows[f"{a:08X}"] for a in pcs[first:last]}))

            if len(copies) > 1:
                offsets = set().union(*(row.keys() for _, row in copies))
                for offset in sorted(offsets):
                    if len({row.get(offset) for _, row in copies}) > 1:
                        details = ", ".join(f"{n}={r.get(offset, 'missing')}" for n, r in copies)
                        out.append(f"{name}+0x{offset:X} differs across overlays ({details})")

    for level, pcs in addresses.items():
        for pc in sorted(set(pcs) - covered[level]):
            out.append(f"{level} {pc:08X} outside catalogue functions")
    return out


def problems(catalogue: Path | None = None) -> list[str]:
    """Returns every way wide.json disagrees with mp_wide.c: the order of the tables, a program
    that is neither "core" nor a level, an address that is not 8 hex digits, a site hostgen does not
    know, and a site that names a table the C does not have."""
    out = []

    def unique(items: list) -> dict:
        row = {}
        for key, value in items:
            if key in row:
                out.append(f"duplicate key {key!r}")
            row[key] = value
        return row

    table = json.loads((HERE / "wide.json").read_text(), object_pairs_hook=unique)
    c_tables = re.findall(r"^\s*X\((\w+),", HOST_C.read_text(), re.M)

    # The ids hostgen passes to rac3_mp_wide_address are positions, so the order must match.
    if table["tables"] != c_tables:
        out.append(f"wide.json tables {table['tables']} != mp_wide.c WIDE_TABLES {c_tables}")

    for key, value in storage().items():
        if table.get(key) != value:
            out.append(f"wide.json {key} is not mp_wide.c's (wide.py --storage writes it)")

    names = set(table["tables"])

    if len(names) != len(table["tables"]):
        out.append("duplicate wide table")
    expected = {"core", *(str(n) for n in range(39, 54))}
    if set(table["sites"]) != expected:
        out.append("expected the core and overlays 39 through 53")

    for program, rows in table["sites"].items():
        if not rows:
            out.append(f"empty site list in {program}")

        for address, text in rows.items():
            # Addresses are written as 8 upper-case hex digits, as hostgen parses them.
            if not re.fullmatch(r"[0-9A-F]{7}[048C]", address):
                out.append(f"{program} {address}: not a word-aligned address")

            seen = set()
            for what in text.split(";"):
                words = what.split()

                # A site is a known kind with exactly its operands.
                if not words or words[0] not in KINDS or len(words) != KINDS[words[0]]:
                    out.append(f"{program} {address}: {what!r} is no site")
                    continue

                kind = words[0]
                registers = words[1:]
                if kind in ("ea", "value", "arg"):
                    if words[1] not in names:
                        out.append(f"{program} {address}: no table {words[1]}")
                    registers = words[2:]
                for register in registers:
                    if not re.fullmatch(r"r([1-9]|[12][0-9]|3[01])", register):
                        out.append(f"{program} {address}: bad register {register}")

                # Only arg can map more than one register at a single instruction.
                key = (kind, words[-1] if kind == "arg" else "")
                if key in seen:
                    out.append(f"{program} {address}: duplicate {kind} site")
                seen.add(key)

    if catalogue and not out:
        out.extend(shared_sites(table["sites"], catalogue))
    return out


def main() -> int:
    """Prints each disagreement and returns 1 when there is any; says so when there is none, unless
    --check asks for silence."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="silent on success")
    parser.add_argument("--storage", action="store_true", help="write where mp_wide.c has the tables into wide.json")
    parser.add_argument("--catalogue", type=Path, help="matched config/levels/functions.tsv")
    args = parser.parse_args()
    if args.storage:
        table = json.loads((HERE / "wide.json").read_text())
        sites = {"sites": table.pop("sites")}
        (HERE / "wide.json").write_text(json.dumps({**table, **storage(), **sites}, indent=1) + "\n", newline="\n")
    found = problems(args.catalogue)
    for p in found:
        print(f"wide.py: {p}", file=sys.stderr)
    if not found and not args.check:
        print("wide.py: mp/wide.json agrees with host/mp_wide.c")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
