#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Up Your Arsenal's frontbin_copies.tsv: the levels' copies of front-end functions that can run their C.

Every story level carries its own copy of many front-end (frontbin) functions: the catalogue's
"frontbin" rows (config/levels/functions.tsv), which hostgen names after their first place
(func_L01_003F27B0 is level 1's copy of func_003820F0; hostgen.json "place_kinds_as_levels"). The
copy is the same code linked again at the level's own addresses: its calls go to the level's copies
of the other front-end functions and its globals are the level's, so the front end's C, written
with frontbin's addresses, cannot run in its place as it is, and hostgen translated every copy from
the level's instructions. This lists the copies whose C can run once renamed: the front end's
words and the copy's first place are read side by side, and must be the same instruction for
instruction but for the addresses they call or form (a jal, a lui and what completes it, a $gp
offset). Each address that differs is a rename of the name the C has for it: a call of
func_0038CB78 is the level's copy of it, a global D_002D2100 the level's D_L01_001F4B40. A function
is left out when its C names an address of the front end that no pair accounts for (a literal, a
symbol no instruction forms), when an address is formed apart from the name the C has for it (two
pairs for one name), or when its words differ otherwise. hostgen.json "frontbin_copies" reads the
table: the C is put into a level unit of its own under the copy's name, with the renames applied
(hostgen.py frontbin_copy_units), and translated as that level's C; the other levels' copies are
the copy's places as before. One row per copy:

    copy  front_end_name  file  renames  as

copy: the level name; file: the front end's C file (from the decompilation's top); renames:
old=new pairs, comma-separated (an address the C has as a number is renamed too); as: for a copy the port's
own C names with another type than the front end's C gives it, the definition with that type, which calls
that C (front_L01_...). With --prep, a hostgen run's prepared copy, the port's own C for the front end's
hand-written assembly ("hand") runs in the copies too, and a copy whose unit Clang cannot read alone is
left out. Re-run after a catalogue change (a decomp pin bump), after a hostgen run:

    python3 port/trespasser/translator/match/frontbin_copies_rac3.py --source games/rac3/decomp \\
        --baserom <rac3-decomp>/baserom --game port/game/rac3-pal/hostgen.json \\
        --prep <hostgen out>/prep --out port/game/rac3-pal/tables/frontbin_copies.tsv

A release of the primary (hostgen.json "release": rac3-ntsc) has its own table, from its own disc: its
catalogue of the levels ("places"), its programs (BASEROM/<version>) and the front end's C in its names,
which only the prepared copy has, so --prep is needed there.
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Callable, Iterable

sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import tables  # noqa: E402
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))

from translator.csource import decomp_view  # noqa: E402
from translator.csource import patched_c  # noqa: E402
from translator.links.copycalls import COMPLETES, elf_sections, formed, words  # noqa: E402

HEADER = "# copy\tfront_end_name\tfile\trenames\tas -- port/trespasser/translator/match/frontbin_copies_rac3.py\n"
# Copies left to their own code, each with why (found by hostgen or discdiff.py).
LEFT_OUT: dict[str, str] = {
}
# Copies whose C is void where the port's own C or hostgen.json's "asm" "signatures" give them a result,
# which no caller's code reads: 0.
RESULT_UNREAD = {
    "func_L01_003F3118", "func_L01_00404F60", "func_L01_004050C0", "func_L01_004054F0", "func_L01_00412C08",
    "func_L01_004215C0", "func_L01_00478B10", "func_L01_004940C0", "func_L01_004AB368", "func_L01_004B88B0",
    "func_L01_004C59F8", "func_L01_004C5A98", "func_L01_004C5E90", "func_L01_004CC298", "func_L01_004CCE80",
    "func_L01_00415390", "func_L01_00421278", "func_L01_00439430", "func_L01_00443E10", "func_L01_00448AE8",
    "func_L01_004C5C50", "func_L01_0042CBC0",
    "func_L01_0051E148", "func_L01_0051F100", "func_L01_0051F940", "func_L01_005216A8",
}
# Copies whose code is another than the front end's by a number (a field's place): the definition in its stead.
OWN = {"func_L39_00648BA0": "int func_L39_00648BA0(int a0) { return *(int *)(a0 + 0x2524); }"}
# A declaration the prepared copy puts ahead of a line for a name of it that keeps its symbol (clangast.py).
ALIAS = re.compile(r"[^;{}\n]*__openrac_(?:decl|implicit)_\d+\s*\([^;{}]*\)\s*__asm__\(\"\w+\"\);[ ]*")
HAND = "/* the port's own C */"  # after the C of a routine that is assembly in the decompilation (blocks)
# D_PAL_001D8D44_003BE448: a release's name for a global it has at another number (release_rac3.py).
# A level's C (game_copies_rac3.py) has its level in it, or fe_ before the front end's name.
NAME = re.compile(r"\b(?:fe_)?(func|D)_(PAL_)?(?:U_)?(?:L\d\d_)?([0-9A-F]{6,8})\w*")
DECLARATION = re.compile(r"\bextern\b[^;{}]*;|^(?!\s|return\b|else\b)[\w \t*]+[ *]\w+[ ]?\([^;{}=]*\)\s*;", re.M)
TYPE = re.compile(r"\btypedef\b[^;{}]*(?:\{(?:[^{}]|\{(?:[^{}]|\{[^{}]*\})*\})*\}[^;{}]*)?;")
NEAR = 0x1000  # how far from a name the C's address can be
QUAD = 16
# A number: hexadecimal, a global below $gp as hand C has it (0x001DC8B0 - 0x2414, one address), or decimal.
LITERAL = re.compile(r"\b0[xX]([0-9A-Fa-f]+)[uU]?(?: - 0x([0-9A-Fa-f]{1,4}))?\b|(?<![\w.])(\d{6,8})(?![\w.])")
NAME_REST = re.compile(r"^(?:fe_)?(?:func|D)_(?:PAL_)?(?:U_)?(?:L\d\d_)?[0-9A-F]{6,8}")
SHORT = re.compile(r"\b(func|D)_([0-9A-F]{1,5})\b((?:_\w+)?)")
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)


def blocks(source: Path, folders: list[str], overrides: dict[str, str] | None = None,
           prep: Path | None = None, skip: Iterable[str] = ()) -> dict[str, tuple[str, str]]:
    """The front end's C in FOLDERS, function by function: name -> (file, the function's block between
    its localdecomp markers, with the file's static helpers and macros it uses). Only blocks that define
    their function. A function's override (OVERRIDES, or the one a prepared copy has at its file's end) stands
    for its definition: a copy runs that C. PREP (a prepared copy): the port's own C for the front end's
    hand-written assembly too ("hand"), which only it has. SKIP: the files hostgen.json leaves out (a
    release's own C whose functions another file has)."""
    from translator.csource import prep as prepare
    from translator.hostgen import candidate_text, needed_items, override_text, top_level_items
    out = {}
    for path in [path for folder in folders for path in sorted((source / folder).glob("*.c"))]:
        if path.relative_to(source).as_posix() in skip:
            continue
        text = path.read_text(encoding="utf-8", errors="surrogateescape")
        file = path.relative_to(source).as_posix()
        for m in re.finditer(r"/\* localdecomp:start (func_(?:L\d\d_)?[0-9A-F]{8}) \*/\n(.*?)/\* localdecomp:end \1 \*/",
                             text, re.S):
            name, body = m.group(1), m.group(2)
            override = override_text(text, name) or (overrides or {}).get(name, "")
            if override:
                body = prepare.without_definitions(body, {name}) + override
            own = re.compile(rf"\b{name}(?:__openrac_decl_\d+)+\b")  # what clangast.py can call the definition
            defined, body = own.sub(name, ALIAS.sub("", body)), own.sub(name, body)
            if re.search(rf"^[^\n;]*\b{name}\s*\([^;]*\)\s*\{{", body, re.M) is None and not (
                    prepare.has_definition(defined, name)):
                continue
            helpers = [i for i in needed_items(top_level_items(text[:m.start()]), body) if NAME.search(i)
                       and re.match(r"\s*(#\s*define|static|inline|__inline)\b", COMMENT.sub(" ", i))]
            out[name] = (file, "".join(helpers) + body)
        prepared = prep / file if prep else None
        if prepared is None or not prepared.is_file():
            continue
        text = prepared.read_text(encoding="utf-8", errors="surrogateescape")
        for name in dict.fromkeys(re.findall(r"^[^\n;#/ ][^\n;]*?\b(func_(?:L\d\d_)?[0-9A-F]{8})(?:__openrac_decl_\d+)?\s*\(",
                                             text[text.find("\n/* hostgen: "):] if "\n/* hostgen: " in text else "", re.M)):
            if name not in out and (body := candidate_text(text, name)):
                out[name] = (file, re.sub(r"__openrac_decl_\d+", "", body) + HAND)
    return out


def catalogue(path: Path) -> list[tuple[str, str, int, list[tuple[int, int]]]]:
    """The catalogue's rows: name, kind, size, places."""
    out = []
    for line in path.read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 7:
            continue
        places = [(int(p[:2]), int(p[3:], 16)) for p in cols[6].split(",") if p]
        out.append((cols[0], cols[1], int(cols[2]), places))
    return out


def level_name(name: str, kind: str, places: list[tuple[int, int]]) -> str:
    """The name hostgen gives a row (place_kinds_as_levels: a front-end row's after its first place)."""
    return f"func_L{places[0][0]:02d}_{places[0][1]:08X}" if kind == "frontbin" else name


def written(w: int) -> int | None:
    """The general register an instruction writes, None for none or one this does not tell (a call's are
    not here: only what a lui's register is used for next matters)."""
    op, rt, rd = w >> 26, (w >> 16) & 31, (w >> 11) & 31
    if op in (0x00, 0x1C):  # SPECIAL and the EE's MMI
        return rd
    if op in (0x10, 0x11, 0x12):  # mfc0, mfc1, cfc1, qmfc2, cfc2
        return rt if (w >> 21) & 31 in (0, 1, 2) else None
    return rt if 0x08 <= op <= 0x0F or 0x18 <= op <= 0x1B or op == 0x1E or 0x20 <= op <= 0x27 or op == 0x37 else None


def formed_now(code: tuple[int, ...], gp: int) -> dict[int, int]:
    """`formed` with a lui's register followed: once written again it completes no address, a move carries
    it on, and lqc2 and sqc2 complete one too."""
    upper: dict[int, int] = {}
    out = {}
    for i, w in enumerate(code):
        op, rs, rt = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        low = (w & 0xFFFF) - ((w & 0x8000) << 1)
        completes = op in COMPLETES + (0x36, 0x3E) or 0x20 <= op <= 0x2B
        if op == 0x0F:
            upper[rt] = (w & 0xFFFF) << 16
            continue
        if completes and rs == 28 and rt != 28 and op != 0x0D:
            out[i] = (gp + low) & 0xFFFFFFFF
        elif completes and rs in upper:
            out[i] = upper[rs] | w & 0xFFFF if op == 0x0D else (upper[rs] + low) & 0xFFFFFFFF
        moved = upper.get(rs) if op == 0 and rt == 0 and w & 0x7FF in (0x21, 0x25, 0x2D) else None
        upper.pop(written(w), None)
        if moved is not None:
            upper[(w >> 11) & 31] = moved
    return out


# The registers a call may leave something else in: $at, $v0 to $t7, $t8, $t9 and $ra.
CALL_WRITES = frozenset([*range(1, 16), 24, 25, 31])


def successors(code: tuple[int, ...], cases: list[int]) -> list[list[tuple[int, bool]]]:
    """Where control goes from each word: (word, whether a call comes between). A branch's delay slot leads
    to both its ends, a branch likely's to its target only; a switch's jump leads to all of CASES."""
    n = len(code)
    after = [[(i + 1, False)] if i + 1 < n else [] for i in range(n)]
    for i, w in enumerate(code[:-1]):
        op, rs, rt, last = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0x3F
        target = i + 1 + (w & 0xFFFF) - ((w & 0x8000) << 1)
        beyond = [(i + 2, False)] if i + 2 < n else []
        flagged = op == 1 or op in (0x11, 0x12) and rs == 8  # bltz and bc1t: what they are is in rt
        if 4 <= op <= 7 or 0x14 <= op <= 0x17 or flagged:
            likely = bool(rt & 2) if flagged else op >= 0x14
            to = [(target, False)] if 0 <= target < n else []
            after[i + 1] = to + ([] if likely or op == 4 and rs == rt else beyond)
            after[i] += beyond if likely else []
        elif op == 3 or op == 0 and last == 9:
            after[i + 1] = [(k, True) for k, _ in beyond]
        elif op == 2 or op == 0 and last == 8:  # a tail call, a return or a switch
            after[i + 1] = [(k, False) for k in cases] if op == 0 and rs != 31 else []
    return after


def formed_flow(code: tuple[int, ...], gp: int, cases: list[int]) -> dict[int, int]:
    """`formed_now` along the paths the code can take, not down its words: a lui's register keeps its value
    where only another path writes it (a return, a branch likely's delay slot). Where paths meet, a register
    they leave with different values has none. CASES: the words a switch's table names (`switch_tables`)."""
    after = successors(code, cases)
    state: list[dict[int, int] | None] = [None] * len(code)
    work: list[tuple[int, dict[int, int]]] = [(0, {})]
    while work:
        i, now = work.pop()
        old = state[i]
        upper = now if old is None else {r: v for r, v in old.items() if now.get(r) == v}
        if upper == old:
            continue
        state[i], upper, w = upper, dict(upper), code[i]
        op, rs, rt = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        moved = upper.get(rs) if op == 0 and rt == 0 and w & 0x7FF in (0x21, 0x25, 0x2D) else None
        upper.pop(written(w), None)
        if op == 0x0F:
            upper[rt] = (w & 0xFFFF) << 16
        elif moved is not None:
            upper[(w >> 11) & 31] = moved
        kept = {r: v for r, v in upper.items() if r not in CALL_WRITES}
        work += [(k, kept if call else upper) for k, call in after[i]]
    out = {}
    for i, w in enumerate(code):
        op, rs, rt = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        low, upper = (w & 0xFFFF) - ((w & 0x8000) << 1), state[i] or {}
        if not (op in COMPLETES + (0x36, 0x3E) or 0x20 <= op <= 0x2B):
            continue
        if rs == 28 and rt != 28 and op != 0x0D:
            out[i] = (gp + low) & 0xFFFFFFFF
        elif rs in upper:
            out[i] = upper[rs] | w & 0xFFFF if op == 0x0D else (upper[rs] + low) & 0xFFFFFFFF
    return out


def switch_tables(sections: list[tuple[int, bytes]], entry: int, code: tuple[int, ...], gp: int) -> dict[int, list[int]]:
    """The tables of the switches in the code at ENTRY: address -> the words of the code each entry names. The
    compiler makes them, so the C has no name for them."""
    out = {}
    for a in set(formed_now(code, gp).values()):
        cases: list[int] = []
        while (w := words(sections, a + 4 * len(cases), 4)) and w[0] % 4 == 0 and entry <= w[0] < entry + 4 * len(code):
            cases.append((w[0] - entry) // 4)
        if cases and a % 4 == 0 and not entry <= a < entry + 4 * len(code):
            out[a] = cases
    return out


def pair_flow(front: tuple[int, ...], copy: tuple[int, ...], gp: int, front_tables: dict[int, list[int]],
              copy_tables: dict[int, list[int]], entries: tuple[int, int] = (0, 0),
              copy_gp: int | None = None) -> tuple[dict[int, set[int]], dict[int, set[int]]] | str:
    """`pair` by formed_flow, without the switches' tables (switch_tables), which must name the same words."""
    cases = sorted({k for t in front_tables.values() for k in t})
    paired = pair(front, copy, gp, lambda code, at: formed_flow(code, at, cases), entries, copy_gp)
    if isinstance(paired, str):
        return paired
    code, data = paired
    for f in front_tables.keys() & data.keys():
        # A table's end is not stated: another one's entries can follow it.
        of_copy = [copy_tables.get(c, []) for c in data.pop(f)]
        if any(not t or any(x != y for x, y in zip(t, front_tables[f])) for t in of_copy):
            return f"the switch's table {f:08X} differs"
    return code, data


def pair(front: tuple[int, ...], copy: tuple[int, ...], gp: int,
         formed: Callable[[tuple[int, ...], int], dict[int, int]] = formed,
         entries: tuple[int, int] = (0, 0), copy_gp: int | None = None) -> tuple[dict[int, set[int]], dict[int, set[int]]] | str:
    """The addresses the front end's words and the copy's differ by: (code pairs, data pairs), each
    front end address -> the copy's; or why the two are not the same code. ENTRIES: where the two start,
    for a jump (hand-written code has them) to its own words. COPY_GP: the copy's program's $gp, where it is another
    (the multiplayer menus')."""
    fa, ca = formed(front, gp), formed(copy, gp if copy_gp is None else copy_gp)
    code: dict[int, set[int]] = {}
    data: dict[int, set[int]] = {}
    for i, (f, c) in enumerate(zip(front, copy)):
        op = f >> 26
        if i in fa or i in ca:
            if i not in fa or i not in ca or (f & 0xFFFF0000) != (c & 0xFFFF0000):
                return f"word {i}: an address formed in one only"
            data.setdefault(fa[i], set()).add(ca[i])
            continue
        if f == c:
            continue
        to, copy_to = (w << 2 & 0x0FFFFFFC for w in (f, c))
        if op == 2 and c >> 26 == 2 and 0 <= to - entries[0] < 4 * len(front):
            if to - entries[0] != copy_to - entries[1]:
                return f"word {i}: a jump to another word"
        elif op in (2, 3) and c >> 26 == op:
            code.setdefault(to, set()).add(copy_to)
        elif op == 0x0F and c >> 26 == 0x0F and (f >> 16) == (c >> 16):
            continue  # a lui: its completion pairs the address
        else:
            return f"word {i}: {f:08X} / {c:08X}"
    return code, data


def global_name(level: int, address: int, placed: dict[str, int]) -> str:
    """LEVEL's name for its datum at ADDRESS. PLACED: the names of the level's C that a release puts at another
    number (release_names.json "level_data"): on NTSC-U, D_L01_001DFD90 is PAL's name for 0x001DFE10, so the
    datum at 0x001DFD90 takes the number's own second name, D_L01_001DFD90_1 (lower.py, global_address)."""
    name = plain = f"D_L{level:02d}_{address:08X}"
    n = 0
    while placed.get(name, address) != address:
        n += 1
        name = f"{plain}_{n}"
    return name


def renames(body: str, code: dict[int, set[int]], data: dict[int, set[int]], level: int,
            names_at: dict[tuple[int, int], str], front: tuple[int, int], entry: int,
            placed: dict[str, int] | None = None, values: dict[str, int | None] | None = None,
            name_of: Callable[[str, int], str | None] | None = None) -> dict[str, str] | str:
    """The front end's names in BODY -> the copy's, or why the C cannot be renamed. PLACED: global_name's. An
    address the C has as a number is a name of the copy's like the others (hostgen.py frontbin_copy_text
    declares it). The port's own C (HAND) was not compiled to the code beside it: a name can lie on either side of
    what the code forms (it steps through a table from another end, or loads the quadword around it), and
    a label of the code itself has none. VALUES: a release's names whose address is not the number in them
    (release_names.json "values"). NAME_OF: the copy is another executable's (game_copies_rac3.py), which has a name
    of its own for every address, moved or not: that of a function ("func") or a datum ("D"), None for none."""
    lo, hi = front
    every = name_of is not None
    called = name_of or (lambda _kind, address: names_at.get((level, address)))
    out: dict[str, str] = {}
    hand = body.endswith(HAND)
    body = COMMENT.sub(" ", body)
    # (kind, address) -> the C's spellings of it (D_2D2100, D_002D2100 and the per-caller
    # D_002D2100_003822C8 are one address). A type named after an address (D_3BD648) is none.
    types = {n for m in TYPE.finditer(body) for n in re.findall(r"(\w+)\s*(?:__attribute__.*)?;$", m.group(0), re.S)}
    named: dict[tuple[str, int], set[str]] = {}
    placeless = set()
    for m in NAME.finditer(body):
        if m.group(0) in types:
            continue
        address = (values or {}).get(m.group(0), None if m.group(2) else int(m.group(3), 16))
        if address is None:
            placeless.add(m.group(0))
        else:
            named.setdefault((m.group(1), address), set()).add(m.group(0))
    moving = {f for f, cs in data.items() if cs != {f}} | {f for f, cs in code.items() if cs != {f}}
    moving_data = [f for f, cs in data.items() if cs != {f} and lo <= f < hi]
    literals: dict[int, set[str]] = {}
    for m in LITERAL.finditer(body):
        a = int(m.group(1), 16) - int(m.group(2) or "0", 16) if m.group(1) else int(m.group(3))
        if a in moving or hand and lo <= a < hi and any(abs(a - f) < NEAR for f in moving_data):
            literals.setdefault(a, set()).add(m.group(0))

    def rename(kind: str, address: int, new: str) -> None:
        spellings = named.get((kind, address), set())
        plain = min(sorted(spellings), key=len) if spellings else ""
        for s in spellings:
            # The C's other spellings of it (func_0038CE20_a003C56E0) stay apart: their declarations differ.
            out[s] = new + (s[len(plain):] if s.startswith(plain) else f"_{address:08X}" + (NAME_REST.sub("", s)))
        for s in literals.get(address, ()) if kind == "D" else ():
            out[s] = f"{new}_{address:08X}"

    # The calls and code addresses: the copy's function at the paired place.
    for f, cs in sorted(code.items()):
        if len(cs) != 1:
            return f"calls {f:08X} as several functions"
        (c,) = cs
        if c == f and not every:
            continue
        if ("func", f) not in named:
            return f"calls {f:08X} by no name of its C"
        target = called("func", c)
        if target is None:
            return f"its copy calls {c:08X}, which the catalogue does not name"
        rename("func", f, target)
    # The globals: each name of the C whose address the copy has elsewhere, by the nearest name at
    # or below each formed address (within NEAR), all its addresses moved by one distance; an
    # address that does not move near a name that does is another datum the C does not name.
    data_names = sorted({a for kind, a in named if kind == "D"} | set(literals))
    moved: dict[int, int] = {}
    for f, cs in sorted(data.items()):
        if len(cs) != 1:
            return f"forms {f:08X} as several addresses"
        (c,) = cs
        if (c != f or every) and ("func", f) in named:
            target = called("func", c)
            if target is None:
                return f"forms {c:08X}, which the catalogue does not name"
            rename("func", f, target)
            continue
        near = [a for a in data_names if a <= f and f - a < NEAR][-1:]
        if hand and not near:
            near = [a for a in data_names if f < a < f + NEAR][:1]
        if not near:
            if c != f and not (hand and f in names_at.get("labels", ())):
                return f"forms {f:08X} by no name of its C"
            continue
        if moved.setdefault(near[0], c - f) != c - f:
            return f"forms D_{near[0]:08X} at two distances"
    for a in data_names:
        # A name whose own address no word forms: the C reaches from it what one does form (`(&D_001D9EBC)[1]`), or, in
        # hand C, the rest of a quadword or a table the code reaches from its start.
        f = min((f for f in moving_data if abs(a - f) < (NEAR if a in literals else QUAD) and (hand or a < f)),
                key=lambda f: abs(a - f), default=None)
        if a not in moved and f is not None:
            moved[a] = next(iter(data[f])) - f
    for base, delta in sorted(moved.items()):
        if delta or every:
            rename("D", base, called("D", base + delta) if every else global_name(level, base + delta, placed or {}))
    # Every other name of the front end's own range is one no pair accounts for, unless the copy forms the
    # same address; and so is every literal that is an address that moves.
    used = {m.group(0) for m in NAME.finditer(DECLARATION.sub(" ", body))}
    for (kind, a), spellings in named.items():
        if lo <= a < hi and not spellings <= set(out) and not (kind == "func" and a == entry):
            if not spellings & used:  # declared only: the copy's C gets a name of no program
                out.update({s: f"unused_{s}" for s in spellings})
                continue
            if kind == "D" and data.get(a) == {a} and not every:
                continue
            return f"names {kind}_{a:08X}, which no pair accounts for"
    if placeless & used:
        return f"names {min(placeless & used)}, which has no address"
    out.update({s: f"unused_{s}" for s in placeless})
    for m in SHORT.finditer(body):
        a = int(m.group(2), 16)
        if m.group(1) != "D" or data.get(a) != {a} or every:
            return f"names {m.group(0)}, an address only the front end's names resolve"
        out[m.group(0)] = f"D_{a:08X}{m.group(3)}"
    for a, spellings in literals.items():
        if not spellings <= set(out):
            return f"has the literal {min(spellings)}"
    return out


def release_names(source: Path, game: Path, cfg: dict) -> Callable[[str], str]:
    """The primary's name of a function -> the name GAME's program has for it: the same but for a
    release (release_carry_rac3.py's names)."""
    if not cfg.get("release"):
        return lambda name: name
    from translator.match.release_carry_rac3 import Names
    own, table = (json.loads((game / "release" / f).read_text(encoding="utf-8")) for f in ("release.json", "release_names.json"))
    names = Names(source, table, own)
    return lambda name: names.function(name)[0]


def name_values(game: Path, cfg: dict) -> dict[str, int]:
    """A release's names whose address is not the number in them (release_names.json "values"). None for the primary."""
    if not cfg.get("release"):
        return {}
    table = json.loads((game / cfg["release"]["table"]).read_text(encoding="utf-8"))
    return {name: int(at, 16) for name, at in table["values"].items()}


def level_places(game: Path, cfg: dict) -> dict[int, dict[str, int]]:
    """A release's "level_data" (release_rac3.py): each level's names of its C and their addresses there. None for
    the primary, whose names state their addresses."""
    if not cfg.get("release"):
        return {}
    table = json.loads((game / cfg["release"]["table"]).read_text(encoding="utf-8"))
    return {int(level): {name: int(at, 16) for name, at in names.items()} for level, names in table["level_data"].items()}


def with_helpers(body: str, code: dict[int, set[int]], data: dict[int, set[int]],
                 read: Callable[[int, int], tuple], sizes: dict[int, int], names_at: dict, level: int,
                 gp: int, copy_gp: int | None = None) -> tuple[dict[int, set[int]], dict[int, set[int]]] | str:
    """The pairs of a hand-written routine with those of the routines it calls that its C (the port's own, BODY) does
    the work of and so does not name: each must be the same code in both, and its calls and data are the C's."""
    code, data = dict(code), {f: set(cs) for f, cs in data.items()}
    done: set[int] = set()
    while inner := [f for f, cs in code.items() if f not in done and len(cs) == 1 and f in sizes
                    and not re.search(rf"\bfunc_{f:08X}", body)]:
        for f in inner:
            done.add(f)
            (c,) = code.pop(f)
            a, b = read(f, sizes[f])[0], read(c, sizes[f])[1]
            if a is None or b is None:
                return f"calls {f:08X}, whose code is not found"
            paired = pair(a, b, gp, formed_now, (f, c), copy_gp)
            if isinstance(paired, str):
                return paired
            for into, more in zip((code, data), paired):
                for k, cs in more.items():
                    if k not in done:
                        into.setdefault(k, set()).update(cs)
    return code, data


def upper_halves(front: tuple[int, ...], copy: tuple[int, ...]) -> dict[int, int]:
    """What each lui of the front end's words loads -> the copy's, where that is one number and another."""
    out: dict[int, set[int]] = {}
    for f, c in zip(front, copy):
        if f >> 26 == c >> 26 == 0x0F:
            out.setdefault((f & 0xFFFF) << 16, set()).add((c & 0xFFFF) << 16)
    return {f: next(iter(cs)) for f, cs in out.items() if len(cs) == 1 and cs != {f}}


def moved_addresses(pairs: list[tuple[int, tuple[int, ...], int, tuple[int, ...]]], gp: int,
                    copy_gp: int | None = None) -> dict[int, int]:
    """Where a copy has what its front-end function has: the addresses the words of PAIRS (a front-end
    function's entry and words, its copy's) call and form, those that move. Two answers for one are none."""
    out: dict[int, set[int]] = {}
    for entry, front, copy_entry, copy in pairs:
        out.setdefault(entry, set()).add(copy_entry)
        paired = pair(front, copy, gp, formed_now, (entry, copy_entry), copy_gp)
        if isinstance(paired, str):
            paired = pair_flow(front, copy, gp, {}, {}, (entry, copy_entry), copy_gp)
        for of in paired if not isinstance(paired, str) else ():
            for f, cs in of.items():
                out.setdefault(f, set()).update(cs)
    return {f: next(iter(cs)) for f, cs in out.items() if len(cs) == 1 and cs != {f} and 0x00100000 <= f < 0x02000000}


def in_copy(text: str, moved: dict[int, int]) -> str:
    """TEXT, which names a front-end function's memory by number (a seed file of discdiff.py), with the numbers of its
    copy (MOVED: moved_addresses): an address between two goes with the nearest below it, else above."""
    def one(m: re.Match) -> str:
        a = int(m.group(1), 16) - int(m.group(2) or "0", 16) if m.group(1) else int(m.group(3))
        near = min((f for f in moved if abs(a - f) < NEAR), key=lambda f: (f > a, abs(a - f)), default=None)
        return m.group(0) if near is None else f"0x{a - near + moved[near]:08X}" + ("u" if m.group(0)[-1] in "uU" else "")

    return LITERAL.sub(one, text)


def rows(places: Path, c_of: dict[str, tuple[str, str]], baserom: Path, gp: int, left_out: set[str],
         gps: dict[str, int], placed: dict[int, dict[str, int]], values: dict[str, int]) -> tuple[list, dict]:
    """The table's rows, and a count of why the others are left out. PLACES: the levels' catalogue;
    C_OF: the front end's C (blocks); GPS: each program's $gp ("level_39"), GP the front end's; PLACED: level_places;
    VALUES: name_values."""
    table = catalogue(places)
    names_at = {}
    for name, kind, _size, places in table:
        for place in places:
            names_at.setdefault(place, level_name(name, kind, places))
    sizes = {int(name[5:], 16): size & ~3 for name, kind, size, _places in table if kind == "frontbin"}
    front = elf_sections(baserom / "frontbin.elf")
    lo = min(a for a, _ in front)
    hi = max(a + len(d) for a, d in front)
    programs = {int(p.name[:2]): elf_sections(p) for p in sorted((baserom / "levels").glob("*.elf"))
                if p.name[:2].isdigit()}
    labels = range(min(sizes, default=0), hi)  # the front end's code
    out, why = [], {}

    def leave(reason: str) -> None:
        key = re.sub(r"[0-9A-F]{8}|\d+", "N", reason)
        why[key] = why.get(key, 0) + 1

    for name, kind, size, places in table:
        if kind != "frontbin" or not places:
            continue
        copy = level_name(name, kind, places)
        if name not in c_of:
            leave("no C")
            continue
        if copy in left_out or name in left_out:
            leave("translated from its code on purpose (LEFT_OUT, retail_patches, candidates_left_out, the port's own C)")
            continue
        level, address = places[0]
        if copy in OWN:
            out.append((copy, name, c_of[name][0], f"{name}={copy}"))
            continue
        size &= ~3
        f = words(front, int(name[5:], 16), size)
        c = words(programs.get(level, []), address, size)
        if f is None or c is None:
            leave("code not found")
            continue
        file, body = c_of[name]
        renamed: dict[str, str] | str = ""
        sections = programs[level]
        entries = (int(name[5:], 16), address)
        copy_gp = gps.get(f"level_{level:02}", gp)
        tables_of = (switch_tables(front, int(name[5:], 16), f, gp), switch_tables(sections, address, c, copy_gp))
        for paired in (pair(f, c, gp, formed, entries, copy_gp), pair(f, c, gp, formed_now, entries, copy_gp),
                       pair_flow(f, c, gp, *tables_of, entries, copy_gp)):
            if body.endswith(HAND) and not isinstance(paired, str):
                paired = with_helpers(body, *paired, lambda a, n, at=address: (
                    words(front, a, n), words(sections, a, n)), sizes, names_at, level, gp, copy_gp)
            renamed = paired if isinstance(paired, str) else renames(
                body, *paired, level, {**names_at, "labels": labels}, (lo, hi), int(name[5:], 16), placed.get(level),
                values)
            if not isinstance(renamed, str):
                break
        if isinstance(renamed, str):
            leave(renamed)
            continue
        if body.endswith(HAND):
            # The upper half of an address the routine leaves in a register, as its C has it (func_003985B8).
            for m in LITERAL.finditer(COMMENT.sub(" ", body)):
                if m.group(1) and not m.group(2) and (upper := upper_halves(f, c).get(int(m.group(1), 16))) is not None:
                    renamed.setdefault(m.group(0), f"0x{upper:08X}")
        # The definition, and the C's per-caller spellings of its own name (a recursive call).
        renamed.update({s: copy for s in re.findall(rf"\b{name}\w*", body)})
        out.append((copy, name, file, ",".join(f"{k}={v}" for k, v in sorted(renamed.items()))))
    return out, why


def copies_only(names: Iterable[str]) -> set[str]:
    """The level functions among NAMES, from hostgen.json's tables. A plain name there is the executable's function (the
    front end's has __frontbin after it), which says nothing of the front end's at the same address."""
    return {name for name in names if name.startswith("func_L")}


def patched(game: Path, patches: dict, table: list) -> set[str]:
    """The functions hostgen.json "retail_patches" changes, which stay with their patched code. But a copy whose
    words change as the front end's do, where the front end's C has the new numbers ("c", patched_c.py, or
    "c_by_hand"), can run that C too (a row of its own in "c"; hostgen.py knows a copy of one in "c_by_hand")."""
    words: dict[tuple[str, str], set[tuple[str, ...]]] = {}
    for row in tables.read_tsv(game / patches["table"]) if patches.get("table") else []:
        words.setdefault((row[0], row[1]), set()).add(tuple(row[2:5]))
    out = {name for program, name in words if program != "boot_elf"}  # which has functions of the front end's names
    in_c = set(patched_c.read(game / patches["c"]) if patches.get("c") else ()) | set(patches.get("c_by_hand", {}))
    for name, kind, _size, places in table:
        copy = level_name(name, kind, places) if kind == "frontbin" and places else name
        if (copy != name and f"{name}__frontbin" in in_c
                and words.get(("levels", copy)) == words.get(("frontbin", name))):
            out -= {name, copy}
    return out


def port_types(game: Path, cfg: dict, files: list[Path], shared: list[Path] | None = None,
               renamed: Callable[[str], str] = str) -> dict[str, tuple[str, bool]]:
    """The type each function the port names has there: name -> (a C function type, whether the port's own C
    in FILES has it too: libraries.tsv's or a declaration, which its C must keep). "": named with no type. The
    names in SHARED, the primary's C a release compiles too, are the primary's: RENAMED gives the release's. Those
    in its own tables and files are its own already. A second executable's names have its "prefix" in the C."""
    prefix = cfg.get("prefix", "")
    out = {name: (text, False) for name, text in cfg.get("asm", {}).get("signatures", {}).items()}
    for name, what in port_types(game, {"prefix": prefix}, shared).items() if shared else ():
        out[renamed(name)] = what if what[1] else out.get(renamed(name), what)
    for path in files:
        text = path.read_text(encoding="utf-8", errors="replace")
        function = r"\b" + (prefix if path.suffix != ".tsv" else "") + r"(func_(?:L\d\d_)?[0-9A-F]{8})"
        for name in set(re.findall(function, COMMENT.sub(" ", text))):
            out.setdefault(name, ("", False))
        if path.suffix == ".tsv":
            continue
        for m in re.finditer(rf"^((?:unsigned |signed )?\w[\w ]*?[ *]+){function}(?:__game)?\(([^;{{}}()]*)\)\s*[;{{]", text, re.M):
            params = [re.sub(r"(?<=[\w*])[ ]*\b(?!int\b|void\b|float\b|long\b|gaddr\b|double\b|char\b|short\b)[A-Za-z_]\w*$", "", " ".join(q.split()))
                      for q in m.group(3).split(",")]
            out[m.group(2)] = (f"{m.group(1).strip()} ({', '.join(params)})".replace("gaddr", "void *"), True)
    return out


def adapter(copy: str, c, typedefs: dict, wanted: str, unread: set[str] = frozenset(RESULT_UNREAD)) -> str | None:
    """The definition of COPY with the type WANTED round its front end's C, of the type C (a program.Signature) and
    named front_...: "" when the types are the same, None when one cannot stand for the other. The EE passes
    integers and floats in registers of their own, each in order, however the two are mixed. UNREAD: the copies whose result
    no caller reads, which can be 0 where the C has none."""
    from translator.csource import ctype
    from translator.catalogue.program import Signature, canon
    want = Signature.of(ctype.parse(wanted))

    def kinds(sig) -> tuple[str, list[str]]:
        return canon(sig.ret, typedefs) or "?", [canon(p, typedefs) or "?" for p in sig.params]

    (ret, params), (want_ret, want_params) = kinds(c), kinds(want)
    if (ret, params) == (want_ret, want_params):
        return ""
    floats = [f"a{i}" for i, p in enumerate(want_params) if p == "float"]
    integers = [f"a{i}" for i, p in enumerate(want_params) if p != "float"]
    passed = []
    for p in params:
        of = floats if p == "float" else integers
        if not of or p in ("?", "double"):
            return None
        passed.append(("(void *)" if p == "gaddr" else "") + of.pop(0))
    if ret == "void" and want_ret not in ("void", "?") and copy not in unread or "float" in (ret, want_ret) and ret != want_ret != "void" != ret:
        return None
    call = f"front_{copy[5:]}({', '.join(passed)});"
    types = {"gaddr": "void *"}
    head = (f"{types.get(want_ret, want_ret)} {copy}("
            + (", ".join(f"{types.get(p, p)} a{i}" for i, p in enumerate(want_params)) or "void") + ")")
    if want_ret == "void":
        return f"{head} {{ {call} }}"
    return f"{head} {{ {call} return 0; }}" if ret == "void" else f"{head} {{ return ({types.get(want_ret, want_ret)}){call} }}"


def readable_rows(table: list, prep: Path, game: Path, cfg: dict, port: dict[str, tuple[str, bool]],
                  why: dict[str, int], unused: set[str], texts_in: Path | None = None,
                  own: dict[str, str] | None = None) -> list:
    """The rows whose unit (hostgen.frontbin_copy_text, from the prepared copy's front-end file)
    Clang reads with hostgen's flags: a block can lean on a static helper or datum of another. A copy the port
    names (PORT: port_types) keeps the type it has there (adapter), the row's last column. WHY counts the others.
    TEXTS_IN: the prepared copy the front end's files are in, where that is another program's. OWN: this program's names
    of the module's OWN."""
    from translator.csource import clangast
    from translator import hostgen
    from translator.catalogue.program import Program, index_unit
    headers = [(game.parent / cfg["headers"]).resolve()] if cfg.get("headers") else []
    flags = clangast.base_flags(headers + [Path(i) for i in cfg["includes"]] + [Path(hostgen.__file__).parent / "include"],
                                cfg["defines"])
    clang = clangast.clang_binary()
    folder = prep / "src/levels/frontbin_copies_check"
    folder.mkdir(parents=True, exist_ok=True)
    texts: dict[str, str] = {}
    own = OWN if own is None else own

    def reads(rel: Path) -> bool:
        """Whether Clang reads REL, with the repairs hostgen makes to a unit (two names of one function of the first
        program can be one here, each declared with types of its own)."""
        return (clangast.run(clang, rel, prep, flags, json_out=False).returncode == 0
                or clangast.parse_unit(clang, prep, rel.as_posix(), flags)[0] is not None)

    def readable(row: tuple) -> tuple | str:
        copy, name, file, pairs = row
        renames = dict(p.split("=", 1) for p in pairs.split(",") if p)
        rel = Path(f"src/levels/frontbin_copies_check/{copy}.c")

        def write(text: str) -> None:
            (prep / rel).write_text(text, encoding="utf-8", errors="surrogateescape", newline="\n")

        text = hostgen.frontbin_copy_text(texts[file], name, renames)
        unread = "Clang cannot read its unit alone (a helper or datum of another block)"
        if text is None:
            return unread
        if copy in own:
            write(hostgen.frontbin_copy_text(texts[file], name, renames, own[copy]))
            return (*row, own[copy]) if reads(rel) else unread
        write(text)
        if copy not in port or not port[copy][0]:
            return (*row, "") if reads(rel) else unread
        unit, _err = clangast.parse_unit(clang, prep, rel.as_posix(), flags)
        if unit is None:
            return unread
        part = Program()
        part.set_names(**{k: cfg.get("names", {}).get(k) for k in ("code", "data")})
        index_unit(part, rel.as_posix(), unit.ast)
        wanted, kept = port[copy]
        f = part.functions[copy]
        if f.tail and not kept:  # its result is that call's (program.py inherit_results)
            return (*row, "")
        as_port = adapter(copy, f.sig, part.typedefs, wanted, unused)
        if as_port is None:
            return "the port has it with a type its C cannot give"
        if not as_port or not kept and "return 0;" not in as_port:
            return (*row, "")
        write(hostgen.frontbin_copy_text(texts[file], name, renames, as_port))
        return (*row, as_port) if reads(rel) else unread

    for row in table:  # read each file once, before the threads
        texts.setdefault(row[2], ((texts_in or prep) / row[2]).read_text(encoding="utf-8", errors="surrogateescape"))
    with ThreadPoolExecutor(max_workers=8) as pool:
        done = list(pool.map(readable, table))
    shutil.rmtree(folder, ignore_errors=True)
    for reason in done:
        if isinstance(reason, str):
            why[reason] = why.get(reason, 0) + 1
    return [row for row in done if not isinstance(row, str)]


def main() -> int:
    """Write the table."""
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--source", type=Path, required=True, help="rac3-decomp (its config and src)")
    ap.add_argument("--baserom", type=Path, help="its baserom (frontbin.elf, levels/); default: SOURCE/baserom")
    ap.add_argument("--game", type=Path, required=True, help="rac3-pal's hostgen.json, or a release's")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--prep", type=Path, help="a hostgen run's prepared copy (OUT/prep): only the copies "
                    "whose unit Clang reads there are kept")
    args = ap.parse_args()
    if json.loads(args.game.read_text(encoding="utf-8")).get("release") and not args.prep:
        ap.error("a release's front-end C is in its names in --prep only")
    with decomp_view.address_view(args.source.resolve(), "rac3") as source:
        args.source = source
        return write_table(args)


def write_table(args: argparse.Namespace) -> int:
    """main's work on the decompilation by address (decomp_view.address_view)."""
    cfg = json.loads(args.game.read_text(encoding="utf-8"))
    gp = int(cfg["asm"]["gp"], 16)
    renamed = release_names(args.source, args.game.parent, cfg)
    left_out = copies_only(cfg.get("candidates_left_out", {})) | {renamed(name) for name in LEFT_OUT}
    left_out |= patched(args.game.parent, cfg.get("retail_patches", {}), catalogue(args.source / cfg["places"]))
    # A copy the port's own C or tables name (host C that calls or wraps it, a library row, a signature) keeps
    # the type it has there (port_types); one the port writes itself (a "host" row) has no C to run.
    game = args.game.parent
    files = [game / "libraries.tsv"]
    shared = sorted(p for d in cfg.get("host_shared", []) for p in (game / d).glob("*.[ch]"))
    files += sorted((game.parent / str(cfg.get("game", "")) / "host").glob("*.[ch]"))
    files += sorted((game / cfg.get("host_dir", "host")).glob("*.[ch]"))
    files = [p for p in files if p.is_file()]
    port = port_types(game, cfg, files, shared, renamed)
    left_out |= copies_only(row[0] for row in tables.read_tsv(files[0]) if len(row) > 3 and row[3] == "host") if files else set()
    left_out |= copies_only(cfg.get("from_assembly", [])) | set(port if not args.prep else ())
    gps = {row[1]: int(row[2], 16) for row in tables.read_tsv(args.source / "config/gp.tsv")
           if row[0] == (cfg.get("release", {}).get("version") or "pal")}
    baserom = (args.baserom or args.source / "baserom") / cfg.get("release", {}).get("version", "")
    folders = [s for s in cfg["sources"] if s.endswith("/frontbin")]
    overrides = {}
    if cfg.get("overrides") and not cfg.get("release"):
        table_of = args.game.parent / cfg["overrides"]
        for row in tables.read_tsv(table_of):
            if len(row) > 2 and row[2] in folders:
                overrides[row[0]] = (table_of.parent / row[1]).read_text(encoding="utf-8") if row[1].endswith(".c") else row[1]
    c_of = blocks(args.prep if cfg.get("release") else args.source, folders, overrides, args.prep,
                  cfg.get("skip", ()))
    table, why = rows(args.source / cfg["places"], c_of, baserom, gp, left_out, gps,
                      level_places(args.game.parent, cfg), name_values(args.game.parent, cfg))
    if args.prep:
        table = readable_rows(table, args.prep, args.game, cfg, port, why, {renamed(name) for name in RESULT_UNREAD})
    args.out.write_text(HEADER + "".join("\t".join(r).rstrip("\t") + "\n" for r in table), newline="\n")
    print(f"{len(table)} copies run their C; left out:")
    for reason, n in sorted(why.items(), key=lambda kv: -kv[1]):
        print(f"  {n:5d}  {reason}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
