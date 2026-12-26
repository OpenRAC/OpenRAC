#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Checks tables/pal60.tsv against NTSC-U's disc without rac3_pal60.py's own rules.

PAL's code with the table's words in it and its NTSC-U twin are both followed instruction by
instruction: each number the code makes is taken to where it is used (a store and its offset, a
call's argument, a comparison, an operand), through whatever registers the two compilers chose. The
uses are lined up, and two numbers used in the same place must be the same, or differ in something
else than time. A pair still in the ratio of 50 to 60 Hz is printed, and so is a number both discs
shared before the table changed it, and a factor between the two rates that only PAL's code has.
The levels' own copies of the front end's functions are checked as well: a level runs those. KNOWN
holds the ones looked at, with why they stay.

    python3 port/trespasser/translator/match/rac3_pal60_check.py --source games/rac3/decomp

Exits with 1 when anything is left that KNOWN does not explain.
"""
from __future__ import annotations

import argparse
import difflib
import sys
from collections import Counter, defaultdict
from pathlib import Path
from typing import NamedTuple

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.match import rac3_pal60 as pal60  # noqa: E402
from translator.match.rac3_level_pairs import catalogue, elf_segments, level_file, words  # noqa: E402

MIXED = "other code there: the two numbers are not one"
# (function, offset of the number): why it is not NTSC-U's.
KNOWN = {
    ("func_L01_0030E630", 0x258): MIXED,
    ("func_L01_0034E080", 0x274): MIXED,
    ("func_L01_0034E080", 0x33C): MIXED,
    ("func_L01_0034E080", 0x3DC): MIXED,
    ("func_L30_003B3358", 0x3C): MIXED,
    ("func_L39_006C5540", 0x1C0): MIXED,
    ("func_L01_005003D0", 0x24D0): MIXED,
    ("func_L01_003241A0", 0x780): "5 ticks where NTSC-U has 6: PAL's code compares with the same register",
    ("func_L30_004AEF20", 0x160): "% 8 < 4 where NTSC-U has % 10 < 5: 4 is half of its 8",
}

SAVED = {*range(16, 24), 28, 29, 30}  # the registers a call keeps
ARGUMENTS = range(4, 12)
FLOAT_ARGUMENTS = range(12, 20)
STACK = 29
STORES = {0x28, 0x29, 0x2B, 0x3F}  # sb, sh, sw, sd
LOADS = {0x1A, 0x1B, 0x1E, *range(0x20, 0x28), 0x37}
EQUAL = {4, 5, 20, 21}  # beq, bne, beql, bnel
FAR = 200  # instructions after which a register is no longer taken for a call's argument


# The factors between the two rates, which PAL's code alone puts in: 5/6, 6/5 and their squares.
FACTORS = (5 / 6, 6 / 5, 25 / 36, 36 / 25)


class Use(NamedTuple):
    """A number where the code uses it."""
    how: tuple  # what uses it: lined up between the two discs
    value: float | None  # None for a call, which only lines the uses up
    made: int  # the index of the instruction that makes it
    at: int  # the index of the one that uses it


class Trace:
    """The numbers a function's registers hold, instruction by instruction, and their uses."""

    def __init__(self) -> None:
        self.general: dict[int, tuple[int, int | None]] = {0: (0, None)}
        self.floats: dict[int, tuple[float, int]] = {}
        self.uses: list[Use] = []

    def used(self, how: tuple, register: int, at: int) -> None:
        """Notes a use of the number a general register holds, if one is known."""
        value, made = self.general.get(register, (0, None))
        if made is not None:
            self.uses.append(Use(how, value, made, at))

    def float_used(self, how: tuple, register: int, at: int) -> None:
        """Notes a use of the number a float register holds, if one is known."""
        if register in self.floats:
            value, made = self.floats[register]
            self.uses.append(Use(how, value, made, at))

    def put(self, register: int | None, value: tuple[int, int | None] | None) -> None:
        """A general register gets VALUE, or something unknown."""
        if register and value is not None:
            self.general[register] = value
        elif register:
            self.general.pop(register, None)

    def called(self, at: int) -> None:
        """A call after its delay slot: its arguments are used, and what it may change is unknown."""
        for register in ARGUMENTS:
            if at - (self.general.get(register, (0, None))[1] or 0) < FAR:
                self.used(("argument", register), register, at)
        for register in FLOAT_ARGUMENTS:
            if at - self.floats.get(register, (0, 0))[1] < FAR:
                self.float_used(("float argument", register), register, at)
        self.uses.append(Use(("call",), None, at, at))
        self.general = {r: v for r, v in self.general.items() if r in SAVED or r == 0}
        self.floats = {r: v for r, v in self.floats.items() if r >= 20}

    def coprocessor(self, word: int, at: int) -> None:
        """A float instruction: moves, arithmetic on singles and conversions."""
        form, ft, fs, fd, function = (word >> 21) & 31, (word >> 16) & 31, (word >> 11) & 31, (word >> 6) & 31, word & 63
        if form == 0:  # mfc1
            self.put(ft, None)
        elif form == 4:  # mtc1
            value, made = self.general.get(ft, (None, None))
            if value is None:
                self.floats.pop(fs, None)
            else:
                self.floats[fs] = (pal60.as_float(value & 0xFFFFFFFF), at if made is None else made)
        elif form == 16 and function == pal60.MOV_S:
            if fs in self.floats:
                self.floats[fd] = self.floats[fs]
            else:
                self.floats.pop(fd, None)
        elif form == 16:
            if function < 4 or function >= 0x18:
                for register in (fs, ft):
                    self.float_used(("operand", function, register == fs), register, at)
            if function < 0x30:  # from there on it compares
                self.floats.pop(fd, None)
        elif form == 20:
            self.floats.pop(fd, None)

    def special(self, word: int, at: int) -> None:
        """A three-register instruction."""
        rs, rt, rd, function = (word >> 21) & 31, (word >> 16) & 31, (word >> 11) & 31, word & 63
        if function in (0x25, 0x2D) and rt == 0:  # or, daddu: a move
            self.put(rd, self.general.get(rs))
            return
        if function in (0x18, 0x19, 0x1A, 0x1B):  # mult, div
            self.used(("product", function), rs, at)
            self.used(("product", function), rt, at)
        elif function in (0x2A, 0x2B):  # slt
            self.used(("less", True), rs, at)
            self.used(("less", False), rt, at)
        if function != 8:  # jr
            self.put(rd, None)

    def step(self, word: int, at: int) -> None:
        """One instruction."""
        op, rs, rt = word >> 26, (word >> 21) & 31, (word >> 16) & 31
        low, offset = word & 0xFFFF, pal60.signed(word & 0xFFFF)
        field = "stack" if rs == STACK else offset
        if op == pal60.LUI:
            self.put(rt, (low << 16, at))
        elif op == pal60.ORI and rs in self.general:
            value, made = self.general[rs]
            self.put(rt, (value | low, at if rs == 0 else made))
        elif op == pal60.ADDIU and rs == 0:
            self.put(rt, (offset, at))
        elif op == pal60.SPECIAL:
            self.special(word, at)
        elif op == pal60.COP1:
            self.coprocessor(word, at)
        elif op in (pal60.SLTI, pal60.SLTIU):
            self.uses.append(Use(("less than",), offset, at, at))
            self.put(rt, None)
        elif op in EQUAL:
            self.used(("equal",), rs, at)
            self.used(("equal",), rt, at)
        elif op in STORES:
            self.used(("store", op, field), rt, at)
        elif op == pal60.SWC1:
            self.float_used(("float store", field), rt, at)
        elif op == pal60.LWC1:
            self.floats.pop(rt, None)
        elif op == pal60.MMI:
            self.put((word >> 11) & 31, None)
        elif op in LOADS or op in (pal60.ADDIU, pal60.ORI, 0x0C, 0x0E, 0x18, 0x19):
            self.put(rt, None)


def uses(code: list[int]) -> list[Use]:
    """The uses of the numbers CODE makes, in order."""
    trace = Trace()
    for at, word in enumerate(code):
        trace.step(word, at)
        if at and code[at - 1] >> 26 == pal60.JAL:
            trace.called(at)
    return trace.uses


def same(a: float, b: float) -> bool:
    """Whether two numbers are one, a float's last digits aside."""
    if isinstance(a, float) and isinstance(b, float):
        return abs(a - b) <= 1e-5 * max(abs(a), abs(b)) + 1e-12
    return a == b


def in_time(pal: float, us: float) -> bool:
    """Whether two numbers used in one place look like one time at 50 and at 60 Hz."""
    if isinstance(pal, float) or isinstance(us, float):
        return pal * us > 0 and (any(abs(pal / us / t - 1) < 0.012 or abs(us / pal / t - 1) < 0.012
                                     for t in pal60.RATIOS) or abs((pal - 1) - 1.2 * (us - 1)) < 1e-4)
    return abs(pal) > 2 and abs(us) > abs(pal) and abs(us - pal * 1.2) <= 1.01


def compare(before: list[int], after: list[int], us_code: list[int]) -> tuple[Counter, dict[int, str]]:
    """PAL's code before and after the table's words against its twin's: how many uses there are and
    how many are the same, and the numbers (by their instruction's index) that are not right."""
    ours, theirs = uses(after), uses(us_code)
    old = {(u.how, u.at): u.value for u in uses(before)}
    count: Counter = Counter()
    wrong: dict[int, str] = {}
    matcher = difflib.SequenceMatcher(None, [u.how for u in ours], [u.how for u in theirs], autojunk=False)
    for tag, i, j, k, l in matcher.get_opcodes():
        if tag != "equal":
            continue
        for p, u in zip(ours[i:j], theirs[k:l]):
            if p.value is None:
                continue
            count["uses"] += 1
            was = old.get((p.how, p.at))
            if same(p.value, u.value):
                count["same"] += 1
                count["made the same"] += was is not None and not same(was, p.value)
            elif in_time(p.value, u.value):
                wrong[p.made] = f"{p.value:.6g} in {p.how}, NTSC-U has {u.value:.6g}"
            elif was is not None and same(was, u.value):
                wrong[p.made] = f"{was:.6g} in {p.how} made {p.value:.6g}, NTSC-U has {u.value:.6g}"
    return count, wrong


def left_adds(after: list[int], us_code: list[int]) -> dict[int, str]:
    """The numbers added to another register that are still PAL's count of ticks, by their
    instruction's index: uses() follows a number that is set, not one that is added."""
    out: dict[int, str] = {}
    matcher = difflib.SequenceMatcher(None, [pal60.shape(w) for w in after], [pal60.shape(w) for w in us_code],
                                      autojunk=False)
    for i, j, n in matcher.get_matching_blocks():
        for k in range(i, i + n):
            word, theirs = after[k], us_code[j + k - i]
            if word >> 26 != pal60.ADDIU or word >> 16 != theirs >> 16 or (word >> 21) & 31 in (0, 28, 29):
                continue
            ours, new = pal60.signed(word & 0xFFFF), pal60.signed(theirs & 0xFFFF)
            made = pal60.set_before(after, k, (word >> 21) & 31)
            if ours != new and in_time(ours, new) and (made is None or after[made] >> 26 != pal60.LUI):
                out[k] = f"{ours} added, NTSC-U has {new}"
    return out


def rate_factors(code: list[int]) -> Counter:
    """How often the code makes each factor between the two rates (FACTORS)."""
    made = (n.value for n in pal60.numbers(code) if n.kind == pal60.FLOAT)
    return Counter(f for value in made for f in FACTORS if abs(value / f - 1) < 1e-5)


def pal_reader(source: Path):
    """A function that reads a PAL function's words: (program, name, bytes) -> words."""
    places = catalogue(source / "config/levels/functions.tsv")
    segments: dict = {}

    def read(program: str, name: str, size: int) -> list[int]:
        if program == "levels":
            # A copy of the front end's function has its first place in its name.
            level, address = (sorted(places[name][1].items())[0] if name in places
                              else (int(name[6:8]), int(name[9:], 16)))
            path = level_file(source / "baserom/levels", level)
        else:
            address, path = int(name.split("_")[1], 16), source / "baserom" / pal60.CORE[program]
        if path not in segments:
            segments[path] = elf_segments(path)
        return list(words(segments[path], address, size) or [])

    return read


def table_words(path: Path) -> dict[tuple[str, str], dict[int, int]]:
    """The table's words: {(program, function): {index: word}}."""
    out: dict[tuple[str, str], dict[int, int]] = defaultdict(dict)
    for line in path.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            program, name, offset, _, word, *_ = line.split("\t")
            out[program, name][int(offset, 16) // 4] = int(word, 16)
    return out


def main(argv: list[str] | None = None) -> int:
    """Print what the table leaves or makes wrong."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--source", type=Path, required=True, help="rac3-decomp with both discs' programs")
    args = ap.parse_args(argv)
    source = args.source.resolve()
    table, read = table_words(pal60.TABLE), pal_reader(source)
    shared = catalogue(source / "config/levels/functions.tsv")
    pairs = pal60.pairs(source)
    pairs += [("levels", pal60.level_copy(name, shared[name][1]), *rest) for program, name, *rest in pairs
              if program == "frontbin" and name in shared]
    total: Counter = Counter()
    left = 0
    for program, name, us_name, size, us_code in pairs:
        before = read(program, name, size)
        after = list(before)
        for k, word in table.get((program, name), {}).items():
            after[k] = word
        count, wrong = compare(before, after, list(us_code))
        total += count
        for factor, n in (rate_factors(after) - rate_factors(list(us_code))).items():
            left += 1
            print(f"{program} {name} ({us_name}): {factor:.6g} {n} more times than NTSC-U's")
        wrong = {**left_adds(after, list(us_code)), **wrong}
        for k, what in sorted(wrong.items()):
            if (name, 4 * k) not in KNOWN:
                left += 1
                print(f"{program} {name} + {4 * k:#x} ({us_name}): {what}")
    print(f"rac3_pal60_check: {total['uses']} uses of numbers, {total['same']} as NTSC-U's "
          f"({total['made the same']} by the table); {len(KNOWN)} known, {left} left")
    return 1 if left else 0


if __name__ == "__main__":
    sys.exit(main())
