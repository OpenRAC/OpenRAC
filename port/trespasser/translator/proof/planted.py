# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Plants faults in a translation, to see how many the run proof finds.

    planted.py plant GENERATED RESULTS OUT [--each 60] [--seed 1]
    planted.py count OUT RESULTS

RESULTS is run_proof.py's results.tsv: first of the good translation, then of OUT. Only a function that
was the same as the disc's gets a fault, and only one. The kinds are the ones real bugs had.
"""
from __future__ import annotations

import argparse
import random
import re
import shutil
import sys
from collections import Counter, defaultdict
from collections.abc import Iterator
from pathlib import Path

if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from translator.proof import run_proof

PLANTED = "planted.tsv"
GOOD, UNKNOWN = ("same", "same in part"), ("not run", "own")
HEAD = re.compile(r"^[a-z][\w *]*?\b(\w+)\([^;]*\)$")
CALL = re.compile(r"\b((?:game_)?func_\w+)\(")
SMALL, FLOAT = re.compile(r"(?<=\()(\d{1,5})(?=\))"), re.compile(r"\b\d+\.\d+f\b")
SIGN = re.compile(r"(?<=GREF\()unsigned (?=char|short)")
PLACE = re.compile(r"(?<=, )0x00[0-9A-F]{6}(?=u\))")


def _swap(pattern: str, new: str):
    return lambda line: ((found.start(), found.end(), new) for found in re.finditer(pattern, line))


def _number(line: str) -> Iterator[tuple[int, int, str]]:
    return ((found.start(), found.end(), str(int(found[0]) + 1)) for found in SMALL.finditer(line))


def _single(line: str) -> Iterator[tuple[int, int, str]]:
    return ((found.start(), found.end(), f"{float(found[0][:-1]) + 0.5}f") for found in FLOAT.finditer(line))


def _address(line: str) -> Iterator[tuple[int, int, str]]:
    return ((found.start(), found.end(), f"0x{int(found[0], 16) + 4:08X}") for found in PLACE.finditer(line))


def _store(line: str) -> Iterator[tuple[int, int, str]]:
    if line.lstrip().startswith("(") and re.search(r"\) = ", line) and line.endswith(";") and "GREF(" in line:
        yield 0, len(line), "    ;"


def arguments(line: str, at: int) -> list[tuple[int, int]]:
    """Where each argument of the call whose "(" is just before `at` starts and ends."""
    depth, start, found = 0, at, []
    for place in range(at, len(line)):
        letter = line[place]
        if depth == 0 and letter in ",)":
            found.append((start, place))
            start = place + 1
            if letter == ")":
                return found if line[at:place].strip() else []
        depth += (letter in "({") - (letter in ")}")
    return []


def _sign(line: str) -> Iterator[tuple[int, int, str]]:
    for found in SIGN.finditer(line):
        if line[:found.start()].strip(" (") != "GREF":   # a store keeps no sign
            yield found.start(), found.end(), "signed "


def _argument(line: str) -> Iterator[tuple[int, int, str]]:
    for call in CALL.finditer(line):
        for start, end in arguments(line, call.end()):
            if line[start:end].strip() not in ("0", "(int)(0)"):
                yield start, end, "0"


KINDS = {"argument": _argument, "number": _number, "float number": _single, "address": _address, "store": _store,
         "width": _swap(r"(?<=GREF\()int(?=,)", "short"),
         "sign": _sign, "limit": _swap(r" < ", " <= "), "condition": _swap(r" == ", " != ")}


def _callee(twins: dict[str, list[str]], pick: random.Random):
    def places(line: str) -> Iterator[tuple[int, int, str]]:
        for call in CALL.finditer(line):
            others = [name for name in twins.get(call[1], ()) if name != call[1]]
            if others:
                yield call.start(1), call.end(1), pick.choice(others)
    return places


def functions(text: str) -> Iterator[tuple[str, int, int]]:
    """The name of each function of a file, with its first line and the one after its last."""
    lines, name, start = text.split("\n"), "", 0
    for at, line in enumerate(lines):
        if (head := HEAD.match(line)) and at + 1 < len(lines) and lines[at + 1] == "{":
            name, start = head[1], at + 2
        elif line == "}" and name:
            yield name, start, at
            name = ""


def read_results(path: Path) -> dict[str, str]:
    """The verdict of each function: the worst one, where several programs have it."""
    found: dict[str, str] = {}
    for line in path.read_text().splitlines():
        _program, _address, name, kind = line.split("\t")[:4]
        if found.get(name, "same") in GOOD:
            found[name] = kind
    return found


def plant(generated: Path, results: Path, out: Path, each: int, seed: int) -> Counter:
    pick, good = random.Random(seed), {n for n, kind in read_results(results).items() if kind in GOOD}
    by_type = defaultdict(list)
    for name, function in run_proof.read_prototypes(generated / "game_protos.h").items():
        by_type[(function.result, function.kinds)].append(name)
    kinds = {**KINDS, "callee": _callee({name: names for names in by_type.values() for name in names}, pick)}
    shutil.copytree(generated, out)
    places = defaultdict(list)
    for path in sorted(out.rglob("*.c")):
        if path.relative_to(out).parts[0] == "prep":
            continue
        text = path.read_text()
        lines = text.split("\n")
        for name, start, end in functions(text):
            for at in range(start, end) if name in good else ():
                for kind, find in kinds.items():
                    places[kind].extend((path, name, at, place) for place in find(lines[at]))
    taken, planted = set(), []
    for kind in sorted(kinds, key=lambda kind: len(places[kind])):
        pick.shuffle(places[kind])
        left = each
        for path, name, at, (start, end, new) in places[kind]:
            if left and name not in taken:
                taken.add(name)
                left -= 1
                planted.append((path, at, start, end, new, kind, name))
    rows = []
    for path, at, start, end, new, kind, name in planted:
        lines = path.read_text().split("\n")
        rows.append(f"{name}\t{kind}\t{path.relative_to(out)}:{at + 1}\t{lines[at][start:end].strip()[:80]}\t{new}\n")
        lines[at] = lines[at][:start] + new + lines[at][end:]
        path.write_text("\n".join(lines))
    (out / PLANTED).write_text("".join(rows))
    return Counter(kind for *_, kind, _name in planted)


def count(out: Path, results: Path) -> str:
    found, seen, lost = read_results(results), defaultdict(Counter), []
    for line in (out / PLANTED).read_text().splitlines():
        name, kind, *_ = line.split("\t")
        seen[kind][found.get(name, "not run")] += 1
        if found.get(name) == "same":
            lost.append(line)
    text = ["kind\tplanted\tfound\tnot on the paths that ran\tnot run\tmissed"]
    for kind, verdicts in sorted(seen.items()):
        same, part = verdicts["same"], verdicts["same in part"]
        idle = sum(verdicts[each] for each in UNKNOWN)
        every = sum(verdicts.values())
        text.append(f"{kind}\t{every}\t{every - same - part - idle}\t{part}\t{idle}\t{same}")
    return "\n".join([*text, "", "missed:", *lost])


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    planting = commands.add_parser("plant")
    planting.add_argument("generated", type=Path)
    planting.add_argument("results", type=Path)
    planting.add_argument("out", type=Path)
    planting.add_argument("--each", type=int, default=60)
    planting.add_argument("--seed", type=int, default=1)
    counting = commands.add_parser("count")
    counting.add_argument("out", type=Path)
    counting.add_argument("results", type=Path)
    args = parser.parse_args(argv)
    if args.command == "count":
        print(count(args.out, args.results))
    else:
        print(dict(plant(args.generated, args.results, args.out, args.each, args.seed)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
