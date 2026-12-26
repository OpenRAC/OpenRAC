# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The part of the link map that a translation needs, as a text file in git (links.tsv).

A build without a disc reads it; a build with one makes it again and compares. It has every function
with more than one copy. A function with one copy calls what its C names, so it is here only for the
calls whose name stands for several functions. One line for each:

  copies    program:address of each, program x being the executable; a * at the end when a program
            has two copies that reach different things
  calls     what each call reaches, in the code's order: one place when every copy calls its own
            program's copy of that function (or code that is always loaded), else =a,b,c, the
            address for each copy

A line that starts with ~ has functions of one shape: the same instructions, but for numbers and
addresses. The C of one level sometimes calls its function by the name of another level's. A line
that starts with ~~ has functions that no one can tell apart (LinkMap.twins).

The lines are sorted and hold no names and no counts, so two branches merge, and a name that the
decompilation changes changes nothing here.
"""
from __future__ import annotations

from pathlib import Path

from translator.links.linkmap import Family, LinkMap, Place, Site

# Shorter functions look alike by chance.
SMALLEST_SHAPE = 16
GAMES = Path(__file__).resolve().parents[2] / "games"
HEAD = "# The game's links, read from the disc. Written by port/trespasser/translate.py links; do not edit.\n"


def file_of(config: Path) -> Path | None:
    """The facts file of the program whose hostgen.json is CONFIG (port/game/<version>/...), or None
    when its links are not known: then each call is found by the older rules (rac4)."""
    folders = config.resolve().parent.parts
    if "game" not in folders:
        return None
    path = GAMES.joinpath(*folders[len(folders) - folders[::-1].index("game"):], "links.tsv")
    return path if path.is_file() else None


def _place(place: Place) -> str:
    return f"{'x' if place[0] < 0 else place[0]}:{place[1]:06X}"


def _read_place(text: str) -> Place:
    program, _, address = text.partition(":")
    return (-1 if program == "x" else int(program)), int(address, 16)


def own_copies(links: LinkMap, callee: Family, caller: Family) -> tuple[int, ...] | None:
    """What CALLER's copies reach when each calls its own program's only copy of CALLEE. None when a
    program has none, or several."""
    by_program: dict[int, int] = {}
    for program, address in callee.copies:
        if program in by_program:
            by_program[program] = -1
        else:
            by_program[program] = address
    out = tuple(by_program.get(program, -1) for program, _ in caller.copies)
    return None if -1 in out else out


def _call(links: LinkMap, family: Family, targets: tuple[int, ...]) -> str:
    if len(set(targets)) == 1 and targets[0] < links.low:
        return _place((-1, targets[0]))
    found = links.at.get(links.place(family.copies[0][0], targets[0]))
    if found is not None and own_copies(links, found[0], family) == targets:
        return _place(found[0].copies[0])
    return "=" + ",".join(f"{address:06X}" for address in targets)


def _unclear(links: LinkMap, family: Family, target: int, split: set[str], shared: set[int]) -> bool:
    """Whether a call's name may not say what it reaches: a function with several copies in the
    program, or one that shares its name, or its shape (SHARED)."""
    program = family.copies[0][0]
    place = links.place(program, target)
    found = links.at.get(place)
    return found is not None and (found[0].name in split or links.shapes[place] in shared
                                  or sum(p == program for p, _ in found[0].copies) > 1)


def text_of(links: LinkMap, split: set[str]) -> str:
    """The file's text. SPLIT: the functions that share their name in the C with another
    (split_places.tsv), so that the name does not say which one a call reaches."""
    alike: dict[int, list[Place]] = {}
    for family in (family for group in links.families.values() for family in group if family.size > SMALLEST_SHAPE):
        alike.setdefault(links.shapes[family.copies[0]], []).append(family.copies[0])
    alike = {shape: places for shape, places in alike.items() if len(places) > 1}
    lines = []
    for group in links.families.values():
        for family in group:
            if len(family.copies) > 1:
                calls = [_call(links, family, site.targets) for site in family.sites if site.kind != "address"]
                copies = " ".join(map(_place, family.copies)) + ("" if family.alike else " *")
                lines.append((family.copies[0], f"{copies}\t{' '.join(calls)}"))
            elif calls := [f"={site.targets[0]:06X}" for site in family.sites
                           if site.kind != "address" and _unclear(links, family, site.targets[0], split, set(alike))]:
                lines.append((family.copies[0], f"{_place(family.copies[0])}\t{' '.join(calls)}"))
    shapes = sorted("~\t" + " ".join(map(_place, sorted(places))) for places in alike.values())
    twins: dict[int, list[Place]] = {}
    classes = links.twins()
    for family in (family for group in links.families.values() for family in group):
        twins.setdefault(classes[id(family)], []).append(family.copies[0])
    shapes += sorted("~~\t" + " ".join(map(_place, sorted(places))) for places in twins.values() if len(places) > 1)
    return "".join([HEAD, f"low\t{links.low:06X}\n", *(line.rstrip() + "\n" for _, line in sorted(lines)),
                    *(line + "\n" for line in shapes)])


def read(path: Path) -> LinkMap:
    """The link map in a file, its functions without names and its words counted from the calls alone."""
    lines = path.read_text(encoding="utf-8").splitlines()
    low = next((line for line in lines if line.startswith("low\t")), None)
    if low is None:
        raise ValueError(f"{path}: no line says where the levels' programs start (low)")
    out = LinkMap(int(low.partition("\t")[2], 16), complete=False)
    calls: list[tuple[Family, int, str]] = []
    alike: dict[str, list[tuple[int, str]]] = {"~": [], "~~": []}
    for number, line in enumerate(lines, 1):
        if not line or line.startswith(("#", "low\t")):
            continue
        copies, _, called = line.partition("\t")
        if copies in alike:
            alike[copies].append((number, called))
            continue
        try:
            family = Family("", tuple(_read_place(p) for p in copies.removesuffix(" *").split(" ")), 0)
        except ValueError as error:
            raise ValueError(f"{path}:{number}: {error}") from error
        family.alike = not copies.endswith(" *")
        out.families.setdefault(copies.partition(" ")[0], []).append(family)
        for column, place in enumerate(family.copies):
            if place in out.at:
                raise ValueError(f"{path}:{number}: {_place(place)} is in two lines")
            out.at[place] = family, column
        calls += [(family, number, call) for call in called.split(" ") if call]
    for into, lines in ((out.shapes, alike["~"]), (out.twin_places, alike["~~"])):
        for number, places in lines:
            for home in map(_read_place, places.split(" ")):
                into.update(dict.fromkeys(out.at[home][0].copies if home in out.at else (home,), number))
    for family, number, call in calls:
        family.sites.append(Site(len(family.sites), "call", _targets(out, family, call, f"{path}:{number}")))
    return out


def _targets(links: LinkMap, family: Family, call: str, where: str) -> tuple[int, ...]:
    if call.startswith("="):
        targets = tuple(int(address, 16) for address in call[1:].split(","))
        if len(targets) != len(family.copies):
            raise ValueError(f"{where}: {call} has {len(targets)} addresses for {len(family.copies)} copies")
        return targets
    program, address = _read_place(call)
    always_loaded = program < 0 and address < links.low
    # A function with one copy has no line: only copies in its own program can call it.
    if always_loaded or (program, address) not in links.at and {p for p, _ in family.copies} == {program}:
        return (address,) * len(family.copies)
    found = links.at.get((program, address))
    targets = own_copies(links, found[0], family) if found else None
    if targets is None:
        raise ValueError(f"{where}: not every copy's program has one copy of {call}")
    return targets
