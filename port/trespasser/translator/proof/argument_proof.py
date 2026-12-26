#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Looks for arguments that a call in the decompilation's C leaves out and the disc's code sets.

    python3 port/trespasser/translator/proof/argument_proof.py --game port/game/rac3-pal/hostgen.json \\
        --program PROGRAM --image DISC.iso GENERATED

GENERATED is the translation, PROGRAM what `translate.py --program-out` wrote. The proof needs the disc.

C matches with `callee()` when the value is in the register anyway. The translator cannot see that value: it
passes the caller's own argument in that register (report.json "arguments_passed_through"), or zero
("arguments_filled_with_zero"). That is right when the disc's code leaves the register alone.

Prints the calls where the disc's code sets the register before the call and the called function reads it: a
wrong argument, unless the instruction puts the same value there. hostgen.json "arguments_left_out" has the
right one. A call after another call has whatever that one left: those are counted, not printed (--all).
"""
from __future__ import annotations

import argparse
import json
import pickle
import re
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path

if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from translator.checks.abicheck import read_tables
from translator.links.linkmap import Place
from translator.mips import asmc
from translator.proof import programs
from translator.proof.run_proof import BC1, BRANCHES, Function, integers_touched, read_prototypes, whole_size

JR_RA, MOVE = 0x03E00008, (0x21, 0x25, 0x2D)
A0, F12, SP = 4, 12, 29
# How many calls deep a register is followed that a function only hands on.
DEPTH = 4
ITEM = re.compile(r"(\w+) argument (\d+)")
# A register: its file ("i" or "f") and number.
Register = tuple[str, int]


def touches(word: int) -> tuple[set[Register], set[Register]]:
    """The registers that an instruction reads and writes."""
    op, rs, rt, rd, sa = word >> 26, (word >> 21) & 31, (word >> 16) & 31, (word >> 11) & 31, (word >> 6) & 31
    read, written = integers_touched(word)
    reads, writes = {("i", r) for r in read}, {("i", written)} if written else set()
    if op == 0x31:
        writes.add(("f", rt))
    elif op == 0x39:
        reads.add(("f", rt))
    elif op == 0x11 and rs == 4:
        writes.add(("f", rd))
    elif op == 0x11 and rs in (0, 16, 20):
        reads |= {("f", rd), ("f", rt)} if rs else {("f", rd)}
        if rs:
            writes.add(("f", sa))
    return reads, writes


def register_of(function: Function, argument: int) -> Register:
    """Where a function's parameter comes, counted from 1."""
    floats = function.kinds[:argument - 1].count("f")
    return ("f", F12 + floats) if function.kinds[argument - 1] == "f" else ("i", A0 + argument - 1 - floats)


def called(word: int) -> int | None:
    """The address that a jal or j goes to."""
    return (word & 0x3FFFFFF) << 2 if word >> 26 in (2, 3) else None


@dataclass
class Code:
    """The disc's functions by place. SIZES: those that are known, by name."""
    disc: object
    at: dict[Place, list[str]]
    sizes: dict[str, int]
    places: dict[str, list[Place]] = field(default_factory=dict)

    def __post_init__(self) -> None:
        for place in sorted(self.at):
            for name in self.at[place]:
                self.places.setdefault(name, []).append(place)

    def words(self, place: Place) -> tuple[int, ...]:
        """A function's code: as long as it is known to be, else to where it ends."""
        part = next((p for p in self.disc.program(place[0]) if p.holds(place[1], 4)), None)
        if part is None:
            return ()
        size = max((self.sizes.get(name, 0) for name in self.at[place]), default=0) or whole_size(part, None, place, 8)
        return struct.unpack_from(f"<{size // 4}I", part.data, place[1] - part.base)

    def place(self, program: int, address: int) -> Place | None:
        """The function that code of a program reaches at an address."""
        return next((p for p in ((program, address), (-1, address)) if p in self.at), None)

    def reads(self, place: Place, register: Register, depth: int = DEPTH) -> bool:
        """Whether a function reads what a register has at its start, itself or by handing it on."""
        words = self.words(place)
        for i, word in enumerate(words):
            read, written = touches(word)
            saved = word >> 26 in (0x1F, 0x2B, 0x39, 0x3F) and (word >> 21) & 31 == SP
            if register in read and not saved:
                return True
            if register in written or word == JR_RA:
                return False
            if (to := called(word)) is not None:
                if register in touches(words[i + 1])[1]:
                    return False
                callee = self.place(place[0], to)
                return callee is None or depth > 0 and self.reads(callee, register, depth - 1)
        return False


    def changes(self, place: Place | None, register: Register, depth: int = DEPTH) -> bool:
        """Whether a call of a function can leave something else in a register."""
        if place is None or depth < 0:
            return True
        return any(register in touches(word)[1] or word >> 26 == 0 and word & 0x3F == 9
                   or word >> 26 == 3 and self.changes(self.place(place[0], called(word)), register, depth - 1)
                   for word in self.words(place))


@dataclass(frozen=True)
class State:
    """What a register holds at an instruction: at first the caller's own argument (OWN), then what the
    instruction at SETTER put there, or what a call left (LEFT); and the registers that hold the argument too."""
    setter: int
    kept: frozenset[Register]


OWN, LEFT = -1, -2


def step(code: Code, home: Place, words: tuple[int, ...], i: int, state: State, register: Register) -> State:
    """The state after an instruction; after a call, not its delay slot."""
    word = words[i]
    if word >> 26 == 3 or word >> 26 == 0 and word & 0x3F == 9:
        kept = frozenset((file, r) for file, r in state.kept if file == "i" and 16 <= r < 24)
        changes = word >> 26 != 3 or code.changes(code.place(home[0], called(word)), register)
        return State(LEFT if changes else state.setter, kept if changes else kept | state.kept & {register})
    reads, writes = touches(word)
    # A move of the argument: `move $s0, $a0`, and back.
    same = word >> 26 == 0 and word & 0x7FF in MOVE and (word >> 16) & 31 == 0 and bool(reads & state.kept)
    setter = (OWN if same else i) if register in writes else state.setter
    return State(setter, state.kept | writes if same else state.kept - writes)


def setters(code: Code, home: Place, call: int, register: Register) -> set[int]:
    """What can have set a register when the call at index CALL is made, over every way through the function."""
    words = code.words(home)
    # Where a jump through a table can go: after each instruction that does not go on to the next.
    cases = [i + 2 for i, w in enumerate(words) if w >> 16 == 0x1000 or w >> 26 == 2 or w >> 26 == 0 and w & 0x3F == 8]
    seen: set[tuple[int, State]] = set()
    todo = [(0, State(OWN, frozenset({register})))]
    out = set()
    while todo:
        i, state = todo.pop()
        if (i, state) in seen or i + 1 >= len(words):
            continue
        seen.add((i, state))
        word, op = words[i], words[i] >> 26
        slot = lambda s, i=i: step(code, home, words, i + 1, s, register)
        target = i + 1 + ((word & 0xFFFF) - ((word & 0x8000) << 1))
        if i == call:
            out.add(slot(state).setter)
        elif op == 3 or op == 0 and word & 0x3F == 9:
            todo.append((i + 2, step(code, home, words, i, slot(state), register)))
        elif op == 0 and word & 0x3F == 8:
            todo += [(case, slot(state)) for case in cases] if word != JR_RA else []
        elif op in BRANCHES or op == 1 or word >> 21 == BC1:
            likely = op >= 0x14 or op == 1 and word >> 16 & 2 or word >> 21 == BC1 and word >> 17 & 1
            todo.append((target, slot(state)))
            if word >> 16 != 0x1000:
                todo.append((i + 2, state if likely else slot(state)))
        elif op != 2:
            todo.append((i + 1, step(code, home, words, i, state, register)))
    return out


@dataclass
class Result:
    """What the proof saw."""
    checked: int = 0
    left_over: list[str] = field(default_factory=list)
    set_by_disc: list[str] = field(default_factory=list)


def compare(report: dict, prototypes: dict[str, Function], code: Code, skip: frozenset[int]) -> Result:
    """Every argument that the report says a call leaves out, in the home copy of its function."""
    out = Result()
    for kind in ("arguments_passed_through", "arguments_filled_with_zero"):
        for name, items in sorted(report[kind].items()):
            home = next((p for p in code.places.get(name, ()) if p[0] not in skip), None)
            if home is None:
                continue
            words = code.words(home)
            for callee, argument in sorted({m.groups() for m in map(ITEM.fullmatch, items) if m}):
                out.checked += 1
                register = register_of(prototypes[callee], int(argument))
                for i, word in enumerate(words):
                    to = code.place(home[0], called(word)) if word >> 26 == 3 else None
                    if to is None or callee not in code.at[to] or not code.reads(to, register):
                        continue
                    found = setters(code, home, i, register)
                    line = f"{name}\t{callee}\t{argument}\t{kind.split('_', 1)[1]}\t{home[0]}:{home[1] + 4 * i:08X}"
                    if places := sorted(k for k in found if k >= 0):
                        out.set_by_disc.append(f"{line}\tset at " + " ".join(f"{home[1] + 4 * k:08X}" for k in places))
                    elif LEFT in found:
                        out.left_over.append(f"{line}\tleft by a call")
    return out


def main(argv: list[str] | None = None) -> int:
    """The command line."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", type=Path, required=True, help="the game's hostgen.json")
    parser.add_argument("--program", type=Path, required=True, help="what translate.py --program-out wrote")
    parser.add_argument("--image", type=Path, required=True, help="the game's disc")
    parser.add_argument("--all", action="store_true", help="also print the registers that a call before left")
    parser.add_argument("generated", type=Path, help="the translation")
    args = parser.parse_args(argv)

    config = json.loads(args.game.read_text(encoding="utf-8"))
    asm = config["asm"]
    asm["retail"] = {**asm.get("retail", {}), "image": str(args.image.resolve())}
    program = pickle.loads(args.program.read_bytes())["program"]
    disc = asmc.retail_source(asm, program, Path())
    # hostgen.json "prefix": the generated C has it before every name, the report does not.
    prefix = config.get("prefix", "")
    at = {place: [name.removeprefix(prefix) for name in names]
          for place, names in read_tables(args.generated / "functions.c")[0].items()}
    prototypes = {name.removeprefix(prefix): f for name, f in read_prototypes(args.generated / "game_protos.h").items()}
    result = compare(json.loads((args.generated / "report.json").read_text(encoding="utf-8")),
                     prototypes, Code(disc, at, program.sizes),
                     programs.loaded_elsewhere(args.game))
    print("\n".join([*result.set_by_disc, *(result.left_over if args.all else ())]))
    print(f"argument_proof: {result.checked} arguments that the C leaves out: {len(result.set_by_disc)} that the disc's "
          f"code sets, {len(result.left_over)} that a call before left", file=sys.stderr)
    return 1 if result.set_by_disc else 0


if __name__ == "__main__":
    sys.exit(main())
