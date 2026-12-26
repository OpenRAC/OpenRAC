# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Compares what the generated C calls with what the disc's code calls, for every copy of every function.

The generated C is read as text, not asked from the translator, so a mistake in how it chose a target
shows. For each copy, each call's target is worked out as the port does it at run time (guest.cpp),
and must be a target of that copy's own instructions; and each target of the instructions must be
called in the C. Two swapped calls inside one function are not seen here: only running it shows them.

With the disc every function is compared. Without it (CI) the facts file answers, for the functions
with more than one copy: those are where a call can go to the wrong program's function.

    link_proof.py --game port/game/rac1-pal/hostgen.json GENERATED [--program FILE --image ISO]

games/<version>/differences.tsv has the differences that are right, each with the reason. Exit 1 for
one that is not there, and for a row that no longer says anything. Exit 77 (skipped) when the
translation is missing.
"""
from __future__ import annotations

import argparse
import json
import pickle
import re
import sys
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path

if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from translator.checks.abicheck import _balanced, _split_top, read_tables
from translator.links import extract
from translator.links import facts
from translator.links.linkmap import LinkMap, Place
from translator.proof import programs

NOT_UNITS = {"functions.c", "stubs.c", "game_info.c", "hooks.c", "libraries.c"}
HEAD = re.compile(r"^([A-Za-z_][^\n;={}]*?)\b(\w+)\(([^;{}]*?)\)\s*\{", re.M)
CALL = re.compile(r"\b(GFN|openrac_guest_call_regs|[A-Za-z_]\w*)\(")
NUMBER = re.compile(r"^\(?(?:\(gaddr\))?(?:0x([0-9A-Fa-f]+)|(\d+))u?\)?$")
NOT_CALLS = {"if", "while", "for", "switch", "return", "sizeof", "offsetof", "defined", "__typeof__", "_Alignof"}
EXE = -1


@dataclass
class Difference:
    """A copy whose calls in the C are not its calls on the disc."""
    function: str
    place: Place
    only_c: list[str]                  # what the C calls and the disc's copy does not
    only_disc: list[str]


@dataclass
class Result:
    """What the comparison found."""
    copies: int = 0
    calls: int = 0
    pointers: int = 0                  # calls through an address that the game computes
    compared: set[str] = field(default_factory=set)       # the functions
    differences: list[Difference] = field(default_factory=list)


def read_bodies(generated: Path) -> dict[tuple[str, str], str]:
    """The functions of the generated C: (file, name) -> the body. A wrapped one's own C (name__game)
    has the name the game's code calls."""
    out = {}
    # A build puts a game's other program (rac3's mp/) inside the first one's folder.
    others = {path.parent for path in generated.glob("*/functions.c")}
    for path in sorted(generated.rglob("*.c")):
        rel = path.relative_to(generated)
        if others.intersection(path.parents):
            continue
        if rel.parts[0].startswith((".", "prep", "first")) or rel.as_posix() in NOT_UNITS:
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        heads = list(HEAD.finditer(text))
        for head, after in zip(heads, [*(h.start() for h in heads[1:]), len(text)]):
            name = head.group(2).removesuffix("__game")
            # A helper of one line has no closing brace of its own line: it ends where the next one starts.
            out[rel.as_posix(), name] = text[head.end():after].split("\n}", 1)[0]
    return out


def _numbers(places: str) -> list[int]:
    """The numbers of a (const uint32_t[]){...} literal."""
    return [int(n, 16) for n in re.findall(r"0x([0-9A-Fa-f]+)", places)]


class Reader:
    """Works out where the calls of a generated function go while a program is loaded."""

    def __init__(self, links: LinkMap, at: dict[Place, list[str]]):
        self.links = links
        self.name_at = {place: names[0] for place, names in at.items()}
        self.places: dict[str, list[Place]] = defaultdict(list)
        for place in sorted(self.name_at):
            self.places[self.name_at[place]].append(place)
        classes = links.twin_places
        if links.complete:
            by_family = links.twins()
            classes = {place: by_family[id(family)] for place, (family, _) in links.at.items()}
        self.twin = {name: classes[places[-1]] for name, places in self.places.items() if places[-1] in classes}

    def names(self, program: int, address: int) -> str:
        """The host function at an address while PROGRAM is loaded, or the address itself."""
        return self.name_at.get(self.links.place(program, address), f"0x{address:08X}")

    def disc_calls(self, place: Place) -> list[tuple[int, int]] | None:
        """(word, target) of each call and tail jump of the copy at PLACE."""
        found = self.links.at.get(self.links.place(*place))
        if found is None:
            return None
        family, column = found
        return [(site.word, site.targets[column]) for site in family.sites if site.kind != "address"]

    def moved(self, home: int, address: int, program: int) -> int | None:
        """The loaded PROGRAM's copy of the function that is at ADDRESS in HOME (openrac_relocate_code)."""
        if home == program or self.links.place(program, address)[0] == EXE and address < self.links.low:
            return address
        name = self.name_at.get((home, address))
        if name is None:
            return None
        here = [a for p, a in self.places[name] if p == program]
        there = [a for p, a in self.places[name] if p == home]
        if not here:
            return None
        return here[there.index(address)] if len(here) == len(there) else here[0]

    def value(self, text: str, program: int, self_at: int) -> int | None:
        """The game address an expression of the generated C gives in the copy at SELF_AT, with
        PROGRAM loaded. None when the game computes it, or nothing answers."""
        text = text.strip()
        while text.startswith("(") and _balanced(text, 0) == len(text):
            text = text[1:-1].strip()
        text = text.removeprefix("(gaddr)").strip()
        if number := NUMBER.match(text):
            return int(number.group(1), 16) if number.group(1) else int(number.group(2))
        if text == "openrac_self_" or text.startswith("openrac_self_ != 0 ?"):
            return self_at
        if either := re.match(r"openrac_guest_overlay\(\) == OPENRAC_OVERLAY_EXE \? (.*?) : (.*)$", text, re.S):
            return self.value(either.group(1 if program == EXE else 2), program, self_at)
        call = re.match(r"(\w+)\(", text)
        if call is None or _balanced(text, call.end() - 1) != len(text):
            return None
        arguments = _split_top(text[call.end():-1])
        rule = getattr(self, "_" + call.group(1).lower(), None)
        return rule(arguments, program, self_at) if rule is not None else None

    def _openrac_code(self, arguments, program, self_at):
        return self.moved(EXE, self.value(arguments[0], program, self_at), program)

    def _openrac_lcode(self, arguments, program, self_at):
        return self.moved(int(arguments[0]), self.value(arguments[1], program, self_at), program)

    def _openrac_call_in_copy(self, arguments, program, self_at):
        home, canon = int(arguments[0]), self.value(arguments[1], program, self_at)
        target = self.value(arguments[4], home, canon)
        there, here = self.disc_calls((home, canon)), self.disc_calls((program, self_at))
        if target is None or not there or not here:
            return None
        words = {word for word, to in there if to == target}
        words = words or {word for word, to in there if self.names(home, to) == self.names(home, target)}
        return next((to for word, to in here if word in words), None)

    def _openrac_code_in_copy(self, arguments, program, self_at):
        """An address the code forms, or, where the C calls a function through a cast, a call's."""
        home, canon = int(arguments[0]), self.value(arguments[1], program, self_at)
        target = self.value(arguments[4], home, canon)
        there, here = (self.links.at.get(self.links.place(*place)) for place in ((home, canon), (program, self_at)))
        if target is not None and there and here and there[0] is here[0]:
            for site in there[0].sites:
                if site.targets[there[1]] == target:
                    return site.targets[here[1]]
        return None if target is None else self.moved(home, target, program)

    _openrac_code_formed = _openrac_code_in_copy

    def _openrac_folded_call(self, arguments, program, self_at):
        family = {((place >> 24) - 1, place & 0xFFFFFF) for place in _numbers(arguments[0])}
        caller = self.value(arguments[2], program, self_at)
        calls = self.disc_calls((program, caller)) or []
        k = int(arguments[4].rstrip("u"))
        to = [to for _, to in calls if (program, to) in family or (EXE, to) in family]
        if k < len(to):
            return to[k]
        if len(set(to)) == 1:
            return to[0]
        near = [a for p, a in family if p == program] or [a for p, a in family if p == EXE]
        return min(near, key=lambda a: abs(a - caller)) if near else None

    def _openrac_link(self, arguments, program, self_at):
        return next((place & 0xFFFFFF for place in _numbers(arguments[0]) if (place >> 24) - 1 == program), None)

    def _openrac_link_copy(self, arguments, program, self_at):
        return next((to for place, to in zip(_numbers(arguments[0]), _numbers(arguments[1]))
                     if place == (program + 1) << 24 | self_at), None)

    def _openrac_hook_in_copy(self, arguments, program, self_at):
        caller, stub, k = (self.value(arguments[i], program, self_at) for i in (0, 4, 5))
        words = [word for word, to in self.disc_calls((EXE, caller)) or () if to == stub]
        if program == EXE or not words:
            return stub
        word = words[k if k < len(words) else 0]
        return next((to for w, to in self.disc_calls((program, self_at)) or () if w == word), stub)

    def _openrac_guest_nearest(self, arguments, program, self_at):
        return self._openrac_folded_call([arguments[0], "", arguments[2] if arguments[2] != "0u" else "openrac_self_",
                                          "", "999999"], program, self_at)


def calls_of(bodies: dict[tuple[str, str], str], known: dict, file: str, name: str,
             inside: tuple[str, ...] = ()) -> list[tuple[str, str]]:
    """The calls in a function's C: ("name", function) or ("address", expression). A static helper's
    calls are its caller's, as the console's compiler puts it in place."""
    body = bodies[file, name]
    out = []
    for call in CALL.finditer(body):
        word = call.group(1)
        if word in ("GFN", "openrac_guest_call_regs"):
            arguments = _split_top(body[call.end():_balanced(body, call.end() - 1) - 1])
            # GFN's first argument is a type, which can have commas of its own inside brackets.
            out.append(("address", arguments[-1] if word == "GFN" else arguments[0]))
        elif word in NOT_CALLS:
            continue
        elif word in known:
            out.append(("name", word))
        elif (file, word) in bodies and word != name and word not in inside:
            out += calls_of(bodies, known, file, word, (*inside, name))
    return out


def compare(generated: Path, links: LinkMap, skip: frozenset[int] = frozenset()) -> Result:
    """Every copy's calls in the generated C against its own instructions'. SKIP: programs that are left out."""
    at, _ = read_tables(generated / "functions.c")
    bodies = read_bodies(generated)
    reader = Reader(links, at)
    by_name = {}
    for file, name in bodies:
        by_name.setdefault(name, file)
    out = Result()
    for name, places in sorted(reader.places.items()):
        if name not in by_name:
            continue
        calls = calls_of(bodies, reader.places, by_name[name], name)
        for program, address in places:
            disc = None if program in skip else reader.disc_calls((program, address))
            if disc is None or not links.complete and len(links.at[program, address][0].copies) == 1:
                continue
            out.copies += 1
            out.compared.add(name)
            # Engine code below `low` belongs to every program: it is judged as the executable runs it.
            called = set()
            for kind, what in calls:
                if kind == "name":
                    called.add(what)
                    continue
                to = reader.value(what, program, address)
                if to is None:
                    out.pointers += 1
                else:
                    called.add(reader.names(program, to))
            out.calls += len(calls)
            on_disc = {reader.names(program, to) for _, to in disc}
            twins = reader.twin
            only_c = [n for n in called - on_disc if twins.get(n, n) not in {twins.get(d, d) for d in on_disc}]
            only_disc = [d for d in on_disc - called if twins.get(d, d) not in {twins.get(n, n) for n in called}]
            if only_c or only_disc:
                out.differences.append(Difference(name, (program, address), sorted(only_c), sorted(only_disc)))
    return out


Row = tuple[str, str, str]             # a function, what only its C calls, and what only its code does


def rows_of(result: Result) -> dict[Row, list[Place]]:
    """The differences, one for all copies of a function that differ by as many calls: the levels'
    copies call the same function by each level's own name. The row has the first one's names."""
    first: dict[tuple[str, int, int], Row] = {}
    alike: dict[Row, list[Place]] = {}
    for d in result.differences:
        row = first.setdefault((d.function, len(d.only_c), len(d.only_disc)),
                               (d.function, " ".join(d.only_c) or "-", " ".join(d.only_disc) or "-"))
        alike.setdefault(row, []).append(d.place)
    return alike


def read_allowed(path: Path) -> dict[Row, str]:
    """The rows of a differences.tsv, with their reasons."""
    if not path.is_file():
        return {}
    out = {}
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line or line.startswith("#"):
            continue
        cells = line.split("\t")
        if len(cells) != 4 or not cells[3].strip():
            raise ValueError(f"{path}:{number}: a row has a function, what only the C calls, what only the "
                             "disc calls, and the reason")
        out[cells[0], cells[1], cells[2]] = cells[3]
    return out


def main(argv: list[str] | None = None) -> int:
    """The command line."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", type=Path, required=True, help="the game's hostgen.json")
    parser.add_argument("--program", type=Path, help="what translate.py --program-out wrote")
    parser.add_argument("--image", type=Path, help="with --program: the game's disc")
    parser.add_argument("generated", type=Path, help="the translation")
    args = parser.parse_args(argv)

    if not (args.generated / "functions.c").is_file():
        print(f"link_proof: no translation in {args.generated}")
        return 77
    committed = facts.file_of(args.game)
    if committed is None:
        parser.error(f"no links file for {args.game}")
    if args.image:
        asm = json.loads(args.game.read_text(encoding="utf-8"))["asm"]
        asm["retail"] = {**asm.get("retail", {}), "image": str(args.image.resolve())}
        links = extract.link_map(pickle.loads(args.program.read_bytes())["program"], asm, Path())
    else:
        links = facts.read(committed)
    result = compare(args.generated, links, programs.loaded_elsewhere(args.game))
    found, allowed = rows_of(result), read_allowed(committed.with_name("differences.tsv"))
    new = [row for row in found if row not in allowed]
    stale = [row for row in allowed if row not in found and row[0] in result.compared]
    for row in new:
        places = found[row]
        print("\t".join((*row, f"{len(places)} from {'x' if places[0][0] < 0 else places[0][0]}:{places[0][1]:06X}")))
    for row in stale:
        print("no longer a difference, remove the row: " + "\t".join(row))
    print(f"link_proof: {result.copies} copies, {result.calls} calls, {result.pointers} through a pointer; "
          f"{len(found)} differences, {len(new)} without a reason, {len(stale)} rows to remove", file=sys.stderr)
    return 1 if new or stale else 0


if __name__ == "__main__":
    sys.exit(main())
