# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Compares where the generated C's addresses go with the disc's code, for every copy of every function.

The C names a global or a function by its address in one program (OPENRAC_LDATA(3, 0x001B2680)). While
another program is loaded, the runtime searches that program's code for the same address. This tool
asks the runtime itself (tests/support/addresses.cpp is linked with runtime/guest.cpp), for each
address of the C in each copy of the function, and reads the answer's truth from the copy's own
instructions.

    address_proof.py --game port/game/rac2-pal/hostgen.json --program FILE --image ISO GENERATED [--write]

It needs the disc, so CI does not run it. --write puts the wrong ones in games/<version>/addresses.tsv:
the translator then writes what each copy reads there. Exit 1 when an address goes wrong.
"""
from __future__ import annotations

import argparse
import json
import pickle
import re
import struct
import subprocess
import sys
import tempfile
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from pathlib import Path

if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from translator.checks.abicheck import read_tables
from translator.disc.retail import Retail
from translator.links import addresses, extract, facts
from translator.links.addresses import Asked
from translator.links.linkmap import LinkMap, Place
from translator.mips import asmc
from translator.proof import programs
from translator.proof.link_proof import read_bodies

TRESPASSER = Path(__file__).resolve().parents[2]
PORT = TRESPASSER.parent
# What the C asks the runtime for, in the order of addresses.cpp's Kind.
KINDS = {form: number for number, form in enumerate((
    "DATA", "CODE", "openrac_data_in_copy", "openrac_code_in_copy", "openrac_code_formed"))}
LEVEL_COPY = re.compile(r"^    \{(\d+), (0x\w+)u, (\d+), (0x\w+)u\},$", re.M)


@dataclass
class Result:
    """What the runtime answered."""
    checked: int = 0
    # What the home copy's instructions do not form: the C has it as part of another number, or it is wrong.
    not_formed: Counter[tuple[str, Asked]] = field(default_factory=Counter)
    wrong: dict[tuple[str, Asked], list[tuple[Place, int, set[int]]]] = field(default_factory=lambda: defaultdict(list))
    truth: dict[tuple[str, int, int], dict[Place, set[int]]] = field(default_factory=lambda: defaultdict(dict))

    def rows(self) -> addresses.Rows:
        """The wrong ones as rows of addresses.tsv: what each copy of the function forms there. Not one that
        a copy forms in two ways."""
        found = {(name, a.home, a.address) for name, a in self.wrong}
        return {key: {place: min(to) for place, to in self.truth[key].items()}
                for key in found if all(len(to) == 1 for to in self.truth[key].values())}


def questions(generated: Path, links: LinkMap, skip: frozenset[int] = frozenset()) -> tuple[
        dict[Place, list[tuple[str, Asked, set[int]]]], Counter[tuple[str, Asked]]]:
    """For each place of a function: its C's addresses, each with what the copy's instructions reach there.
    SKIP: programs that are left out."""
    at, _ = read_tables(generated / "functions.c")
    places: dict[str, list[Place]] = defaultdict(list)
    for place, names in at.items():
        if place[0] not in skip:
            places[names[0]].append(place)
    out: dict[Place, list[tuple[str, Asked, set[int]]]] = {}
    not_formed: Counter[tuple[str, Asked]] = Counter()
    for (_, name), body in read_bodies(generated).items():
        for asked in set(addresses.asked_in(body)):
            for place in places.get(name, ()):
                found = links.at.get(links.place(*place))
                if found is None:
                    continue
                family, column = found
                homes = [c for c, (program, address) in enumerate(family.copies)
                         if program == asked.home and asked.canon in (0, address)]
                truth = {site.targets[column] for site in family.sites for home in homes
                         if site.targets[home] == asked.address}
                if truth:
                    out.setdefault(place, []).append((name, asked, truth))
                else:
                    not_formed[name, asked] += 1
    return out, not_formed


def questions_file(generated: Path, start: bytes, disc: Retail,
                   asked: dict[Place, list[tuple[str, Asked, set[int]]]]) -> tuple[bytes, list]:
    """What addresses.cpp reads: the setup, the functions' count and tables, the level copies, then the
    programs, then each program's questions; and the questions in the order of the answers."""
    text = (generated / "functions.c").read_text(encoding="utf-8")
    at, _ = read_tables(generated / "functions.c")
    number = {name: i for i, name in enumerate(dict.fromkeys(names[0] for names in at.values()))}
    tables: dict[int, list[tuple[int, int]]] = defaultdict(list)
    for (program, address), names in at.items():
        tables[program].append((address, number[names[0]]))
    out = [start, programs.words(len(number), len(tables))]
    for program, table in sorted(tables.items()):
        out.append(programs.words(program, len(table), *(n for row in table for n in row)))
    copies = [int(n, 0) for row in LEVEL_COPY.findall(text) for n in row]
    out.append(programs.words(len(copies) // 4, *copies))
    out.append(programs.programs(disc))
    order = []
    for program in programs.numbers(disc):
        here = [(place, *row) for place, rows in sorted(asked.items()) if place[0] == program for row in rows]
        out.append(programs.words(len(here)))
        out += [programs.words(KINDS[a.form], a.home, a.address, a.canon, a.size, place[1]) for place, _, a, _ in here]
        order += here
    return b"".join(out), order


def ask(questions_bytes: bytes, count: int, work: Path) -> tuple[int, ...]:
    """The runtime's answers."""
    program = work / "addresses"
    subprocess.run(["clang++", "-std=c++20", "-O2", "-I", PORT / "runtime/include", "-I", PORT,
                    TRESPASSER / "tests/support/addresses.cpp", *(PORT / p for p in programs.RUNTIME),
                    "-o", program], check=True)
    (work / "questions").write_bytes(questions_bytes)
    subprocess.run([program, work / "questions", work / "answers"], check=True, stderr=subprocess.DEVNULL)
    return struct.unpack(f"<{count}I", (work / "answers").read_bytes())


def _gp(game: Path) -> int:
    return int(json.loads(game.read_text(encoding="utf-8"))["asm"]["gp"], 0)


def _links(game: Path, program, image: Path) -> tuple[Retail, LinkMap]:
    asm = json.loads(game.read_text(encoding="utf-8"))["asm"]
    asm["retail"] = {**asm.get("retail", {}), "image": str(image.resolve())}
    return asmc.retail_source(asm, program, Path()), extract.link_map(program, asm, Path())


def compare(game: Path, generated: Path, program, image: Path) -> Result:
    """Every address of the generated C, in every copy of its function."""
    disc, links = _links(game, program, image)
    asked, not_formed = questions(generated, links, programs.loaded_elsewhere(game))
    data, order = questions_file(generated, programs.setup(game, disc, links.low, _gp(game)), disc, asked)
    with tempfile.TemporaryDirectory() as work:
        answers = ask(data, len(order), Path(work))
    out = Result(len(order), not_formed)
    for (place, name, a, truth), answer in zip(order, answers):
        out.truth[name, a.home, a.address][place] = truth
        if answer not in truth:
            out.wrong[name, a].append((place, answer, truth))
    return out


def named(game: Path, generated: Path, program, image: Path, rows: list[list[str]]) -> addresses.Rows:
    """The rows of --is: what each copy of the function forms where its first copy forms DISC."""
    links = _links(game, program, image)[1]
    at, _ = read_tables(generated / "functions.c")
    bodies = {name: body for (_, name), body in read_bodies(generated).items()}
    out: addresses.Rows = {}
    for function, in_c, on_disc in rows:
        home = min(place for place, names in at.items() if names[0] == function)
        family, column = links.at[links.place(*home)]
        found = {tuple(site.targets) for site in family.sites if site.targets[column] == int(on_disc, 16)}
        if len(found) != 1:
            raise SystemExit(f"address_proof: {function} at {home[0]}:{home[1]:08X} has {len(found)} links to {on_disc}")
        copies = dict(zip(family.copies, found.pop()))
        # The C asks for the address as one program's, or has it as a bare number (-1).
        asked = {a.home for a in addresses.asked_in(bodies[function]) if a.address == int(in_c, 16)}
        out.update({(function, asked_as, int(in_c, 16)): copies for asked_as in asked or {-1}})
    return out


def main(argv: list[str] | None = None) -> int:
    """The command line."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", type=Path, required=True, help="the game's hostgen.json")
    parser.add_argument("--program", type=Path, required=True, help="what translate.py --program-out wrote")
    parser.add_argument("--image", type=Path, required=True, help="the game's disc")
    parser.add_argument("--write", action="store_true", help="add the wrong ones to addresses.tsv")
    parser.add_argument("--is", nargs=3, action="append", default=[], dest="named", metavar=("FUNCTION", "C", "DISC"),
                        help="add a row: the disc's code of FUNCTION has the address DISC where the C has C")
    parser.add_argument("--not-formed", action="store_true", help="print the addresses that the code does not form")
    parser.add_argument("generated", type=Path, help="the translation")
    args = parser.parse_args(argv)

    program = pickle.loads(args.program.read_bytes())["program"]
    path = facts.file_of(args.game).with_name("addresses.tsv")
    if args.named:
        rows = named(args.game, args.generated, program, args.image, args.named)
        addresses.write(path, {**addresses.read(path), **rows})
        return 0
    result = compare(args.game, args.generated, program, args.image)
    for (name, a), rows in sorted(result.wrong.items(), key=lambda row: (row[0][0], row[0][1].address)):
        place, answer, truth = rows[0]
        print(f"{name}\t{a.form}\t{a.home}:{a.address:08X}\t{len(rows)} copies, in {place[0]}:{place[1]:08X} "
              f"{answer:08X} is {' or '.join(f'{t:08X}' for t in sorted(truth))}")
    for (name, a), copies in sorted(result.not_formed.items(), key=lambda row: (row[0][0], row[0][1].address)):
        if args.not_formed:
            print(f"{name}\t{a.form}\t{a.home}:{a.address:08X}\t{copies} copies, not formed")
    if args.write and result.wrong:
        addresses.write(path, {**addresses.read(path), **result.rows()})
    kinds = Counter(a.form for _, a in result.wrong)
    print(f"address_proof: {result.checked} addresses in copies, {len(result.wrong)} go wrong "
          f"({', '.join(f'{k} {n}' for k, n in kinds.items()) or 'none'}); {result.not_formed.total()} that the code does "
          "not form as they are in the C", file=sys.stderr)
    return 1 if result.wrong else 0


if __name__ == "__main__":
    sys.exit(main())
