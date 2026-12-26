# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Levels that are relocatable modules: their C with one name for each thing (hostgen.json "modules").

Size Matters keeps its front end and each level in a file of its own (LVL/LEVEL_01.REL, in SN's SNR2
format) that the game loads into its heap and relocates. Each is a whole program, engine and all. Its
decompilation names their functions and data by the offset in the module (`func_0999B0`, `D_001F62C8`),
so one name is another thing in each module, and the same function has another name in each.

hostgen knows a function or a global by the address its name states. So the modules' C is written again,
once for each function, whichever modules have it, by its place in the first of them (its home):

    func_0999B0  ->  func_L01_00DE4D30    a function of LEVEL_01 (overlay 1), which the game loads at
                                          0x00D4B380, and of every other module: it has a place in each
    D_001F62C8   ->  D_L01_00F41648       a datum of LEVEL_01, which is somewhere else in the others
    memset       ->  memset               a function of the executable, which the modules link by name
    func_1B83E0  ->  varies_L02_00EEAF60_5F3A2B1C    another function in some of the modules

Where a datum or a function is in the module that is loaded comes from a table that hostgen writes
beside the C (places.json, program.py): a shared function reads a row of it (`OPENRAC_PLACE`).

hostgen.json says which modules the program has and where the game loads each. The first ones are the
homes of what several have:

    "modules": {
      "names": "tables/modules",
      "programs": [{"overlay": 1, "folder": "01_pokitaru", "file": "LVL/LEVEL_01.REL", "base": "0x00D4B380"}]
    }

The units are `modules/levels/<folder>/<offset>.c`, by the home. The bodies are the rows of the
decompilation's config/levels/bodies.tsv; one with no C to read stands in "skip" by its unit and is
translated from the disc like any function with no C, in each module by itself, and so is one in
"from_assembly".

Where a name goes cannot be read from the name: a source written for one module spells that module's
offsets wherever it is placed. `names` holds the port's tables (module_names.py writes them from the
decompilation's objects and the disc): each function's places, where the names of its C go that do not
go where they are spelled, and the data the modules share. hostgen stops when a source has other names
than the tables were written for.

With the disc, the module itself is relocated the same way for the assembly stage (`retail_parts`):
what the console's loader leaves in memory, at the same address.
"""
from __future__ import annotations

import json
import re
import struct
import sys
import tempfile
import zlib
from bisect import bisect_right
from collections.abc import Iterator, Mapping
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass, field, replace
from pathlib import Path

sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import iso9660, tables  # noqa: E402

from translator.csource import cxx_c  # noqa: E402
from translator.disc import retail  # noqa: E402
from translator.catalogue.program import VARIES, is_varying  # noqa: E402

# The decompilation's tables: the accepted bodies, where each module's code ends, the executable's symbols.
BODIES = "config/levels/bodies.tsv"
CODE_ENDS = "config/levels/code_intervals.tsv"
BOOT_SYMBOLS = "config/boot/symbols.tsv"
# The shared headers of the levels' sources.
SHARED = "src/levels/shared"
# The port's tables (module_names.py).
FUNCTIONS, DATA = "functions.tsv", "data.tsv"
# Where the units are, below the prepared copy of the sources, and beside them the places of what they name.
UNITS = "modules"
PLACES, SYMBOLS = "places.json", "symbols.txt"


class ModuleError(Exception):
    """A module, a table or a source is not what the port's tables were written for."""


# ---- The file ---------------------------------------------------------------------------------

_HEADER = struct.Struct("<15I")
_SYMBOL = struct.Struct("<IIHBB")
_RELOCATION = struct.Struct("<IIi")
_WORD = struct.Struct("<I")
# The header's fields: the end of the image (where the relocations by symbol start), their number, the
# symbols and their number, and the packed list of the module's references to itself.
_IMAGE_END, _RELOCATIONS, _SYMBOLS, _SYMBOL_COUNT, _ALIGNMENT, _PACKED = 1, 2, 3, 4, 10, 13
# The header's pointers, which the loader makes whole.
_POINTERS = (4, 12, 20, 24, 28, 32, 52, 56)
# The module that was loaded before this one: the loader's own.
_NEXT_MODULE = 0x30
R_32, R_26, R_HI16, R_LO16 = 2, 4, 5, 6
# A packed reference has its kind in two bits.
_PACKED_KINDS = {0: R_LO16, 1: R_HI16, 2: R_26, 3: R_32}
# A symbol of the executable, that the module only names.
_IMPORT = 1


def signed16(value: int) -> int:
    """The low half of VALUE as the signed number it is in an instruction."""
    return (value & 0xFFFF) - ((value & 0x8000) << 1)


@dataclass(frozen=True)
class Site:
    """One word that the loader changes: its kind, the symbol it names (None for the module itself), and
    what is in it: the offset (plus the symbol's address), or the half of one."""
    kind: int
    symbol: str | None
    value: int
    whole: int | None = None  # of an upper half of the module's own: the offset with its lower half


class Module:
    """A relocatable module: its symbols, and every word that the loader changes."""

    def __init__(self, name: str, data: bytes):
        self.name, self.data = name, data
        self.head = _HEADER.unpack_from(data)
        self.end = self.head[_IMAGE_END]
        self.symbols: list[tuple[str, int, int]] = []  # name, offset, kind
        for i in range(self.head[_SYMBOL_COUNT]):
            name_at, offset, _aux, kind, _flags = _SYMBOL.unpack_from(data, self.head[_SYMBOLS] + i * _SYMBOL.size)
            self.symbols.append((data[name_at:data.index(b"\0", name_at)].decode("ascii"), offset, kind))
        self.exports = {n: offset for n, offset, _kind in self.symbols if offset}
        self.sites: dict[int, Site] = {}
        for at, site in [*self._own_references(), *self._named_references()]:
            if at in self.sites:
                raise ModuleError(f"{name}: two references at 0x{at:X}")
            self.sites[at] = site

    def word(self, at: int) -> int:
        """The word at offset AT, as it is in the file."""
        return _WORD.unpack_from(self.data, at)[0]

    def _packed_list(self) -> list[tuple[int, int]]:
        """(kind, offset) of each reference to the module itself. A byte holds the kind and the distance from
        the one before; a distance of 0 has the offset itself behind it, and an offset of 0 ends the list."""
        out, at, site = [], self.head[_PACKED], 0
        while at:
            descriptor = self.data[at]
            at += 1
            if descriptor & 0xFC:
                site += descriptor & 0xFC
            else:
                site = self.word(at)
                at += 4
                if site == 0:
                    break
            out.append((_PACKED_KINDS[descriptor & 3], site))
        return out

    def _own_references(self) -> Iterator[tuple[int, Site]]:
        packed = self._packed_list()
        # An upper half goes with the next lower half of the list.
        lows: list[int | None] = [None] * len(packed)
        low = None
        for i in range(len(packed) - 1, -1, -1):
            lows[i] = low
            if packed[i][0] == R_LO16:
                low = packed[i][1]
        for (kind, at), pair in zip(packed, lows):
            word = self.word(at)
            if kind == R_HI16:
                if pair is None:
                    raise ModuleError(f"{self.name}: an upper half with no lower half at 0x{at:X}")
                yield at, Site(kind, None, word & 0xFFFF, ((word & 0xFFFF) << 16) + signed16(self.word(pair)))
            elif kind == R_LO16:
                yield at, Site(kind, None, word & 0xFFFF)
            else:
                yield at, Site(kind, None, (word & 0x03FFFFFF) << 2 if kind == R_26 else word)

    def _named_references(self) -> Iterator[tuple[int, Site]]:
        for i in range(self.head[_RELOCATIONS]):
            at, info, addend = _RELOCATION.unpack_from(self.data, self.end + i * _RELOCATION.size)
            yield at, Site(info & 0xFF, self.symbols[info >> 8][0], addend)

    def relocated(self, base: int, executable: Mapping[str, int]) -> bytes:
        """The module's code and data as the game's loader leaves them at BASE (its tables of symbols and
        relocations are behind them). EXECUTABLE has the addresses of the executable's symbols; one it does not
        have is 0, as on the console."""
        if base % self.head[_ALIGNMENT]:
            raise ModuleError(f"{self.name}: 0x{base:08X} is no place for it (a multiple of {self.head[_ALIGNMENT]})")
        image = bytearray(self.data[:self.end])
        for field in _POINTERS:
            if self.word(field):
                _WORD.pack_into(image, field, base + self.word(field))
        _WORD.pack_into(image, _NEXT_MODULE, 0)
        addresses = {}
        for name, offset, kind in self.symbols:
            addresses[name] = executable.get(name, 0) if kind == _IMPORT else base + offset
        for at, site in self.sites.items():
            word = self.word(at)
            target = (addresses[site.symbol] if site.symbol is not None else base) + (
                site.whole if site.whole is not None else site.value)
            if site.kind == R_26:
                word = (word & 0xFC000000) | ((target >> 2) & 0x03FFFFFF)
            elif site.kind == R_HI16:
                word = (word & 0xFFFF0000) | (((target + 0x8000) >> 16) & 0xFFFF)
            elif site.kind == R_LO16:
                word = (word & 0xFFFF0000) | (target & 0xFFFF)
            elif site.kind == R_32:
                word = target & 0xFFFFFFFF
            else:
                raise ModuleError(f"{self.name}: a reference of kind {site.kind} at 0x{at:X}")
            _WORD.pack_into(image, at, word)
        return bytes(image)


# ---- The names --------------------------------------------------------------------------------

_TOKEN = re.compile(
    r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'"
    r"|[A-Za-z_$][\w$]*|0[xX][0-9A-Fa-f]+\w*|\.?\d[\w.]*|\s+|.", re.S)
_IDENTIFIER = re.compile(r"[A-Za-z_$][\w$]*\Z")
# A name that spells an offset in the module it was written for.
SPELLED = re.compile(r"(?:func|D|DAT|d|jtbl|lbl|sub|off)_([0-9A-Fa-f]{6,8})(?:_\w+)?\Z")
_ASM_LABEL = re.compile(r"(?:__asm__|__asm|asm)\Z")
# Each header a source includes has its hash in a comment on the line; the other #include lines are in
# comments (where the C runtime's sources come from).
_INCLUDE = re.compile(r"^[ \t]*#[ \t]*include[ \t]+\"([^\"]+)\"[ \t]*/\* sha256: [0-9a-f]{64} \*/[ \t]*$", re.M)

# Where a name goes, as the tables write it: an offset in the module (`0999B0`), a symbol of the
# executable plus bytes (`@db_dlist+54`), a plain number that the linker made a symbol of (`#1C`), or
# nowhere, when nothing that the body does uses it (`-`: a declaration, a local name).
UNUSED = "-"


def is_offset(target: str) -> bool:
    """Whether TARGET is a place in the module."""
    return target[0] not in "@#-"


def spelled(name: str) -> str | None:
    """Where NAME goes if it goes where it says: the offset it spells, as the tables write one."""
    found = SPELLED.match(name)
    return f"{int(found.group(1), 16):06X}" if found else None


def names_in(text: str) -> Iterator[tuple[int, str]]:
    """(position among the tokens, name) of each identifier of the C in TEXT, and of each assembler label
    on a declaration (`extern Rec D_reset __asm__("D_22F7D8")`), which names the symbol."""
    before = ["", ""]  # the last two tokens that are code
    for i, token in enumerate(_TOKEN.findall(text)):
        if _IDENTIFIER.match(token):
            yield i, token
        elif token.startswith('"') and before[1] == "(" and _ASM_LABEL.match(before[0]):
            yield i, token[1:-1]
        if not (token.isspace() or token.startswith(("/*", "//"))):
            before = [before[1], token]


def targets_of(text: str, elsewhere: Mapping[str, str]) -> dict[str, str]:
    """Each name of TEXT that stands for a thing of the module -> where it goes: as ELSEWHERE has it, else
    where it is spelled."""
    out = {}
    for _i, name in names_in(text):
        target = elsewhere.get(name) or spelled(name)
        if target is not None:
            out[name] = target
    return out


def check_of(targets: Mapping[str, str]) -> str:
    """A short check of a body's names and where they go, for the table."""
    return f"{zlib.crc32(chr(10).join(f'{n}={t}' for n, t in sorted(targets.items())).encode()):08X}"


def written_out(text: str, folders: list[Path], inside: tuple[str, ...] = (), kept: frozenset[str] = frozenset()) -> str:
    """The source with its headers in place: a shared header's names are those of the source that
    includes it, so they are translated with it. KEPT are the ones the port has its own copies of."""
    def one(match: re.Match) -> str:
        name = match.group(1)
        if name in kept:
            return f'#include "{name}"'
        path = next((f / name for f in folders if (f / name).is_file()), None)
        if path is None or name in inside:
            raise ModuleError(f"no header {name}")
        body = written_out(path.read_text(encoding="utf-8"), folders, (*inside, name), kept)
        return f"/* from {name} */\n{body}\n/* end of {name} */"
    return _INCLUDE.sub(one, text)


# The one block of assembly in the levels' C, in one function of each module: a joint's matrix, copied
# as three quadwords through $t0 to $t2. The same copy as C.
_COPY_48 = re.compile(
    r'__asm__ __volatile__\(\s*"lq \$8, 0\(%1\)\\n\\tnop\\n\\tlq \$9, 16\(%1\)\\n\\tnop\\n\\t'
    r'lq \$10, 32\(%1\)\\n\\tnop\\n\\t"\s*"sq \$8, 0\(%0\)\\n\\tnop\\n\\tsq \$9, 16\(%0\)\\n\\tnop'
    r'\\n\\tsq \$10, 32\(%0\)"\s*: : "r"\((\w+)\), "r"\(&([^()]+)\) : "\$8", "\$9", "\$10", "memory"\);')


def assembly_as_c(text: str) -> str:
    """TEXT with its block of assembly as C."""
    return _COPY_48.sub(r"*\1 = \2;", text)


# ---- The units --------------------------------------------------------------------------------

@dataclass(frozen=True)
class Program:
    """One module of the program: its overlay number, its folder's name, its file on the disc and the
    address the game loads it at."""
    overlay: int
    folder: str
    file: str
    base: int


@dataclass(frozen=True)
class Body:
    """One accepted body of a module."""
    offset: int
    size: int
    source: str


@dataclass(eq=False)
class Function:
    """One function: its place in each module that has it, the first one its home, and where the names of its C
    go: the check of them all, those that go somewhere else than they are spelled (`elsewhere`, at the home), and
    by name and module those that go to another thing than at the home (`apart`). The C is the one that the
    decompilation has for the place `written_for`. One module's own copy of a function
    that is translated from its instructions has that function as `whole`."""
    places: dict[int, int]
    size: int = 0
    check: str = ""
    elsewhere: dict[str, str] = field(default_factory=dict)
    apart: dict[tuple[str, int], int] = field(default_factory=dict)
    written_for: tuple[int, int] = (0, 0)
    whole: Function | None = None

    @property
    def home(self) -> tuple[int, int]:
        """Its place in its first module."""
        return next(iter(self.places.items()))

    @property
    def row(self) -> Function:
        """The function as the port's table has it, in all its modules."""
        return self.whole or self


class Layout:
    """What is where in the modules: the functions and the data that they share. A place is (module, offset). DATA has
    the code that no accepted body has as well; ALONE are those of it that each module has to itself, as it has a
    function that is translated from its instructions."""

    def __init__(self, code_ends: Mapping[int, int], functions: list[Function], data: list[dict[int, int]],
                 sizes: Mapping[tuple[int, int], int], alone: frozenset[tuple[int, int]] = frozenset()):
        self.code_ends, self.functions, self.data, self.alone = code_ends, functions, data, alone
        self.datum = {place: d for d in data for place in d.items()}
        self._starts: dict[int, list[int]] = {module: [] for module in code_ends}
        self._at = {}
        for f in functions:
            for place in f.places.items():
                self._starts[place[0]].append(place[1])
                self._at[place] = (f, sizes[place])
        for starts in self._starts.values():
            starts.sort()

    def holder(self, module: int, offset: int) -> tuple[Function, int] | None:
        """The function that has the code at a place, and how far into it that is."""
        starts = self._starts[module]
        i = bisect_right(starts, offset) - 1
        if i < 0:
            return None
        f, size = self._at[module, starts[i]]
        return (f, offset - starts[i]) if offset < starts[i] + size else None

    def usual(self, place: tuple[int, int], module: int) -> int | None:
        """Where the thing at PLACE is in MODULE: the same function's place there, or the datum's. None when nothing
        says so."""
        if place[0] == module:
            return place[1]
        found = self.holder(*place)
        if found is not None:
            places, more = found[0].row.places, found[1]
            return places[module] + more if module in places else None
        return self.datum.get(place, {}).get(module)


class Modules:
    """The modules of a program (hostgen.json "modules"), read from the decompilation's tables and the port's."""

    def __init__(self, source: Path, config_dir: Path, cfg: dict, tables: bool = True):
        spec = cfg["modules"]
        self.source, self.names = source, config_dir / spec["names"]
        self.programs = [Program(p["overlay"], p["folder"], p["file"], int(p["base"], 16)) for p in spec["programs"]]
        self.by_number = {p.overlay: p for p in self.programs}
        # The headers the port has copies of (hostgen.json "headers") stay an #include.
        headers = config_dir / cfg["headers"] if cfg.get("headers") else None
        self.kept = frozenset(p.name for p in headers.glob("*.h")) if headers else frozenset()
        self.skip = set(cfg.get("skip", []))
        self.layout = self.read_layout(set(cfg.get("from_assembly", []))) if tables else None

    def accepted(self) -> dict[int, list[Body]]:
        """The accepted bodies of each module."""
        out: dict[int, list[Body]] = {p.overlay: [] for p in self.programs}
        by_file = {p.file.rpartition("/")[2]: p.overlay for p in self.programs}
        for row in tables.read_tsv(self.source / BODIES, ["module", "offset", "size", "source"], required=True):
            if row["module"] in by_file:
                out[by_file[row["module"]]].append(Body(int(row["offset"], 0), int(row["size"], 0), row["source"]))
        return out

    def sizes(self) -> dict[tuple[int, int], int]:
        """The size of the body at each place."""
        return {(module, b.offset): b.size for module, found in self.accepted().items() for b in found}

    def code_ends(self) -> dict[int, int]:
        """Where the code of each module ends."""
        ends = {row[0]: int(row[2], 16) for row in tables.read_tsv(self.source / CODE_ENDS, required=True)
                if row[2].startswith("0x")}
        try:
            return {p.overlay: ends[p.file.rpartition("/")[2]] for p in self.programs}
        except KeyError as e:
            raise ModuleError(f"{CODE_ENDS} has no {e.args[0]}") from None

    def read_layout(self, from_assembly: set[str]) -> Layout:
        """The functions and the data, as the port's tables have them. One that is translated from its instructions
        ("skip", FROM_ASSEMBLY) has those of each module, so it is a function of its own in each."""
        accepted = {(module, b.offset): b for module, found in self.accepted().items() for b in found}
        self.source_of = {place: b.source for place, b in accepted.items()}
        functions, known = [], set()
        for row in tables.read_tsv(self.names / FUNCTIONS, required=True):
            home, check, others, elsewhere, apart, module = [*row, "", "", "", ""][:6]
            places = dict(_places(home) + _places(others))
            f = Function(places, 0, check, dict(cell.rsplit("=", 1) for cell in elsewhere.split()),
                         {(name, int(module)): int(to, 16) for name, module, to in
                          (_APART.fullmatch(cell).groups() for cell in apart.split())})
            if any(place not in accepted for place in places.items()):
                raise ModuleError(f"{FUNCTIONS} has places that {BODIES} does not have, {home} (write it again: module_names.py)")
            f.size = accepted[f.home].size
            f.written_for = (int(module), places[int(module)]) if module else f.home
            known.update(places.items())
            if len(places) > 1 and (self.unit(f) in self.skip or self.name_at(*f.home, True) in from_assembly):
                functions += [replace(f, places=dict([place]), whole=f) for place in places.items()]
            else:
                functions.append(f)
        if len(known) != len(accepted):
            raise ModuleError(f"{FUNCTIONS} has {len(known)} of {len(accepted)} bodies (write it again: module_names.py)")
        self._copies: dict[str, list[str]] = {}
        for f in functions:
            if f.whole is not None:
                self._copies.setdefault(self.name_at(*f.whole.home, True), []).append(self.name_at(*f.home, True))
        data = [dict(_places(first) + _places(others)) for first, others in
                tables.read_tsv(self.names / DATA, required=True)]
        alone = set()
        for d in data:
            name = self.name_at(*next(iter(d.items())), True)
            if name in from_assembly:
                alone |= d.items()
                self._copies[name] = [self.name_at(*place, True) for place in d.items()]
        return Layout(self.code_ends(), functions, data, {place: b.size for place, b in accepted.items()}, frozenset(alone))

    def copies(self, name: str) -> list[str]:
        """The names of the functions that stand for the function NAME of hostgen.json: one for each module that has
        it when it is translated from its instructions, else itself."""
        return self._copies.get(name, [name])

    def units(self) -> list[str]:
        """The units, one for each function that has C to read."""
        return [self.unit(f) for f in self.layout.functions if not self.skipped(f)]

    def unit(self, f: Function) -> str:
        """The unit of F."""
        module, offset = f.home
        return f"{UNITS}/levels/{self.by_number[module].folder}/{offset:06X}.c"

    def skipped(self, f: Function) -> bool:
        """Whether hostgen.json's "skip" leaves F's C out."""
        return self.unit(f.row) in self.skip

    def inputs(self) -> list[Path]:
        """What the units are written from, for hostgen's fingerprint (the headers and the port's tables are
        in it already)."""
        return [self.source / t for t in (BODIES, CODE_ENDS, BOOT_SYMBOLS)] + sorted(
            {self.source / self.source_of[f.row.written_for] for f in self.layout.functions})

    def executable(self) -> dict[str, int]:
        """The executable's symbols and their addresses."""
        return {r[0]: int(r[1], 16) for r in tables.read_tsv(self.source / BOOT_SYMBOLS, required=True)
                if r[0] != "symbol"}

    def name_at(self, module: int, offset: int, code: bool) -> str:
        """The name that says a place."""
        return f"{'func' if code else 'D'}_L{module:02d}_{self.by_number[module].base + offset:08X}"

    def text_of(self, body: Body) -> str:
        """The body's source, its headers in place and its assembly as C, with the names it was written with."""
        path = self.source / body.source
        return assembly_as_c(written_out(path.read_text(encoding="utf-8"), [path.parent, self.source / SHARED], kept=self.kept))

    def places(self, out: Path) -> dict:
        """Where the functions are and what they look up, as `write` left it under OUT."""
        return json.loads((out / UNITS / PLACES).read_text(encoding="utf-8"))

    def tables(self, out: Path) -> dict[str, list[str]]:
        """The tables that `write` leaves under OUT: what to add to hostgen.json's "catalogues" and "symbols"."""
        return {"catalogues": [str(out / UNITS / FUNCTIONS)], "symbols": [str(out / UNITS / SYMBOLS)]}

    def write(self, out: Path, jobs: int) -> None:
        """The functions' units under OUT, at their names, and their tables. Only files whose text changed are
        written."""
        for program in self.programs:
            (out / UNITS / "levels" / program.folder).mkdir(parents=True, exist_ok=True)
        state = (Writer(self), out)
        functions = self.layout.functions
        if jobs > 1:
            with ProcessPoolExecutor(jobs, initializer=_start, initargs=state) as pool:
                done = list(pool.map(_write_function, range(len(functions)), chunksize=32))
        else:
            _start(*state)
            done = [_write_function(i) for i in range(len(functions))]
        problems = [d.problem for d in done if d.problem]
        if problems:
            raise ModuleError(f"{len(problems)} of {len(done)} functions: " + "; ".join(problems[:4]))
        wanted = {d.path for d in done if d.path}
        for old in (out / UNITS / "levels").rglob("*.c"):
            if old not in wanted:
                old.unlink()
        base = {p.overlay: p.base for p in self.programs}
        symbols = {name: value for d in done for name, value in d.symbols.items()}
        _write(out / UNITS / SYMBOLS, "".join(f"{name} = 0x{value:08X};\n" for name, value in sorted(symbols.items())))
        # Where the functions are, and what the units look up in the module that is loaded.
        code = {name: places for d in done for name, places in d.inside.items()}
        code.update({self.name_at(*f.home, True): f.places for f in functions})
        for d in self.layout.data:
            module, offset = next(iter(d.items()))
            if offset < self.layout.code_ends[module]:
                each = [dict([place]) for place in d.items()] if (module, offset) in self.layout.alone else [d]
                code.update({self.name_at(*next(iter(one.items())), True): one for one in each})
        # Every function by its home's address, with the size of a body: hostgen then knows those that no C names as
        # well (reached through data), and those with no C to read.
        size = {self.name_at(*f.home, True): f.size for f in functions}
        first = {name: next(iter(places.items())) for name, places in code.items()}
        _write(out / UNITS / FUNCTIONS, "".join(
            f"{name}\t0x{base[module] + offset:08X}\t{size.get(name, 0)}\n" for name, (module, offset) in sorted(first.items())))
        looked_up = {name: places for d in done for name, places in d.looked_up.items()}
        where = lambda places: [[module, base[module] + offset] for module, offset in places.items()]  # noqa: E731
        _write(out / UNITS / PLACES, json.dumps({
            "modules": [[p.overlay, p.base] for p in self.programs],
            "functions": {name: where(places) for name, places in sorted(code.items())},
            "looked_up": {name: where(places) for name, places in sorted(looked_up.items())}}, indent=0))

    def retail_programs(self) -> dict:
        """What the assembly stage needs to read the modules from the disc (hostgen.json "asm" "retail")."""
        ends = self.code_ends()
        return {"symbols": str(self.source / BOOT_SYMBOLS), "programs": [
            {"overlay": p.overlay, "file": p.file, "base": p.base, "code_end": ends[p.overlay]} for p in self.programs]}


# A name that goes to another thing in one module: `func_1B83E0@02=1C4410`.
_APART = re.compile(r"(\S+)@(\d+)=([0-9A-F]+)")

def _places(text: str) -> list[tuple[int, int]]:
    """The places of a table's cell."""
    return [(int(module), int(offset, 16)) for module, _, offset in (cell.partition(":") for cell in text.split(",") if cell)]


@dataclass
class Written:
    """What came of one function: its file (None for one that "skip" leaves out), the names of its C that are no place
    in a module and their values, what it looks up in the module that is loaded, the functions it names that start
    inside a body, and what is wrong."""
    path: Path | None = None
    symbols: dict[str, int] = field(default_factory=dict)
    looked_up: dict[str, dict[int, int]] = field(default_factory=dict)
    inside: dict[str, dict[int, int]] = field(default_factory=dict)
    problem: str | None = None


class Writer:
    """Writes the names of the functions' C: what each says, and where the thing is."""

    def __init__(self, modules: Modules):
        self.modules, self.layout, self.executable = modules, modules.layout, modules.executable()

    def goes(self, f: Function, name: str, target: str) -> dict[int, int]:
        """Where NAME of F's C, which goes to TARGET at the home of the row it is from, goes in each of F's modules."""
        home = f.row.home[0]
        out = {}
        for module in f.places:
            to = f.apart.get((name, module))
            out[module] = to if to is not None else self.layout.usual((home, int(target, 16)), module)
            if out[module] is None:
                raise ModuleError(f"nothing says where {name} goes in module {module}")
        return out

    def spelling(self, goes: dict[int, int]) -> tuple[str, dict[int, int]]:
        """The name for what is at GOES, and all the places it has."""
        module, offset = next(iter(goes.items()))
        code = {to < self.layout.code_ends[m] for m, to in goes.items()}
        if len(goes) == 1 and code == {False}:
            # Read in one module only: by its place there.
            return self.modules.name_at(module, offset, False), goes
        found = self.layout.holder(module, offset)
        if found is not None:
            f, more = found
            places = {m: at + more for m, at in f.places.items()}
        else:
            places = self.layout.datum.get((module, offset), {})
            if not places or (module, offset) in self.layout.alone:
                places = {module: offset}
        if goes.items() <= places.items():
            return self.modules.name_at(*next(iter(places.items())), code == {True}), places
        # Other things in some of the modules: a name for this very set of places.
        check = zlib.crc32(",".join(f"{m}:{to:X}" for m, to in goes.items()).encode())
        return f"{VARIES}_L{module:02d}_{self.modules.by_number[module].base + offset:08X}_{check:08X}", goes

    def new_names(self, f: Function, targets: Mapping[str, str]) -> tuple[dict[str, str], dict[str, dict[int, int]]]:
        """Each name of F's C and the one it gets, and the places of the things in the modules, by the names that say
        them. A second name of one thing (declared with a type of its own) has a number after it; the body's own names
        come first."""
        def name_of(name: str) -> str | None:
            target = targets[name]
            if target == UNUSED:
                return None
            if target.startswith("#"):
                return f"D_{int(target[1:], 16):08X}"
            if target.startswith("@"):
                symbol, _plus, more = target[1:].partition("+")
                # Inside a thing of the executable, which never moves: the address itself.
                return f"D_{self.executable[symbol] + int(more, 16):08X}" if more else symbol
            goes = self.goes(f, name, target)
            new, places[new] = self.spelling(goes)
            module, offset = f.home
            if offset <= goes[module] < offset + f.size:
                own.add(name)
            return new
        places: dict[str, dict[int, int]] = {}
        own: set[str] = set()
        names = {name: name_of(name) for name in targets}
        out: dict[str, str] = {}
        taken: dict[str, int] = {}
        for name in sorted(names, key=lambda n: (n not in own, n)):
            new = names[name]
            if new is None:
                out[name] = f"unref_{name}"
                continue
            number = taken.get(new, 0)
            taken[new] = number + 1
            out[name] = f"{new}_{number}" if number else new
        return out, places

    def rewritten(self, text: str, f: Function, targets: Mapping[str, str], done: Written) -> str:
        """TEXT with its names written anew, everything else as it is. DONE gets the places of what it looks up, and
        of the functions that start inside a body (a source can define a second one)."""
        new, places = self.new_names(f, targets)
        pieces = _TOKEN.findall(text)
        called = set(places)  # what it only calls or declares needs no look-up
        for i, name in names_in(text):
            if name not in new:
                continue
            after = next((t for t in pieces[i + 1:] if not (t.isspace() or t.startswith(("/*", "//")))), "")
            if after != "(":
                called.discard(_SECOND.sub("", new[name]) if new[name] not in places else new[name])
            pieces[i] = f'"{new[name]}"' if pieces[i].startswith('"') else new[name]
        done.looked_up = {name: where for name, where in places.items()
                          if len(f.places) > 1 and (is_varying(name) or name not in called)}
        for name, where in places.items():
            found = self.layout.holder(*next(iter(where.items())))
            if found is not None and found[1] and not is_varying(name):
                done.inside[name] = where
        return "".join(pieces)


# The number of a second name (Writer.new_names).
_SECOND = re.compile(r"_\d{1,3}\Z")
_UNREAD = re.compile(r"\bunref_D_[0-9A-Fa-f]{6,8}\b")
_STATE: tuple = ()


def _start(*state) -> None:
    """What each process that writes functions needs."""
    global _STATE
    _STATE = state


def _write_function(number: int) -> Written:
    """The unit of one function."""
    writer, out = _STATE
    modules = writer.modules
    f = modules.layout.functions[number]
    source = modules.source_of[f.row.written_for]
    done = Written()
    try:
        text = modules.text_of(Body(f.row.home[1], f.size, source))
        targets = targets_of(text, f.elsewhere)
        if check_of(targets) != f.check:
            raise ModuleError(f"it has other names than {FUNCTIONS} was written for (write it again: module_names.py)")
        if modules.skipped(f):
            return done
        text = writer.rewritten(text, f, targets, done)
        if source.endswith(".cc"):
            with tempfile.TemporaryDirectory(prefix="openrac-cxx-") as scratch:
                text = cxx_c.convert(text, Path(scratch) / "unit.cc")
    except (ModuleError, cxx_c.NotC, KeyError, OSError) as e:
        done.problem = f"{source} at {f.home[0]:02d}:{f.home[1]:06X}: {e or type(e).__name__}"
        return done
    done.path = out / modules.unit(f)
    # A datum that only C whose result nothing uses reads: the disc's code has no word for it. It is at address 0, so
    # that the rest of the function still comes through.
    done.symbols = dict.fromkeys(_UNREAD.findall(text), 0)
    # A plain number that the linker made a symbol of, under each name that it has here.
    for value in {int(to[1:], 16) for to in targets.values() if to.startswith("#")}:
        done.symbols.update(dict.fromkeys(re.findall(rf"\bD_{value:08X}(?:_\d+)?\b", text), value))
    _write(done.path, text)
    return done


def _write(path: Path, text: str) -> None:
    if not path.is_file() or path.read_text(encoding="utf-8") != text:
        path.write_text(text, encoding="utf-8", newline="\n")


# ---- The disc ---------------------------------------------------------------------------------

def retail_parts(spec: dict, *, image: Path | None = None, folder: Path | None = None) -> dict[int, list[retail.Part]]:
    """The modules of SPEC (Modules.retail_programs) as the assembly stage reads a level's program: from the
    disc IMAGE, or from FOLDER, where the decompilation's setup put the disc's files beside the executable.
    Overlay -> the parts, at the addresses the game gives them. A module that is not there is left out."""
    executable = {r[0]: int(r[1], 16) for r in tables.read_tsv(Path(spec["symbols"]), required=True) if r[0] != "symbol"}
    out = {}
    for p in spec["programs"]:
        if image is not None:
            try:
                data = iso9660.read(image, p["file"])
            except FileNotFoundError:
                continue
        elif folder is not None and (folder / p["file"]).is_file():
            data = (folder / p["file"]).read_bytes()
        else:
            continue
        module = Module(p["file"], data)
        loaded, base, end = module.relocated(p["base"], executable), p["base"], p["code_end"]
        # The header takes the first 0x80 bytes, and the data follows the code.
        start = module.head[_ALIGNMENT]
        out[p["overlay"]] = [retail.Part("header", base, loaded[:start], False),
                             retail.Part("text", base + start, loaded[start:end], True),
                             retail.Part("data", base + end, loaded[end:], False)]
    return out


def beside_the_executable(asm: dict, base: Path) -> list[Path]:
    """The module files that the assembly stage reads when it has no disc image (hostgen.json "asm" "retail" "exe",
    relative to BASE): for hostgen's fingerprint."""
    exe = (asm.get("retail") or {}).get("exe")
    return [(base / exe).parent / p["file"] for p in (asm.get("modules") or {}).get("programs", [])] if exe else []


def configured(source: Path, config_dir: Path, cfg: dict, tables: bool = True) -> Modules | None:
    """The modules of hostgen.json CFG, None for a program that has none. TABLES: read the port's tables."""
    return Modules(source, config_dir, cfg, tables) if cfg.get("modules") else None
