# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The link map: what each call and each address of the game's code reaches, in every program.

A disc has several programs: the executable, and one for each level. A function is in many of them, and
each copy has its own calls and addresses. The copies are equal but for those, so the instruction
at one offset is one site, and what it reaches in each copy is its link. Nothing is guessed: a word
that differs between the copies and is no part of a link is a finding.

A place is (program, address), program -1 being the executable. A name is only how a place is written.
"""
from __future__ import annotations

import bisect
import struct
import zlib
from collections import Counter
from dataclasses import dataclass, field

from translator.disc import flow
from translator.disc.retail import Part, Retail

Place = tuple[int, int]
# How many calls deep two functions are compared (LinkMap.twins).
TWIN_ROUNDS = 6


@dataclass(slots=True)
class Site:
    """One instruction that reaches something, in every copy of its function."""
    word: int                          # its offset in the function, in instructions
    kind: str                          # "call", "jump" (out of the function), or "address"
    targets: tuple[int, ...]           # what it reaches: an address for each copy


@dataclass(slots=True)
class Family:
    """A function and its copies."""
    name: str
    copies: tuple[Place, ...]
    size: int
    sites: list[Site] = field(default_factory=list)
    code: int = 0                      # its instructions, but for what the sites reach, as a hash
    alike: bool = True                 # no program has two copies of it that reach different things


@dataclass
class LinkMap:
    """The functions of a program and its levels, and what each place is."""
    low: int                                                  # below it the executable's code is always loaded
    complete: bool = True                                     # read from a disc: every function has its sites
    families: dict[str, list[Family]] = field(default_factory=dict)
    at: dict[Place, tuple[Family, int]] = field(default_factory=dict)    # a copy's place -> its column
    shapes: dict[Place, int] = field(default_factory=dict)    # a copy's place -> its instructions without
    #                                                           numbers, as a hash (bind_call's last way)
    twin_places: dict[Place, int] = field(default_factory=dict)   # from a facts file: twins(), for each place
    findings: list[tuple[str, str, str]] = field(default_factory=list)   # (kind, function, what)
    counts: Counter = field(default_factory=Counter)

    def place(self, program: int, address: int) -> Place:
        """The place ADDRESS is while PROGRAM is loaded."""
        return (program if address >= self.low else -1), address

    def twins(self) -> dict[int, int]:
        """The functions no one can tell apart: id(family) -> its class. They have the same
        instructions and numbers, their calls reach such functions too, and their addresses under
        `low` are the same. The decompilation names a few functions apart that are the same code (the
        executable's and the levels' copy of one, or small ones in one program)."""
        every = [family for group in self.families.values() for family in group]
        classes = {id(f): hash((f.size, f.code, tuple(s.targets[0] if s.targets[0] < self.low else 0
                                                     for s in f.sites if s.kind == "address"))) for f in every}
        for _ in range(TWIN_ROUNDS):
            classes = {id(f): hash((classes[id(f)], *(self._class_at(f, s, classes) for s in f.sites
                                                      if s.kind != "address"))) for f in every}
        return classes

    def _class_at(self, family: Family, site: Site, classes: dict[int, int]) -> int:
        found = self.at.get(self.place(family.copies[0][0], site.targets[0]))
        return classes[id(found[0])] if found else 0


class _Code:
    """The code of the disc's programs, as words."""

    def __init__(self, retail: Retail):
        self.retail = retail
        self.parts = {home: retail.code_parts(home) for home in (-1, *retail.levels)}
        self.programs: dict[int, list[Part]] = {}

    def body(self, place: Place, size: int) -> tuple[int, ...] | None:
        """A copy's instructions, with the delay slot of a last jr $ra that the catalogue leaves out."""
        home, base = place
        part = next((p for p in self.parts.get(home, ()) if p.holds(base, max(size, 4))), None)
        if part is None or size <= 0 or (base | size) & 3:
            return None
        if part.word(base + size - 4) == flow.JR_RA and part.holds(base, size + 4):
            size += 4
        return struct.unpack_from(f"<{size // 4}I", part.data, base - part.base)

    def word(self, home: int, address: int) -> int | None:
        """A word of game memory with program HOME loaded."""
        if home not in self.programs:
            self.programs[home] = self.retail.program(home)
        return next((p.word(address) for p in self.programs[home] if p.holds(address)), None)

    def called(self) -> dict[int, set[int]]:
        """The functions that every program's own code calls with a jal, by program."""
        out: dict[int, set[int]] = {home: set() for home in self.parts}
        for home, parts in self.parts.items():
            for part in parts:
                for word in set(struct.unpack_from(f"<{len(part.data) // 4}I", part.data)):
                    if word >> 26 == 3:
                        to = flow.jump_target(word, part.base)
                        out[home if to >= self.retail.low else -1].add(to)
        return out

    def size_to(self, place: Place, ends: list[int]) -> int:
        """A copy's size when no table gives it: up to the next of ENDS (sorted) or its part's end,
        without the padding."""
        home, base = place
        part = next((p for p in self.parts.get(home, ()) if p.holds(base)), None)
        if part is None:
            return 0
        after = bisect.bisect_right(ends, base)
        end = min(ends[after] if after < len(ends) else part.base + len(part.data), part.base + len(part.data))
        # A return's delay slot is often a nop and belongs to the function.
        while end - base > 8 and part.word(end - 4) == 0 and part.word(end - 8) != flow.JR_RA:
            end -= 4
        return end - base


def build(functions: dict[str, tuple[int, list[Place]]], retail: Retail, gp: int | None) -> LinkMap:
    """The link map of these functions (name -> its size, 0 when unknown, and places). GP: what $gp
    holds."""
    out = LinkMap(retail.low)
    code = _Code(retail)
    starts = code.called()
    for _, places in functions.values():
        for home, address in places:
            starts.setdefault(home, set()).add(address)
    ends = {home: sorted(addresses) for home, addresses in starts.items()}
    for name, (size, places) in sorted(functions.items()):
        size = size or min((n for p in places if (n := code.size_to(p, ends.get(p[0], [])))), default=0)
        alike: dict[tuple[int, ...], list[tuple[Place, tuple[int, ...]]]] = {}
        for place in sorted(set(places)):
            words = code.body(place, size)
            if words is None:
                out.findings.append(("no code", name, f"{place[0]}:{place[1]:08X} has no {size} bytes of code"))
                continue
            alike.setdefault(tuple(map(flow.masked, words)), []).append((place, words))
        if len(alike) > 1:
            out.findings.append(("copies differ", name, " / ".join(
                ", ".join(f"{home}:{address:08X}" for (home, address), _ in group) for group in alike.values())))
        for group in alike.values():
            family = Family(name, tuple(place for place, _ in group), 4 * len(group[0][1]))
            out.families.setdefault(name, []).append(family)
            _read_sites(out, family, [words for _, words in group], code, gp)
            shape = zlib.crc32(struct.pack(f"<{len(group[0][1])}I", *map(flow.masked, group[0][1])))
            for column, place in enumerate(family.copies):
                out.at[place] = family, column
                out.shapes[place] = shape
    return out


def _read_sites(out: LinkMap, family: Family, bodies: list[tuple[int, ...]], code: _Code, gp: int | None) -> None:
    """The family's sites, and the words that differ between its copies and belong to none."""
    first, (home, base) = bodies[0], family.copies[0]
    pairs = flow.address_pairs(first, base, lambda address: code.word(home, address))
    explained = {high for highs in pairs.values() for high in highs}
    differs = [False] * len(first) if len(bodies) == 1 else [len(set(words)) > 1 for words in zip(*bodies)]
    for i, word in enumerate(first):
        op = word >> 26
        if op in (2, 3):
            targets = tuple(flow.jump_target(body[i], place[1] + 4 * i) for body, place in zip(bodies, family.copies))
            if op == 2 and all(0 <= to - place[1] < family.size for to, place in zip(targets, family.copies)):
                if len({to - place[1] for to, place in zip(targets, family.copies)}) > 1:
                    out.findings.append(("copies differ", family.name, f"+{4 * i:#x}: a jump inside the function"))
                continue
            family.sites.append(Site(i, "call" if op == 3 else "jump", targets))
        elif i in pairs:
            _read_address(family, bodies, i, pairs[i], gp)
        elif differs[i] and i not in explained:
            out.findings.append(("unexplained word", family.name, f"+{4 * i:#x}: " + ", ".join(
                f"{body[i]:08X}" for body in dict.fromkeys(bodies))[:200]))
    linked = {site.word for site in family.sites} | explained
    family.code = zlib.crc32(struct.pack(f"<{len(first)}I", *(
        flow.masked(word) if i in linked else word for i, word in enumerate(first))))
    columns: dict[int, list[int]] = {}
    for column, (program, _) in enumerate(family.copies):
        columns.setdefault(program, []).append(column)
    family.alike = all(len({site.targets[c] for c in same}) == 1
                       for same in columns.values() if len(same) > 1 for site in family.sites)
    out.counts.update(site.kind for site in family.sites)
    out.counts.update({f"{kind}, every copy": len(family.copies) * n
                       for kind, n in Counter(site.kind for site in family.sites).items()})


def _read_address(family: Family, bodies: list, i: int, highs: tuple[int, ...], gp: int | None) -> None:
    """An address site: the instruction at I with one of the high halves, or with $gp."""
    if not highs:
        if gp is not None:
            family.sites.append(Site(i, "address", tuple(gp + flow.low_half(body[i]) for body in bodies)))
        return
    # Two ways through the function can bring two high halves: then the instruction forms both.
    for targets in sorted({tuple(flow.formed(body, i, high) for body in bodies) for high in highs}):
        family.sites.append(Site(i, "address", targets))
