# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Reads a program's links from its disc and writes or checks its facts file (facts.py)."""
from __future__ import annotations

import difflib
import sys
from pathlib import Path
from typing import TYPE_CHECKING

from translator.links import facts, linkmap
from translator.mips import asmc

if TYPE_CHECKING:
    from translator.catalogue.program import Program

# How many lines of a facts file that is out of date are shown.
SHOWN = 12


def link_map(program: Program, asm: dict, base: Path) -> linkmap.LinkMap | None:
    """The link map of the program's functions from the disc that ASM (hostgen.json "asm") names, or
    None without one. BASE: where its paths start."""
    disc = asmc.retail_source(asm, program, base)
    if disc is None:
        return None
    places: dict[str, list[linkmap.Place]] = {}
    for place, name in program.by_place.items():
        places.setdefault(name, []).append(place)
    functions = {name: (_size(program, name), at) for name, at in places.items()}
    return linkmap.build(functions, disc, int(asm["gp"], 0) if asm.get("gp") else None)


def _size(program: Program, name: str) -> int:
    """The function's size, or that of the one it is a part of (split_places.tsv). 0: not known."""
    return program.sizes.get(name) or program.sizes.get(program.split_parent.get(name, ""), 0)


def shared_names(program: Program) -> set[str]:
    """The functions that share their name in the C with another."""
    return {*program.split_parent, *program.splits, *program.split_parent.values(), *program.split_twin}


def write(program: Program, asm: dict, base: Path, out: Path) -> int:
    """Writes the facts file, and says what the map could not explain."""
    links = link_map(program, asm, base)
    if links is None:
        print("hostgen: error: --links-out needs the disc (--retail-image)", file=sys.stderr)
        return 1
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(facts.text_of(links, shared_names(program)), encoding="utf-8")
    for kind, name, what in links.findings:
        print(f"hostgen: links: {kind}: {name}: {what}", file=sys.stderr)
    print(f"hostgen: links: {sum(map(len, links.families.values()))} functions, {len(links.at)} copies, "
          f"{links.counts['call'] + links.counts['jump']} calls, {len(links.findings)} findings; {out}",
          file=sys.stderr)
    return 0


def out_of_date(program: Program, asm: dict, base: Path, committed: Path) -> list[str]:
    """With a disc: the lines in which the committed facts file is not what the disc says."""
    links = link_map(program, asm, base)
    if links is None or {p for p, _ in facts.read(committed).at} - {p for p, _ in links.at}:
        return []      # no disc, or only some of its programs (an executable without the level dumps)
    now, then = facts.text_of(links, shared_names(program)), committed.read_text(encoding="utf-8")
    changed = [line for line in difflib.unified_diff(then.splitlines(), now.splitlines(), lineterm="", n=0)
               if line[:1] in "+-" and line[:3] not in ("+++", "---")] if now != then else []
    return changed[:SHOWN]
