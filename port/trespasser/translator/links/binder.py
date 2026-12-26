# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Which function a call in the C reaches, in every copy of the function it is in.

bind_call is the one place that decides it, from the link map (facts.py). The C's name only says which
of the disc's calls it is. What it reaches is what the disc's instruction reaches: the name is never
followed to a copy that looks alike.
"""
from __future__ import annotations

from collections.abc import Iterable
from dataclasses import dataclass

from translator.links.linkmap import Family, LinkMap, Place, Site


@dataclass(frozen=True)
class Link:
    """What one call reaches: each copy of its function, with the address that copy calls."""
    targets: tuple[tuple[Place, int], ...]
    several_in_one: bool               # one program has copies of the function that call apart

    def places(self) -> list[Place]:
        """A target for each program, where every program has one."""
        return [(place[0], to) for place, to in self.targets]


def family_of(links: LinkMap, places: list[Place]) -> Family | None:
    """The function that is at these places, or None when the map has none or several there."""
    found = {id(hit[0]): hit[0] for place in places if (hit := links.at.get(place)) is not None}
    return next(iter(found.values())) if len(found) == 1 else None


def _reached(links: LinkMap, family: Family, site: Site) -> list[Place]:
    return [links.place(program, to) for (program, _), to in zip(family.copies, site.targets)]


def _calls_of(links: LinkMap, family: Family, callee: frozenset[Place],
              others: list[frozenset[Place]]) -> list[Site]:
    """The disc's calls that the C writes as calls to CALLEE. Where two functions have
    the same twin in some level, the catalogue gives both that level's place: the call is the one's
    that the most copies reach."""
    hits = []
    for site in family.sites:
        reached = _reached(links, family, site)
        n = sum(place in callee for place in reached)
        hits.append(n if n and all(sum(place in other for place in reached) <= n for other in others) else 0)
    most = max(hits, default=0)
    return [site for site, n in zip(family.sites, hits) if most and n == most]


def _by_name(links: LinkMap, family: Family, sites: list[Site], own: frozenset[Place],
             kin: Iterable[frozenset[Place]]) -> list[Site]:
    """Those of SITES that the C's own name says, when each of the names in the C has some of them and
    together they have all: then the C tells the calls apart. Else none."""
    mine: dict[frozenset[Place], list[Site]] = {places: [] for places in (own, *kin)}
    for site in sites:
        reached = _reached(links, family, site)
        having = [places for places in mine if all(place in places for place in reached)]
        if len(having) != 1:
            return []
        mine[having[0]].append(site)
    return mine[own] if len(mine) > 1 and all(mine.values()) else []


def bind_call(links: LinkMap, caller: list[Place], callee: frozenset[Place], nth: int,
              named: Iterable[frozenset[Place]] = (), own: tuple[frozenset[Place], int] = (frozenset(), 0),
              kin: Iterable[frozenset[Place]] = ()) -> Link | None:
    """The link of the NTH call (from 0) to a function at the places CALLEE, in the function at the
    places CALLER. None when the map does not answer: the disc has no such call there, or more than
    one that differ and fewer than the C. NAMED: the places of each function the caller's C calls.

    CALLEE has the places of every function that the C's name can stand for. OWN has only those of the
    function with that name, and which call by that name this is. KIN has the same of the other such
    functions that the C names. The compiler can put the calls in another order than the C has them,
    so the order counts only where the names do not tell the calls apart."""
    family = family_of(links, caller)
    if family is None:
        return None
    others = [places for places in named if not (places <= callee or places >= callee)]
    sites = _calls_of(links, family, callee, others)
    if apart := _by_name(links, family, sites, own[0], kin):
        sites, nth = apart, own[1]
    calls = [site.targets for site in sites]
    if not calls:
        # The C calls its level's function by another level's name: the one call to a function of that
        # shape that the C does not name is it.
        shapes = {links.shapes[place] for place in callee if place in links.shapes}
        elsewhere = frozenset().union(*others)
        calls = [site.targets for site in family.sites if all(
            links.shapes.get(place) in shapes and place not in elsewhere for place in _reached(links, family, site))]
        if len(set(calls)) != 1:
            return None
    if len(set(calls)) == 1:
        targets = calls[0]
    elif nth < len(calls):
        targets = calls[nth]
    else:
        return None
    by_program: dict[int, set[int]] = {}
    for (program, _), to in zip(family.copies, targets):
        by_program.setdefault(program, set()).add(to)
    return Link(tuple(zip(family.copies, targets)), any(len(to) > 1 for to in by_program.values()))


def one_function(links: LinkMap, link: Link, name_at) -> str | None:
    """The function every copy calls, when it is one and which of its copies runs makes no difference:
    then the C calls it by its name. NAME_AT gives the name of the function at a place."""
    names = {name_at(links.place(place[0], to)) for place, to in link.targets}
    if len(names) != 1 or None in names:
        return None
    for place, to in link.targets:
        found = links.at.get(links.place(place[0], to))
        if found is not None and not found[0].alike:
            return None
    return names.pop()
