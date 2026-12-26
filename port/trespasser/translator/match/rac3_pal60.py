#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Up Your Arsenal's PAL code at NTSC-U's 60 Hz: the immediates a 60 Hz PAL program needs.

The PAL game has a 60 Hz mode of its own (its state word 0x00143950 and the speed scales every level
load sets, func_L01_0044DF00), but about 2,700 of its functions keep a 50 Hz number in their code: a
timer of 150 ticks where NTSC-U's twin counts 180, a step of 1/50 s where NTSC-U's takes 1/60.
rac3-pal runs at 60 ticks a second in that mode, so those would run 1.2 times too fast. This writes
each such word, PAL's and the 60 Hz one, to port/game/rac3-pal/tables/pal60.tsv; hostgen's
"retail_patches" puts the new words into PAL's programs as it reads them from the player's disc, and
translates those functions from that code (asmc.retail_source).

Each function is compared with its NTSC-U twin (rac3-decomp's config/us/map.tsv, or the most alike
one, partners). A word is taken only where the twin bears it out: its number is in the ratio of the
two rates (6:5, squared or cubed for a rate's square or cube; a whole count rounded; a factor applied
each tick to the power of 5/6), never a load's or store's offset or an address. Twins of the same
size are compared word by word (timing_words); for others the runs of the same instructions are
matched (aligned_timing_words), then the order of their numbers and calls (number_words). PAL's code
also makes 50 Hz counts of NTSC-U's, whatever its mode, which are undone (fifths). A level function
is kept only where every PAL copy of it (the catalogue's places) has the same words there. The levels
carry their own copies of many of the front end's functions, and run those: each gets the same rows.

What these rules cannot decide was read by hand, both versions' C and code, and is in
port/game/rac3-pal/tables/pal60_by_hand.tsv with a reason a row; its rows go before the rules', and a
row whose word is PAL's own keeps it. rac3_pal60_check.py checks the table without any of this.

    python3 port/trespasser/translator/match/rac3_pal60.py --source games/rac3/decomp [--write]

Numbers the game reads as data are kept too, in port/game/rac3-pal/host/pal60_words.h, for the port
to set when a program or a level's settings are loaded (host/pal60_data.c): each program's data,
matched by the runs of words both discs' hold, and the levels' moby settings (the gameplay file's),
which the discs place alike. The multiplayer executable is on no map of the decompilation's: its
front end's code words are matched the same way, as program "mp_boot".

It needs both discs' programs in the decompilation's baserom/ (its setup's dumps) and both images.
"""
from __future__ import annotations

import argparse
import bisect
import difflib
import math
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path
from typing import NamedTuple

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.disc import retail  # noqa: E402
from translator.match.rac3_level_pairs import catalogue, elf_segments, level_file, words  # noqa: E402

PORT = Path(__file__).resolve().parents[3]
TABLE = PORT / "game/rac3-pal/tables/pal60.tsv"
HAND = PORT / "game/rac3-pal/tables/pal60_by_hand.tsv"
WORDS = PORT / "game/rac3-pal/host/pal60_words.h"
IMAGES = ("SCES_524.56.iso", "SCUS_973.53.iso")  # PAL's and NTSC-U's, in baserom/
# The core programs as rac3-decomp's baserom/ holds them.
CORE = {"boot_elf": "boot_elf.elf", "frontbin": "frontbin.elf", "i5bootn": "i5bootn.elf"}
LUI, ORI, ADDIU, SLTI, SLTIU = 0x0F, 0x0D, 0x09, 0x0A, 0x0B
JAL, LWC1, SWC1 = 0x03, 0x31, 0x39
# Instructions whose immediate is a memory offset: their differences are addresses or fields.
MEMORY = {0x1E, 0x1F, 0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x28, 0x29, 0x2B, 0x31, 0x35, 0x36, 0x37,
          0x39, 0x3D, 0x3E, 0x3F}
RATIOS = (1.2, 1.44, 1.728)
CLOSE = 0.002  # how near to one a lone number's ratio has to be (left_alone)
COP1 = 0x11
ADD_S, MUL_S, DIV_S, MOV_S = 0, 2, 3, 6  # its arithmetic on singles
# Instructions that set their rt: arithmetic with an immediate, and the loads.
SPECIAL, REGIMM, MMI, COPROCESSORS = 0x00, 0x01, 0x1C, (0x10, 0x11, 0x12)
WRITES = {*range(0x08, 0x10), 0x18, 0x19, 0x1A, 0x1B, 0x1E, *range(0x20, 0x28), 0x37}


def signed(value: int) -> int:
    """A 16-bit immediate as a signed number."""
    return value - 0x10000 if value & 0x8000 else value


def upper_float(value: int) -> float:
    """The float a lui's immediate is the upper half of."""
    return struct.unpack("<f", struct.pack("<I", value << 16))[0]


def in_ratio(pal: float, us: float, exact: bool) -> bool:
    """PAL's and NTSC-U's numbers in the ratio of 50 to 60 Hz (or its square or cube), either way.
    Without EXACT, a small count may be rounded (8 and 10, 17 and 20)."""
    if pal == 0 or us == 0 or (pal < 0) != (us < 0):
        return False
    r = abs(pal / us)
    if any(abs(r - t) < 0.012 * t or abs(r - 1 / t) < 0.012 / t for t in RATIOS):
        return True
    return not exact and max(abs(pal), abs(us)) <= 400 and (abs(pal * 6 - us * 5) <= 6 or abs(us * 6 - pal * 5) <= 6)


def whole_timing(pal: int, us: int) -> bool:
    """Whether two whole numbers are one count of ticks: NTSC-U's is 6:5 of PAL's, a small one
    rounded (8 and 10, 17 and 20). It only ever grows."""
    if pal * us <= 0 or abs(pal) < 2 or abs(us) <= abs(pal):
        return False
    return abs(us / pal - 1.2) < 0.012 or abs(us) <= 400 and abs(pal * 6 - us * 5) <= 6


def register_set(word: int) -> int | None:
    """The general register an instruction sets, or None: rd of a three-register one (MMI's too), rt
    of one with an immediate, of a load and of a move from a coprocessor."""
    op, rs, rt, rd = word >> 26, (word >> 21) & 31, (word >> 16) & 31, (word >> 11) & 31
    if op in (SPECIAL, MMI):
        return rd or None
    if op in WRITES or op in COPROCESSORS and rs in (0, 1, 2):
        return rt
    return None


def set_before(code: list[int], k: int, register: int) -> int | None:
    """The index of the last instruction before CODE[K] that sets REGISTER, or None."""
    return next((n for n in range(k - 1, -1, -1) if register_set(code[n]) == register), None)


def address_half(code: list[int], k: int) -> bool:
    """Whether the addiu at CODE[K] adds the lower half of an address: the last word that set the
    register it adds to is a lui."""
    at = set_before(code, k, (code[k] >> 21) & 31)
    return at is None or code[at] >> 26 == LUI  # with none, nothing shows what it is


def wide_number(code: list[int], k: int) -> tuple[int, int] | None:
    """The whole number the lui at CODE[K] makes with an ori (180000), and the ori's index; None for
    a float, an address (its lower half is an addiu's or a load's) or a lui alone."""
    rt = (code[k] >> 16) & 31
    if code[k] & 0xFFFF >= 0x200:
        return None
    for j in range(k + 1, min(k + 9, len(code))):
        if code[j] >> 26 == ORI and (code[j] >> 16) & 0x3FF == rt << 5 | rt:
            return (code[k] & 0xFFFF) << 16 | code[j] & 0xFFFF, j
        if register_set(code[j]) == rt:
            break
    return None


def wide_timing(pal: int, us: int) -> bool:
    """Whether two such numbers are one count of ticks: 6:5 itself, since a colour can be near it."""
    return pal > 0 and abs(us * 5 - pal * 6) <= 5


def whole_float(code: list[int], k: int) -> float:
    """The float the lui at CODE[K] makes, with the lower half an ori adds to its register in the
    next few instructions."""
    rt = (code[k] >> 16) & 31
    low = 0
    for word in code[k + 1:k + 9]:
        if word >> 26 == ORI and (word >> 21) & 31 == rt:
            low = word & 0xFFFF
            break
        if word >> 26 == LUI and (word >> 16) & 31 == rt:
            break
    return struct.unpack("<f", struct.pack("<I", (code[k] & 0xFFFF) << 16 | low))[0]


def float_timing(pal: float, us: float) -> bool:
    """Whether two floats that are not in the ratio itself are one timing number: a whole count of
    ticks, rounded (4 and 5, 17 and 20), or what a speed keeps each tick (0.9 and 0.916: the same
    after a second, so NTSC-U's is PAL's to the power of 5/6)."""
    if pal == int(pal) and us == int(us):
        return abs(us) > abs(pal) and in_ratio(pal, us, exact=False)
    return 0.3 < pal < us < 1 and abs(math.log(pal) / math.log(us) - 1.2) < 0.03


def timing_word(p: int, u: int, floats: set[int], whole: tuple[float, float] | None = None) -> str | None:
    """What PAL's word P is against NTSC-U's U, the same instruction: a 50 Hz number (what it is),
    an address or a field ("") or something else (None). FLOATS: the registers whose upper half
    is a timing float's. WHOLE: for a lui, both floats with their lower halves (whole_float)."""
    op = p >> 26
    if op != u >> 26:
        return None
    if op in (2, 3):  # j, jal: another place of the same callee
        return ""
    if (p >> 16) != (u >> 16):  # another register or another opcode
        return None
    pv, uv = p & 0xFFFF, u & 0xFFFF
    rs = (p >> 21) & 31
    if op == LUI:
        if in_ratio(upper_float(pv), upper_float(uv), exact=True):
            return f"float {upper_float(pv):.6g} -> {upper_float(uv):.6g}"
        if whole is not None and all(math.isfinite(f) for f in whole) and float_timing(*whole):
            return f"float {whole[0]:.6g} -> {whole[1]:.6g}"
        return "" if 0x10 <= pv < 0x200 and 0x10 <= uv < 0x200 else None  # an address's upper half
    if op == ORI and rs in floats:
        return f"its lower half {pv:#06x} -> {uv:#06x}"
    if op in (SLTI, SLTIU) or (op in (ADDIU, ORI) and rs == 0):
        return f"{signed(pv)} -> {signed(uv)}" if whole_timing(signed(pv), signed(uv)) else None
    if op == ADDIU and rs not in (28, 29) and abs(signed(uv) / (signed(pv) or 1) - 1.2) < 0.012:
        return f"{signed(pv)} -> {signed(uv)}"
    if op in MEMORY or op in (ADDIU, ORI):
        return ""  # an address's lower half or a moved field
    return None


def timing_words(pal: list[int], us: list[int], partial: bool = False) -> dict[int, tuple[int, str]] | None:
    """{word index: (NTSC-U's word, what it is)} for a pair whose words differ only in timing and in
    addresses, or None when anything else differs. With PARTIAL, a word that differs otherwise
    keeps PAL's and the others go on (aligned_timing_words)."""
    out: dict[int, tuple[int, str]] = {}
    floats: set[int] = set()  # the registers whose upper half is a timing float's
    lows: set[int] = set()  # the lower halves of whole numbers, taken with the upper ones
    for k, (p, u) in enumerate(zip(pal, us)):
        rt = (p >> 16) & 31
        if k in lows:
            continue
        if p >> 26 == LUI and p >> 16 == u >> 16:
            ours, theirs = wide_number(pal, k), wide_number(us, k)
            if ours and theirs and ours[1] == theirs[1] and wide_timing(ours[0], theirs[0]):
                what = f"{ours[0]} -> {theirs[0]}"
                out[k], out[ours[1]] = (u, what), (us[ours[1]], f"its lower half {what}")
                lows.add(ours[1])
                continue
        whole = (whole_float(pal, k), whole_float(us, k)) if p >> 26 == u >> 26 == LUI else None
        what = "" if p == u else timing_word(p, u, floats, whole)
        if p >> 26 == LUI:
            floats.discard(rt)
            if what:
                floats.add(rt)
        if what is None and not partial:
            return None
        if what:
            out[k] = (u, what)
    return out


def shape(word: int) -> int:
    """An instruction without its immediate or jump target: what aligned_timing_words matches."""
    op = word >> 26
    if op in (2, 3):
        return op << 26
    return word & 0xFFFF0000 if op else word


# How many numbers rounded to the ratio show that an aligned function's are timing: one may be
# another number, several are the tick counts of its animations.
ROUNDED_ENOUGH = 3


def aligned_timing_words(pal: list[int], us: list[int]) -> dict[int, tuple[int, str]]:
    """timing_words for a pair of other sizes or with other differences: the runs of the same
    instructions in both (difflib), each a PARTIAL pair. A function with no number in
    the ratio itself and fewer than ROUNDED_ENOUGH rounded ones is left out."""
    out: dict[int, tuple[int, str]] = {}
    matcher = difflib.SequenceMatcher(None, [shape(w) for w in pal], [shape(w) for w in us], autojunk=False)
    for i, j, n in matcher.get_matching_blocks():
        for k, found in (timing_words(pal[i:i + n], us[j:j + n], partial=True) or {}).items():
            out[i + k] = found
    numbers = [what for _, what in out.values() if " -> " in what and not what.startswith("its")]
    return out if len(numbers) >= ROUNDED_ENOUGH or any(map(exact_ratio, numbers)) else {}


def added_ticks(pal: list[int], us: list[int]) -> dict[int, tuple[int, str]]:
    """The counts of ticks PAL's code adds to another number (`timer + 17` where NTSC-U's has
    `timer + 20`), in the runs of the same instructions in both. Not the lower half of an address."""
    out: dict[int, tuple[int, str]] = {}
    matcher = difflib.SequenceMatcher(None, [shape(w) for w in pal], [shape(w) for w in us], autojunk=False)
    for i, j, n in matcher.get_matching_blocks():
        for k in range(i, i + n):
            word, theirs = pal[k], us[j + k - i]
            base = (word >> 21) & 31
            if word >> 26 != ADDIU or word >> 16 != theirs >> 16 or base in (0, 28, 29):
                continue
            at = set_before(pal, k, base)
            ours, new = signed(word & 0xFFFF), signed(theirs & 0xFFFF)
            if whole_timing(ours, new) and (at is None or pal[at] >> 26 != LUI):
                out[k] = (theirs, f"{ours} -> {new}")
    return out


def exact_ratio(what: str) -> bool:
    """Whether a timing word's numbers (what it is) are in the ratio itself, not rounded to it."""
    pal, _, us = what.removeprefix("float ").partition(" -> ")
    return in_ratio(float(pal), float(us), exact=True)


ALIKE = 0.64  # the least of two functions' instructions that are the same where they are one function
PARTNER_WORDS = 20  # shorter ones are alike by chance, so each of their instructions has to be
SHORTEST_PARTNER = 10


def partners(ours: dict, theirs: dict, in_order=None) -> dict[tuple[str, str], str]:
    """The NTSC-U function of each PAL one the map leaves without: the same program and a level both
    are in, most of the instructions the same (ALIKE), and no other one near as like it. Of several
    that are, the one in the most of its levels, then the one between its neighbours' own pairs in
    the most levels (IN_ORDER(name, NTSC-U name): in how many). OURS and THEIRS: {(program, name):
    (words, levels)}."""
    def kinds(of: dict) -> dict:
        return {at: ([shape(w) for w in code], levels) for at, (code, levels) in of.items()
                if code and len(code) >= SHORTEST_PARTNER}

    theirs = kinds(theirs)
    counts = {at: Counter(code) for at, (code, _) in theirs.items()}
    out = {}
    for (prog, name), (code, levels) in kinds(ours).items():
        mine, likes = Counter(code), []
        for (us_prog, us_name), (us_code, us_levels) in theirs.items():
            both = len(code) + len(us_code)
            if us_prog != prog or levels and not levels & us_levels:
                continue
            if 2 * (mine & counts[us_prog, us_name]).total() < ALIKE * both:
                continue
            likes.append((difflib.SequenceMatcher(None, code, us_code, autojunk=False).ratio(), us_name))
        likes.sort(reverse=True)
        least = ALIKE if len(code) >= PARTNER_WORDS else 1.0
        likes = [us_name for ratio, us_name in likes if ratio >= least and likes[0][0] - ratio <= 0.05]
        for rank in (lambda us_name: len(levels & theirs[prog, us_name][1]),
                     lambda us_name: in_order(name, us_name) if in_order and levels else 0):
            ranks = {us_name: rank(us_name) for us_name in likes} if len(likes) > 1 else {}
            likes = [us_name for us_name in likes if not ranks or ranks[us_name] == max(ranks.values())]
        if len(likes) == 1:
            out[prog, name] = likes[0]
    return out


def order_of(table: list[list[str]], pal_cat: dict, us_cat: dict):
    """In how many levels an NTSC-U function lies between the pairs of a PAL one's neighbours
    (partners' IN_ORDER), by the map's own pairs: both discs' levels have the code in nearly one
    order."""
    known: dict[int, list[tuple[int, int]]] = {}
    for cols in table:
        if cols[1] == "levels" and cols[0] in pal_cat and cols[2] in us_cat:
            us_places = us_cat[cols[2]][1]
            for level, address in pal_cat[cols[0]][1].items():
                if level in us_places:
                    known.setdefault(level, []).append((address, us_places[level]))
    for places in known.values():
        places.sort()

    def in_order(name: str, us_name: str) -> int:
        us_places, count = us_cat.get(us_name, (0, {}))[1], 0
        for level, address in pal_cat.get(name, (0, {}))[1].items():
            places = known.get(level, [])
            at = bisect.bisect(places, (address, 0))
            if level in us_places and 0 < at < len(places):
                count += places[at - 1][1] <= us_places[level] <= places[at][1]
        return count

    return in_order


def pairs(source: Path) -> list[tuple[str, str, str, int, list[int]]]:
    """rac3-decomp's `differs` pairs, and those it has no pair for (partners): program, PAL name,
    NTSC-U name, PAL's size and NTSC-U's words (of their own size)."""
    pal_cat = catalogue(source / "config/levels/functions.tsv")
    us_cat = catalogue(source / "config/us/levels/functions.tsv")
    us_sizes = {}
    for line in (source / "config/us/inventory.tsv").read_text().splitlines():
        cols = line.split("\t")
        if not line.startswith("#") and len(cols) >= 4:
            us_sizes[(cols[0], int(cols[2], 16))] = int(cols[3])
    segs: dict[tuple[str, int], list] = {}

    def program(version: str, name: str, level: int = -1) -> list:
        key = (version + name, level)
        if key not in segs:
            folder = source / "baserom" / ("us" if version == "us" else "")
            path = level_file(folder / "levels", level) if level >= 0 else folder / CORE[name]
            segs[key] = elf_segments(path) if path is not None and path.is_file() else []
        return segs[key]

    def pal_words(prog: str, name: str, size: int) -> list[int] | None:
        if prog != "levels":
            return words(program("pal", prog), int(name.split("_")[1], 16), size)
        level, address = min(pal_cat.get(name, (0, {}))[1].items(), default=(-1, 0))
        return words(program("pal", prog, level), address, size) if level >= 0 else None

    def only_us(prog: str, place: str, size: int) -> list[int] | None:
        level, _, address = place.rpartition(":")
        return words(program("us", prog, int(level) if level else -1), int(address, 16), size)

    out = []
    table = [line.split("\t") for line in (source / "config/us/map.tsv").read_text().splitlines()
             if not line.startswith("#")]
    # The multiplayer executable's rows (program mp_core, since rac3-decomp carries it to NTSC-U)
    # are not read here: its words are matched from the two discs' programs (mp_boot_words).
    table = [cols for cols in table if len(cols) >= 7 and (cols[1] in CORE or cols[1] == "levels")]
    # The functions the map has no pair for, each disc's: matched by their instructions. (One may be
    # there twice, its C with a pair and a draft without.)
    paired = {(c[1], c[0]) for c in table if c[2] != "-"}
    ours = {(c[1], c[0]): (pal_words(c[1], c[0], int(c[4])), {level for level in pal_cat.get(c[0], (0, {}))[1]})
            for c in table if c[0] != "-" and c[6] in ("none", "near") and (c[1], c[0]) not in paired}
    theirs = {(c[1], c[2]): (only_us(c[1], c[3], int(c[4])), {level for level in us_cat.get(c[2], (0, {}))[1]})
              for c in table if c[0] == "-"}
    for (prog, name), us_name in partners(ours, theirs, order_of(table, pal_cat, us_cat)).items():
        code, us_code = ours[prog, name][0], theirs[prog, us_name][0]
        out.append((prog, name, us_name, 4 * len(code), us_code))
    for cols in table:
        if cols[6] != "differs":
            continue
        name, prog, us_name, place, size = cols[0], cols[1], cols[2], cols[3], int(cols[4])
        if prog == "levels":
            level, _, address = place.partition(":")
            us_size = us_cat.get(us_name, (0, {}))[0]
            us_words = words(program("us", prog, int(level)), int(address, 16), us_size) if us_size else None
            if name not in pal_cat:
                continue
        else:
            us_size = us_sizes.get((prog, int(place, 16)))
            us_words = words(program("us", prog), int(place, 16), us_size) if us_size else None
        if us_words is not None:
            out.append((prog, name, us_name, size, us_words))
    return out


def by_hand() -> dict[str, dict[int, tuple[int, int, str]]]:
    """pal60_by_hand.tsv: each function's words by their index: PAL's, the 60 Hz one, what it is."""
    out: dict[str, dict[int, tuple[int, int, str]]] = defaultdict(dict)
    for line in HAND.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            name, at, old, word, what, _ = line.split("\t")
            out[name][int(at, 16) // 4] = (int(old, 16), int(word, 16), what)
    return out


def level_copy(name: str, places: dict[int, int]) -> str:
    """The name of the levels' own copy of the front end's function NAME: its first place's, as
    hostgen names it (program.read_places, "place_kinds_as_levels")."""
    level, address = min(places.items())
    return f"func_L{level:02d}_{address:08X}"


def rows(source: Path) -> tuple[list[list[str]], Counter]:
    """The table's rows (pal60.tsv) and a count of why the other pairs were left out."""
    pal_cat = catalogue(source / "config/levels/functions.tsv")
    seen: Counter = Counter()
    out = []
    segs: dict[tuple[str, int], list] = {}

    def pal_program(name: str, level: int = -1) -> list:
        key = (name, level)
        if key not in segs:
            path = level_file(source / "baserom/levels", level) if level >= 0 else source / "baserom" / CORE[name]
            segs[key] = elf_segments(path) if path is not None and path.is_file() else []
        return segs[key]

    done = set()
    hand = by_hand()
    for prog, name, us_name, size, us_words in pairs(source):
        if prog == "levels":
            places = sorted(pal_cat[name][1].items())
            copies = [words(pal_program(prog, level), address, size) for level, address in places]
        else:
            copies = [words(pal_program(prog), int(name.split("_")[1], 16), size)]
        if not copies or any(c is None for c in copies):
            seen["not read"] += 1
            continue
        done.add((prog, name))
        found = timing_words(copies[0], us_words) if len(us_words) == len(copies[0]) else None
        kind = "timing"
        if found is None:
            found, kind = aligned_timing_words(copies[0], us_words), "timing, aligned"
            code = list(copies[0])
            found = twin_words(code, us_words, found, whole=name in READ)
        found = {**added_ticks(list(copies[0]), list(us_words)), **found}
        own = hand.pop(name, {})
        if not found and not own and kind == "timing, aligned":
            seen["other differences"] += 1
            continue
        if not found and not own:
            seen["addresses only"] += 1
            continue
        # Each copy is the same code at another place: its addresses may differ, its timing words not.
        found = {k: v for k, v in found.items() if not (
            copies[0][k] >> 26 == ADDIU and (copies[0][k] >> 21) & 31 and address_half(list(copies[0]), k))}
        other = {k for k in found if any(c[k] != copies[0][k] for c in copies[1:])}
        if other:
            seen["its PAL copies differ there"] += len(other)
            found = {k: v for k, v in found.items() if k not in other}
        for k, (old, word, what) in own.items():
            if (other := next((c[k] for c in copies if c[k] != old), None)) is not None:
                raise SystemExit(f"rac3_pal60: {HAND.name} has {old:08X} at {name} + {4 * k:#x}, PAL's disc {other:08X}")
            if word == old:  # stays PAL's, whatever the rules say
                found.pop(k, None)
            else:
                found[k] = (word, what)
        seen[kind] += 1
        found_rows = [[prog, name, f"{4 * k:X}", f"{copies[0][k]:08X}", f"{word:08X}", us_name, what]
                      for k, (word, what) in sorted(found.items())]
        out += found_rows
        # The levels carry copies of the front end's functions, which run there in its place.
        if prog == "frontbin" and found and name in pal_cat:
            places = pal_cat[name][1]
            for level, address in places.items():
                copy = words(pal_program("levels", level), address, size)
                if copy is None or any(copy[k] != copies[0][k] for k in found):
                    raise SystemExit(f"rac3_pal60: level {level}'s copy of {name} is not the front end's code")
            seen["levels' copies"] += 1
            out += [["levels", level_copy(name, places), *row[2:]] for row in found_rows]
    # The functions with no twin: only what needs none. (One that is the same on both discs has none
    # of PAL's counts.)
    alone = {cols[0] for line in (source / "config/us/map.tsv").read_text().splitlines()
             if len(cols := line.split("\t")) >= 7 and cols[1] == "levels" and cols[6] in ("none", "near")}
    for name, (size, at) in pal_cat.items():
        if name not in alone:
            continue
        copies = [words(pal_program("levels", level), address, size) for level, address in sorted(at.items())]
        if ("levels", name) in done or not copies or any(c is None for c in copies):
            continue
        found = fifths(copies[0])
        for k, (old, word, what) in hand.pop(name, {}).items():
            if copies[0][k] != old:
                raise SystemExit(f"rac3_pal60: {HAND.name} has {old:08X} at {name} + {4 * k:#x}, "
                                 f"PAL's disc {copies[0][k]:08X}")
            found[k] = (word, what)
        if found and all(c[k] == copies[0][k] for c in copies for k in found):
            seen["timing, no twin"] += 1
            out += [["levels", name, f"{4 * k:X}", f"{copies[0][k]:08X}", f"{word:08X}", "-", what]
                    for k, (word, what) in sorted(found.items())]
    if hand:
        raise SystemExit(f"rac3_pal60: {HAND.name}'s functions have no NTSC-U twin: {', '.join(sorted(hand))}")
    return out, seen


# The numbers of a function's code, for twins whose instructions do not line up.
FLOAT, WHOLE, WIDE, COMPARED, CALL = "float", "li", "lui and ori", "slti", "call"
SLL, ADDU, SUBU, MULT, DIV, DIVU = 0x00, 0x21, 0x23, 0x18, 0x1A, 0x1B  # SPECIAL's (and MMI's) functions
# Functions read in both versions: their numbers differ in nothing but timing, and too many of them
# for the numbers round each to agree (two particles' lives and what is divided by them).
READ = {"func_L01_004632D0", "func_L01_00466B78"}
NEAR = 12  # numbers apart that the compiler may have moved one by
CELLS = 12_000_000  # of the two lists' table: the largest pair (the hero's update) has 3.3 million


class Number(NamedTuple):
    """A number the code makes, or a call (which lines the numbers up)."""
    kind: str
    value: float
    at: int  # the index of its instruction (a float's lui)
    low: int | None = None  # its ori's


def numbers(code: list[int]) -> list[Number]:
    """The numbers CODE makes and its calls, in order."""
    out = []
    for k, word in enumerate(code):
        op, rs, rt, value = word >> 26, (word >> 21) & 31, (word >> 16) & 31, word & 0xFFFF
        if op == 3:
            out.append(Number(CALL, 0, k))
        elif op == LUI and (wide := wide_number(code, k)) is not None:
            out.append(Number(WIDE, wide[0], k, wide[1]))
        elif op == LUI and not 0x10 <= value < 0x200:
            low = None
            for j in range(k + 1, min(k + 9, len(code))):
                if code[j] >> 26 == ORI and (code[j] >> 16) & 0x3FF == rt << 5 | rt:
                    low = j
                    break
                if code[j] >> 26 in (LUI, ADDIU, ORI) and (code[j] >> 16) & 31 == rt:
                    break
            made = as_float(value << 16 | (code[low] & 0xFFFF if low is not None else 0))
            if math.isfinite(made):
                out.append(Number(FLOAT, made, k, low))
        elif op in (SLTI, SLTIU):
            out.append(Number(COMPARED, signed(value), k))
        elif op in (ADDIU, ORI) and rs == 0:
            out.append(Number(WHOLE, signed(value), k))
    return out


def number_timing(p: Number, u: Number) -> bool:
    """Whether PAL's number P and NTSC-U's U are one timing number. A whole one only grows, by the
    ratio itself: the smaller of PAL's 6 and 5 is its own choice between its two modes."""
    if p.kind != u.kind or p.kind == CALL:
        return False
    if p.kind == FLOAT:
        # (n * 5 + 2) / 6, made by the compiler.
        fifth = u.value > 2 and abs(p.value - (u.value * 5 + 2) / 6) < 1e-4
        return abs(p.value) > 1e-6 and (fifth or in_ratio(p.value, u.value, exact=True)
                                        or float_timing(p.value, u.value))
    return (wide_timing if p.kind == WIDE else whole_timing)(int(p.value), int(u.value))


def line_up(pal: list[Number], us: list[Number]) -> list[tuple[int, int]]:
    """The pairs (in PAL, in US) of the cheapest way to line the two lists up: the same number
    costs nothing, a timing number little, another one more, and one left alone less than that."""
    alone = 2
    above = [k * alone for k in range(len(us) + 1)]
    steps = []
    for i, p in enumerate(pal):
        row, step = [(i + 1) * alone], bytearray(len(us) + 1)
        for j, u in enumerate(us):
            if p.kind != u.kind:
                cost = 9
            elif p.value == u.value:
                cost = 0
            else:
                cost = 1 if number_timing(p, u) else 3
            both, up, left = above[j] + cost, above[j + 1] + alone, row[j] + alone
            best = min(both, up, left)
            step[j + 1] = 0 if both == best else 1 if up == best else 2
            row.append(best)
        steps.append(step)
        above = row
    out = []
    i, j = len(pal), len(us)
    while i and j:
        step = steps[i - 1][j]
        if step == 0:
            out.append((i - 1, j - 1))
        i -= step != 2
        j -= step != 1
    return out[::-1]


def set_number(code: list[int], number: Number, value: float) -> dict[int, tuple[int, str]]:
    """The words that make NUMBER another value, as timing_words gives them. A float that one lui
    makes takes the nearest one a lui can."""
    if number.kind not in (FLOAT, WIDE):
        what = f"{number.value:.0f} -> {value:.0f}"
        return {number.at: (code[number.at] & 0xFFFF0000 | int(value) & 0xFFFF, what)}
    bits = float_bits(value) if number.kind == FLOAT else int(value)
    if number.low is None:
        bits = bits + 0x8000 & 0xFFFF0000
    what = (f"float {number.value:.6g} -> {as_float(bits):.6g}" if number.kind == FLOAT
            else f"{number.value:.0f} -> {value:.0f}")
    out = {number.at: (code[number.at] & 0xFFFF0000 | bits >> 16, what)}
    if number.low is not None:
        out[number.low] = (code[number.low] & 0xFFFF0000 | bits & 0xFFFF,
                           f"its lower half {code[number.low] & 0xFFFF:#06x} -> {bits & 0xFFFF:#06x}")
    return out


def number_words(code: list[int], us_code: list[int],
                 done: frozenset[int] = frozenset(), whole: bool = False) -> dict[int, tuple[int, str]]:
    """timing_words for twins whose instructions do not line up (NTSC-U's 1.0 needs one less than
    PAL's 1.44): their numbers and calls do. A number is taken where those round it agree; one
    both compilers placed apart where no other is like it; and a factor of 1.2 or its square that
    only PAL has is NTSC-U's 1.0, which its compiler left out. DONE: the words that are NTSC-U's
    already. WHOLE: the lists are the same but for timing (READ)."""
    pal, us = numbers(code), numbers(us_code)
    if len(pal) * len(us) > CELLS:
        return {}
    pairs = line_up(pal, us)
    if not whole and len(pairs) < 0.9 * max(len(pal), len(us)):
        return {}
    same = [pal[i].kind == us[j].kind and pal[i].value == us[j].value for i, j in pairs]
    timing = [pal[i].at not in done and number_timing(pal[i], us[j]) for i, j in pairs]
    out: dict[int, tuple[int, str]] = {}
    for n, (i, j) in enumerate(pairs):
        if not timing[n] and (not whole or same[n] or pal[i].kind != us[j].kind):
            continue
        near = [k for k in range(max(0, n - 3), min(len(pairs), n + 4)) if k != n]
        good = 3 * sum(same[k] or timing[k] for k in near) >= 2 * len(near)
        # Two neighbours in the other order look like a number and its ratio.
        swapped = any(us[pairs[k][1]].value == pal[i].value != pal[pairs[k][0]].value
                      or pal[pairs[k][0]].value == us[j].value != us[pairs[k][1]].value for k in near)
        if whole or good and not swapped:
            out.update(set_number(code, pal[i], us[j].value))
    # The numbers left alone, by where they would be in NTSC-U's list.
    ours = {i: j for i, j in pairs}
    theirs = {j for _, j in pairs}
    alone = [j for j in range(len(us)) if j not in theirs and us[j].kind == FLOAT]
    place = 0
    for i, p in enumerate(pal):
        place = ours.get(i, place)
        if i in ours or p.kind != FLOAT or p.at in done:
            continue
        moved = [j for j in alone if abs(j - place) <= NEAR and us[j].value == p.value]
        like = [j for j in alone if abs(j - place) <= NEAR and number_timing(p, us[j])]
        if moved:
            alone.remove(moved[0])
        elif len({us[j].value for j in like}) == 1:
            out.update(set_number(code, p, us[like[0]].value))
            alone.remove(like[0])
        # Where NTSC-U's has one alone too, which of PAL's are factors is not known.
        elif (any(abs(p.value - ratio) < 1e-5 for ratio in RATIOS)
              and all(us[j].value != p.value for j in alone)):
            out.update(set_number(code, p, 1.0))
    return out


FORMULA = 24  # instructions back that the parts of `n * 5 + 2` are looked for in
FLOATS = {0x31, 0x35, 0x36, 0x39, 0x3D, 0x3E}  # the loads and stores of other registers than these
CALLERS = {*range(1, 16), 24, 25}  # the registers a call does not keep


def is_branch(word: int) -> bool:
    """Whether an instruction is a branch to a place its immediate states."""
    op = word >> 26
    return op in (REGIMM, 4, 5, 6, 7, 20, 21, 22, 23) or op in COPROCESSORS and (word >> 21) & 31 == 8


def reached(code: list[int], k: int) -> list[int]:
    """The instructions the value CODE[K] sets can reach, along the branches and up to where its
    register is set again (that one too) or a call the register does not outlive."""
    register = register_set(code[k])
    seen: set[int] = set()
    ahead = [k + 1]
    if k and is_branch(code[k - 1]):  # set in a delay slot: the branch's way too
        ahead.append(k + signed(code[k - 1] & 0xFFFF))
    while ahead:
        j = ahead.pop()
        if j in seen or not 0 <= j < len(code):
            continue
        seen.add(j)
        x = code[j]
        op, rs, rt, function = x >> 26, (x >> 21) & 31, (x >> 16) & 31, x & 0x3F
        branch = is_branch(x)
        call = op == 3 or op == SPECIAL and function == 9
        leaves = op == 2 or op == SPECIAL and function == 8
        if branch or call or leaves:
            seen.add(j + 1)  # the delay slot runs on either way
            if j + 1 < len(code) and register_set(code[j + 1]) == register:
                continue
            if branch:
                ahead.append(j + 1 + signed(x & 0xFFFF))
            if not (leaves or call and register in CALLERS or op == 4 and rs == rt):
                ahead.append(j + 2)
        elif register_set(x) != register:
            ahead.append(j + 1)
    return sorted(j for j in seen if j < len(code))


def is_fifth(code: list[int], add: int) -> bool:
    """Whether CODE[ADD] is the `addiu 2` that ends a number times 5 and 2 more (n * 4 + n, n * 16 - n
    or a multiplication, then the 2). The number's own words are looked for in the few before, since
    a branch can lie between."""
    if code[add] >> 26 != ADDIU or code[add] & 0xFFFF != 2:
        return False
    product = set_before(code, add, (code[add] >> 21) & 31)
    if product is None or code[product] >> 26 not in (SPECIAL, MMI):
        return False
    word = code[product]
    function, of = word & 0x3F, ((word >> 21) & 31, (word >> 16) & 31)
    for before in code[max(0, product - FORMULA):product]:
        if register_set(before) not in of:
            continue
        shifted = (before >> 6) & 31 if before >> 26 == SPECIAL and before & 0x3F == SLL and before else 0
        if (function == ADDU and shifted == 2 or function == SUBU and shifted == 4
                or function == MULT and before >> 26 in (ADDIU, ORI) and before & 0x03E0FFFF in (5, 15)):
            return True
    return False


def dividends(code: list[int], k: int) -> list[int]:
    """The instructions whose value the division at CODE[K] can divide: the last one before it that
    sets its dividend, and any other that reaches it along a branch."""
    register = (code[k] >> 21) & 31
    last = set_before(code, k, register)
    return [n for n, word in enumerate(code)
            if register_set(word) == register and (n == last or k in reached(code, n))]


def sixfold(code: list[int], add: int) -> dict[int, tuple[int, str]]:
    """For a conversion whose 6 the code needs for more: its `n * 5 + 2`, whose `addiu 2` is at ADD,
    made `n * 5 + n`, so that the division by 6 gives n. {} where n is gone by then."""
    total = (code[add] >> 21) & 31
    product = set_before(code, add, total)
    word = code[product]
    for number, other in (((word >> 21) & 31, (word >> 16) & 31), ((word >> 16) & 31, (word >> 21) & 31)):
        shift = set_before(code, product, other)
        if (word & 0x3F == ADDU and number not in (total, other) and shift is not None
                and code[shift] & 0xFC0007FF == 2 << 6 and (code[shift] >> 16) & 31 == number
                and all(register_set(x) != number for x in code[shift + 1:add])):
            made = total << 21 | number << 16 | ((code[add] >> 16) & 31) << 11 | ADDU
            return {add: (made, "n * 5 + 2 -> n * 6")}
    return {}


def float_set(word: int) -> int | None:
    """The float register WORD writes, if any."""
    op, form = word >> 26, (word >> 21) & 31
    if op == LWC1:
        return (word >> 16) & 31
    if op != COP1 or form not in (4, 16, 20) or form == 16 and word & 0x3F >= 0x30:
        return None  # (from 0x30 on it compares)
    return (word >> 11) & 31 if form == 4 else (word >> 6) & 31


def float_before(code: list[int], k: int, register: int) -> int | None:
    """The last instruction before K that writes the float REGISTER; a call writes those below f20."""
    for j in range(k - 1, -1, -1):
        if float_set(code[j]) == register:
            return j
        if register < 20 and j < k - 1 and code[j] >> 26 == JAL:
            return None
    return None


def float_reads(code: list[int], k: int, register: int) -> set[int]:
    """The instructions after K that read what it left in the float REGISTER, up to the next write."""
    out = set()
    for j in range(k + 1, len(code)):
        x = code[j]
        if (x >> 21 == COP1 << 5 | 16 and register in ((x >> 11) & 31, (x >> 16) & 31)
                or x >> 21 == COP1 << 5 and (x >> 11) & 31 == register
                or x >> 26 == SWC1 and (x >> 16) & 31 == register):
            out.add(j)
        if float_set(x) == register or register < 20 and x >> 26 == JAL:
            break
    return out


def float_fifths(code: list[int]) -> dict[int, tuple[int, str]]:
    """Floats' `x * 5 / 6` and `(x * 5 + 2) / 6` as x: their arithmetic made moves, since the 5, the
    2 and the 6 are often in registers that other code reads too."""
    made = {n.at: n.value for n in numbers(code) if n.kind == FLOAT}

    def value(k: int, register: int) -> float | None:
        """The number in the float REGISTER at K, if the code makes one there."""
        at = float_before(code, k, register)
        if at is None or code[at] >> 21 != COP1 << 5 | 4:
            return None
        lui = LUI << 10 | (code[at] >> 16) & 31
        return made.get(next((j for j in range(at - 1, -1, -1) if code[j] >> 16 & ~(31 << 5) == lui), None))

    def operand(k: int | None, function: int, number: int, after: int | None = None) -> int | None:
        """What the instruction at K computes with NUMBER, if it is that FUNCTION and only the one
        at AFTER reads its result."""
        if k is None or code[k] >> 21 != COP1 << 5 | 16 or code[k] & 0x3F != function:
            return None
        if after is not None and float_reads(code, k, (code[k] >> 6) & 31) != {after}:
            return None
        left, right = (code[k] >> 11) & 31, (code[k] >> 16) & 31
        if value(k, right) == number:
            return left
        return right if function != DIV_S and value(k, left) == number else None

    out: dict[int, tuple[int, str]] = {}
    for k in range(len(code)):
        if (product := operand(k, DIV_S, 6)) is None:
            continue
        steps = [(k, product, "x / 6 -> x")]
        before = float_before(code, k, product)
        if (rest := operand(before, ADD_S, 2, k)) is not None:
            steps.append((before, rest, "x + 2 -> x"))
            before = float_before(code, before, rest)
        if (x := operand(before, MUL_S, 5, steps[-1][0])) is not None:
            for at, register, what in [*steps, (before, x, "x * 5 -> x")]:
                out[at] = (COP1 << 26 | 16 << 21 | register << 11 | code[at] & 31 << 6 | MOV_S, what)
    return out


def fifths(code: list[int]) -> dict[int, tuple[int, str]]:
    """PAL's counts of NTSC-U's ticks made 50 Hz ones in the code, whatever its mode: `(n * 5 + 2) / 6`
    (and floats' `x * 5 / 6`, `(x * 5 + 2) / 6`), which NTSC-U's has nowhere. Divided by 5 it is n.
    A 6 that is for anything else (`n % 6`, `limit * 7 / 6`) stays, and so do one that is for both and
    every other 6 that divides in the same place: sixfold changes their dividends instead."""
    divisions: dict[int, set[int]] = {}  # each 6's conversions
    adds: dict[int, list[int]] = {}  # each conversion's dividends
    stay: set[int] = set()
    for k, word in enumerate(code):
        if word >> 26 not in (ADDIU, ORI) or word & 0x03E0FFFF != 6:
            continue
        register = (word >> 16) & 31
        divisions[k] = set()
        for j in reached(code, k):
            x = code[j]
            op, rs, rt, function = x >> 26, (x >> 21) & 31, (x >> 16) & 31, x & 0x3F
            if op in (SPECIAL, MMI) and function in (DIV, DIVU) and rt == register:
                adds.setdefault(j, dividends(code, j))
                if adds[j] and all(is_fifth(code, add) for add in adds[j]):
                    divisions[k].add(j)
                else:
                    stay.add(k)
            elif x and op not in (2, 3, LUI, *COPROCESSORS) and (
                    rs == register or rt == register and op not in (REGIMM, *FLOATS) and register_set(x) != register
                    or rt == register and op in (SPECIAL, MMI)):
                stay.add(k)
    # Places that share a division, or a dividend, have to agree on the divisor.
    while True:
        by_six = {j for k in stay for j in divisions[k]}
        kept = {add for j in by_six for add in adds[j]}
        more = {k for k, of in divisions.items() if any(kept & set(adds[j]) for j in of)} - stay
        if not more:
            break
        stay |= more
    out = {k: (code[k] & 0xFFFF0000 | 5, "6 -> 5") for k, of in divisions.items() if of and k not in stay}
    for add in sorted(kept):
        out.update(sixfold(code, add))
    return out | float_fifths(code)


def confirmed(code: list[int], us_code: list[int], found: dict[int, tuple[int, str]],
              sure: dict[int, tuple[int, str]]) -> dict[int, tuple[int, str]]:
    """The words of FOUND that NTSC-U's numbers bear out, beside those of SURE: its code makes the
    new number, and the old one less often than PAL's still does. So a number both games have stays,
    whatever its ratio to another one is."""
    def count(of: list[int]) -> Counter:
        return Counter((n.kind, n.value) for n in numbers(of))

    out = dict(sure)
    now = list(code)
    for k, (word, _) in sure.items():
        now[k] = word
    ours, theirs = count(now), count(us_code)
    waiting = []
    for number in numbers(now):
        words = {k: found[k] for k in (number.at, number.low) if k in found and k not in sure}
        if words:
            changed = list(now)
            for k, (word, _) in words.items():
                changed[k] = word
            waiting.append((number, next(n for n in numbers(changed) if n.at == number.at), words))
    # Again while any is borne out: a 50 that is 60 shows only once the 42 beside it is 50.
    taken = True
    while taken:
        taken = False
        for entry in list(waiting):
            number, new, words = entry
            old, made = (number.kind, number.value), (new.kind, new.value)
            # The nearest a lone lui comes to a number that takes two.
            near = any(kind == FLOAT and abs(value - new.value) <= abs(new.value) / 256
                       for kind, value in theirs) if new.kind == FLOAT else False
            if ours[old] > theirs[old] and (theirs[made] or near):
                out |= words
                ours[old] -= 1
                ours[made] += 1
                waiting.remove(entry)
                taken = True
    # What is no number of its own: an amount added to a register.
    makers = {k for n in numbers(now) for k in (n.at, n.low)}
    return {k: v for k, v in found.items() if k not in makers and not address_half(code, k)} | out


def twin_words(code: list[int], us_code: list[int], runs: dict[int, tuple[int, str]],
               whole: bool) -> dict[int, tuple[int, str]]:
    """What each way finds for twins that differ in more than timing: fifths, number_words, and what
    the runs of the same instructions show (RUNS, aligned_timing_words's) where those two say
    nothing. Each word is set once, from PAL's: its 4 that is 5 now is not its 5 that is 6."""
    out = fifths(code)
    now = list(code)
    for k, (word, _) in out.items():
        now[k] = word
    undone = out
    out = confirmed(code, us_code, number_words(now, us_code, frozenset(out), whole), undone)
    made = {as_float(float_bits(n.value)) for n in numbers(us_code) if n.kind == FLOAT}
    floats = [n for n in numbers(code) if n.kind == FLOAT]
    halves = {k for n in floats for k in (n.at, n.low)}
    more = {k: v for k, v in runs.items() if k not in halves}
    for number in floats:
        if number.at in out or number.at not in runs:
            continue
        # A float's two halves together, as a number NTSC-U's code makes.
        upper = (runs[number.at][0] & 0xFFFF) << 16
        lows = [0] if number.low is None else [runs.get(number.low, (code[number.low],))[0] & 0xFFFF, 0]
        for low in lows:
            if as_float(upper | low) in made:
                more.update(set_number(code, number, as_float(upper | low)))
                break
    out = confirmed(code, us_code, more, out)
    for k, (word, _) in out.items():
        now[k] = word
    return {k: v for k, v in left_alone(now, us_code, {k for k, word in enumerate(now) if word != code[k]}).items() if k not in out} | out


def multiplies(code: list[int], number: Number) -> bool:
    """Whether the float NUMBER is only ever a factor: each register it is moved to (mtc1) goes into
    a multiplication before it holds something else."""
    moves = [k for k in reached(code, number.low or number.at)
             if code[k] >> 26 == COP1 and (code[k] >> 21) & 31 == 4
             and (code[k] >> 16) & 31 == (code[number.at] >> 16) & 31]
    for k in moves:
        register = (code[k] >> 11) & 31
        used = False
        for x in code[k + 1:k + FORMULA]:
            if x >> 26 != COP1 or (x >> 21) & 31 != 16:  # no arithmetic on singles
                if x >> 26 == COP1 and (x >> 21) & 31 == 4 and (x >> 11) & 31 == register or (
                        x >> 26 in FLOATS and (x >> 16) & 31 == register):
                    break
                continue
            if register in ((x >> 11) & 31, (x >> 16) & 31):
                if x & 0x3F not in (0x02, 0x1A, 0x1C, 0x1D):  # mul.s, mula.s, madd.s, msub.s
                    return False
                used = True
            if (x >> 6) & 31 == register:
                break
        if not used:
            return False
    return bool(moves)


def lone_ratio(p: tuple[str, float], u: tuple[str, float]) -> bool:
    """Whether two lone numbers (kind, value) are one timing number: closer to the ratio than
    number_timing asks, since nothing beside them bears them out."""
    if p[0] != u[0] or p[0] == CALL or not p[1] * u[1] > 0:
        return False
    if p[0] != FLOAT:
        # (A small one can be a count of things: an options page's 9 and 10 rows.)
        return p[0] == WIDE and wide_timing(int(p[1]), int(u[1])) or p[1] > 12 and whole_timing(int(p[1]), int(u[1]))
    if any(abs(p[1] / u[1] / t - 1) < CLOSE for step in RATIOS for t in (step, 1 / step)):
        return True
    # A factor applied each tick: PAL's is 1.2 times as far from 1 (1.03 and 1.036, 0.4 and 0.28).
    if 0.05 < p[1] < 2 and abs((p[1] - 1) - 1.2 * (u[1] - 1)) < 1e-5:
        return True
    # One over a rounded count of ticks (1/17 and 1/20).
    counts = [round(1 / f) for f in (p[1], u[1])] if max(abs(p[1]), abs(u[1])) < 0.4 else [0, 0]
    return whole_timing(*counts) and all(abs(f * n - 1) < 1e-5 for f, n in zip((p[1], u[1]), counts))


def beside_changed(ours: list[Number], i: int, changed: set[int]) -> bool:
    """Whether one of the two numbers before or after OURS[I], no call between, is a CHANGED one."""
    for step in (-1, 1):
        for j in (i + step, i + 2 * step):
            if not 0 <= j < len(ours) or ours[j].kind == CALL:
                break
            if ours[j].at in changed or ours[j].low in changed:
                return True
    return False


def left_alone(code: list[int], us_code: list[int], changed: set[int]) -> dict[int, tuple[int, str]]:
    """For PAL's CODE with the words found so far (CHANGED): a number only it makes, where NTSC-U's
    makes one in the exact ratio just as many times more than PAL's does, and neither has another
    such; a float beside a changed one, where NTSC-U's code has the one in the exact ratio but makes
    it fewer times (its compiler keeps it in a register); and a factor of 1.2 or its square that
    NTSC-U's code has nowhere, which is 1.0 at its rate."""
    def counted(of: list[Number]) -> Counter:
        return Counter((n.kind, round(n.value, 9)) for n in of)

    ours = numbers(code)
    mine, theirs = counted(ours), counted(numbers(us_code))
    only = {at: n for at, n in mine.items() if at not in theirs}
    more = {at: n - mine[at] for at, n in theirs.items() if n > mine[at]}
    out: dict[int, tuple[int, str]] = {}
    for i, number in enumerate(ours):
        own = (number.kind, round(number.value, 9))
        if own not in only:
            continue
        kept = [u for u in theirs if u[0] == number.kind == FLOAT
                and any(abs(number.value - t * u[1]) < 1e-6 * abs(number.value) for t in RATIOS)]
        like = [u for u in more if lone_ratio(own, u)]
        if (len(like) == 1 and (more[like[0]] == only[own] or like[0] not in mine)
                and sum(lone_ratio(p, like[0]) for p in only) == 1):
            out.update(set_number(code, number, next(n.value for n in numbers(us_code)
                                                     if (n.kind, round(n.value, 9)) == like[0])))
        elif (not like and number.kind == FLOAT and any(abs(number.value - t) < 1e-5 for t in RATIOS)
              and multiplies(code, number)):
            out.update(set_number(code, number, 1.0))
        elif len(kept) == 1 and beside_changed(ours, i, changed):
            out.update(set_number(code, number, next(n.value for n in numbers(us_code)
                                                     if (n.kind, round(n.value, 9)) == kept[0])))
    return out


# A program's word that holds an address: both discs' programs lie in this range.
POINTERS = range(0x1C0000, 0x780000)
RUN = 4  # words of a run both discs' data hold, to match them by
CHANGED = 24  # a longer stretch of other words is other data, not numbers
# pal60_words.h's programs beside the levels (pal60_data.c): the front end's overlay, the boot
# program and the multiplayer executable.
FRONT_END, BOOT, MP_BOOT = 100, -1, -2
# The gameplay file's header words for the mobys' settings, and the settings most vehicles and
# troops have: seven numbers in a row, which pal60_data.c sets wherever they are.
SETTINGS = 0x60
# What each tick adds to the clock of a match without a server (func_001959F8, addiu v0,s2):
# PAL's word and NTSC-U's. Every other number of that code is an address.
CLOCK_STEP = (0x26420014, 0x26420010)
HANDLING = (0x3B24B5BE, 0x3B24B5BE, 0x3E00ADFD, 0x3A9D4952, 0x3A9D4952, 0x3D75C28F, 0x3C03126F)


# The height of the 2D shapes (the HUD's and the menus' frames), D_001D8060 in the front end, and the
# words before it in every program that draws them. A shape is as tall as this over the view's height
# (func_003AA3C8), which func_003873C0 makes 0.756 of its width at 50 Hz and 0.775 at 60 Hz: PAL's
# 0.98 is for the first. At 60 Hz this gives the same height, the one PAL's places for the texts,
# icons and bars were made for; with 0.98 each frame was 2.5% shorter than what it holds.
FRAME_HEIGHT = (0x33001, 0, 0x47, 0, 0x3F7AE148)
FULL_HEIGHT = 0x3F8097B4  # 0.98 * 0.775 / 0.756 = 1.00463


def float_bits(value: float) -> int:
    """VALUE's bits as a float."""
    return struct.unpack("<I", struct.pack("<f", value))[0]


def as_float(word: int) -> float:
    """The float WORD's bits are."""
    return struct.unpack("<f", struct.pack("<I", word))[0]


def data_timing(p: int, u: int) -> bool:
    """Whether a data word P of PAL's and NTSC-U's U are one timing number: a whole one (NTSC-U's
    rounded up from PAL's) or a float."""
    if p < 0x10000 and u < 0x10000:
        return whole_timing(p, u)
    pal, us = as_float(p), as_float(u)
    if not all(math.isfinite(f) and 1e-7 < abs(f) < 1e6 for f in (pal, us)):
        return False
    return in_ratio(pal, us, exact=True) or float_timing(pal, us)


def same_runs(pal: list, us: list, run: int = RUN) -> list[tuple[int, int]]:
    """The places (in PAL, in US) of the runs of RUN words each holds once, in both's order. None
    stands for an address, which the discs place apart."""
    def places(code: list) -> dict[tuple, list[int]]:
        found = defaultdict(list)
        for k in range(len(code) - run + 1):
            key = tuple(code[k:k + run])
            if sum(w not in (None, 0) for w in key) >= 2:
                found[key].append(k)
        return found

    ours, theirs = places(pal), places(us)
    both = sorted((at[0], theirs[key][0]) for key, at in ours.items()
                  if len(at) == 1 and len(theirs.get(key, ())) == 1)
    # The longest part of them that goes up in both.
    ends: list[int] = []
    last: list[int] = []
    before: list[int | None] = []
    for k, (_, at) in enumerate(both):
        n = bisect.bisect_left(ends, at)
        ends[n:n + 1] = [at]
        last[n:n + 1] = [k]
        before.append(last[n - 1] if n else None)
    out = []
    k = last[-1] if last else None
    while k is not None:
        out.append(both[k])
        k = before[k]
    return out[::-1]


def data_words(pal: list, us: list) -> dict[int, int]:
    """{word index in PAL's data: NTSC-U's word} for the timing numbers between the runs both hold."""
    out = {}
    i = j = -1
    for a, b in [*same_runs(pal, us), (len(pal), len(us))]:
        if a - i == b - j:
            other = [k for k in range(1, a - i) if pal[i + k] != us[j + k]
                     and None not in (pal[i + k], us[j + k])]
            if len(other) <= CHANGED:
                out.update({i + k: us[j + k] for k in other if data_timing(pal[i + k], us[j + k])})
        i, j = a, b
    return out


def frame_height(pal: list) -> dict[int, int]:
    """{word index in PAL's data: FULL_HEIGHT} for the height factor of the 2D shapes (FRAME_HEIGHT)."""
    last = len(FRAME_HEIGHT) - 1
    return {k + last: FULL_HEIGHT for k in range(len(pal) - last) if tuple(pal[k:k + last + 1]) == FRAME_HEIGHT}


def unpacked(body: bytes) -> list:
    """The words of BODY, None for an address."""
    return [None if w in POINTERS else w for w in struct.unpack_from(f"<{len(body) // 4}I", body)]


def level_data(path: Path, cat: dict, level: int) -> tuple[int, list]:
    """The address and the words of a level's program before its code."""
    base, body = elf_segments(path)[0][:2]
    code = min(at[level] for _, at in cat.values() if level in at)
    return base, unpacked(body[:code - base])


def core_data(path: Path, inventory: Path, name: str) -> tuple[list[int], list]:
    """The addresses and the words of a core program, None in its functions."""
    functions = []
    for line in inventory.read_text().splitlines():
        cols = line.split("\t")
        if cols[0] == name and len(cols) >= 4:
            functions.append((int(cols[2], 16), int(cols[3])))
    addresses: list[int] = []
    out: list = []
    for base, body in (segment[:2] for segment in elf_segments(path)):
        part = unpacked(body)
        for at, size in functions:
            for k in range(max(0, (at - base) // 4), min(len(part), (at - base + size + 3) // 4)):
                part[k] = None
        addresses += range(base, base + 4 * len(part), 4)
        out += part
    return addresses, out


def program_words(source: Path) -> list[tuple[int, int, int, int]]:
    """(program, address, PAL's word, NTSC-U's) of the timing numbers in the programs' data."""
    pal, us = source / "baserom", source / "baserom/us"
    pal_cat = catalogue(source / "config/levels/functions.tsv")
    us_cat = catalogue(source / "config/us/levels/functions.tsv")
    out = []
    for level in range(64):
        ours, theirs = level_file(pal / "levels", level), level_file(us / "levels", level)
        if ours is None or theirs is None:
            continue
        base, data = level_data(ours, pal_cat, level)
        found = data_words(data, level_data(theirs, us_cat, level)[1]) | frame_height(data)
        out += [(level, base + 4 * k, data[k], word) for k, word in sorted(found.items())]
    for program, name in ((FRONT_END, "frontbin"), (BOOT, "boot_elf")):
        addresses, data = core_data(pal / CORE[name], source / "config/inventory.tsv", name)
        found = data_words(data, core_data(us / CORE[name], source / "config/us/inventory.tsv", name)[1])
        found |= frame_height(data)
        out += [(program, addresses[k], data[k], word) for k, word in sorted(found.items())]
    return out


def mp_boot_words(images: list[Path]) -> tuple[list[tuple[int, int, int, int]], list[list[str]]]:
    """The multiplayer executable's: its data's as program_words gives them, and its front end's
    code's as pal60.tsv's rows (each word its own function: the decompilation has none of them)."""
    ours, theirs = (retail.Retail.from_image(image, 0, "I5BOOTN.ELF").exe for image in images)
    data, code = [], []
    for p, u in zip(ours, theirs):
        pal, us = (list(struct.unpack_from(f"<{len(part.data) // 4}I", part.data)) for part in (p, u))
        if not p.code:
            found = data_words(unpacked(p.data), unpacked(u.data))
            data += [(MP_BOOT, p.base + 4 * k, pal[k], word) for k, word in sorted(found.items())]
        elif p.name == "core.text":  # the libraries' and the network's: one number of its own
            for i, j in same_runs([shape(w) for w in pal], [shape(w) for w in us], run=6):
                if (pal[i], us[j]) == CLOCK_STEP:
                    code.append(["mp_boot", f"func_{p.base + 4 * i:08X}", "0", f"{pal[i]:08X}", f"{us[j]:08X}", "-",
                                 "20 -> 16 ms a tick of an offline match's clock"])
        elif p.name == ".text":  # the front end's
            for i, j in same_runs([shape(w) for w in pal], [shape(w) for w in us], run=6):
                for word, what in (timing_words(pal[i:i + 1], us[j:j + 1], partial=True) or {}).values():
                    at = f"{p.base + 4 * i:08X}"
                    code.append(["mp_boot", f"func_{at}", "0", f"{pal[i]:08X}", f"{word:08X}", "-", what])
    return data, code


def gameplay_files(image: Path) -> dict[int, bytes]:
    """Each level's gameplay file, unpacked, from a disc."""
    retail.editor_modules()
    from disc import Disc  # noqa: E402
    from level import decoded  # noqa: E402
    import wads  # noqa: E402
    out = {}
    with Disc(image) as disc:
        version = wads.identify(disc)
        for entry in wads.WadDisc(disc, version).levels():
            part = entry.get(wads.LEVEL)
            r = wads.level_ranges(part["header"], version)["gameplay"] if part else {"sectors": 0}
            if r["sectors"]:
                out[int(entry["id"])] = decoded(disc.sectors(part["lba"] + r["sector"], r["sectors"]))
    return out


def moby_settings(file: bytes) -> tuple[int, ...]:
    """The words of a gameplay file's moby settings, up to its next part."""
    header = struct.unpack_from("<40I", file)
    start = header[SETTINGS // 4]
    end = min([at for at in header if at > start] + [len(file)])
    return struct.unpack_from(f"<{(end - start) // 4}I", file, start)


def image_of(baserom: Path, name: str) -> Path:
    """A disc image in BASEROM, or in its us/ folder."""
    for path in (baserom / name, baserom / "us" / name):
        if path.is_file():
            return path
    raise SystemExit(f"rac3_pal60: no {name} in {baserom}")


def settings_words(images: list[Path]) -> list[tuple[int, int, int, int]]:
    """(level, offset in its moby settings, PAL's word, NTSC-U's) of the timing numbers that are not
    in a HANDLING row."""
    ours, theirs = (gameplay_files(image) for image in images)
    out = []
    for level in sorted(ours.keys() & theirs.keys()):
        pal, us = moby_settings(ours[level]), moby_settings(theirs[level])
        if len(pal) != len(us):
            raise SystemExit(f"rac3_pal60: level {level}'s moby settings are of two sizes")
        k = 0
        while k < len(pal):
            if pal[k:k + len(HANDLING)] == HANDLING:
                k += len(HANDLING)
                continue
            if pal[k] != us[k] and pal[k] >= 0x10000 and data_timing(pal[k], us[k]):
                out.append((level, 4 * k, pal[k], us[k]))
            k += 1
    return out


def write_words(programs: list[tuple[int, int, int, int]], settings: list[tuple[int, int, int, int]],
                path: Path) -> None:
    """pal60_words.h: the data words pal60_data.c sets."""
    def lines(name: str, what: str, table: list[tuple[int, int, int, int]]) -> str:
        body = "".join(f"    {{{program}, 0x{at:08X}u, 0x{pal:08X}u, 0x{us:08X}u}},\n"
                       for program, at, pal, us in table)
        return (f"/* {what} */\n// clang-format off: one word a line, as the tool compares them.\n"
                f"static const Pal60Word {name}[] = {{\n{body}}};\n// clang-format on\n")

    path.write_text(
        "/* SPDX-License-Identifier: GPL-3.0-or-later */\n"
        "/* Copyright (c) 2026 the OpenRAC contributors */\n\n"
        "/* Up Your Arsenal's PAL data words that keep a 50 Hz number, and NTSC-U's. Generated by\n"
        " * port/trespasser/translator/match/rac3_pal60.py; never by hand. */\n"
        "#ifndef RAC3_PAL60_WORDS_H\n#define RAC3_PAL60_WORDS_H\n\n#include <stdint.h>\n\n"
        "/* A word of a program's data (or of a level's moby settings). */\n"
        "typedef struct Pal60Word {\n"
        "    int program;   /* the level, 100 the front end, -1 the boot program, -2 multiplayer's */\n"
        "    uint32_t at;   /* its address (or its offset in the settings) */\n"
        "    uint32_t pal;  /* PAL's number */\n    uint32_t ntsc; /* NTSC-U's */\n} Pal60Word;\n\n"
        + lines("kProgramWords", "The programs' data, in the order of their programs.", programs) + "\n"
        + lines("kSettingsWords", "The levels' moby settings.", settings)
        + "\n#endif /* RAC3_PAL60_WORDS_H */\n", newline="\n")


def write(table: list[list[str]], path: Path) -> None:
    """The table, with its header."""
    head = ("# Up Your Arsenal's PAL words that keep a 50 Hz number, and NTSC-U's (rac3_pal60.py; never by\n"
            "# hand): program, function (rac3-decomp's PAL name), offset in it, PAL's word, NTSC-U's word,\n"
            "# NTSC-U's function (its twin) and what the word is. hostgen.json \"retail_patches\".\n")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(head + "".join("\t".join(r) + "\n" for r in table), newline="\n")


def main(argv: list[str] | None = None) -> int:
    """Print what the table would hold (with --write, write it)."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--source", type=Path, required=True, help="rac3-decomp with both discs' programs")
    ap.add_argument("--write", action="store_true", help=f"write {TABLE.relative_to(PORT.parent)} and {WORDS.name}")
    args = ap.parse_args(argv)
    source = args.source.resolve()
    table, seen = rows(source)
    functions = len({(r[0], r[1]) for r in table})
    aligned = seen.pop("timing, aligned", 0)
    alone = seen.pop("timing, no twin", 0)
    shared = seen.pop("levels' copies", 0)
    seen.pop("timing", None)
    print(f"rac3_pal60: {functions} functions ({aligned} aligned, {alone} with no twin, {shared} the levels' copies "
          f"of the front end's), {len(table)} words; left out: "
          + ", ".join(f"{n} {why}" for why, n in sorted(seen.items())))
    images = [image_of(source / "baserom", name) for name in IMAGES]
    mp_data, mp_code = mp_boot_words(images)
    programs, settings = program_words(source) + mp_data, settings_words(images)
    print(f"rac3_pal60: {len(programs)} data words, {len(settings)} moby settings, "
          f"{len(mp_code)} words of the multiplayer executable's code")
    if args.write:
        write(table + mp_code, TABLE)
        write_words(programs, settings, WORDS)
    return 0


if __name__ == "__main__":
    sys.exit(main())
