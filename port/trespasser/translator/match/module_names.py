#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Which functions relocatable modules share and where the names in their C go, read from the disc and written as
the port's tables.

hostgen writes each function's C once, for every module that has it (modules.py). Which bodies are one function
follows from their code and from what their C takes (shared_modules.py, interface). Where a name of the C goes in each module is not in the name, but
in the bytes: the decompilation's compiled object of a body says which of its words use which name, and the
module's own relocation records say where those words go. This solves every name at every place from the two,
for the modules of hostgen.json "modules", and writes two tables:

    functions.tsv   each function by its place in the first module that has it (its home): a check of all the
                    names of its C, its places in the other modules, the names that go somewhere else than
                    their spelling says, and the ones that go to another thing in another module
    data.tsv        each datum that functions of several modules use: its place in each

    python3 port/trespasser/translator/match/module_names.py --game port/game/rac5-ntsc/hostgen.trial.json \\
        --source <a built rac5-sm-decomp> --objects <its level gate's work folder> [--image <the disc>]
    ... --check        # only say whether the tables are what this would write

The objects are the ones the decompilation's gate proved against the disc (its tools/level_c_gate.py leaves
them as body_<source>.o). Each is compared with the module here too: the same instructions, and the same
words changed by the loader. Without --image the modules are read from the decompilation's baserom.

The tables hold names, offsets and checks, nothing of the game's code or data.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import sys
from collections import Counter, defaultdict
from collections.abc import Iterable
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass, field, replace
from pathlib import Path

sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import iso9660, resources, tables  # noqa: E402


sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.catalogue import modules as module_view  # noqa: E402
from translator.catalogue import shared_modules  # noqa: E402
from translator.catalogue.modules import R_26, R_32, R_HI16, R_LO16, Body, Module, ModuleError, signed16  # noqa: E402

PINS = "config/levels/modules.tsv"
SOURCES = "config/levels/body_sources.tsv"
NUMBERS = "config/levels/absolute_symbols.tsv"

# The bits of an instruction that a relocation leaves alone.
_KEPT = {R_26: 0xFC000000, R_HI16: 0xFFFF0000, R_LO16: 0xFFFF0000, R_32: 0}


# ---- The object -------------------------------------------------------------------------------

@dataclass(frozen=True)
class Use:
    """One word of a compiled body that uses a name, or a section of its own (".rodata"): the name's
    address plus `addend`; `whole` is the addend of an upper half with its lower half."""
    offset: int
    kind: int
    name: str
    addend: int
    whole: int


@dataclass
class Object:
    """A compiled body: its code, what its words use, and the functions it defines."""
    code: bytes
    uses: list[Use]
    defined: dict[str, int]


_SECTION = struct.Struct("<10I")
_ELF_SYMBOL = struct.Struct("<IIIBBH")
_REL, _RELA, _SYMTAB = 9, 4, 2


def read_object(data: bytes, name: str = "object") -> Object:
    """The code and the relocations of a little-endian MIPS ELF object with one body in .text."""
    word = lambda at: struct.unpack_from("<I", data, at)[0]  # noqa: E731
    text_at = lambda at: data[at:data.index(b"\0", at)].decode()  # noqa: E731
    count, names_index = struct.unpack_from("<HH", data, 48)
    sections = [_SECTION.unpack_from(data, word(32) + _SECTION.size * i) for i in range(count)]
    section_names = [text_at(sections[names_index][4] + s[0]) for s in sections]
    table = next(s for s in sections if s[1] == _SYMTAB)
    symbols, defined = [], {}
    code_index = section_names.index(".text")
    for at in range(table[4], table[4] + table[5], _ELF_SYMBOL.size):
        name_at, value, _size, info, _other, section = _ELF_SYMBOL.unpack_from(data, at)
        # A section's symbol has the section's name.
        symbol = section_names[section] if info & 0xF == 3 else text_at(sections[table[6]][4] + name_at)
        symbols.append(symbol)
        if section == code_index and info & 0xF == 2 and symbol:
            defined[symbol] = value
    base, size = sections[code_index][4], sections[code_index][5]
    uses = []
    for s in sections:
        if s[1] not in (_REL, _RELA) or s[7] != code_index:
            continue
        step = 12 if s[1] == _RELA else 8
        entries = [struct.unpack_from("<II", data, at) for at in range(s[4], s[4] + s[5], step)]
        given = [struct.unpack_from("<i", data, at + 8)[0] for at in range(s[4], s[4] + s[5], step)] if step == 12 else None
        words = [word(base + offset) for offset, _info in entries]
        for i, (offset, info) in enumerate(entries):
            kind, symbol = info & 0xFF, info >> 8
            if kind not in _KEPT:
                raise ModuleError(f"{name}: relocation type {kind} at +0x{offset:X}")
            if given is not None:
                uses.append(Use(offset, kind, symbols[symbol], given[i], given[i]))
                continue
            addend = {R_26: (words[i] & 0x03FFFFFF) << 2, R_32: words[i], R_LO16: signed16(words[i]),
                      R_HI16: (words[i] & 0xFFFF) << 16}[kind]
            whole = addend
            if kind == R_HI16:
                # The record of the lower half that goes with it is the next one of the same symbol.
                low = next((words[k] for k in range(i + 1, len(entries))
                            if entries[k][1] & 0xFF == R_LO16 and entries[k][1] >> 8 == symbol), None)
                if low is None:
                    raise ModuleError(f"{name}: an upper half with no lower half at +0x{offset:X}")
                whole += signed16(low)
            uses.append(Use(offset, kind, symbols[symbol], addend, whole))
    return Object(data[base:base + size], sorted(uses, key=lambda u: u.offset), defined)


# ---- One body ---------------------------------------------------------------------------------

@dataclass
class Placed:
    """Where each name of a body goes at one place: as modules.py's tables write it."""
    targets: dict[str, str] = field(default_factory=dict)
    problems: list[str] = field(default_factory=list)


def one_address(uses: list[Use], module: Module, start: int) -> int:
    """The one offset in the module that every word of these uses agrees on; ModuleError without one."""
    values, lows, highs = set(), set(), []
    for use in uses:
        site = module.sites[start + use.offset]
        if use.kind in (R_26, R_32):
            values.add((site.value - use.addend) & 0xFFFFFFFF)
        elif use.kind == R_LO16:
            lows.add((site.value - use.addend) & 0xFFFF)
        else:
            highs.append((site.value, use.whole))
    if len(lows) > 1 or bool(lows) != bool(highs):
        raise ModuleError("its halves do not go together")
    if lows:
        # The offset has this lower half, and with each use's addend that use's upper half (rounded, as the
        # lower half is signed).
        low, (first, whole) = next(iter(lows)), highs[0]
        near = {((((first << 16) - whole + step) >> 16) & 0xFFFF) << 16 | low for step in (-0x10000, 0, 0x10000)}
        values |= {v for v in near if all(((v + w + 0x8000) >> 16) & 0xFFFF == high for high, w in highs)}
    if len(values) != 1:
        raise ModuleError(f"its words give {len(values)} addresses")
    return values.pop()


def place(module: Module, body: Body, obj: Object, numbers: dict[str, int]) -> Placed:
    """Where each name OBJ uses goes at BODY's place in MODULE. NUMBERS are the names the linker gave a plain
    number: the module has it in the instructions, and no record."""
    out = Placed()
    start, end = body.offset, body.offset + body.size
    sites = {at: module.sites[at] for at in range(start, end, 4) if at in module.sites}
    uses: dict[str, list[Use]] = defaultdict(list)
    for use in obj.uses:
        if use.offset < body.size and use.name not in numbers:
            uses[use.name].append(use)
    words = {start + u.offset: u.kind for group in uses.values() for u in group}
    if words != {at: site.kind for at, site in sites.items()}:
        out.problems.append("the loader changes other words than the object's relocations")
        return out
    plain = {start + u.offset for u in obj.uses if u.name in numbers}
    for at in range(start, end, 4):
        kept = 0xFFFFFFFF if at not in sites and at not in plain else _KEPT[sites[at].kind] if at in sites else 0xFFFF0000
        if (module.word(at) ^ struct.unpack_from("<I", obj.code, at - start)[0]) & kept:
            out.problems.append(f"another instruction at +0x{at - start:X}")
            return out
    for name, group in uses.items():
        symbols = {sites[start + u.offset].symbol for u in group}
        try:
            if symbols == {None}:
                offset = one_address(group, module, start)
                if name in obj.defined and offset != start + obj.defined[name]:
                    raise ModuleError("the body's own name goes elsewhere")
                if name == ".text" and offset != start:
                    raise ModuleError("the body itself is elsewhere")
                out.targets[name] = f"{offset:06X}"
                continue
            # Linked by name: a symbol of the executable, or one that the module gives out itself.
            more = {sites[start + u.offset].value - u.whole for u in group}
            if len(symbols) != 1 or len(more) != 1:
                raise ModuleError("its words name different things")
            symbol, plus = symbols.pop(), more.pop()
            out.targets[name] = (f"{module.exports[symbol] + plus:06X}" if symbol in module.exports else
                                 f"@{symbol}+{plus:X}" if plus else f"@{symbol}")
        except ModuleError as e:
            out.problems.append(f"{name}: {e}")
    out.targets.update({name: f"{start + at:06X}" for name, at in obj.defined.items()})
    out.targets.update({name: f"#{value:X}" for name, value in numbers.items()})
    return out


def elsewhere_of(text: str, targets: dict[str, str]) -> dict[str, str]:
    """The names of the body's TEXT that a table has to list: those that do not go where they are spelled."""
    out = {}
    for name in {n for _i, n in module_view.names_in(text)}:
        spelled = module_view.spelled(name)
        real = targets.get(name, module_view.UNUSED if spelled is not None else None)
        # A symbol of the executable under its own name is no name of the module.
        if real is not None and real != spelled and not (real == f"@{name}" and spelled is None):
            out[name] = real
    by_symbol = Counter(t for t in out.values() if t.startswith("@") and "+" not in t)
    if any(n > 1 for n in by_symbol.values()) or any(t[1:] in targets for t in by_symbol):
        raise ModuleError("two names for one symbol of the executable")
    return out


# ---- The tables -------------------------------------------------------------------------------

_STATE: tuple = ()


def _start(*state) -> None:
    global _STATE
    _STATE = state


def code_of(module: Module, body: Body) -> bytes:
    """What BODY's code is, without where the words that the loader changes go."""
    out = hashlib.sha256()
    for at in range(body.offset, body.offset + body.size, 4):
        site = module.sites.get(at)
        word = module.word(at)
        if site is None:
            out.update(struct.pack("<I", word))
        else:
            out.update(struct.pack("<BI", site.kind, word & _KEPT[site.kind]))
            if site.symbol is not None and site.symbol not in module.exports:
                out.update(f"{site.symbol}+{site.value:X}".encode())
    return out.digest()


@dataclass
class Row:
    """One function: its place in each module that has it (its home first), the module whose C is read, the check of
    its names and the ones that go elsewhere at the home, and where each name that is a place in the module goes in
    each of them."""
    places: dict[int, int]
    written_for: int = 0
    check: str = ""
    elsewhere: dict[str, str] = field(default_factory=dict)
    goes: dict[str, dict[int, int]] = field(default_factory=dict)


# ---- What a source says that its function takes and returns ------------------------------------

# A definition: what comes before the name, the name, and the parameters. The body or a K&R definition's declarations
# follow.
_DEFINITION = re.compile(r"^[ \t]*((?:extern[ \t]+\"C\"[ \t]+)?[A-Za-z_][\w \t*&]*?[ \t*&])(\w+)[ \t]*\(([^;{}]*)\)\s*(\{|(?!__|asm\b)[A-Za-z_])", re.M)
_STATEMENTS = {"if", "for", "while", "switch", "return", "sizeof", "do", "else"}
_INTEGERS = {"char", "short", "int", "long", "bool", "_Bool", "signed", "unsigned", "enum"}
_WORDS_ONLY = {"const", "volatile", "register", "extern", "inline", "__inline__", "__inline", "C"}


def kind_of(declared: str, text: str, depth: int = 0) -> str:
    """How the EE passes something DECLARED so in TEXT: i a general register, l one with all its 64 bits (n for a plain
    long), f a float register, d a double, r a record, v nothing."""
    if re.search(r"[*&\[(]", declared):
        return "i"
    words = [w for w in re.findall(r"\w+", declared) if w not in _WORDS_ONLY]
    if not words or words[0] == "void":
        return "v"
    if words[0] in ("struct", "union"):
        return "r"
    if words[0] in ("float", "double"):
        return words[0][0]
    if words[0] in _INTEGERS:
        return {0: "i", 1: "n"}.get(words.count("long"), "l")
    found = re.search(rf"\btypedef\s+([^;{{}}]*?(?:\{{.*?\}})?[^;{{}}]*?)\b{words[0]}\s*(\)|\[|;)", text, re.S)
    if found is None:
        # A record by its own name, as C++ has it; else a type that the shared headers have.
        return "r" if re.search(rf"\b(?:struct|union|class)\s+{words[0]}\b", text) else f"<{words[0]}>"
    if found.group(2) != ";":
        return "i"
    return "r" if "{" in found.group(1) and "enum" not in found.group(1) else (
        kind_of(found.group(1), text, depth + 1) if depth < 8 else "?")


@dataclass(frozen=True)
class Interface:
    """What the functions that a source defines take, and what the first of them returns, as kind_of has it."""
    takes: str
    returns: str


def interface(source: str) -> Interface:
    """The interface of the functions that SOURCE defines for the program."""
    text = re.sub(r"/\*.*?\*/|//[^\n]*", " ", source, flags=re.S)
    takes, returns = [], []
    for before, name, parameters, after in _DEFINITION.findall(text):
        words = set(re.findall(r"\w+", before))
        if name in _STATEMENTS or words & (_STATEMENTS | {"static", "typedef"}) or (words & {"inline", "__inline__"}):
            continue
        listed = [p for p in parameters.split(",") if p.strip()]
        # In a K&R definition the types are elsewhere: its own words tell it from others.
        kinds = "".join(kind_of(p, text) for p in listed) if after == "{" else f"({parameters})"
        takes.append("" if kinds == "v" else kinds)
        returns.append(kind_of(before, text))
    return Interface(";".join(takes), returns[0] if returns else "?")


def _row(places: dict[int, int]) -> tuple[Row, dict[int, int], str | None]:
    """The row of the function at PLACES, the places where it is another one after all, and what is wrong."""
    _view, _modules, _bodies, _objects, _pins, _numbers, interfaces = _STATE
    home = next(iter(places))
    returns = {module: interfaces[module, at].returns for module, at in places.items()}
    # Its C is the home's own, but for one that returns nothing where another says what it returns.
    better = next((m for m, kind in returns.items() if returns[home] == "v" and kind != "v"), home)
    same = {module: at for module, at in places.items() if returns[module] in ("v", returns[better])}
    row, others, problem = _placed(same, better)
    if problem and better != home:
        row, others, problem = _placed(same, home)
    return row, {module: at for module, at in places.items() if module in others or module not in same}, problem


def _placed(places: dict[int, int], written_for: int) -> tuple[Row, dict[int, int], str | None]:
    """_row with the C that the decompilation has for the module WRITTEN_FOR."""
    view, modules, bodies, objects, pins, numbers, _interfaces = _STATE
    home = next(iter(places))
    body = bodies[written_for, places[written_for]]
    row, others = Row({}, written_for), {}
    try:
        source = (view.source / body.source).read_bytes().replace(b"\r\n", b"\n")
        if hashlib.sha256(source).hexdigest() != pins[body.source]:
            raise ModuleError("not the source its object was made from")
        path = objects / f"body_{Path(body.source).stem}.o"
        obj, text = read_object(path.read_bytes(), path.name), view.text_of(body)
        for module, offset in places.items():
            # The object of this C at every place: the same instructions, and where the names go there.
            placed = place(modules[module], replace(body, offset=offset), obj, numbers.get((written_for, body.source), {}))
            if module == home:
                if placed.problems:
                    raise ModuleError("; ".join(placed.problems[:3]))
                row.elsewhere = elsewhere_of(text, placed.targets)
                targets = module_view.targets_of(text, row.elsewhere)
                row.check = module_view.check_of(targets)
                row.goes = {name: {} for name, target in targets.items() if module_view.is_offset(target)}
            elif placed.problems:
                # One name of this C is two things there.
                others[module] = offset
                continue
            row.places[module] = offset
            for name, goes in row.goes.items():
                goes[module] = int(placed.targets[name], 16)
    except (ModuleError, KeyError, OSError) as e:
        return row, others, f"{body.source} at {home:02d}:{places[home]:06X}: {e or type(e).__name__}"
    return row, others, None


def module_bytes(view: module_view.Modules, program: module_view.Program, image: Path | None) -> bytes:
    """PROGRAM's file, from the disc IMAGE or the decompilation's baserom, checked against the decompilation's pin."""
    data = iso9660.read(image, program.file) if image else (view.source / "baserom" / program.file).read_bytes()
    pin = {r[0]: r[2] for r in tables.read_tsv(view.source / PINS, required=True)}.get(program.file)
    if hashlib.sha256(data).hexdigest() != pin:
        raise ModuleError(f"{program.file} is not the one the decompilation is of")
    return data


def rows_of(view: module_view.Modules, modules: dict[int, Module], objects: Path, jobs: int) -> list[Row]:
    """Every function of the modules."""
    pins = {r[0]: r[1] for r in tables.read_tsv(view.source / SOURCES, required=True)}
    by_file = {p.file.rpartition("/")[2]: p.overlay for p in view.programs}
    numbers: dict[tuple[int, str], dict[str, int]] = defaultdict(dict)
    for row in tables.read_tsv(view.source / NUMBERS, ["module", "source", "symbol", "value"]):
        if row["module"] in by_file:
            numbers[by_file[row["module"]], row["source"]][row["symbol"]] = int(row["value"], 0)
    bodies = {(module, b.offset): b for module, found in view.accepted().items() for b in found}
    sources = {b.source for b in bodies.values()}
    said = {source: interface((view.source / source).read_text(encoding="utf-8")) for source in sources}
    interfaces = {place: said[b.source] for place, b in bodies.items()}
    # The same code is not the same function when the sources say that it takes other things: one that only calls
    # another hands on whatever is in the registers, and its C names them.
    functions = shared_modules.shared({
        p.overlay: {at: (code_of(modules[module], b), interfaces[module, at].takes)
                    for (module, at), b in bodies.items() if module == p.overlay} for p in view.programs})
    order = [p.overlay for p in view.programs]
    state = (view, modules, bodies, objects, pins, dict(numbers), interfaces)
    rows: list[Row] = []
    with ProcessPoolExecutor(jobs, initializer=_start, initargs=state) as pool:
        while functions:
            done = list(pool.map(_row, functions, chunksize=32))
            problems = [p for _row_, _others, p in done if p]
            if problems:
                raise ModuleError(f"{len(problems)} of {len(done)} functions: " + "; ".join(problems[:6]))
            rows += [row for row, _others, _problem in done]
            functions = [others for _row_, others, _problem in done if others]
    return sorted(rows, key=lambda r: (order.index(next(iter(r.places))), next(iter(r.places.values()))))


def data_of(goes: Iterable[dict[int, int]]) -> list[dict[int, int]]:
    """What the names that go nowhere into a function stand for: each thing's place in each module, put together from
    where the functions' names go (GOES). Two that disagree about a module stay two, the one more names say first."""
    times = Counter(tuple(sorted(g.items())) for g in goes)
    at: dict[tuple[int, int], dict[int, int]] = {}
    for one, _n in sorted(times.items(), key=lambda x: (-len(x[0]), -x[1], x[0])):
        whole = dict(one)
        found = {id(at[p]): at[p] for p in one if p in at}
        for other in found.values():
            if any(whole.get(m, o) != o for m, o in other.items()):
                break
            whole.update(other)
        else:
            for p in whole.items():
                at[p] = whole
    return list({id(d): d for d in at.values()}.values())


def places_text(places: Iterable[tuple[int, int]]) -> str:
    """Places as the tables write them."""
    return ",".join(f"{module:02d}:{offset:06X}" for module, offset in places)


def tables_of(view: module_view.Modules, rows: list[Row]) -> dict[str, str]:
    """The texts of the port's tables, by their files' names."""
    order = [p.overlay for p in view.programs]
    layout = module_view.Layout(view.code_ends(), [module_view.Function(r.places) for r in rows],
                                [], view.sizes())
    outside = [goes for r in rows for goes in r.goes.values() if layout.holder(*next(iter(goes.items()))) is None]
    data = []
    for found in data_of(outside):
        places = sorted(found.items(), key=lambda p: order.index(p[0]))
        if len(places) > 1:
            data.append(places)
    data.sort(key=lambda places: (order.index(places[0][0]), places[0][1]))
    layout = module_view.Layout(view.code_ends(), layout.functions, [dict(d) for d in data], view.sizes())
    lines = []
    for r in rows:
        (home, offset), *others = r.places.items()
        apart = [f"{name}@{module:02d}={to:06X}" for name, goes in sorted(r.goes.items()) for module, to in goes.items()
                 if layout.usual((home, goes[home]), module) != to]
        lines.append("\t".join([places_text([(home, offset)]), r.check, places_text(others),
                                " ".join(f"{n}={t}" for n, t in sorted(r.elsewhere.items())), " ".join(apart),
                                f"{r.written_for:02d}" if r.written_for != home else ""]).rstrip("\t"))
    top = ("# Written by port/trespasser/translator/match/module_names.py from the disc and the decompilation's objects; do not edit.\n"
           "# Names, offsets and checks, nothing of the game's code or data. A place is module:offset.\n")
    return {module_view.FUNCTIONS: (
        "# The functions of the modules, each by its place in the first module that has it.\n" + top +
        "#\n"
        "# place\tcheck of its names\tplaces in other modules\tnames that do not go where they are spelled: an offset, "
        "@symbol+bytes of the\n"
        "# executable, #number, or - when nothing uses it\tname@module=offset where one does not go to the same function or "
        "datum as at the first place\tthe\n"
        "# module whose C it is, when not the first\n"
        "#\n" + "".join(line + "\n" for line in lines)),
        module_view.DATA: (
        "# What the functions of several modules use there, besides each other: its place in each.\n" + top +
        "#\n# first place\tplaces in other modules\n#\n" +
        "".join(f"{places_text(d[:1])}\t{places_text(d[1:])}\n" for d in data))}


def main(argv: list[str] | None = None) -> int:
    """Write the tables, or with --check compare them; the exit code."""
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", type=Path, required=True, help="the game's hostgen.json")
    ap.add_argument("--source", type=Path, required=True, help="the decompilation")
    ap.add_argument("--objects", type=Path, required=True, help="the folder with its compiled bodies (body_*.o)")
    ap.add_argument("--image", type=Path, help="the disc image (default: the modules in the decompilation's baserom)")
    ap.add_argument("--check", action="store_true", help="write nothing: say whether the tables are up to date")
    ap.add_argument("--jobs", type=int, default=0)
    args = ap.parse_args(argv)
    cfg = json.loads(args.game.read_text(encoding="utf-8"))
    status = 0
    try:
        view = module_view.configured(args.source.resolve(), args.game.resolve().parent, cfg, tables=False)
        if view is None:
            ap.error(f"{args.game} has no \"modules\"")
        modules = {p.overlay: Module(p.file, module_bytes(view, p, args.image)) for p in view.programs}
        rows = rows_of(view, modules, args.objects, args.jobs or resources.hostgen_workers(1, 0))
        print(f"{len(modules)} modules, {sum(len(r.places) for r in rows)} bodies, {len(rows)} functions")
        for name, text in tables_of(view, rows).items():
            path = view.names / name
            same = path.is_file() and path.read_text(encoding="utf-8") == text
            if args.check:
                status |= not same
            elif not same:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8", newline="\n")
            print(f"{path}: {len(text)} bytes, " + ("up to date" if same else "OUT OF DATE" if args.check else "written"))
    except (ModuleError, OSError) as e:
        print(f"module_names: error: {e}", file=sys.stderr)
        return 1
    return status


if __name__ == "__main__":
    sys.exit(main())
