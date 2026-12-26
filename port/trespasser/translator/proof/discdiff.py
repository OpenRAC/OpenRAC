#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Checks hand C against the disc's own instructions, bit for bit, and says how much of them ran.

    python3 port/trespasser/translator/proof/discdiff.py --baserom <rac3-decomp>/baserom                all of checks.tsv
    python3 port/trespasser/translator/proof/discdiff.py --baserom ... func_0038D348 [more names]       these rows
    python3 port/trespasser/translator/proof/discdiff.py --baserom ... --file new.c --args ppi NAME     C with no row yet
    python3 port/trespasser/translator/proof/discdiff.py --baserom ... --gen <dir> NAME [more names]    the decompilation's C
    python3 port/trespasser/translator/proof/discdiff.py --baserom ... --game port/game/rac3-ntsc       NTSC-U's, on its disc

Each trial gives both sides the same memory and arguments, runs the disc's function in the repo's
test-only EE interpreter (tools/interpreter) and the C as hostgen writes it for the port, and
compares the result, main memory, the scratchpad, the hardware registers, VU0's memory and every
call out of the function with its arguments. Registers the function may not count on hold junk. It
then lists the instructions no trial ran: only SAME with every reachable instruction run is a pass.
handdiff.py compares with hostgen's translation of the assembly instead; this needs no such trust.

--gen names hostgen's output of the whole game, made with the disc: the function is checked as that has
it, which is how the port runs a function of the decompilation (one taken out of hostgen.json's
"from_assembly", or a row of the 60 Hz tables). Their rows are in hand/c_checks.tsv; hand C asked for by
name takes its row of checks.tsv when it has none there. A local variable's address is the C's own, so of
a pointer to one only the word it points at is compared.

The table (hand/checks.tsv beside hostgen.json) has a row per function: name, the instructions that
must have run, its --args, its seed file (hand/checks/), its --run and a note. --args has a letter per
parameter: p a pointer to fresh memory, i a small number, w any word, f a float, ? any of them.
--run names functions that run for real on the disc's side: assembly helpers whose work the C does
itself (NAME:BYTES for one the decompilation's catalogue does not have). A seed file is C++ that puts sensible data in memory, included by tests/discdiff.cpp, which has the
helpers (W32, W16, W8, WF, R32, rnd, rndf, pick_float, arena). It may define:

    SEED(a)                  before each trial; a: the arguments' words, which it may change
    RETURNS(at, n, kind)     what the nth call out returns, kind 'f' for a float
    WRITES(at, n, args, ram) what the nth call out puts in the memory of the side it is on: of a local variable's
                             address, what is compared is the word there after it
    VU0_BEFORE(vf)           VU0's registers before the disc's side runs
    AFTER_DISC(ram, vf)      after the disc's side: what the C keeps elsewhere, copied to where it does
    TAKES_NOTHING(at)        whether the function at an address reads no argument, though its declaration has one:
                             what the registers hold when it is called is not compared

The seed file of a level's copy of a front-end function (tables/frontbin_copies.tsv) can be the front end's,
"front:FILE": it is read with the addresses the copy has in place of the front end's.

Where the game's tables of 8 players get more slots (hostgen.json "asm" "wide": Up Your Arsenal's multiplayer),
the disc's instructions run with the edits the table of sites gives them, and the C with hostgen's, in rooms of 8
to 16 players on both sides (tests/discdiff_wide.h). It lists the sites no trial took past the game's slots.

A release that reads its primary's hand C in its own names (hostgen.json "hand_shared") has its own
checks.tsv: the C and the seed files are read in those names too, and run beside its own disc.

It needs the discs' programs as the decompilation's `tools/levels.py dump` writes them (baserom/,
another release's in its folder there), and pyelftools. Nothing of them leaves the work directory.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import NamedTuple

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.mips import asmc  # noqa: E402
from translator.csource import decomp_view  # noqa: E402
from translator.match.frontbin_copies_rac3 import RESULT_UNREAD, formed_now, in_copy, moved_addresses, release_names  # noqa: E402
from translator.match.release_hand import Shared  # noqa: E402

REPO = Path(__file__).resolve().parents[4]
PORT = REPO / "port"
INTERPRETER = REPO / "tools/interpreter/src"
RUNTIME = ("runtime/ps2float.cpp", "runtime/ee.cpp", "common/ps2_float.cpp", "common/env.cpp", "common/log.cpp")
C_TYPES = {"f": "float", "w": "uint32_t", "q": "uint64_t", "d": "double", "v": "void"}
# What a hand file is translated with: the settings of hostgen.json that say how C is read.
SETTINGS = ("id", "title", "game", "serial", "frame_rate", "tick_rate", "variadic_thunks", "includes", "defines",
            "groups", "overlay_hook", "relocate", "headers", "returns_64", "level_short_names", "records_by_address")


class Check(NamedTuple):
    """A row of checks.tsv."""

    name: str
    ran: int
    args: str = ""
    seed: str = ""
    run: str = ""
    note: str = ""


class Place(NamedTuple):
    """Where a function is on the disc."""

    program: str  # boot_elf (or the second executable's mp_core), frontbin or levels
    level: int
    address: int
    size: int


def shell(command: list) -> str:
    """Run a command and return its output; exits with its errors when it fails."""
    r = subprocess.run([str(c) for c in command], capture_output=True, text=True)

    if r.returncode != 0:
        raise SystemExit(f"discdiff: {' '.join(str(c) for c in command)[:200]}\n{(r.stderr + r.stdout)[-3000:]}")

    return r.stdout


def rows(path: Path) -> list[list[str]]:
    """A table's rows, without its comments."""
    return [line.split("\t") for line in path.read_text(encoding="utf-8").splitlines()
            if line and not line.startswith("#")]


def bare(name: str) -> str:
    """The decompilation's name: hostgen's without the program's suffix."""
    return name.removesuffix("__frontbin")


def unprefixed(text: str, prefix: str) -> str:
    """Hostgen's C of a second executable (hostgen.json "prefix": mp_func_0011F178) with the decompilation's names,
    and its header by the name alone."""
    text = re.sub(rf"\b{prefix}(?=func_)", "", text) if prefix else text
    return re.sub(r'#include "(?:\.\./)+game_protos\.h"', '#include "game_protos.h"', text)


class Disc:
    """The disc's programs and where each function is in them."""

    def __init__(self, source: Path, baserom: Path, game: Path, work: Path):
        # Another release of the decompilation (hostgen.json "release") has its own programs and tables.
        cfg = json.loads((game / "hostgen.json").read_text(encoding="utf-8"))
        release = cfg.get("release", {}).get("version", "")
        self.baserom, self.work, self.source, config = baserom / release, work, source, source / "config" / release
        # The program the levels run with: a second executable's (mp/hostgen.json) is its core.
        self.core = "mp_core" if cfg.get("prefix") else "boot_elf"
        self.sizes = {(r[0], int(r[2], 16)): int(r[3]) for r in rows(config / "inventory.tsv")
                      if len(r) > 4 and r[3].isdigit()}
        catalogue = [r for r in rows(config / "levels/functions.tsv") if len(r) > 2 and r[2].isdigit()]
        self.level_sizes = {r[0]: int(r[2]) for r in catalogue}
        # A level function's address in each level that has it.
        places = [(r[0], {int(p[:2]): int(p[3:], 16) for p in r[6].split(",") if p[2:3] == ":"})
                  for r in catalogue if len(r) > 6]
        self.level_places = dict(places)
        # The same by any of the addresses: a level's copy of a front-end function goes by its own.
        self.level_copies = {(level, at): p for _, p in places for level, at in p.items()}
        self.copy_sizes = {(level, at): self.level_sizes[n] for n, p in places for level, at in p.items()}
        # Places the catalogue files under another function, which C of that level calls by this name.
        for name, text in cfg.get("more_places", {}).items():
            if m := re.fullmatch(r"func_L(\d\d)_([0-9A-F]{8})", name):
                more = {int(p[:2]): int(p[3:], 16) for p in reversed(text.split(","))}
                at = (int(m[1]), int(m[2], 16))
                self.level_places[name] = more | (self.level_places.get(name) or self.level_copies.get(at) or dict([at]))
        self.front_ends = {place: r[0] for r in catalogue if len(r) > 6 and r[1] == "frontbin"
                           for place in dict(places)[r[0]].items()}
        # A copy whose C is void where the port has it with a result, which no caller reads (frontbin_copies.tsv).
        copies = game / cfg.get("frontbin_copies", "tables/frontbin_copies.tsv")
        first = (game / cfg.get("frontbin_copies_of", "hostgen.json")).resolve()  # the program whose C they are
        renamed = release_names(source, first.parent, json.loads(first.read_text(encoding="utf-8")))
        unread = {renamed(n) for n in RESULT_UNREAD}
        self.no_result = unread | ({r[0] for r in rows(copies) if r[-1].endswith("return 0; }") or r[1] in unread}
                                   if copies.is_file() else set())
        # Where functions start: not data the trials may change.
        self.entries = {at for _, at in self.sizes} | {at for _, at in self.level_copies}
        self.gp = {r[1]: int(r[2], 16) for r in rows(source / "config/gp.tsv") if r[0] == (release or "pal")}
        self.gp.setdefault(self.core, int(cfg["asm"]["gp"], 16))
        # The words of the 60 Hz patch, the table's programs by the names the discs' have here (mp_boot: mp_core).
        patched = cfg.get("retail_patches", {})
        spelled = patched.get("sizes_programs", {})
        self.patches = [[spelled.get(r[0], r[0]), *r[1:]] for r in rows(game / patched["table"])] if patched else []
        # The compiler's own routines (doubles, 64-bit products), which the C has as the host's arithmetic.
        self.compiler = {int(r[0][-8:], 16) for r in rows(game / cfg["libraries"]) if r[1:2] == ["libgcc"]}
        # The edits for more players than the game's tables have slots for, by program and address.
        asm = cfg.get("asm") or {}
        asmc.load_wide(asm, game)
        self.wide_table = asm.get("wide")
        self.wide = asmc.parse_wide(self.wide_table)
        self.wide_source = game / self.wide_table["source"] if self.wide_table else None

    def place(self, name: str) -> Place:
        """A function's place. A level's name has its level and address; NAME:BYTES says the size itself."""
        name, _, size = name.partition(":")
        address = int(bare(name).split("_")[-1], 16)

        if m := re.match(r"func_L(\d\d)_", name):
            return Place("levels", int(m[1]), address, int(size or self.level_sizes.get(bare(name)) or self.copy_sizes[int(m[1]), address]) & ~3)

        program = "frontbin" if name.endswith("__frontbin") else self.core
        return Place(program, 0, address, int(size or self.size_at(program, address)) & ~3)

    def size_at(self, program: str, address: int) -> int:
        """The inventory's size of the function at an address. An entry inside a function (one the levels call a few
        instructions in, func_0012FE98) runs to that function's end."""
        if (program, address) not in self.sizes:
            for (where, start), size in self.sizes.items():
                if where == program and start < address < start + size:
                    return start + size - address

        return self.sizes[program, address]

    def words(self, place: Place, address: int, count: int) -> tuple[int, ...]:
        """Words of the program at an address; none where the disc has nothing for it."""
        data, at = self.image(place).read_bytes(), 0
        found: tuple[int, ...] = ()

        while at < len(data):
            start, size = struct.unpack_from("<II", data, at)
            if start <= address and address + 4 * count <= start + size:
                found = struct.unpack_from(f"<{count}I", data, at + 8 + address - start)
            at += 8 + size

        return found

    def code(self, name: str, place: Place) -> tuple[int, ...]:
        """The function's words with the patch in."""
        found = self.words(place, place.address, place.size // 4)
        new = self.patched(name, place)
        return tuple(new.get(4 * i, w) for i, w in enumerate(found))

    def patched(self, name: str, place: Place) -> dict[int, int]:
        """The words hostgen.json "retail_patches" puts into the function (60 Hz), by how far into it they are. A row
        can name a place inside a function of the executable (func_00195C7C, in func_001959F8)."""
        if place.program == "levels":
            return {int(r[2], 16): int(r[4], 16) for r in self.patches if r[:2] == ["levels", bare(name)]}

        found = {int(r[1].split("_")[1], 16) + int(r[2], 16) - place.address: int(r[4], 16)
                 for r in self.patches if r[0] == place.program}
        return {at: word for at, word in found.items() if 0 <= at < place.size}

    def compilers(self, places: list[Place]) -> list[Place]:
        """The compiler's routines that functions call, with what those call: they run on the disc's side, for the
        C's has no call there."""
        found: dict[int, Place] = {}
        todo = [(p, self.compiler) for p in places]
        while todo:
            place, wanted = todo.pop()
            for w in self.words(place, place.address, place.size // 4):
                at = (w & 0x3FFFFFF) << 2
                if w >> 26 in (2, 3) and at not in found and at in (wanted or {a for p, a in self.sizes if p == self.core}):
                    found[at] = Place(self.core, 0, at, self.size_at(self.core, at) & ~3)
                    todo.append((found[at], None))
        return [p for at, p in sorted(found.items()) if all(p.address != at for p in places)]

    def known(self, name: str) -> bool:
        """Whether the inventory has the function."""
        try:
            return self.place(name).size > 0
        except KeyError:
            return False

    def front_of(self, name: str) -> str | None:
        """The front-end function a level's name is a copy of."""
        if (m := re.fullmatch(r"func_L(\d\d)_([0-9A-F]{8})", name)) is None:
            return None
        return self.front_ends.get((int(m[1]), int(m[2], 16)))

    def copy_seed(self, text: str, names: list[str]) -> str:
        """A front-end function's seed file for its copy: NAMES, the copy and the functions that run with it."""
        pairs = []
        for name in names:
            if (front := self.front_of(bare(name).partition(":")[0])) is None:
                continue
            a, b = self.place(front + "__frontbin"), self.place(name)
            pairs.append((a.address, self.words(a, a.address, b.size // 4), b.address, self.words(b, b.address, b.size // 4)))
        return in_copy(text, moved_addresses(pairs, self.gp["frontbin"], self.pointer(self.place(names[0]))))

    def address_in(self, name: str, level: int) -> int | None:
        """Where a function is in a level: a shared one's name has another level's address. None: not there."""
        if (found := re.match(r"func_(?:L(\d\d)_)?([0-9A-F]{6,8})(?![0-9A-F])", name)) is None:
            return None

        if found[1] is None:
            return int(found[2], 16)

        home, address = int(found[1]), int(found[2], 16)
        places = self.level_places.get(name) or self.level_copies.get((home, address)) or {home: address}
        return places.get(level)

    def moved_from(self, name: str, place: Place, text: str) -> list[tuple[int, int, int]]:
        """Where the addresses of another level that a function's C has (OPENRAC_LDATA(16, ...), OPENRAC_LCODE) are
        in PLACE's program: (the level, its address, this one's). A function several levels carry can be written
        with another's names; its two copies form the same address with the same instruction."""
        wanted = {(int(m[1]), int(m[2], 16)) for m in
                  re.finditer(r"OPENRAC_L(?:DATA|CODE)\((\d+), 0x([0-9A-Fa-f]+)u?\)", text) if int(m[1]) != place.level}
        copies = self.level_copies.get((place.level, place.address), {})
        own = formed_now(self.words(place, place.address, place.size // 4), self.pointer(place))
        out = []
        for level in {level for level, _ in wanted}:
            pairs: dict[int, int] = {}
            if level in copies:
                there = place._replace(level=level, address=copies[level])
                theirs = formed_now(self.words(there, there.address, there.size // 4), self.pointer(there))
                pairs = {at: own[i] for i, at in sorted(theirs.items(), reverse=True) if i in own}
            for at in sorted(at for n, at in wanted if n == level):
                code = self.level_copies.get((level, at), {}).get(place.level)
                # An address between two the code forms (a field of a record) moves as the one before it.
                near = max((a for a in pairs if a <= at < a + 0x1000), default=None)
                if code is not None or near is not None:
                    out.append((level, at, code if code is not None else pairs[near] + at - near))
        return out

    def pointer(self, place: Place) -> int:
        """The program's $gp."""
        return self.gp[f"level_{place.level:02}" if place.level else place.program]

    def image(self, place: Place) -> Path:
        """A file of the memory the function's program runs in: the executable and what is loaded over it."""
        from elftools.elf.elffile import ELFFile

        out = self.work / f"image_{place.program}_{place.level}.bin"

        if out.is_file():
            return out

        programs = [self.baserom / f"{self.core}.elf"]

        if place.program == "frontbin":
            programs.append(self.baserom / "frontbin.elf")
        elif place.level:
            programs.append(next((self.baserom / "levels").glob(f"{place.level:02}_*.elf")))

        data = b""

        for path in programs:
            with path.open("rb") as f:
                for s in ELFFile(f).iter_segments():
                    if s["p_type"] == "PT_LOAD" and s["p_filesz"]:
                        held = self.decrypted(s["p_vaddr"], s.data()) if place.level else s.data()
                        data += struct.pack("<II", s["p_vaddr"], s["p_filesz"]) + held

        out.write_bytes(data)
        return out

    def decrypted(self, base: int, data: bytes) -> bytes:
        """A level's segment with its DNAS blocks as they run (rac3-decomp's include/dnas.h): decrypted, the
        first record's flag set so that nothing decrypts them again, and no call to encrypt them after. The
        same bytes when it has none, or the decompilation has no such tool."""
        if not (self.source / "tools/dnas_blocks.py").is_file():
            return data

        if (tools := str(self.source / "tools")) not in sys.path:
            sys.path.append(tools)

        import dnas
        import dnas_blocks

        program = dnas_blocks.Program.__new__(dnas_blocks.Program)
        program.base, program.data = base, data
        program.words = struct.unpack(f"<{len(data) // 4}I", data[:len(data) & ~3])
        words, tables = list(program.words), {}

        for block in program.blocks():
            skip, why = dnas_blocks.skipped(program, block, tables)

            if why:
                sys.exit(f"the DNAS block at 0x{program.address(block.start):08X}: {why}")

            words[block.start:block.end] = dnas.decrypt(program.words[block.start:block.end], block.k2, skip)
            words[block.stub + 8] = 1
            driver, after = dnas_blocks.driver_of(program, block), block.end + dnas.AFTER

            for i in range(after, min(after + 12, len(words))):
                if words[i] >> 26 == 3 and (words[i] & 0x3FFFFFF) << 2 == (driver or 0) & 0xFFFFFFC:
                    words[i] = 0
                    break

        return struct.pack(f"<{len(words)}I", *words) + data[len(data) & ~3:]

    def patch(self, name: str, place: Place, out: Path) -> Path:
        """A file of the words hostgen.json "retail_patches" puts into the function (60 Hz)."""
        words = self.patched(name, place)
        out.write_bytes(b"".join(struct.pack("<III", place.address + at, 4, word) for at, word in words.items()))
        return out


def wide_sites(disc: Disc, place: Place, runs: list[Place]) -> list[tuple[int, dict]]:
    """The sites of asm.wide in the code of a case, as the disc's instructions take them (asmc.py): one of a kind at
    an instruction, but for a call's arguments."""
    if not disc.wide:
        return []

    found = []
    for (home, at), sites in sorted(disc.wide["sites"].items()):
        if home == (place.level or -1) and any(p.address <= at < p.address + p.size for p in runs):
            seen: set[str] = set()
            for site in sites:
                if site["kind"] == "arg" or site["kind"] not in seen:
                    found.append((at, site))
                seen.add(site["kind"])

    return found


def wide_case(disc: Disc, place: Place, sites: list[tuple[int, dict]]) -> str:
    """What tests/discdiff_wide.h has of the case: the sites and the tables they name, where the game has them."""
    names = disc.wide_table["tables"]
    letters = {"ea": "e", "value": "v", "arg": "a", "scratch": "s", "rowoff": "o", "rowptr": "p", "bound": "b", "span": "n"}
    edits = ", ".join(
        f"{{{at:#x}u, '{letters[s['kind']]}', {s.get('table', -1)}, {s.get('register', s.get('slot', 0))}, {s.get('row', 0)}, "
        f"\"{' '.join([s['kind'], *([names[s['table']]] if 'table' in s else [])])}\"}}" for at, s in sites)
    program = disc.wide_table["programs"].get(str(place.level or 39), {})
    tables = []

    for k in sorted({s["table"] for _, s in sites if "table" in s}):
        where, offset, stride, count = disc.wide_table["storage"].get(names[k], "none 0 0 0").split()
        base = {"at": 0, "settings": 0}.get(where, int(program.get(where, "0"), 16))
        if where in ("at", "settings") or base:
            tables.append(f"{{{k}, {base + int(offset, 16):#x}u, {stride}, {count}, {str(where == 'settings').lower()}}}")

    return ("#define WIDE\nstruct Edit { uint32_t at; char kind; int table; int a, b; const char* name; };\n"
            f"const std::vector<Edit> EDITS = {{{edits}}};\n"
            "struct Table { int id; uint32_t at, stride, count; bool of_settings; };\n"
            f"const std::vector<Table> TABLES = {{{', '.join(tables)}}};\n"
            f"constexpr uint32_t SETTINGS = 0x{disc.wide_table['settings']}u;\n")


def wide_object(disc: Disc, work: Path) -> Path:
    """The port's functions the edits call, with what they remember in sections the test program puts back."""
    out = work / "wide.o"
    sections = work / "wide_sections.h"
    sections.write_text('#pragma clang section bss="wide_bss" data="wide_data"\n')
    shell(["clang", "-std=gnu11", "-O1", "-w", "-fno-strict-aliasing", "-fwrapv", "-fno-pic", "-DRAC3_PAL", "-include", sections,
           "-I", disc.wide_source.parent, "-I", REPO / "sdk/include", "-I", PORT / "game/common/include",
           "-I", PORT / "runtime/include", "-I", PORT, "-c", disc.wide_source, "-o", out])
    return out


def kind(t: str) -> str:
    """A C type's kind: f float, d double, q 64-bit, v void, else w (a word)."""
    if "*" in t:
        return "w"
    if re.search(r"\b(float|f32|openrac_f32)\b", t):
        return "f"
    if "double" in t:
        return "d"
    if re.search(r"long long|[us]64\b|int64", t):
        return "q"
    return "v" if t.strip() == "void" else "w"


def narrow(t: str) -> str:
    """A parameter smaller than a register: B, b, H, h (unsigned, signed char and short), else a space."""
    if "*" in t or not (m := re.search(r"\b(char|short|[us](?:8|16))\b", t)):
        return " "
    letter = "b" if m[1] == "char" or m[1].endswith("8") else "h"
    return letter.upper() if "unsigned" in t or m[1].startswith("u") else letter


def parameters(text: str) -> list[str]:
    """The types in a parameter list."""
    params = [p.strip() for p in text.split(",") if p.strip() and p.strip() != "void"]
    return [re.sub(r"\w+$", "", p) if re.search(r"\w[ *]+\w+$", p) else p for p in params]


def translate(game: Path, source: Path, hand: Path, names: list[str], work: Path) -> Path:
    """hostgen's output for a hand file alone: a decompilation of one unit with the names' ASM_FUNC lines."""
    unit = work / "source/src/unit.c"
    unit.parent.mkdir(parents=True)

    for folder in ("include", "config"):
        os.symlink((source / folder).resolve(), work / "source" / folder)

    unit.write_text('#include "common.h"\n' + "".join(f'ASM_FUNC("asm", {bare(n)});\n' for n in names))
    cfg = json.loads((game / "hostgen.json").read_text())
    frontbin = any(n.endswith("__frontbin") for n in names)
    small = {k: cfg[k] for k in SETTINGS if k in cfg}
    small.update(source="src", sources=["src"], entry=names[0], roots=names, symbols=[], hand="hand.tsv",
                 libraries="libraries.tsv", ps2_float=names,
                 asm={"enabled": False, "spr_copies": cfg["asm"].get("spr_copies", False)})
    small["groups"] = [dict(g, path="src") for g in cfg.get("groups", [])] if frontbin else []
    (work / "game").mkdir()
    (work / "game/hostgen.json").write_text(json.dumps(small))
    (work / "game/libraries.tsv").write_text("")
    (work / "game" / hand.name).write_text(Shared(game, cfg).text(hand), encoding="utf-8", errors="surrogateescape")
    (work / "game/hand.tsv").write_text("".join(f"{bare(n)}\t{hand.name}\n" for n in names))

    if "headers" in cfg:
        headers = Path(os.path.normpath(work / "game" / cfg["headers"]))
        headers.parent.mkdir(exist_ok=True)
        os.symlink((game / cfg["headers"]).resolve(), headers)

    r = subprocess.run([sys.executable, str(PORT / "trespasser/translate.py"), "--game", str(work / "game/hostgen.json"),
                        "--source", str(work / "source"), "--out", str(work / "gen"), "--jobs", "1",
                        "--allow-unreadable"], capture_output=True, text=True)
    out = work / "gen/unit.c"

    if r.returncode != 0 or not out.is_file() or "could not read" in out.read_text()[:300]:
        errors = subprocess.run(["clang", "--target=mipsel-linux-gnu", "-std=gnu89", "-fsyntax-only", "-nostdinc",
                                 "-DM2CTX", "-DOPENRAC_HOSTGEN", "-I", str(game / cfg.get("headers", ".")),
                                 "-I", str(source / "include"), "-w", str(hand)], capture_output=True, text=True).stderr
        raise SystemExit(f"discdiff: hostgen does not read {hand}\n{errors[-3000:] or (r.stdout + r.stderr)[-3000:]}")

    return work / "gen"


def seeds(game: Path, hand: Path | None, work: Path, name: str = "") -> Path:
    """The folder of the seed files for a hand file's checks: a release that shares its primary's
    has them written in its names, and so has a second program that reads a file of the first (../../hand/FILE).
    No file of the primary's (the decompilation's C, a line of overrides.tsv, the release's own C): in those the
    names table has for function NAME."""
    shared = Shared(game, json.loads((game / "hostgen.json").read_text(encoding="utf-8")))
    within = Path(os.path.relpath(hand, shared.folder)).as_posix() if hand and shared.folder else "../"
    of_primary = not within.startswith("../") or within in shared.names

    if shared.folder is None or not (of_primary or name):
        return game / "hand/checks"

    out = work / "checks"
    out.mkdir(parents=True)
    file = within if of_primary else name

    # A row may take a file of another hand folder of the primary's (rac3's multiplayer, the boot program's C):
    # its seeds are beside it.
    for folder in dict.fromkeys([shared.folder, hand.parent if hand else shared.folder]):
        for path in (folder / "checks").glob("*.h"):
            (out / path.name).write_text(shared.text(path, file), encoding="utf-8")

    for path in (game / "hand/checks").glob("*.h"):  # the release's own
        shutil.copy(path, out)

    return out


def libraries(work: Path) -> list[Path]:
    """Compile the interpreter and the port's EE runtime once; returns their objects."""
    rename = work / "rename.h"
    rename.write_text('extern "C" void openrac_ee_dma_register_runtime(const char*, unsigned, unsigned);\n')
    crash = work / "crash.cpp"
    crash.write_text('#include "common/crash.h"\n#include <cstdlib>\n'
                     "namespace openrac::crash { const char* report(const char*, Kind) { std::abort(); } }\n")
    flags = ["clang++", "-std=c++20", "-O2", "-w", "-fno-pic", "-ffp-contract=off"]
    port = ["-I", PORT / "runtime/include", "-I", PORT, "-include", rename,
            "-Dopenrac_ee_dma_register=openrac_ee_dma_register_runtime"]
    jobs = [([*flags, "-I", INTERPRETER, "-I", INTERPRETER / "ps2"], p) for p in sorted((INTERPRETER / "ps2").glob("*.cpp"))]
    jobs += [([*flags, *port], p) for p in (*(PORT / r for r in RUNTIME), crash)]

    def build(numbered) -> Path:
        i, (command, path) = numbered
        out = work / f"library_{i}.o"
        shell([*command, "-c", path, "-o", out])
        return out

    with ThreadPoolExecutor(os.cpu_count()) as pool:
        return list(pool.map(build, enumerate(jobs)))


def stub(symbol: str, prototype: tuple[str, str], address: int) -> tuple[str, str]:
    """A function the C calls: its row of the case's CALLEES and its body, which notes the call."""
    result, kinds = kind(prototype[0]), "".join(kind(p) for p in parameters(prototype[1]))
    params = ", ".join(f"{C_TYPES[k]} a{i}" for i, k in enumerate(kinds)) or "void"
    # (Of a double, the word that says most: the upper.)
    copies = "".join(f" memcpy(&x[{i}], (char*)&a{i}{' + 4' if k == 'd' else ''}, 4);" for i, k in enumerate(kinds))
    back = {"v": "(void)v;", "f": "float f; uint32_t t = (uint32_t)v; memcpy(&f, &t, 4); return f;",
            "d": "float f; uint32_t t = v & 0x7F800000 ? (uint32_t)v : (uint32_t)v & 0x80000000u; memcpy(&f, &t, 4); return f;"}.get(
        result, f"return ({C_TYPES[result]})(int64_t)(int32_t)v;")
    body = (f"{C_TYPES[result]} {symbol}({params}) {{ uint32_t x[{len(kinds) + 1}];{copies} "
            f"uint64_t v = discdiff_call(0x{address:X}u, '{result}', {len(kinds)}, x); {back} }}")
    return f"{{0x{address:X}u, \"{kinds}\", '{result}'}}", body


def own_name(name: str) -> tuple[bool, int]:
    """A key that sorts the names of one address with the function's own last: a level's name with nothing after it,
    then the shortest. func_L01_00420340_00456C70 is a caller's own spelling, or another place, and func_004AABF0 a
    declaration without the level, whose type need not be func_L01_004AABF0's (it is void)."""
    return re.fullmatch(r"func_L\d\d_[0-9A-F]{8}", name) is not None, -len(name)


def without_result(source: Path, gen: Path, unit: Path, name: str) -> bool:
    """Whether the decompilation's C of a function is void. hostgen gives one that ends in a call that call's result
    (program.py inherit_results), and a bare `return;` in it zero: nothing the C says."""
    file = source / "src" / unit.relative_to(gen)
    return file.is_file() and bool(re.search(rf"^void\s+{bare(name)}\s*\(", file.read_text(errors="replace"), re.M))


def symbols(objects: list[Path], option: str) -> set[str]:
    """The symbols nm lists of object files with an option (--defined-only, -u)."""
    return {line.split()[-1] for o in objects for line in shell(["nm", option, o]).splitlines() if line.split()}


def numbers_of(disc: Disc, name: str, place: Place) -> tuple[list[int], list[int]]:
    """The numbers a function's code compares with or loads, and the globals it forms the addresses of:
    what the trials of the decompilation's C put into memory, so that its branches go both ways."""
    code = disc.code(name, place)
    formed = {a for a in formed_now(code, disc.pointer(place)).values() if 0x00100000 <= a < 0x01800000}
    small = set()

    for w in code:
        op, rs, low = w >> 26, (w >> 21) & 31, (w & 0xFFFF) - ((w & 0x8000) << 1)
        if op in (0x0A, 0x0B) or op in (0x09, 0x0D, 0x19) and rs == 0 or op == 0x09 and low < 0 and rs != 29:
            small.add(abs(low))

    def of_code(a: int) -> bool:
        """Whether an address is code, or a switch's table of places in it."""
        first = disc.words(place, a & ~3, 1)
        end = place.address + place.size
        return a in disc.entries or place.address <= a < end or bool(first and place.address <= first[0] < end)

    return sorted(small), sorted(a for a in formed if not of_code(a))


def compile_case(check: Check, disc: Disc, gen: Path, unit: Path, seed: Path | None, library: list[Path],
                 known: set[str], work: Path, decompiled: bool, says_nothing: bool = False, guided: bool = False) -> Path:
    """The test program of one function. DECOMPILED: its C is the decompilation's (--gen), which says
    less of what registers and pointers hold than hand C does; tests/discdiff.cpp allows for it.
    SAYS_NOTHING: its C is void, so where it only returns, its result is not compared."""
    name, place = check.name, disc.place(check.name)
    text = unit.read_text()

    if says_nothing:
        start = re.search(rf"^[A-Za-z_][\w *]*?\b{name}\([^;{{]*\)\s*\{{", text, re.M).end()
        end = text.index("\n}\n", start)
        body = re.sub(r"\breturn 0;", "{ openrac_no_result = 1; return 0; }", text[start:end])
        text = "extern int openrac_no_result;\n" + text[:start] + body + text[end:]
        unit = work / "says_nothing.c"
        unit.write_text(text)

    m = re.search(rf"^(?P<type>[A-Za-z_][\w *]*?)\s*\b{name}\((?P<params>[^)]*)\)\s*\{{", text, re.M)

    if m is None:
        raise SystemExit(f"discdiff: the translation of the hand C has no {name}")

    result, types = kind(m["type"]), parameters(m["params"])
    if name in disc.no_result or decompiled and not re.search(r"\breturn\b", text[m.end():].partition("\n}\n")[0]):
        result = "v"  # C with no return in it says nothing of the result
    kinds = "".join(map(kind, types))
    letters = check.args or "".join("p" if "gaddr" in t else "?" for t in types)
    protos = {p[1]: (p[0], p[2]) for p in
              re.findall(r"^(\w[\w *]*?)\s*\b(func_\w+)\(([^)]*)\);", (gen / "game_protos.h").read_text(), re.M)}
    include = ["-I", gen, "-I", REPO / "sdk/include", "-I", PORT / "game/common/include", "-I", PORT / "runtime/include",
               "-I", PORT]
    groups = SEARCH.get(name, [])
    (work / "literals.h").write_text("extern const char openrac_literal_is[]; extern const double openrac_literal[];\n"
                                     "#define OPENRAC_LITERAL(k, v) "
                                     "(openrac_literal_is[k] ? (__typeof__(v))openrac_literal[k] : (v))\n")
    include += ["-include", work / "literals.h"]
    shell(["clang", "-std=gnu11", "-O1", "-w", "-fno-strict-aliasing", "-fwrapv", "-fsigned-char", "-ffp-contract=off",
           "-fno-pic", *include, "-c", unit, "-o", work / "c.o"])
    callees, bodies, pointers, called = [], [], [], set()

    # The functions it calls through their addresses too (openrac_guest_call_regs).
    by_address = {at: n for n in sorted(protos, key=own_name)
                  if n.endswith("__frontbin") == (place.program == "frontbin")
                  or n.startswith("func_L") if (at := disc.address_in(n, place.level))}
    # (With --gen the unit is this function and its static helpers, which call them for it.)
    taken = {int(a, 16) for a in re.findall(r"0x([0-9A-Fa-f]{8})u?\b",
                                            text if decompiled else m[0] + text[m.end():].partition("\n}\n")[0])}

    # A folded function's place in this level (openrac_folded_call: the level and one, above the address).
    for places in re.findall(r"\bopenrac_folded_call\(\(const uint32_t\[\]\)\{([^}]*)\}", text):
        taken |= {int(p, 16) & 0xFFFFFF for p in re.findall(r"0x([0-9A-Fa-f]+)", places)
                  if int(p, 16) >> 24 in (0, (place.level or 0) + 1)}

    named = {disc.address_in(s, place.level) for s in symbols([work / "c.o"], "-u")}

    for at in sorted((taken & by_address.keys()) - named):
        row, body = stub(f"discdiff_at_{at:08X}", protos[by_address[at]], at)
        callees.append(row)
        bodies.append(body)
        pointers.append(at)

    for s in sorted(symbols([work / "c.o"], "-u") - known):
        if address := disc.address_in(s, place.level):
            called.add(address)
            row, body = stub(s, protos.get(s, ("int", "")), address)
            callees.append(row)
            bodies.append(body)

    (work / "stubs.c").write_text("#include <stdint.h>\n#include <string.h>\n"
                                  "uint64_t discdiff_call(uint32_t, char, int, const uint32_t*);\n" + "\n".join(bodies))
    shell(["clang", "-O1", "-w", "-fno-pic", "-c", work / "stubs.c", "-o", work / "stubs.o"])
    # The file's other routines run for real on both sides.
    own = [s for s in symbols([work / "c.o"], "--defined-only") if re.fullmatch(r"func_(L\d\d_)?[0-9A-F]{8}(__frontbin)?", s)]
    runs = [disc.place(n) for n in dict.fromkeys([name, *own, *filter(None, check.run.split(","))])]
    runs = [p._replace(address=disc.address_in(n, place.level) or p.address)
            for n, p in zip(dict.fromkeys([name, *own, *filter(None, check.run.split(","))]), runs)]
    compilers = [p for p in disc.compilers(runs) if p.address not in called]  # (C can call one by its name)
    loads = "".join(f"uint64_t v{i} = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(a[{i}]))); "
                    if k == "q" else f"double v{i} = a_double(a[{i}]); " if k == "d" else f"{C_TYPES[k]} v{i}{{}}; memcpy(&v{i}, &a[{i}], 4); " for i, k in enumerate(kinds))
    call = f"{name}({', '.join(f'v{i}' for i in range(len(kinds)))})"
    names = numbers_of(disc, name, place) if decompiled else ([], [])
    sites = wide_sites(disc, place, runs)
    moved = disc.moved_from(name, place, text) if place.level else []
    tried = ", ".join("{" + ", ".join(f"{{{k}, {v!r}}}" for k, v in g) + "}" for g in groups)
    patched = ", ".join(hex(int(r[2], 16)) for r in disc.patches if r[:2] == [place.program, bare(name)])
    back = {"v": f"{call}; return 0;", "f": f"return fbits({call});",
            "d": f"const double d = {call}; uint64_t v = 0; memcpy(&v, &d, 8); return v;"}.get(result, f"return static_cast<uint64_t>({call});")
    (work / "discdiff_case.inc").write_text(
        f"const std::vector<Callee> CALLEES = {{{', '.join(callees)}}};\n"
        f"const uint32_t RUN[][2] = {{{', '.join(f'{{0x{p.address:X}u, {p.size}u}}' for p in [*runs, *compilers])}}};\n"
        f"constexpr size_t OWN = {len(runs)};  // the rest are the compiler's\n"
        f'#define NAME "{name}"\n#define ENTRY 0x{place.address:X}u\n#define SIZE {place.size}u\n'
        f"#define GP 0x{disc.pointer(place):X}u\n#define LEVEL {-1 if place.level is None else place.level}\n#define KINDS \"{kinds}\"\n#define RESULT '{result}'\n"
        f"#define DECOMPILED {str(decompiled).lower()}\n#define GUIDED {str(guided).lower()}\n"
        f'#define NARROW "{"".join(map(narrow, types))}"\n'
        f'#define ARGS "{letters}"\n'
        f"const std::vector<std::vector<std::pair<int, double>>> GROUPS = {{{tried}}};\n"
        f"const std::vector<uint32_t> CONSTANTS = {{{', '.join(f'{v & 0xFFFFFFFF:#x}u' for v in names[0])}}};\n"
        f"const std::vector<uint32_t> GLOBALS = {{{', '.join(f'{v:#x}u' for v in names[1])}}};\n"
        f"const std::vector<uint32_t> PATCHED = {{{patched}}};\n"
        + (wide_case(disc, place, sites) if disc.wide else "") +
        "struct Moved { int level; uint32_t from, to; };\n"
        f"const std::vector<Moved> MOVED = {{{', '.join(f'{{{n}, {a:#x}u, {b:#x}u}}' for n, a, b in moved)}}};\n}}\n"
        + "".join(f'extern "C" void discdiff_at_{at:08X}();\n' for at in pointers)
        + "namespace {\nstruct At { uint32_t at; void (*function)(); };\n"
        f"const std::vector<At> POINTERS = {{{', '.join(f'{{0x{at:X}u, discdiff_at_{at:08X}}}' for at in pointers)}}};\n}}\n"
        f"extern \"C\" {C_TYPES[result]} {name}({', '.join(C_TYPES[k] for k in kinds)});\n"
        "namespace {\nuint32_t fbits(float f);\n"
        "/** The double a trial's word stands for: the single of those bits, never a denormal. */\n"
        "[[maybe_unused]] double a_double(uint32_t bits) {\n"
        "    float f; bits &= bits & 0x7F800000 ? ~0u : 0x80000000u; memcpy(&f, &bits, 4); return f;\n}\n"
        f"[[maybe_unused]] uint64_t call_c([[maybe_unused]] const uint32_t* a) {{ {loads}{back} }}\n")
    given = [f'-DSEED_FILE="{seed.resolve()}"'] if seed else []
    shell(["clang++", "-std=c++20", "-O2", "-w", "-fno-pic", *given, "-I", work, "-I", INTERPRETER, "-I",
           INTERPRETER / "ps2", "-c", REPO / "port/trespasser/tests/support/discdiff.cpp", "-o", work / "main.o"])
    shell(["clang++", "-no-pie", "-o", work / "case", work / "main.o", work / "c.o", work / "stubs.o", *library, "-lm", "-pthread", "-lrt"])
    return work / "case"


# --search: a function's groups of literals and the numbers to try in them, each [[literal, number], ...].
SEARCH: dict[str, list] = {}
DEFINITION = re.compile(r"^(?P<head>[A-Za-z_][\w *]*?\b(?P<name>func_\w+)\([^;{]*\))\s*\{.*?^\}$", re.M | re.S)


def alone(unit: Path, name: str, out: Path, prefix: str = "") -> Path:
    """The unit with one of its functions only: the others it defines are calls out, as other files' are.
    A function the port wraps (libraries.tsv) is NAME__game there: it gets its own name back."""
    whole = re.sub(rf"\b{name}__game\b", name, unprefixed(unit.read_text(), prefix))
    text = DEFINITION.sub(lambda m: m[0] if m["name"] == name or m["head"].startswith("static") else m["head"] + ";",
                          whole)
    out.write_text(f'#line 1 "{unit.name}"\n{text}')
    return out


def units_of(gen: Path, names: list[str], prefix: str = "") -> dict[str, Path]:
    """The units of hostgen's output that define the names, but for those it took from assembly."""
    wanted, found = set(names), {}

    for path in sorted(gen.rglob("*.c")):
        if path.relative_to(gen).parts[0] in ("prep", "first") or path.name.startswith("asm_"):
            continue
        for m in re.finditer(r"^[A-Za-z_][\w *]*?\b(func_\w+)\([^;{]*\)\s*\{", unprefixed(path.read_text(), prefix), re.M):
            if (own := m[1].removesuffix("__game")) in wanted:
                found[own] = path

    return found


def main(argv: list[str] | None = None) -> int:
    """Check the functions named, or every row; 1 when one is not a pass."""
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--baserom", type=Path, required=True, help="the disc's programs (the decompilation's baserom/)")
    ap.add_argument("--game", type=Path, default=PORT / "game/rac3-pal", help="the game's directory")
    ap.add_argument("--source", type=Path, default=REPO / "games/rac3/decomp", help="the decompilation")
    ap.add_argument("--file", type=lambda file: Path(file).resolve(),
                    help="the hand C, for functions hand.tsv does not have")
    ap.add_argument("--gen", type=Path, help="hostgen's output of the whole game, to check the C it has")
    ap.add_argument("--args", help="in place of the row's")
    ap.add_argument("--seed-file", type=Path, help="in place of the row's")
    ap.add_argument("--run", help="in place of the row's")
    ap.add_argument("--search", type=Path, help="a file of numbers to try in the C (literal_trial.py)")
    ap.add_argument("--guided", action="store_true",
                    help="build the trials on those that ran something new (tests/discdiff_guide.h): for a long function")
    ap.add_argument("--trials", type=int, default=500)
    ap.add_argument("--random", default="1", help="the seed of the trials' random numbers")
    ap.add_argument("--jobs", type=int, default=os.cpu_count())
    ap.add_argument("names", nargs="*")
    args = ap.parse_args(argv)
    cfg = json.loads((args.game / "hostgen.json").read_text(encoding="utf-8"))
    prefix = cfg.get("prefix", "")
    by_hand_rows, c_rows = ([r for r in rows(path)] if (path := args.game / "hand" / file).is_file() else []
                            for file in ("checks.tsv", "c_checks.tsv"))
    hand, c_table = ({r[0]: Check(r[0], int(r[1]), *r[2:]) for r in table} for table in (by_hand_rows, c_rows))
    table = c_table if args.gen else hand
    if args.search:
        SEARCH.update(json.loads(args.search.read_text()))
    names = args.names or list(SEARCH) or list(table)
    # The files by name: hand.tsv has a frontbin function without its suffix, its file says which program.
    files: dict[str, Path] = {}
    shared = Shared(args.game, cfg)

    for tsv in ("hand.tsv", "overrides.tsv", "units.tsv"):
        path = args.game / "hand" / tsv

        for name, file, *_ in rows(path) if path.is_file() else []:
            if "{" in file:
                continue  # the function itself, in the table (hostgen.py read_table_of_c)
            files[name + "__frontbin" if file.startswith("frontbin_") and "__" not in name else name] = shared.path(path, file)

    checks = []

    for name in names:
        c = table.get(name) or hand.get(name, Check(name, 0))  # with --gen, hand C asked for by name has its row too
        checks.append(c._replace(args=args.args or c.args, run=args.run or c.run))

    with (tempfile.TemporaryDirectory(prefix="discdiff-") as folder,
          decomp_view.address_view(args.source.resolve(), "rac3") as source):
        work = Path(folder)
        disc = Disc(source, args.baserom, args.game, work)
        # Hand C is held to what checks.tsv is, in a level's copy of its routine too.
        by_hand = {bare(r[0]) for r in by_hand_rows if r[0] not in {c[0] for c in c_rows}}
        library = libraries(work) + ([wide_object(disc, work)] if disc.wide else [])
        known = symbols(library, "--defined-only")
        by_file: dict[Path, list[Check]] = {}

        units = units_of(args.gen, names, prefix) if args.gen else {}
        headers = args.gen
        if args.gen and prefix:  # the prototypes in the names of the C
            headers = work / "headers"
            headers.mkdir()
            (headers / "game_protos.h").write_text(unprefixed((args.gen / "game_protos.h").read_text(), prefix))

        failed = [n for n in names if args.gen and n not in units]
        print("".join(f"{n}: {args.gen} has no C of it\n" for n in failed), end="")
        unsized = [n for n in names if not disc.known(n)]
        print("".join(f"{n}: the inventory has no size for it\n" for n in unsized), end="")
        failed += [n for n in unsized if n not in failed]
        checks = [c for c in checks if c.name not in failed]

        for c in checks:
            by_file.setdefault(args.file or units.get(c.name) or files[c.name], []).append(c)

        for place in {(p.program, p.level): p for p in (disc.place(c.name) for c in checks)}.values():
            disc.image(place)

        def one(gen: Path, unit: Path, checks_dir: Path, c: Check) -> tuple[bool, str]:
            here = work / f"case_{c.name}"
            here.mkdir()
            seed = args.seed_file or (checks_dir / c.seed if c.seed else None)

            try:
                if c.seed.startswith("front:") and not args.seed_file:
                    text = (checks_dir / c.seed.removeprefix("front:")).read_text(encoding="utf-8")
                    text = re.sub(r'^#include "(\w+\.h)"$', lambda m: (checks_dir / m[1]).read_text(encoding="utf-8"), text, flags=re.M)
                    seed = here / "seed.h"
                    seed.write_text(disc.copy_seed(text, [c.name, *filter(None, c.run.split(","))]), encoding="utf-8")
                says_nothing = False
                if args.gen:
                    says_nothing = without_result(source, args.gen, unit, c.name)
                    unit = alone(unit, c.name, here / "unit.c", prefix)
                decompiled = bool(args.gen) and by_hand.isdisjoint((bare(c.name), disc.front_of(c.name)))
                program = compile_case(c, disc, gen, unit, seed, library, known, here, decompiled, says_nothing, args.guided)
            except SystemExit as e:
                shutil.rmtree(here)
                return False, f"{c.name}: {e}\n"

            place = disc.place(c.name)
            r = subprocess.run([str(program), str(args.trials), args.random, str(disc.image(place)),
                                str(disc.patch(c.name, place, here / "patch.bin"))], capture_output=True, text=True)
            ran = re.search(r"(\d+)/(\d+) instructions run", r.stdout)
            enough = ran is not None and int(ran[1]) >= (c.ran or int(ran[2]))
            shutil.rmtree(here)
            said = r.stdout + ("" if ran else f"{c.name}: the test program stopped ({r.returncode})\n")
            said += "" if enough or r.returncode else f"  only {ran[1]} instructions ran, {c.ran or ran[2]} have to\n"
            return r.returncode == 0 and enough, said

        def a_file(numbered) -> list[tuple[Check, bool, str]]:
            i, (file, wanted) = numbered
            home = work / f"file_{i}"
            home.mkdir()

            if args.gen:
                return [(c, *one(headers, file, seeds(args.game, files.get(c.name), home / c.name, c.name), c)) for c in wanted]

            try:
                gen = translate(args.game, args.source, file, [c.name for c in wanted], home)
                checks_dir = seeds(args.game, file, home)
            except SystemExit as e:
                return [(c, False, str(e) + "\n") for c in wanted]

            return [(c, *one(gen, gen / "unit.c", checks_dir, c)) for c in wanted]

        with ThreadPoolExecutor(args.jobs) as pool:
            # hostgen's output is there already: each function by itself, a file of many would take one job.
            work_items = ([(file, [c]) for file, wanted in by_file.items() for c in wanted] if args.gen
                          else list(by_file.items()))
            for results in pool.map(a_file, enumerate(work_items)):
                for c, passed, said in results:
                    print(said, end="", flush=True)
                    failed += [] if passed else [c.name]

    print(f"discdiff: {len(names) - len(failed)} of {len(names)} pass" + (f"; not {' '.join(failed)}" if failed else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
