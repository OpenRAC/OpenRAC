#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""hostgen: a decompilation's C, written again to run natively in the port.

    python3 port/trespasser/translate.py --game port/game/rac1-pal/hostgen.json \\
        --source games/rac1 --out build/port/rac1/gen

reads every C file of the decompilation (as the console's C, through Clang),
and writes, under --out:

    <unit>.c          each file of the decompilation, as host C (lower.py)
    game_protos.h     every function of the program, with its definition's signature
    stubs.c           the functions that have no C yet: they log that they ran
    functions.c       every function by code address, per overlay, for GFN
    hooks.c           the hook points mods may take (libraries.tsv `hook`), and their table
    units.txt         the list of generated .c files, for the build
    report.json/.md   what was translated, what became a stub and why

The decompilation is never changed; hostgen works on prepared copies under
--out/prep (prep.py). See port/trespasser/README.md.
"""

from __future__ import annotations

import argparse
import bisect
import hashlib
import json
import os
import pickle
import re
import shutil
import subprocess
import sys
import time
from collections import Counter
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from pathlib import Path, PurePosixPath

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
sys.path.insert(1, str(next(p for p in Path(__file__).resolve().parents if (p / "tools/openrac_common").is_dir()) / "tools"))
from openrac_common import resources, tables  # noqa: E402


sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if p.name == "trespasser")))
from translator.mips import asmc  # noqa: E402
from translator.links import data_refs  # noqa: E402
from translator.links import extract  # noqa: E402
from translator.links import addresses, facts  # noqa: E402
from translator.mips import asmext  # noqa: E402
from translator.csource import clangast  # noqa: E402
from translator.csource import trees  # noqa: E402
from translator.catalogue import derived  # noqa: E402
from translator.csource import decomp_view  # noqa: E402
from translator.catalogue import release  # noqa: E402
from translator.disc import retail  # noqa: E402
from translator.links import variant_check  # noqa: E402
from translator.checks import level_variants  # noqa: E402
from translator.catalogue import modules as module_view  # noqa: E402
from translator.csource import ctype  # noqa: E402
from translator.csource import patched_c  # noqa: E402
from translator.csource import wide_c  # noqa: E402
from translator.csource import prep  # noqa: E402
from translator.match.release_hand import Shared  # noqa: E402
from translator.lower.lower import FnReport, LEVEL_SHORT_MISS, OTHER_LEVEL, STALE_JUMP_TABLE, Unit, UnitReport  # noqa: E402
from translator.catalogue.program import Function, Program, Signature, callers_of_unprototyped, foreign_level, is_varying, keep_place_levels, named_level, shared_without_c, users_of_unresolved_derived, users_of_vu0_assembly, vu0_moves, _vu0_op, canon, cname, index_unit, prototype, inherit_results, uninherit_void_results, unbacked_results, merge, read_call_copies, read_level_twins, read_places, read_split_places, read_symbols, read_catalogue, params_from_declarations, widen_forwarded, widen_returns  # noqa: E402
from translator.catalogue import program as program_module  # noqa: E402  (its NAME_PREFIX)

HERE = Path(__file__).resolve().parent
PROGRAM_FILES = ["stubs.c", "functions.c", "hooks.c", "libraries.c", "game_info.c", "game_protos.h"]

_STATE: dict = {}


def read_extents(spec: dict | None, source: Path) -> dict[int, int]:
    """hostgen.json "executable_extents": where each executable function starts and how far it
    runs, so that a name the C only declares inside another function's extent (an address of
    another version or another program) starts nothing there (retail.starts_of). Up Your
    Arsenal's front-end C declares frontbin's and the US release's names, which cut boot_elf's
    functions apart and dropped their jump tables' targets.

    "sources": [DIR, ...]: the decompilation's own definitions under those directories, its C
    definitions and its INCLUDE_ASM, ASM_FUNC and LINKER_REMNANT lines, each running to the next
    one. "report": PATH with "units": PREFIX: the sizes its objdiff progress report gives (the
    units whose name starts with PREFIX)."""
    if not spec:
        return {}
    out: dict[int, int] = {}
    starts: set[int] = set()
    for folder in spec.get("sources", []):
        for path in sorted((source / folder).rglob("*.c")):
            text = path.read_text(errors="replace")
            for m in _DEFINED.finditer(text):
                name = m.group(1) or m.group(2)
                starts.add(int(name[5:13], 16))
    ordered = sorted(starts)
    for a, b in zip(ordered, ordered[1:]):
        if b - a <= _LONGEST:  # not across the gap between two code sections
            out[a] = b - a
    report = spec.get("report")
    path = source / report if report else None
    if path is not None and path.is_file():
        for unit in json.loads(path.read_text()).get("units", []):
            if not unit.get("name", "").startswith(spec.get("units", "")):
                continue
            for f in unit.get("functions", []):
                address = int(f.get("metadata", {}).get("virtual_address", 0))
                if address:
                    out[address] = int(f.get("size", 0))
    return out


# The longest a function is taken to run to the next definition (the longest of boot_elf's is
# 0x2000 bytes): past it lies another code section.
_LONGEST = 0x10000

# A function the decompilation defines: an assembly stub line, or a C definition's head (its
# name, then its parameters, not ended by a semicolon).
_DEFINED = re.compile(
    r'^[ \t]*(?:INCLUDE_ASM|ASM_FUNC|LINKER_REMNANT)\(\s*"[^"]*"\s*,\s*(func_[0-9A-F]{8})\s*\)'
    r'|^(?!extern\b|typedef\b)[A-Za-z_][\w \t\*]*?\b(func_[0-9A-F]{8})[ \t]*\([^;{}]*\)[ \t]*(?:\{[^\n]*)?$',
    re.M)

def _init(state: dict) -> None:
    _STATE.update(state)
    program_module.set_name_prefix(state.get("prefix", ""))


def _index_one(rel: str):
    """REL read alone: its tree kept for the lowering, and what it defines (_index_unit)."""
    s = _STATE
    unit, err = clangast.parse_unit(s["clang"], s["root"], rel, s["flags"])
    if unit is None:
        return rel, None, [f"Clang could not read it: {err.strip()[:2000]}"], []
    trees.store(s["out"] / trees.FOLDER, unit, rel)
    return _index_unit(rel, unit)


def _index_unit(rel: str, unit: clangast.Unit):
    """What a unit defines: a Program of its own, the problems, and the changes made to its C."""
    s = _STATE
    part = Program()
    part.set_names(s["names"].get("code"), s["names"].get("data"))
    part.groups = s["groups"]
    part.records_by_address = s.get("records_by_address", False)
    part.records_in_registers = s.get("records_in_registers", False)
    problems = index_unit(part, rel, unit.ast)
    note_aliases(part, rel, unit.fixes)
    return rel, part, problems, unit.fixes


def note_aliases(part: Program, rel: str, fixes: list[str]) -> None:
    """Gives a unit's Program the names its corrections (clangast.fix_from_diagnostics) made up."""
    for fix in fixes:
        if fix.startswith("alias "):
            _, name, symbol = fix.split()
            part.aliases[(rel, name)] = symbol


def _index_one_pickled(rel: str) -> bytes:
    """_index_one's answer as the pool hands it back, pickled already: the main process keeps the
    bytes for a second translation (main's FIRST) and reads them again rather than the units."""
    return pickle.dumps(_index_one(rel), protocol=4)


def _refused(rels: list[str]) -> list[str]:
    return trees.refused(_STATE["command"], _STATE["root"], rels)


def _index_batch(rels: list[str]) -> dict[str, bytes]:
    """_index_one_pickled's answers for a batch of units that one Clang reads (trees.py), without
    the units that have to be read alone."""
    s = _STATE
    answers = {}

    def use(rel: str, unit: clangast.Unit) -> None:
        trees.store(s["out"] / trees.FOLDER, unit, rel)
        answers[rel] = pickle.dumps(_index_unit(rel, unit), protocol=4)

    with trees.quiet_collector():
        trees.read_batch(s["command"], s["root"], rels, use)
    return answers


def _lower_one(rel: str):
    s = _STATE
    report = UnitReport(rel)
    unit, err = trees.load(s["out"] / trees.FOLDER, s["root"], rel), ""
    if unit is None:
        unit, err = clangast.parse_unit(s["clang"], s["root"], rel, s["flags"])
    out = s["out"] / generated_name(rel)
    if unit is None:
        report.problems.append(f"Clang could not read it: {err.strip()[:2000]}")
        # The build still expects the file: its functions are stubs (stubs.c).
        out.parent.mkdir(parents=True, exist_ok=True)
        _write(out, f"/* Generated by port/trespasser: Clang could not read {rel}; report.md says why.\n"
                    " * Its functions are stubs (stubs.c) until it reads. */\n")
        return report
    report.fixes = s["fixes"].get(rel, unit.fixes)
    text = protos_include(Unit(s["program"], rel, unit.ast, report).emit(), generated_name(rel))
    report.problems += other_level_references(s["program"], text)
    out.parent.mkdir(parents=True, exist_ok=True)
    if not out.exists() or out.read_text() != text:
        out.write_text(text)
    return report


# What a translation writes for a level's function or global (OPENRAC_LDATA(1, ...), a call of
# mp_func_L01_..., openrac_call_in_copy(1, ...)): the level it is that level's.
LEVEL_REFERENCE = re.compile(r"\bOPENRAC_L(?:DATA|CODE)\(\s*(\d+)\s*,\s*\w+\)"
                             r"|\bopenrac_(?:call|code|data)_in_copy\(\s*(\d+)\s*,\s*\w+"
                             r"|\b\w*?(?:func|FUN)_L(\d\d)_[0-9A-Fa-f]{8}(?:_[0-9A-Fa-f]{8})?(?![0-9A-Za-z])")


DEFINITION = re.compile(r"^(?!static const|typedef|struct|union|enum)[A-Za-z_][\w \t*]*?\b(\w+)\([^;]*$")


def other_level_references(program: Program, text: str) -> list[str]:
    """What a translated unit takes from a level this executable does not load (hostgen.json
    "place_levels"), one problem each: another executable's level function or global, at that
    executable's address. The multiplayer program ran the story's C at its own places and wrote level
    1's globals (0x001DFD00) into its own data (#1408): its menus' guber table read 0 and a WAD header
    broke. Such a function goes in "from_assembly" (its instructions, at this program's addresses)."""
    if getattr(program, "place_levels", None) is None:
        return []
    found = {}
    fn = None
    for line in text.splitlines():
        head = DEFINITION.match(line)
        if head:
            fn = head.group(1)
        for m in LEVEL_REFERENCE.finditer(line):
            level = int(next(g for g in m.groups() if g is not None))
            if level not in program.place_levels and m.group(0) != fn:
                found.setdefault((fn or "the unit", m.group(0)), level)
    return [f"{OTHER_LEVEL}{fn}: {what} is level {level}'s, which this executable does not load"
            for (fn, what), level in sorted(found.items())]


def protos_include(text: str, name: str) -> str:
    """A unit's TEXT with its game_protos.h named from the unit's own folder (NAME, generated_name)
    when it is a second executable's ("prefix"): the game's library compiles it with the first
    program's generated folder on its include path, whose game_protos.h is the first program's."""
    depth = name.count("/")
    if not program_module.NAME_PREFIX or not depth:
        return text
    return text.replace('#include "game_protos.h"', f'#include "{"../" * depth}game_protos.h"', 1)


def generated_name(rel: str) -> str:
    """A unit's name in the generated folder: its path without the leading "src/"."""
    return rel[4:] if rel.startswith("src/") else rel


def load_config(path: Path) -> dict:
    """A game's hostgen.json, with the defaults of the keys it leaves out."""
    cfg = json.loads(path.read_text())
    cfg.setdefault("sources", ["src"])
    cfg.setdefault("skip", [])
    cfg.setdefault("includes", ["include", "src"])
    cfg.setdefault("defines", [])
    cfg.setdefault("host_functions", [])
    cfg.setdefault("names", {})
    cfg.setdefault("symbols", [])
    cfg.setdefault("groups", [])
    # The units frontbin_copy_units writes (hostgen.json "frontbin_copies"), which the decompilation
    # does not have: units_of lists them, so the build knows their files before a run.
    cfg["frontbin_copy_units"] = frontbin_copy_rows(path.parent, cfg)
    # And those own_units writes (hostgen.json "own_units"): the port's C for functions with no file there.
    cfg["own_unit_texts"] = own_unit_texts(path.parent, cfg)
    # asm.wide: the widened arrays' sites (asmc.parse_wide), a JSON file beside the configuration.
    asmc.load_wide(cfg.get("asm") or {}, path.parent)
    # "prefix": every C name the program defines starts with it (program.cname), a second executable
    # of the disc built into the same port ("executables" of the first: cmake/Games.cmake).
    program_module.set_name_prefix(cfg.get("prefix", ""))
    return cfg


def read_table_of_c(table: Path, within: str = "", shared: Shared | None = None) -> dict[str, str]:
    """name -> C from a "name<TAB>file" table (files relative to the table's
    directory); several names may share one file, which
    then stands for all of them (the same text object). A row's third column names the source
    directory its function is in, where two programs have a function of one name (rac3's boot
    program and front end): only WITHIN that directory's rows are read, else those with none. A row
    may have the function itself for its file ("name<TAB>void name(s32 a) { ... }"), for one of a line.
    SHARED: the primary release's files, read in this release's names (hostgen.json "hand_shared")."""
    shared = shared or Shared(table.parent, {})
    out: dict[str, str] = {}
    texts: dict[Path, str] = {}
    for line in table.read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, rel, *program = line.split("\t")
        if (program[0].strip() if program else "") != within:
            continue
        if "{" in rel:
            out[name.strip()] = rel.strip() + "\n"
            continue
        path = shared.path(table, rel.strip())
        if path.is_file():
            if path not in texts:
                texts[path] = shared.text(path)
            out[name.strip()] = texts[path]
    return out


def read_hand(config_dir: Path, cfg: dict, within: str = "") -> dict[str, str]:
    """The port's own C for the game's hand-written assembly (hostgen.json
    "hand": a table beside the game's configuration, files relative to it):
    written from what each retail routine does, in the decompilation's
    dialect, and translated like the game's C. WITHIN: read_table_of_c."""
    table = cfg.get("hand")
    if not table or not (config_dir / table).is_file():
        return {}
    return read_table_of_c(config_dir / table, within, Shared(config_dir, cfg))


def read_overrides(config_dir: Path, cfg: dict, within: str = "") -> dict[str, str]:
    """The port's own C for functions the decompilation has as matching C (hostgen.json
    "overrides": a table beside the game's configuration, files relative to it, as "hand"): what
    the port has to do otherwise than the matching C says, in the decompilation's dialect,
    translated like the game's C in place of the matched definition (prep.use_overrides). WITHIN: read_table_of_c."""
    table = cfg.get("overrides")
    if not table or not (config_dir / table).is_file():
        return {}
    return read_table_of_c(config_dir / table, within, Shared(config_dir, cfg))


def read_long_long_128(source: Path, cfg: dict) -> dict[str, tuple[str, ...]]:
    """The units whose `long long` is a 128-bit integer (hostgen.json "long_long_128"), as paths
    from the decompilation's top (src/game/draw.c): every unit of "sources" but "skip" and the
    objects a table of the decompilation names as another compiler's, {"except_objects": TABLE,
    "except_compilers": [NAME, ...]}: whitespace-separated rows, the object (its path with the
    build directory first, build-sn/core/00125630.o for src/core/00125630.c) first, the compiler
    third. rac1-pal: SN's GCC 2.95.3, which built the game, has a 128-bit long long; Sony's 2.9-ee
    built the libraries config/core_text.objects marks ee29 (libmpeg's 64-bit `long long v[2]`).
    Or {"units": {UNIT: [NAME, ...]}}: those units alone, each with the typedefs of `long long` it
    uses, where few do (rac3's levels copy quadwords through common.h's u64). Each unit -> those."""
    spec = cfg.get("long_long_128")
    if not spec:
        return {}
    if "units" in spec:
        return {unit: tuple(names) for unit, names in spec["units"].items()}
    others: set[str] = set()
    table = source / spec.get("except_objects", "")
    if spec.get("except_objects") and table.is_file():
        compilers = set(spec.get("except_compilers", []))
        for line in table.read_text().splitlines():
            row = line.split()
            if not row or row[0].startswith("#") or len(row) < 3 or row[2] not in compilers:
                continue
            others.add(Path(*Path(row[0]).parts[1:]).with_suffix(".c").as_posix())
    units = set()
    for src in cfg["sources"]:
        for p in c_files(source / src):
            rel = p.relative_to(source).as_posix()
            if any(rel == s or rel.startswith(s.rstrip("/") + "/") for s in cfg["skip"]) or other_levels_unit(rel, cfg):
                continue
            if any(rel == f"{s.rstrip('/')}/{o}" for s in cfg["sources"] for o in others):
                continue
            units.add(rel)
    return dict.fromkeys(sorted(units), ())


def read_aliases(source: Path, cfg: dict) -> dict[str, str]:
    """The decompilation's readable names, each a macro for an address name (hostgen.json
    "aliases": headers in the decompilation of `#define NAME func_ADDR` lines), or none.
    A `.json` entry is a table of values its own build derived ({"values": {name: "0x..."}},
    Going Commando's build/boot/placed.json), read for its carried names only (prep.py,
    read_carried_aliases)."""
    out: dict[str, str] = {}
    for header in cfg.get("aliases", []):
        path = source / header
        if not path.is_file():
            continue
        if path.suffix == ".json":
            out.update(prep.read_carried_aliases(path.read_text(encoding="utf-8", errors="surrogateescape")))
        else:
            # A readable name for an address name: in another release, for the release's name (the
            # carried names above are the release's already).
            out.update({k: in_release(v) for k, v in prep.read_aliases(prep.read_alias_header(path)).items()})
    return out


def read_drafts(config_dir: Path, cfg: dict) -> tuple[str, set[str]] | None:
    """The files whose own pending C is read in place of their assembly stub (hostgen.json
    "drafts": {"guard": the macro the decompilation keeps it under, "units": a list beside the
    game's configuration, one file a line from the decompilation's top, # for comments})."""
    drafts = cfg.get("drafts")
    if not drafts or not (config_dir / drafts["units"]).is_file():
        return None
    units = {line.split("#")[0].strip() for line in (config_dir / drafts["units"]).read_text().splitlines()}
    return drafts["guard"], units - {""}


def read_candidates(source: Path, cfg: dict, files: dict[str, str] | None = None) -> dict[str, str]:
    """Candidate C for functions the decompilation still has as assembly
    (hostgen.json "candidates": a table in the decompilation, one
    "name<TAB>file[<TAB>...]" line each, the file relative to the decompilation, further
    columns ignored; lines
    starting with # are comments). A missing table means none: the
    decompilation decides what it offers. Each is C that does what the retail
    function does without matching its bytes; the matching build never sees it.
    hostgen.json "candidates_left_out" (name -> why) names those that cannot be read yet, and
    "candidate_folders_left_out" (folder -> why) leaves out every candidate whose file is under one
    of those folders of the decompilation (a program whose retail code the build reads, so its
    instructions are translated in place of another release's drafts). "candidate_gates_left_out"
    (verdict -> why) leaves out every candidate whose gate column (the table's sixth: the functional
    gate's verdict, `differs-fuzz; ...` or `build: ...`) starts with one of those words: C the gate
    found to behave otherwise than retail, or could not build or run, is not put in its place.
    FILES, when given, gets each candidate's file (relative to the decompilation)."""
    table = cfg.get("candidates")
    left_out = cfg.get("candidates_left_out", {})
    folders = tuple(f.rstrip("/") + "/" for f in cfg.get("candidate_folders_left_out", {}))
    gates = set(cfg.get("candidate_gates_left_out", {}))
    if not table or not (source / table).is_file():
        return {}
    out: dict[str, str] = {}
    texts: dict[Path, str] = {}
    for line in (source / table).read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        # name, file, and any columns after them (a gate's verdict, a note): only the first two count
        name, _, rest = line.partition("\t")
        cols = rest.split("\t")
        rel = cols[0]
        path = source / rel.strip()
        gate = re.split(r"[\s;:]", cols[4].strip(), maxsplit=1)[0] if len(cols) > 4 else ""
        if gates and gate in gates:
            continue
        if path.is_file() and name.strip() not in left_out and not (folders and rel.strip().startswith(folders)):
            if path not in texts:
                texts[path] = path.read_text(encoding="utf-8", errors="surrogateescape")
            out[name.strip()] = texts[path]
            if files is not None:
                files[name.strip()] = rel.strip()
    return out


def stale_candidates_left_out(source: Path, cfg: dict) -> list[str]:
    """The hostgen.json "candidates_left_out" rows that leave nothing out: the candidates table has
    no row of that name whose file is there (the decompilation matched the function, or dropped its
    draft, since the row was written). Such a row is inert, as an "asm" "signatures" entry for a
    function with C is (asmc.apply_signatures); hostgen says so, so the table can shrink with the
    decompilation. Without the table (a build without the decompilation's candidates) nothing is
    stale."""
    table = cfg.get("candidates")
    left_out = cfg.get("candidates_left_out", {})
    if not left_out or not table or not (source / table).is_file():
        return []
    present: set[str] = set()
    for line in (source / table).read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, _, rest = line.partition("\t")
        if (source / rest.split("\t")[0].strip()).is_file():
            present.add(name.strip())
    return sorted(name for name in left_out if name not in present)


def library_api(config_dir: Path, cfg: dict) -> dict[str, str]:
    """The library functions every game shares (port/game/common/libraries.tsv):
    name -> signature, implemented by the port as openrac_lib_<name>."""
    path = config_dir / cfg.get("library_api", "../common/libraries.tsv")
    return {row[0]: row[2] for row in tables.read_tsv(path, strip=True) if len(row) >= 3}


def host_table(config_dir: Path, cfg: dict) -> dict[str, tuple[str, str]]:
    """The functions the port writes itself, from the game's library table
    (port/game/<id>/libraries.tsv: symbol, library, name, port, notes,
    signature; port = host for those): symbol -> (name, signature). A row
    without a signature takes the shared one of its name."""
    out = {}
    table = cfg.get("libraries")
    if not table:
        return out
    api = library_api(config_dir, cfg)
    for row in tables.read_tsv(config_dir / table, strip=True, required=True):
        if len(row) >= 4 and row[3] == "host":
            name = row[2]
            sig = row[5] if len(row) > 5 and row[5] else api.get(name, "")
            out[row[0]] = (name, sig)
    return out


def wrapped(config_dir: Path, cfg: dict) -> set[str]:
    """Functions whose C is kept under <name>__game, for a host <name> that
    calls it (libraries.tsv rows with port = wrap, and the hook points, port =
    hook, whose host <name> hostgen writes itself: hooks.c)."""
    table = cfg.get("libraries")
    if not table:
        return set()
    return {row[0] for row in tables.read_tsv(config_dir / table, strip=True, required=True)
            if len(row) >= 4 and row[3] in ("wrap", "hook")}


def wrapped_by_host(config_dir: Path, cfg: dict) -> set[str]:
    """Functions with a `wrap` row: the port's host C is their <name>. One that is a hook point too
    gets its hook under the port's function: hooks.c writes <name>__hooked (the mod's replacement
    or the game's C), which the host C calls where it would call <name>__game."""
    table = cfg.get("libraries")
    if not table:
        return set()
    return {row[0] for row in tables.read_tsv(config_dir / table, strip=True, required=True)
            if len(row) >= 4 and row[3] == "wrap"}


def hooked(config_dir: Path, cfg: dict) -> dict[str, str]:
    """The hook points mods may take (docs/port/MODS.md): libraries.tsv rows with port = hook,
    symbol -> the hook point's name (the third column), the same for every disc of a game. Several
    rows may give one name: the level copies of one function (each level's own C, the same job),
    which are one hook point (write_hooks)."""
    out: dict[str, str] = {}
    table = cfg.get("libraries")
    if not table:
        return out
    for row in tables.read_tsv(config_dir / table, strip=True, required=True):
        if len(row) >= 4 and row[3] == "hook":
            sym, name = row[0], row[2]
            if not re.fullmatch(r"[A-Za-z_]\w*", name):
                raise ValueError(f"{table}: hook point {sym} has no name a mod can ask for ({name!r})")
            if sym in out and out[sym] != name:
                raise ValueError(f"{table}: {sym} is both hook point {out[sym]} and {name}")
            out[sym] = name
    return out


# A type of the shared prototypes as a hook point's signature writes it (docs/port/MODS.md, section 4).
_HOOK_TYPES = {
    "void": "void", "gaddr": "u32", "float": "f32",
    "char": "i8", "signed char": "i8", "unsigned char": "u8", "_Bool": "u8",
    "short": "i16", "short int": "i16", "signed short": "i16",
    "unsigned short": "u16", "unsigned short int": "u16",
    "int": "i32", "signed": "i32", "signed int": "i32", "long": "i32", "long int": "i32",
    "unsigned": "u32", "unsigned int": "u32", "unsigned long": "u32", "unsigned long int": "u32",
    "long long": "i64", "long long int": "i64", "signed long long": "i64",
    "unsigned long long": "u64", "unsigned long long int": "u64",
}


def hook_signature(f: Function, typedefs: dict) -> tuple[str, list[str], str] | None:
    """A hook point's signature (`void(i32,f32)`), its parameters' C types and its result's, as
    game_protos.h writes them; None where a type has no such form (a record by value, a double,
    varargs, a function without a prototype)."""
    sig = f.sig
    ret = canon(sig.ret, typedefs)
    if ret is None or ret not in _HOOK_TYPES or not sig.prototyped or sig.variadic:
        return None
    params = []
    for p in sig.params:
        c = canon(p, typedefs)
        if c is None or c not in _HOOK_TYPES or c == "void":
            return None
        params.append(c)
    text = f"{_HOOK_TYPES[ret]}({','.join(_HOOK_TYPES[c] for c in params)})"
    return text, params, ret


def write_hook_copies(program: Program, name: str, syms: list[str], lines: list[str],
                      rows: list[str]) -> list[str]:
    """One hook point over several functions, the level copies of one job (the hero's update in
    each family of levels): one slot, whichever copy the game calls. The mod's replacement is told
    nothing of the copy; its original runs the copy that called it (the host's <name>__original,
    through the copy noted for the call, restored after it, so a nested call sees its own). One row
    in the table, under the first copy's symbol. A copy the port wraps too (a `wrap` row: the hero's
    move-state setters, hero_grab.c) gets its hook under the port's function, as <name>__hooked,
    which the port's function calls, as write_hooks does for one function. Returns the copies with
    no hook signature, or that pass a tail call's result on (none is then written); the signature
    must be the same for all."""
    shapes = []
    for sym in syms:
        f = program.functions.get(sym)
        shape = hook_signature(f, program.typedefs) if f is not None else None
        if shape is None or f.inherits:
            return list(syms)
        shapes.append(shape)
    if any(sh[0] != shapes[0][0] for sh in shapes):
        raise ValueError(f"hook point {name}: its copies have other signatures "
                         f"({', '.join(f'{s} {sh[0]}' for s, sh in zip(syms, shapes))})")
    text, params, ret = shapes[0]
    slot, game = f"hook_{name}", f"hook_{name}__copy"
    decl = ", ".join(f"{t} a{i}" for i, t in enumerate(params)) or "void"
    args = ", ".join(f"a{i}" for i in range(len(params)))
    fptr = f"{ret} (*)({', '.join(params) or 'void'})"
    give = "" if ret == "void" else "return "
    lines += [f"static void* {slot};",
              f"static void* {game};",
              f"static {ret} {name}__original({decl}) {{ {give}(({fptr}){game})({args}); }}"]
    for sym in syms:
        c = cname(sym)
        entry = f"{c}__hooked" if sym in program.wrap_host else c
        lines += [f"{ret} {entry}({decl}) {{",
                  f"    if ({slot} != 0) {{",
                  f"        void* was = {game};",
                  f"        {game} = (void*){c}__game;"]
        if ret == "void":
            lines += [f"        (({fptr}){slot})({args});",
                      f"        {game} = was;",
                      "        return;"]
        else:
            lines += [f"        {ret} r = (({fptr}){slot})({args});",
                      f"        {game} = was;",
                      "        return r;"]
        lines += ["    }", f"    {give}{c}__game({args});", "}", ""]
    rows.append(f"    {{\"{name}\", \"{syms[0]}\", \"{text}\", &{slot}, (void*){name}__original}},")
    return []


def write_hooks(program: Program, out: Path, game: str) -> list[str]:
    """hooks.c: for each hook point, the host function of its name, which calls the replacement a
    mod hooked there (a slot the mod loader fills, port/game/common/mods.cpp) or else the game's C
    (<name>__game), and the table of them, openrac_game_hook_points. With no mod the slot is null:
    a load and a branch. Written for every game, the table empty where it has none. Returns the
    hook points that have no signature a hook can take."""
    lines = [f"/* Generated by port/trespasser for {game}. Do not edit. */",
             "#include \"openrac/guest.h\"", "#include \"game_protos.h\"", "",
             "/* port/game/common/mods.h reads this table. */",
             "typedef struct openrac_hook_point {",
             "    const char* name;      /* the hook point's name, for mods */",
             "    const char* symbol;    /* the function's, in this disc's build */",
             "    const char* signature; /* docs/port/MODS.md, section 4 */",
             "    void** slot;           /* the replacement called, null for the game's C */",
             "    void* original;        /* the game's C */",
             "} openrac_hook_point;", ""]
    rows, skipped = [], []
    copies: dict[str, list[str]] = {}
    for sym in sorted(program.hook, key=lambda s: (program.hook[s], s)):
        copies.setdefault(program.hook[sym], []).append(sym)
    for name, syms in copies.items():
        if len(syms) > 1:
            skipped += write_hook_copies(program, name, syms, lines, rows)
    for sym in sorted(program.hook, key=lambda s: program.hook[s]):
        if len(copies[program.hook[sym]]) > 1:
            continue
        f = program.functions.get(sym)
        shape = hook_signature(f, program.typedefs) if f is not None else None
        if shape is None:
            skipped.append(sym)
            continue
        text, params, ret = shape
        c = cname(sym)
        slot = f"hook_{c}"
        # Under a wrap of the port's own (wrapped_by_host): the hook is <name>__hooked, which the
        # port's <name> calls.
        entry = f"{c}__hooked" if sym in program.wrap_host else c
        decl = ", ".join(f"{t} a{i}" for i, t in enumerate(params)) or "void"
        args = ", ".join(f"a{i}" for i in range(len(params)))
        if f.inherits:
            # A `void` definition that passes its tail call's result on (program.py, inherit_results)
            # returns that result to the game's callers, but mods take it as the decompilation
            # declares it, `void(...)`, the signature the SDK's tables give it. Its callers get the
            # result the game's C gave when the mod calls the original, else 0.
            text = "void" + text[text.index("("):]
            kept, original = f"result_{c}", f"{c}__original"
            lines += [f"static {ret} {kept};",
                      f"static void {original}({decl}) {{ {kept} = {c}__game({args}); }}",
                      f"static void* {slot};",
                      f"{ret} {entry}({decl}) {{",
                      f"    if ({slot} != 0) {{",
                      f"        {kept} = 0;",
                      f"        ((void (*)({', '.join(params) or 'void'})){slot})({args});",
                      f"        return {kept};",
                      "    }", f"    return {c}__game({args});", "}", ""]
            rows.append(f"    {{\"{program.hook[sym]}\", \"{sym}\", \"{text}\", &{slot}, (void*){original}}},")
            continue
        fptr = f"{ret} (*)({', '.join(params) or 'void'})"
        give = "" if ret == "void" else "return "
        lines += [f"static void* {slot};",
                  f"{ret} {entry}({decl}) {{",
                  f"    if ({slot} != 0) {{",
                  f"        {give}(({fptr}){slot})({args});"]
        if ret == "void":
            lines.append("        return;")
        lines += ["    }", f"    {give}{c}__game({args});", "}", ""]
        rows.append(f"    {{\"{program.hook[sym]}\", \"{sym}\", \"{text}\", &{slot}, (void*){c}__game}},")
    lines.append(f"const openrac_hook_point {program_module.NAME_PREFIX}openrac_game_hook_points[] = {{")
    lines += rows or ["    {0, 0, 0, 0, 0},"]
    lines += ["};", f"const int {program_module.NAME_PREFIX}openrac_game_hook_point_count = {len(rows)};", ""]
    _write(out / "hooks.c", "\n".join(lines))
    return skipped


def other_levels_unit(rel: str, cfg: dict) -> bool:
    """A level's unit (src/levels/shared/L01_0041BFE8.c, src/levels/01_veldin/...) named after a
    level that this executable does not load (hostgen.json "place_levels"): its C is written with
    another executable's addresses, so this one translates its copies from their instructions
    (program.keep_place_levels)."""
    levels = cfg.get("place_levels")
    level = named_level(rel) if levels is not None and "levels/" in rel else None
    return level is not None and level not in levels


def c_files(entry: Path) -> list[Path]:
    """The C files of a "sources" entry: the file itself when it names one (a body a decompilation
    keeps in another program's folder), else every one below the folder."""
    return [entry] if entry.is_file() else sorted(entry.rglob("*.c"))


def units_of(root: Path, cfg: dict) -> list[str]:
    """The decompilation's C files to translate: those under the sources, less the skipped ones."""
    units = []
    # A checkout whose files have names is listed by their addresses, as the build names its own.
    moved = decomp_view.address_paths(root) if cfg.get("game") in decomp_view.GAMES else {}
    for src in cfg["sources"]:
        found = (p.relative_to(root).as_posix() for p in c_files(root / src))
        # In the same order on Windows, whose own paths sort without regard to case.
        for rel in sorted((moved.get(rel, rel) for rel in found), key=PurePosixPath):
            if any(rel == s or rel.startswith(s.rstrip("/") + "/") for s in cfg["skip"]) or other_levels_unit(rel, cfg):
                continue
            units.append(rel)
    # The bodies of relocatable modules (modules.py), which the prepared copy has with names of their own.
    units += cfg["module_view"].units() if cfg.get("module_view") else []
    # The levels' copies that run the front end's C (frontbin_copy_units): the prepared copy has
    # them, the decompilation does not.
    units += [u for u in (frontbin_copy_unit(r[0]) for r in cfg.get("frontbin_copy_units", [])) if u not in units]
    # The port's own C for functions no file of the decompilation has (own_units).
    units += [u for u in cfg.get("own_unit_texts", {}) if u not in units]
    return units


# ---- The program-wide files ----

def write_program_files(program: Program, out: Path, game: str) -> dict:
    """Write the files of the whole program (game_protos.h and the tables) under OUT; return counts for
    the report."""
    head = [
        f"/* Generated by port/trespasser for {game}. Do not edit. */",
    ]
    guard = f"OPENRAC_{program_module.NAME_PREFIX.upper()}GAME_PROTOS_H"
    protos = head + [f"#ifndef {guard}", f"#define {guard}",
                     "#include <stdarg.h>", "#include \"openrac/guest.h\"", ""]
    unprototyped = []
    for sym in sorted(program.functions):
        f = program.functions[sym]
        p = prototype(f, program.typedefs)
        if p is None:
            unprototyped.append(sym)
            continue
        protos.append(p + ";")
        if sym in program.wrap:
            protos.append(p.replace(f" {cname(sym)}(", f" {cname(sym)}__game(", 1) + ";")
        if sym in program.hook and sym in program.wrap_host:
            protos.append(p.replace(f" {cname(sym)}(", f" {cname(sym)}__hooked(", 1) + ";")
    protos += ["", "#endif", ""]
    _write(out / "game_protos.h", "\n".join(protos))

    stubs = head + ["#include \"openrac/guest.h\"", "#include \"game_protos.h\"", ""]
    stub_count = 0
    for f in program.stubs():
        p = prototype(f, program.typedefs)
        if p is None:
            continue
        ret = canon(f.sig.ret, program.typedefs)
        # Another name of a place the port writes itself (rac3-decomp's per-file names,
        # func_0011A264_00398288 for memset): the port's function, its arguments by kind.
        forward = host_alias_call(program, f)
        if forward is not None:
            # The port's function may hand back nothing where this name's callers read a result
            # (the EE's $v0 left as it was): 0, as for a stub.
            gives = canon(program.functions[program.canonical(f.symbol)].sig.ret, program.typedefs) != "void"
            if ret == "void":
                body = f"    {forward};"
            elif gives:
                body = f"    return ({ret}){forward};"
            else:
                body = f"    {forward};\n    return 0;"
            stubs.append(f"{p} {{\n{body}\n}}\n")
            continue
        # Its own site (guest.h, openrac_reach_site): the calls are counted in a word of its own,
        # and the first is logged, as openrac_guest_missing does.
        kind = "asm" if f.asm else "no-c"
        body = (f"    static openrac_reach_site site_ = {{\"{f.symbol}\", \"{kind}\", 0, 0, 0}};\n"
                f"    openrac_guest_reach(&site_);")
        if ret != "void":
            body += "\n    return 0;"
        # A wrapped function's own name is the host's: with no C (a build that reads no disc for its
        # assembly), its stub stands in for <name>__game, which the host calls.
        if f.symbol in program.wrap:
            p = p.replace(f" {cname(f.symbol)}(", f" {cname(f.symbol)}__game(", 1)
        stubs.append(f"{p} {{\n{body}\n}}\n")
        stub_count += 1
    stubs += [map_copy_text(program, name, parent) for name, parent in sorted(program.copy_of.items())]
    _write(out / "stubs.c", "\n".join(stubs))

    # Every function with a code address, per overlay.
    # (The translation's calls through a code address take the type of the function found there:
    # Program.function_at, from the same tables.)
    program._code_tables = None
    code_tables = program.code_tables()
    fn = head + ["#include \"openrac/guest.h\"", "#include \"game_protos.h\"", ""]
    for overlay in sorted(code_tables):
        name = "exe" if overlay < 0 else f"overlay_{overlay:02d}"
        fn.append(f"static const openrac_fn_entry k_{name}[] = {{")
        # In the tables' order: the runtime keeps the first of two functions at one address.
        for addr, sym in code_tables[overlay]:
            fn.append(f"    {{0x{addr:08X}u, (openrac_host_fn){cname(sym)}, \"{sym}\"}},")
        fn.append("};")
        fn.append("")
    # Each function's thunk, for a call through its address with the EE's registers as they are
    # (guest.h, openrac_guest_call_regs; where OPENRAC_REGS_THUNKS is on: Windows).
    thunks = []
    for sym in sorted({s for entries in code_tables.values() for _a, s in entries}):
        text = thunk_text(sym, program.functions[sym], program.typedefs, len(thunks))
        if text is not None:
            thunks.append((sym, text))
    # hostgen.json "variadic_thunks": the variadic functions' thunks on every platform. The cast in
    # openrac_guest_call_regs hands the registers on as fixed arguments, which a variadic function
    # does not read where its variadic ones travel apart (Apple's arm64: on the stack): Up Your
    # Arsenal's sprintf (0x0011B2E8) formatted the vendor's cost and bolts from the stack's leftovers.
    always = [(k, sym, t) for k, (sym, t) in enumerate(thunks)
              if program.variadic_thunks and program.functions[sym].sig.variadic]
    if always:
        fn += ["static double thunk_d_(uint64_t b) { double d; memcpy(&d, &b, sizeof d); return d; }",
               "static uint64_t thunk_bits_(double d) { uint64_t b; memcpy(&b, &d, sizeof b); return b; }"]
        fn += [t for _k, _sym, t in always]
        fn.append("static const openrac_thunk_entry k_variadic_thunks[] = {")
        fn += [f"    {{(openrac_host_fn){cname(sym)}, thunk_{k}}}," for k, sym, _t in always]
        fn += ["};", ""]
    if thunks:
        fn += ["#if OPENRAC_REGS_THUNKS"]
        if not always:
            fn += ["static double thunk_d_(uint64_t b) { double d; memcpy(&d, &b, sizeof d); return d; }",
                   "static uint64_t thunk_bits_(double d) { uint64_t b; memcpy(&b, &d, sizeof b); return b; }"]
        kept = {k for k, _sym, _t in always}
        fn += [text for k, (_sym, text) in enumerate(thunks) if k not in kept]
        fn.append("static const openrac_thunk_entry k_thunks[] = {")
        fn += [f"    {{(openrac_host_fn){cname(sym)}, thunk_{k}}}," for k, (sym, _t) in enumerate(thunks)
               if k not in kept]
        fn += ["};", "#endif", ""]
    if program.looked_up:
        # What the functions that several relocatable modules have look up in the one that is loaded (OPENRAC_PLACE):
        # a row for each module, 0 for what it does not have.
        for overlay, _base in program.modules:
            fn.append(f"static const gaddr k_places_{overlay:02d}[] = {{")
            row = [f"0x{places.get(overlay, 0):08X}u," for places in program.looked_up.values()]
            fn += ["    " + " ".join(row[i:i + 8]) for i in range(0, len(row), 8)]
            fn += ["};", ""]
        fn.append("static const openrac_module_places k_module_places[] = {")
        fn += [f"    {{{overlay}, 0x{base:08X}u, k_places_{overlay:02d}}}," for overlay, base in program.modules]
        fn += ["};", ""]
    copies = getattr(program, "level_copies", [])
    if copies:
        fn.append("static const openrac_level_copy k_level_copies[] = {")
        fn += [f"    {{{lv}, 0x{a:08X}u, {src}, 0x{sa:08X}u}}," for lv, a, src, sa in copies]
        fn += ["};", ""]
    fn.append(f"void {program_module.NAME_PREFIX}openrac_game_register_functions(void) {{")
    for overlay in sorted(code_tables):
        name = "exe" if overlay < 0 else f"overlay_{overlay:02d}"
        fn.append(f"    openrac_guest_register({overlay}, k_{name}, sizeof k_{name} / sizeof k_{name}[0]);")
    if always:
        fn += ["    openrac_guest_register_thunks(k_variadic_thunks, sizeof k_variadic_thunks / sizeof k_variadic_thunks[0]);"]
    if thunks:
        fn += ["#if OPENRAC_REGS_THUNKS", "    openrac_guest_register_thunks(k_thunks, sizeof k_thunks / sizeof k_thunks[0]);",
               "#endif"]
    if program.looked_up:
        fn.append(f"    openrac_guest_set_module_places(k_module_places, {len(program.modules)}, {len(program.looked_up)});")
    if copies:
        fn.append("    openrac_guest_add_level_copies(k_level_copies, sizeof k_level_copies / sizeof k_level_copies[0]);")
    fn.append("}")
    _write(out / "functions.c", "\n".join(fn) + "\n")
    return {"stubs": stub_count, "unprototyped": unprototyped,
            "addresses": sum(len(v) for v in code_tables.values())}


def _stack_arg(ni: int) -> str:
    """The ni-th integer argument past the eighth, from where the calling code left it: 0($sp) up,
    a doubleword each, at the guest stack pointer the call through the address saved
    (OPENRAC_ASM_CALL). Up Your Arsenal's message box takes eleven; its thunk used to pass 0."""
    return f"GREF(uint64_t, openrac_guest_sp + {8 * (ni - 8)}u)"


def thunk_text(sym: str, f: Function, typedefs: dict, k: int) -> str | None:
    """thunk_<k>: f called with the EE's argument registers, integers from i[] in order and floats
    from f[], by its definition's parameters; its result as the EE has it (a float in *r). None
    where a parameter or the result has no form there (a record by value)."""
    sig = f.sig
    ret = canon(sig.ret, typedefs)
    if ret is None or ret in ("long double", "va_list"):
        return None
    args: list[str] = []
    if not sig.prototyped:
        args = [f"(int)i[{n}]" for n in range(8)]
    else:
        ni = nf = 0
        for p in sig.params:
            c = canon(p, typedefs)
            if c is None or c in ("va_list", "long double"):
                return None
            if c == "float":
                args.append(f"f[{nf}]" if nf < 8 else "0.0f")
                nf += 1
            elif c == "double":
                args.append(f"thunk_d_(i[{ni}])" if ni < 8 else f"thunk_d_({_stack_arg(ni)})")
                ni += 1
            else:
                args.append(f"({c})i[{ni}]" if ni < 8 else f"({c}){_stack_arg(ni)}")
                ni += 1
        if sig.variadic:
            args += [f"i[{n}]" for n in range(ni, 8)]
    call = f"{cname(sym)}({', '.join(args)})"
    if ret == "void":
        body = f"{call}; return 0;"
    elif ret == "float":
        body = f"*r = {call}; return 0;"
    elif ret == "double":
        body = f"return thunk_bits_({call});"
    else:
        body = f"return (uint64_t)({call});"
    return (f"static uint64_t thunk_{k}(const uint64_t* i, const float* f, float* r) {{ "
            f"(void)i; (void)f; (void)r; {body} }}")


def _c_string(text: str | None) -> str:
    if text is None:
        return "NULL"
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def rows_without_function(program: Program, host_rows: dict) -> list[str]:
    """The library table's host, wrap and hook rows that name no function of the program. Such a
    row binds nothing: a renamed or moved function would run its console C, or lose its wrap,
    without a word. hostgen fails on them."""
    rows = set(host_rows) | program.wrap | set(program.hook)
    return sorted(sym for sym in rows if sym not in program.functions)


def map_copy_text(program: Program, name: str, parent: str) -> str:
    """The definition of a map's copy NAME that runs PARENT's C (Program.copy_of): that function's own C, not what the
    port wraps it in, and as NAME's own C where the port wraps this one."""
    f, target = program.functions[name], program.functions[parent]
    ret, gives = (canon(g.sig.ret, program.typedefs) for g in (f, target))
    own = {n: cname(n) + ("__game" if n in program.wrap else "") for n in (name, parent)}
    call = f"{own[parent]}({arguments_by_kind(program, f, target)});"
    if ret == "void":
        body = f"    {call}"
    else:
        body = f"    return ({ret}){call}" if gives != "void" else f"    {call}\n    return 0;"
    return prototype(f, program.typedefs).replace(f" {cname(name)}(", f" {own[name]}(", 1) + f" {{\n{body}\n}}\n"


def host_alias_call(program: Program, f: Function) -> str | None:
    """The call of the port's own function at the place of F, a function with no C, when F is
    another name of that place (Program.canonical); its parameters given to the port's function's
    by kind, in order, as the EE's registers carry them. None when F is no such name."""
    other = program.canonical(f.symbol)
    if other == f.symbol or other not in program.host:
        return None
    target = program.functions.get(other)
    if target is None or f.sig.variadic or target.sig.variadic:
        return None
    return f"{cname(other)}({arguments_by_kind(program, f, target)})"


def arguments_by_kind(program: Program, f: Function, target: Function) -> str:
    """F's parameters as the arguments of TARGET, by kind, in order."""
    floats = [f"a{i}" for i, t in enumerate(f.sig.params) if canon(t, program.typedefs) == "float"]
    ints = [f"a{i}" for i, t in enumerate(f.sig.params) if canon(t, program.typedefs) != "float"]
    args = []
    for t in target.sig.params:
        c = canon(t, program.typedefs)
        pool = floats if c == "float" else ints
        args.append(f"({c}){pool.pop(0)}" if pool else f"({c})0")
    return ", ".join(args)


def write_libraries(program: Program, out: Path, rows: dict, api: dict) -> int:
    """libraries.c: each library address the game's table binds to a shared
    replacement, as a function of that address calling openrac_lib_<name>."""
    lines = ["/* Generated by port/trespasser from the game's libraries.tsv. Do not edit. */",
             "#include \"openrac/guest.h\"", "#include \"game_protos.h\"", ""]
    bound = 0
    for sym, (name, _sig) in sorted(rows.items()):
        if name not in api:
            continue  # the game's own host code provides it (port/game/<id>/host)
        f = program.functions.get(sym)
        shared = Signature.of(ctype.parse(api[name]))
        proto = prototype(f, program.typedefs) if f else None
        shared_proto = prototype(Function(f"openrac_lib_{name}", shared), program.typedefs)
        if proto is None or shared_proto is None:
            continue
        shared_proto = shared_proto.replace(f" {program_module.NAME_PREFIX}game_openrac_lib_", " openrac_lib_", 1)
        sig = f.sig
        args = []
        for i, p in enumerate(shared.params):
            c = canon(p, program.typedefs)
            args.append(f"({c})a{i}" if i < len(sig.params) else f"({c})0")
        call = f"openrac_lib_{name}({', '.join(args)})"
        body = f"    {call};" if canon(sig.ret, program.typedefs) == "void" else f"    return {call};"
        if shared.variadic or sig.variadic:
            body = f"    openrac_guest_missing(\"{sym} ({name}): variadic, bind it by hand\");" + (
                "" if canon(sig.ret, program.typedefs) == "void" else "\n    return 0;")
        else:
            lines.append(shared_proto + ";")
        lines += [f"/* {name} */", proto + " {", body, "}", ""]
        bound += 1
    _write(out / "libraries.c", "\n".join(lines))
    return bound


def write_game_info(program: Program, out: Path, cfg: dict) -> None:
    """game_info.c: the game's description, its entry, and its overlay hook."""
    entry = cfg.get("entry")
    lines = ["/* Generated by port/trespasser from the game's hostgen.json. Do not edit. */",
             "#include \"openrac/game_host.h\"", "#include \"game_protos.h\"", "",
             f"const openrac_game_info {program_module.NAME_PREFIX}openrac_game = {{",
             f"    {_c_string(cfg.get('id'))}, {_c_string(cfg.get('title'))}, {_c_string(cfg.get('game'))},",
             f"    {_c_string(cfg.get('serial'))}, {int(cfg.get('frame_rate', 60))}, {_c_string(entry)},",
             # hostgen.json "tick_rate": the ticks a second the port runs the game at (vsync.cpp tick_rate): 60,
             # unless the disc's code has its own rate built in (Going Commando's PAL: 50).
             f"    {int(cfg.get('tick_rate', 60))},",
             "};", "", f"int {program_module.NAME_PREFIX}openrac_game_run(void) {{"]
    f = program.functions.get(entry) if entry else None
    if f is None:
        if entry:
            lines.append(f"    openrac_guest_missing(\"{entry} (the game's entry)\");")
            lines.append("    return 1;")
        else:
            lines.append("    return 0; /* the game's main is not known yet */")
    else:
        zeros = ", ".join("0" for _ in f.sig.params) if f.sig.prototyped else ""
        lines.append(f"    {cname(entry)}({zeros});")
        lines.append("    return 1;")
    lines.append("}")
    if not cfg.get("overlay_hook") and not program_module.NAME_PREFIX:
        lines += ["", "/* The game has no overlay hook (hostgen.json): code addresses are the executable's. */",
                  "int openrac_game_loaded_overlay(void) {", "    return OPENRAC_OVERLAY_EXE;", "}", "",
                  "/* Nor a level to set back when a warm save-state is restored. */",
                  "void openrac_game_restore_overlay(int overlay) {", "    (void)overlay;", "}"]
    _write(out / "game_info.c", "\n".join(lines) + "\n")


def _write(path: Path, text: str) -> None:
    if not path.exists() or path.read_text() != text:
        path.write_text(text)


def call_graph(fns: list[FnReport], copy_of: dict[str, str]) -> dict[str, list[str]]:
    """What each function with C calls. A copy that runs another function's C (Program.copy_of) calls that one: no
    unit has its text, and without this a function only such copies reach looks like one nothing calls."""
    return {**{name: [parent] for name, parent in sorted(copy_of.items())},
            **{f.name: sorted(f.calls) for f in fns if f.status == "translated" and f.calls}}


def write_report(out: Path, reports: list[UnitReport], program: Program, extra: dict, game: str) -> dict:
    """Write report.json and report.md under OUT and return the summary."""
    fns = [f for r in reports for f in r.functions]
    translated = [f for f in fns if f.status == "translated"]
    stubbed = [f for f in fns if f.status == "stub"]
    reasons: dict[str, int] = {}
    for f in stubbed:
        key = f.reason.split(" (")[0] if f.reason.startswith("inline assembly") else f.reason
        reasons[key] = reasons.get(key, 0) + 1
    no_c = [f for f in program.stubs()]
    stage = extra.pop("asm", None) or asmc.Stage()
    allow = extra.pop("assembly_allow", {})
    result_allow = extra.pop("result_allow", None)
    data_allow = extra.pop("data_allow", None)
    stub_allow = extra.pop("stub_allow", None)
    stub_callers_left_out = extra.pop("stub_callers_left_out", {})
    wrapped = extra.pop("wrapped", [])
    data_places = extra.pop("data_places", {})
    result_unjudged = set(extra.pop("result_unjudged", []))
    never_run, never_run_left_out = extra.pop("never_run", {}), extra.pop("never_run_left_out", {})
    asm_reasons: dict[str, int] = {}
    for why in stage.unsupported.values():
        key = re.sub(r",? at [0-9A-F]{8}\b| \([0-9A-F]{8}\)", "", why)
        key = re.sub(r"\$\w+(?:, \$\w+)*", "a register", key)
        key = re.sub(r"\b(?:func|FUN)_\w+|\b[A-Za-z_]\w*(?=, which)", "a function", key)
        asm_reasons[key] = asm_reasons.get(key, 0) + 1
    # What translated assembly calls counts for the frontier like what translated C calls.
    fns_and_asm = fns + [r.report for r in stage.translated if r.report is not None]
    summary = {
        "game": game,
        "units": len(reports),
        "units_unreadable": [r.unit for r in reports if any(p.startswith("Clang could not") for p in r.problems)],
        "functions_translated": len(translated),
        "functions_stubbed": len(stubbed),
        "functions_without_c": len(no_c),
        "functions_without_c_asm": sum(1 for f in no_c if f.asm),
        "functions_without_c_other_spelling": sum(1 for f in no_c if program.canonical(f.symbol) != f.symbol),
        "arguments_passed_through": {f.name: f.passthrough for f in fns if f.passthrough},
        "arguments_filled_with_zero": {f.name: f.zero_args for f in fns if f.zero_args},
        "computed_gotos": {f.name: f.computed_gotos for f in fns if getattr(f, "computed_gotos", None)},
        "call_site_mismatches": {f.name: sorted(set(f.mismatches)) for f in fns if f.mismatches},
        # Each function whose definition returns another kind of result (or none) than a caller's
        # declaration of it reads: the decompilation matches each file alone, so nothing there sees
        # it (func_002E46C0 defined float, declared int where StartSoundEmitter calls it).
        "extern_result_mismatch": extern_result_mismatch(fns),
        # Not a function another release's view marks as one this release does not have
        # (func_V1_...): nothing runs it.
        "results_zeroed": {f.name: sorted(f.zeroed_results) for f in fns
                           if f.status == "translated" and getattr(f, "zeroed_results", None)
                           and f"_{release.DEAD}_" not in f.name},
        "results_fallen": sorted(f.name for f in fns if f.status == "translated" and getattr(f, "fallen", False)),
        "call_graph": call_graph(fns, program.copy_of),
        # The functions the decompilation's global initializers name (callback tables): the game
        # reaches them through its data, which call_graph does not show (data_guard).
        "data_references": {program.canonical(sym): sorted(where) for sym, where in sorted(program.data_refs.items())},
        "hardware_accesses": sum(f.hw for f in fns),
        "functions_touching_hardware": sorted(f.name for f in fns if f.hw),
        "literal_addresses": {f.name: f.literals for f in fns if f.literals},
        "stub_reasons": dict(sorted(reasons.items(), key=lambda kv: -kv[1])),
        "fixes": {r.unit: r.fixes for r in reports if r.fixes},
        "problems": {r.unit: r.problems for r in reports if r.problems},
        "stubbed": {f.name: f.reason for f in stubbed},
        "inline_assembly_skipped": {f.name: ", ".join(f.asm_skipped) for f in translated if f.asm_skipped},
        "inline_assembly_unsupported": {f.name: sorted(set(f.asm_unsupported)) for f in translated
                                        if getattr(f, "asm_unsupported", None)},
        "functions_from_assembly": len(stage.translated),
        "from_assembly": {r.name: r.source for r in stage.translated},
        "assembly_unsupported": dict(sorted(stage.unsupported.items())),
        "assembly_unsupported_reasons": dict(sorted(asm_reasons.items(), key=lambda kv: -kv[1])),
        # asm.signature_check: what each translated function's code takes or reads back that the
        # signatures it is translated and called with leave out (asmc.Translator.dropped).
        "assembly_signature_drops": dict(sorted({
            **(stage.translator.dropped if stage.translator else {}),
            **{name: (stage.translator.dropped.get(name, []) if stage.translator else []) + what
               for name, what in extra.pop("variant_signature_drops", {}).items()}}.items())),
        # The same over the functions with C (asmc.c_argument_drops): argument registers their retail
        # code reads that their definitions do not name, so their callers' values never reach them.
        "c_argument_drops": dict(sorted(getattr(stage, "c_drops", {}).items())),
        "c_argument_reads": dict(sorted(getattr(stage, "c_reads", {}).items())),
        # asm.params_from_code: the definitions given the parameters their code reads (asmc.params_from_code).
        "params_from_code": sorted(getattr(stage, "params_from_code", [])),
        "without_c_or_assembly": sorted(stage.without_asm),
        "shadows": {**{k: "translated" for k in stage.shadows}, **stage.shadow_why},
        # Each function with no C or with C from its assembly: where it sits, and the spelling with
        # C its calls go to instead (no_c.py classifies them from this).
        "without_c_places": {
            f.symbol: {"places": [[ov, f"{a:08X}"] for ov, a in program.code_places(f.symbol)],
                       "kind": "asm" if f.asm else "no-c",
                       **({"other_spelling": program.canonical(f.symbol)}
                          if program.canonical(f.symbol) != f.symbol else {})}
            for f in no_c + [program.functions[r.name] for r in stage.translated if r.name in program.functions]},
        **extra,
    }
    if stage.level_variants is not None:
        summary["level_variants"] = stage.level_variants
    summary["call_graph"].update({r.name: sorted(r.report.calls) for r in stage.translated
                                  if r.report is not None and r.report.calls})
    frontier = boot_frontier(fns_and_asm, program, extra.get("roots", []))
    summary["frontier"] = frontier
    summary.update(assembly_guard(summary, allow, {*(stub_allow or {}), *never_run}, stub_callers_left_out,
                                  {f.name: r.unit for r in reports for f in r.functions}))
    if result_allow is not None:
        summary.update(result_guard(summary, result_allow, result_unjudged))
    if data_allow is not None:
        summary.update(data_guard(summary, data_allow, wrapped, data_places))
    # The guard judges a build that translated the disc's assembly: without it (OPENRAC_HOSTGEN_NO_DISC,
    # CI) every function with no C is a stub, so its findings would be those of the missing disc.
    summary["never_run"] = sorted(never_run)
    summary["never_run_called"] = never_run_guard(summary, never_run, never_run_left_out,
                                                  {f.name: r.unit for r in reports for f in r.functions})
    if stub_allow is not None and stage is not None and stage.translator is not None:
        summary.update(stub_guard(summary, stub_allow, stub_callers_left_out,
                                  {f.name: r.unit for r in reports for f in r.functions}, uncalled_statics(reports)))
    (out / "report.json").write_text(json.dumps(summary, indent=1, sort_keys=True) + "\n")
    md = [
        f"# hostgen report: {game}",
        "",
        "| | |",
        "|---|---:|",
        f"| Units read | {summary['units']} |",
        f"| Functions translated | {summary['functions_translated']} |",
        f"| Functions with C that could not be translated (stubs) | {summary['functions_stubbed']} |",
        f"| ... translated without inline assembly the host does not run | "
        f"{len(summary['inline_assembly_skipped'])} |",
        f"| Functions translated from assembly (no C yet; asmc.py) | {summary['functions_from_assembly']} |",
        f"| Functions with no C (still assembly, or libraries) | {summary['functions_without_c']} |",
        f"| ... of them another spelling of a function with C, whose calls go there | "
        f"{summary['functions_without_c_other_spelling']} |",
        f"| Functions from candidates (C that is not the matched C) | {len(extra.get('candidates_used', []))} |",
        f"| Matched functions the port's own C overrides | {len(extra.get('overrides_used', []))} |",
        f"| Functions by code address | {extra.get('addresses', 0)} |",
        f"| Catalogue places of functions with C that no address answers | "
        f"{len(extra.get('places_without_function', []))} |",
        f"| Arguments passed through from the caller's registers | "
        f"{sum(map(len, summary['arguments_passed_through'].values()))} |",
        f"| Arguments a call leaves out, filled with 0 | "
        f"{sum(len(v) for v in summary['arguments_filled_with_zero'].values())} |",
        f"| Accesses to hardware register addresses | {summary['hardware_accesses']} "
        f"in {len(summary['functions_touching_hardware'])} functions |",
        f"| Literal addresses relocated as their globals would be | "
        f"{sum(len(v) for v in summary['literal_addresses'].values())} "
        f"in {len(summary['literal_addresses'])} functions |",
        "",
        "## Why functions became stubs",
        "",
        *[f"- {n} x {why}" for why, n in summary["stub_reasons"].items()],
        "",
    ]
    if stage.level_variants is not None:
        md += level_variants.markdown(stage.level_variants)
    if summary["inline_assembly_skipped"]:
        md += [
            "## Inline assembly the host does not run",
            "",
            "These functions are translated with their asm statements skipped (each one an ordering",
            "barrier): what those instructions compute is missing, and the C after them reads whatever",
            "their outputs held. Give such a function C of the port's own (an override, or host C).",
            "",
            "| Function | Instructions skipped |",
            "|---|---|",
            *[f"| {name} | {what} |" for name, what in sorted(summary["inline_assembly_skipped"].items())],
            "",
        ]
    if extra.get("places_without_function"):
        md += [
            "## Places with no function by address",
            "",
            "The catalogue has these functions at these places, but `functions.c` gives the address no",
            "function: a call through it stops the game. Each needs its C registered there.",
            "",
            *[f"- {place}" for place in extra["places_without_function"]],
            "",
        ]
    if stage.translated or stage.unsupported:
        md += [
            "## Functions with no C, translated from their assembly",
            "",
            f"{len(stage.translated)} functions the decompilation has no C for run as C written from their",
            f"instructions (asmc.py); {len(stage.unsupported)} with assembly stay stubs, and",
            f"{len(stage.without_asm)} have no assembly here. C in the decompilation replaces a translation.",
            "",
            "Why a function with assembly stays a stub:",
            "",
            *[f"- {n} x {why}" for why, n in summary["assembly_unsupported_reasons"].items()],
            "",
            "| Function | Why it stays a stub |",
            "|---|---|",
            *[f"| {name} | {why} |" for name, why in summary["assembly_unsupported"].items()],
            "",
        ]
    if summary["arguments_filled_with_zero"]:
        md += [
            "## Calls short of arguments, filled with 0",
            "",
            "The callee takes more than the call passes, and the caller has no argument of its own in",
            "that register. On the console the register held whatever the caller last left there, which",
            "the C does not say: check each against the assembly, and pass the value explicitly.",
            "",
            "| Caller | Callee and argument |",
            "|---|---|",
            *[f"| {caller} | {', '.join(args)} |" for caller, args in sorted(summary["arguments_filled_with_zero"].items())],
            "",
        ]
    if frontier["roots"]:
        md += [
            "## The frontier: what the program reaches that has no C",
            "",
            f"From {', '.join(frontier['roots'])}, following direct calls and functions whose address is",
            f"taken: {frontier['reachable']} functions reachable, {len(frontier['missing'])} of them without C",
            "(nearest first; a function is only reached through ones that have C). The port stops",
            "at the first of these it runs; decompiling them moves it on.",
            "",
            "| Function | Depth | Called from |",
            "|---|---:|---|",
            *[f"| {m['name']} | {m['depth']} | {m['from']} |" for m in frontier["missing"]],
            "",
        ]
    (out / "report.md").write_text("\n".join(md))
    return summary


def boot_frontier(fns, program: Program, roots: list[str]) -> dict:
    """Functions reachable from roots, and those among them without C."""
    calls = {f.name: f.calls for f in fns if f.status == "translated"}
    seen = {}
    queue = [(r, 0, "") for r in roots]
    missing = []
    while queue:
        name, depth, parent = queue.pop(0)
        if name in seen:
            continue
        seen[name] = depth
        if name in program.host or name in calls:
            for c in sorted(calls.get(name, ())):
                if c not in seen:
                    queue.append((c, depth + 1, name))
        else:
            missing.append({"name": name, "depth": depth, "from": parent})
    return {"roots": roots, "reachable": len(seen), "missing": missing}


def _file_names(path: Path) -> list[str]:
    """PATH if it is a file, else every file below it (symbolic links to files included, the
    folders they link to not followed), outside __pycache__, as strings. By os.scandir, whose
    listing names each entry's kind: rglob and is_file asked the file system about each file
    again, and a decompilation's folder holds hundreds of thousands (its setup's assembly)."""
    if path.is_file():
        return [str(path)]
    out: list[str] = []
    if path.is_dir() and "__pycache__" not in path.parts:
        folders = [str(path)]
        while folders:
            try:
                entries = list(os.scandir(folders.pop()))
            except OSError:          # a folder it may not read, as rglob passes over it
                continue
            for entry in entries:
                if entry.name == "__pycache__":
                    continue
                if entry.is_dir(follow_symlinks=False):
                    folders.append(entry.path)
                elif entry.is_file():
                    out.append(entry.path)
    return out


def _files(path: Path):
    """_file_names as paths."""
    return map(Path, _file_names(path))


def _relative_name(name: str, root: Path) -> str:
    """NAME (one of _file_names(ROOT)) relative to ROOT, or its own name when it is ROOT."""
    top = str(root)
    if name == top:
        return root.name
    lead = top if top.endswith(os.sep) else top + os.sep
    return name[len(lead):] if name.startswith(lead) else str(Path(name).relative_to(root))


def _file_sha256(path: Path) -> bytes:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while chunk := f.read(1 << 20):
            h.update(chunk)
    return h.digest()


# A file's hash in inputs.cache is taken again when its size, times or file number change, and so
# is the hash of one changed less than this long before it was read (its time could still be
# that of a change made just after: git's "racily clean" files).
_SETTLED_NS = 2_000_000_000


def _file_digests(files: list[str], cache: Path | None) -> dict[str, bytes]:
    """Each file's SHA-256, the large ones on several threads (hashlib lets go of the interpreter
    while it reads a large file: a decompilation's directory can hold its disc images), streamed
    rather than read whole. CACHE (the translation's inputs.cache) keeps the hashes by each file's
    size, times and file number, and a file whose are the same is not read again: hashing the
    400,000 files (3 GB) of Up Your Arsenal's decompilation took half a minute of every
    translation. What it learns is written by save_input_cache."""
    known: dict = {}
    if cache is not None:
        try:
            known = pickle.loads(cache.read_bytes())
        except (OSError, pickle.UnpicklingError, EOFError, ValueError, TypeError, AttributeError):
            known = {}
        if not isinstance(known, dict):
            known = {}
    read_at = time.time_ns()
    stats = {}
    digests: dict[str, bytes] = {}
    todo = []
    for f in files:
        st = os.stat(f)
        # (Windows's st_ctime is the file's creation, which a change leaves as it is.)
        stats[f] = key = (st.st_size, st.st_mtime_ns, 0 if os.name == "nt" else st.st_ctime_ns, st.st_ino)
        hit = known.get(f)
        if hit is not None and hit[0] == key:
            digests[f] = hit[1]
        else:
            todo.append(f)
    if todo:
        # The large ones on threads, the small ones (nearly all) here meanwhile: handing each of
        # those to a thread cost more than reading it.
        large = [f for f in todo if stats[f][0] >= 1 << 20]
        with ThreadPoolExecutor(max(1, min(8, os.cpu_count() or 1))) as ex:
            hashed = ex.map(_file_sha256, large)
            digests.update((f, _file_sha256(f)) for f in todo if stats[f][0] < 1 << 20)
            digests.update(zip(large, hashed))
    if cache is not None:
        settled = read_at - _SETTLED_NS
        kept = {f: (key, digests[f]) for f, key in stats.items() if max(key[1], key[2]) < settled}
        _CACHE_UPDATE[cache] = kept if kept != known else None
    return digests


# The hashes inputs_digest worked out, by its CACHE, until save_input_cache writes them (or None
# when they are those the cache holds): only a translation writes anything in its folder.
_CACHE_UPDATE: dict[Path, dict | None] = {}


def save_input_cache(cache: Path) -> None:
    """Writes what inputs_digest learnt of the files' hashes to CACHE (_file_digests)."""
    kept = _CACHE_UPDATE.pop(cache, None)
    if kept is None:
        return
    cache.parent.mkdir(parents=True, exist_ok=True)
    tmp = cache.with_name(f"{cache.name}.{os.getpid()}.tmp")
    tmp.write_bytes(pickle.dumps(kept, protocol=4))
    os.replace(tmp, cache)


def inputs_digest(source: Path, config: Path, cfg: dict, options: list[str], cache: Path | None = None) -> str:
    """A fingerprint of everything hostgen reads: the decompilation's C and tables, the game's
    configuration, hostgen's own code and the openrac_common modules it imports, the Clang it parses with and the options. Equal
    fingerprints write the same files, so a build whose generated C is already in place (a CI
    cache, a second configure) skips the translation. CACHE: where the files' hashes are kept
    between runs (_file_digests)."""
    paths = [source / d for d in sorted(set(cfg["sources"] + cfg["includes"]))]
    paths += [source / t for t in cfg["symbols"]]
    # Fingerprint the address view's inputs, never its temporary files. An include
    # of "." already covers the entire checkout (including the exporter).
    if cfg.get("game") == "rac3" and source not in paths:
        paths += [source / "config/names.tsv", source / "config/file_names.tsv"]
        paths += sorted(source.glob("config/mp_core/*.txt"))
        paths += sorted(source.glob("tests/mp_*.c"))
        paths += [source / "tools" / name for name in
                  ("rename.py", "symbols.py", "names.py", "srcfiles.py", "targets.py", "gp.py")]
    if cfg.get("module_view"):
        paths += cfg["module_view"].inputs()
    # Aliases and catalogues outside the include directories count too.
    paths += [source / t for t in cfg.get("aliases", []) + cfg.get("catalogues", [])]
    for key in ("places", "candidates", "executable_functions"):
        if cfg.get(key):
            paths.append(source / cfg[key])
    # The table that names the units of another compiler (long_long_128) decides how their C reads.
    if (cfg.get("long_long_128") or {}).get("except_objects"):
        paths.append(source / cfg["long_long_128"]["except_objects"])
    table = source / cfg["candidates"] if cfg.get("candidates") else None
    if table and table.is_file():
        for line in table.read_text().splitlines():
            if line.strip() and not line.startswith("#"):
                # name, file, then any columns (read_candidates reads only the first two)
                paths.append(source / line.partition("\t")[2].split("\t")[0].strip())
    # Frontend C++ does not affect translation. Keep the configuration's tables, hand C and
    # headers, plus the shared host wrappers whose signatures the assembly stage reads.
    paths += [config]
    paths += sorted(p for p in config.parent.rglob("*")
                    if p.is_file() and p.suffix in (".json", ".tsv", ".c", ".h", ".txt", ".inc"))
    # The port's own copies of headers of the decompilation ("headers"), which can be another
    # version's folder (rac3-ntsc reads ../rac3-pal/headers).
    if cfg.get("headers"):
        paths.append(config.parent / cfg["headers"])
    paths += [config.parent / cfg.get("library_api", "../common/libraries.tsv"), HERE / "include"]
    for shared in [config.parent / d for d in cfg.get("host_shared", [])] or [
            config.parent.parent / str(cfg.get("game", "")) / "host"]:
        paths += sorted(shared.glob("*.c"))
    if (cfg.get("asm") or {}).get("wide_c"):
        paths.append(config.parent / cfg["asm"]["wide_c"])
    for key in ("libraries", "hand", "assembly_allow", "stub_allow", "result_allow", "data_allow", "overrides", "own_units", "split_places", "call_copies", "misnamed_calls", "data_copies", "level_twins", "folded_wrappers", "play_queries"):
        if cfg.get(key):
            paths.append(config.parent / cfg[key])
    if links := facts.file_of(config):
        paths += [path for path in (links, links.with_name("addresses.tsv")) if path.is_file()]
    if cfg.get("drafts"):
        paths.append(config.parent / cfg["drafts"]["units"])
    if cfg.get("retail_patches"):
        paths.append(config.parent / cfg["retail_patches"]["table"])
        if cfg["retail_patches"].get("c"):
            paths.append(config.parent / cfg["retail_patches"]["c"])
    # Hand/override tables may name C outside the configuration's own directory.
    shared = Shared(config.parent, cfg)
    for key in ("hand", "overrides", "own_units"):
        if cfg.get(key):
            table = config.parent / cfg[key]
            if table.is_file():
                for line in table.read_text().splitlines():
                    if line.strip() and not line.startswith("#") and "{" not in line:
                        paths.append(shared.path(table, line.split("\t")[1].strip()))
    paths += sorted(HERE.rglob("*.py"))
    # The shared helpers it reads its tables through (tools/openrac_common) are its code as well.
    paths += sorted(Path(tables.__file__).parent.glob("*.py"))
    # Each file's own hash, worked out once (the include directories hold the sources again). The
    # names are strings: pathlib's sorting and relative_to over the 400,000 took seconds.
    files = [(root, f) for root in paths for f in sorted(_file_names(root))]
    unique = list(dict.fromkeys(f for _, f in files))
    digests = _file_digests(unique, cache)
    h = hashlib.sha256()
    if (first := first_config(config, cfg)) is not None:
        h.update(inputs_digest(source, *first, options).encode())
    for root, f in files:
        h.update(_relative_name(f, root).encode() + b"\0")
        h.update(digests[f])
    # The assembly the setup wrote and the player's disc (hostgen.json "asm", --asm, --asm-source,
    # --retail-*): C is translated from them too, so a new setup or a disc set up after a build
    # changes the output. They are large (thousands of files, a disc image), so each file counts
    # by its path, size and time rather than its bytes.
    a = asmc.asm_config(cfg)
    if a:
        h.update(json.dumps(a, sort_keys=True, default=str).encode())
        base = Path(a["source"]) if a.get("source") else source
        stat_roots = [base / d for d in a.get("dirs", [])]
        # The disc's files are named relative to the decompilation (rac2's "baserom/SCUS_972.68"),
        # as asmc.retail_source reads them; relative to the build's own folder they were never
        # found, so a disc set up after the first build left the stub-only C in place.
        stat_roots += [base / v for v in (a.get("retail") or {}).values() if v and isinstance(v, str)]
        stat_roots += module_view.beside_the_executable(a, base)
        for root in stat_roots:
            for f in sorted(_files(root)):
                st = f.stat()
                h.update(f"{f}\0{st.st_size}\0{st.st_mtime_ns}\0".encode())
    try:
        clang = subprocess.run([clangast.clang_binary(), "--version"], capture_output=True, text=True).stdout
    except (OSError, SystemExit):
        clang = ""
    h.update((clang + sys.platform + "\0".join(options)).encode())
    return h.hexdigest()


def parse_arguments(argv: list[str] | None) -> argparse.Namespace:
    """The command line (see the module docstring and README.md)."""
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", type=Path, required=True, help="the game's hostgen.json")
    ap.add_argument("--source", type=Path, required=True, help="the decompilation's directory")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--jobs", type=int, default=int(os.environ.get("HOSTGEN_JOBS") or 0),
                    help="worker processes (default: as many as the memory left holds, openrac_common.resources)")
    ap.add_argument("--share", type=int, default=1, help="translations running at once, for the default --jobs")
    ap.add_argument("--reserve-mb", type=int, default=0,
                    help="memory the jobs beside this run may take, for the default --jobs")
    ap.add_argument("--only", action="append", default=[], help="translate only these units (for checks)")
    ap.add_argument("--ps2-floats", action="store_true",
                    help="compute every function's floats as the console does (for proof/run_proof.py: too slow to play)")
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--allow-unreadable", action="store_true",
                    help="build without the source files Clang cannot read, instead of stopping")
    ap.add_argument("--list", action="store_true", help="print the files it would write, and stop (for the build)")
    ap.add_argument("--asm", choices=["on", "off"],
                    help="translate stubs from their assembly or not, whatever hostgen.json's \"asm\" says")
    ap.add_argument("--asm-source", type=Path, metavar="DIR",
                    help="where the assembly's directories (hostgen.json \"asm\") are, if not in --source: "
                         "a copy of the decompilation the game's setup ran in")
    ap.add_argument("--retail-image", type=Path, metavar="ISO",
                    help="with \"asm\" on: read the instructions of the functions with no C from the player's disc "
                         "image (its executable and every level's program; retail.py), where the assembly files "
                         "do not have them")
    ap.add_argument("--retail-exe", type=Path, metavar="ELF",
                    help="the same from the executable itself (and --retail-dump, the level dumps)")
    ap.add_argument("--retail-dump", type=Path, metavar="DIR",
                    help="with --retail-exe: the level dumps (level_NN/manifest.json and its records)")
    ap.add_argument("--asm-interface-out", type=Path, metavar="FILE",
                    help="with the disc: write what the assembly stage gave the program (asmext.py), the "
                         "interface a build without the disc is given")
    ap.add_argument("--asm-interface-base", type=Path, metavar="FILE",
                    help="with --asm-interface-out: keep the address-named source's interface too")
    ap.add_argument("--patched-c-out", type=Path, metavar="FILE",
                    help="with the disc: write which functions hostgen.json \"retail_patches\" changes "
                         "can keep their C, its literals changed alike (patched_c.py)")
    ap.add_argument("--patched-c-uses", type=Path, metavar="FILE",
                    help="with --patched-c-out: also write those functions' literals and code, for literal_proof.py")
    ap.add_argument("--literals-apart", type=Path, metavar="FILE",
                    help="translate the functions FILE names from their C whatever \"retail_patches\" and "
                         "\"from_assembly\" say, each number in it a macro, for discdiff.py --search; the "
                         "output is for that only")
    ap.add_argument("--program-out", type=Path, metavar="FILE",
                    help="the program before the assembly stage (a pickle), for jumptables.py")
    ap.add_argument("--links-out", type=Path, metavar="FILE",
                    help="with the disc: write what the game's calls reach (links/facts.py), and stop")
    ap.add_argument("--asm-console", type=Path, metavar="DIR",
                    help="also write each executable function translated from assembly in the console's "
                         "form, a candidate file each in DIR (for rac1-decomp's tools/fcheck.py)")
    ap.add_argument("--asm-console-names", type=Path, metavar="FILE",
                    help="with --asm-console: the functions to write (one a line), whether or not they have C")
    args = ap.parse_args(argv)
    if args.asm_interface_base and not args.asm_interface_out:
        ap.error("--asm-interface-base requires --asm-interface-out")
    if args.jobs <= 0:
        args.jobs = resources.hostgen_workers(args.share, args.reserve_mb)
        # On stderr: --list's stdout is the build's list of hostgen's files (cmake/Games.cmake).
        print(f"hostgen: {args.jobs} workers ({resources.memory_mb()} MB free, {resources.cpu_count()} threads)",
              file=sys.stderr)
    args.jobs = pool_size(args.jobs)
    return args


# Windows waits on at most 63 handles at once, and a process pool there refuses more than 61
# workers (concurrent.futures.process, ValueError "max_workers must be <= 61"): a computer with
# more threads than that ran no translation at all.
WINDOWS_MAX_WORKERS = 61


def pool_size(jobs: int, windows: bool = os.name == "nt") -> int:
    """JOBS worker processes as this system's process pools take them: one at least, and on
    Windows no more than WINDOWS_MAX_WORKERS."""
    jobs = max(1, jobs)
    return min(jobs, WINDOWS_MAX_WORKERS) if windows else jobs


def apply_assembly_options(cfg: dict, args: argparse.Namespace) -> None:
    """The command line's say over hostgen.json's "asm" (on or off, where the assembly and the retail data are)."""
    if args.asm is not None and cfg.get("asm"):
        cfg["asm"] = {**cfg["asm"], "enabled": args.asm == "on"}
    if args.asm_source and cfg.get("asm"):
        cfg["asm"] = {**cfg["asm"], "source": str(args.asm_source.resolve())}
    # The port's interface for a build without the disc (asmext.py), beside hostgen.json.
    if cfg.get("asm") and cfg["asm"].get("interface"):
        cfg["asm"] = {**cfg["asm"], "interface_path": str((args.game.resolve().parent / cfg["asm"]["interface"]))}
    if cfg.get("asm") and (args.retail_image or args.retail_exe):
        kept = {k: v for k, v in (cfg["asm"].get("retail") or {}).items() if k in ("programs", "required", "executable", "levels")}
        cfg["asm"] = {**cfg["asm"], "retail": {
            k: str(v.resolve()) for k, v in (("image", args.retail_image), ("exe", args.retail_exe),
                                             ("dump", args.retail_dump)) if v}}
        cfg["asm"]["retail"].update(kept)


def add_derived_names(cfg: dict, args: argparse.Namespace, source: Path) -> Path | None:
    """The names the decompilation's build derives (hostgen.json "derived"), added to the
    config's aliases and symbols: its build's table, or the port's copy. Neither there raises
    derived.Missing, at configure, not in a program whose functions that use them are stubs."""
    derived_table = derived.resolve(source, args.game.resolve().parent, cfg)
    if derived_table is not None:
        cfg["aliases"] = cfg.get("aliases", []) + [str(derived_table)]
        cfg["symbols"] = cfg["symbols"] + [str(derived_table)]
    return derived_table


def add_modules(cfg: dict, args: argparse.Namespace, source: Path) -> None:
    """The program's relocatable modules (hostgen.json "modules", modules.py): their units, and where the
    assembly stage finds what has no C on the disc."""
    view = module_view.configured(source, args.game.resolve().parent, cfg)
    cfg["module_view"] = view
    if view is None:
        return
    # A function that is translated from its instructions is one of its own in each module that has it: what
    # hostgen.json says of it, by its place in the first, is said of them all.
    for key in ("from_assembly", "returns_64"):
        cfg[key] = [copy for name in cfg.get(key, []) for copy in view.copies(name)]
    if cfg.get("asm"):
        signatures = {copy: text for name, text in cfg["asm"].get("signatures", {}).items() for copy in view.copies(name)}
        cfg["asm"] = {**cfg["asm"], "modules": view.retail_programs(), "signatures": signatures}


def print_outputs(source: Path, cfg: dict) -> None:
    """--list: the files a run writes, for the build to depend on."""
    for u in units_of(source, cfg):
        print(generated_name(u))
    for name in asmc.file_names(cfg):
        print(name)
    for name in PROGRAM_FILES:
        print(name)


def is_up_to_date(out: Path, digest: str, source: Path, cfg: dict) -> bool:
    """Whether what a run reads is what the last one wrote from, and its files are all there."""
    stamp = out / "inputs.sha256"
    expected = [generated_name(u) for u in units_of(source, cfg)] + PROGRAM_FILES + ["report.json"]
    return stamp.is_file() and stamp.read_text().strip() == digest and all((out / f).is_file() for f in expected)


def warn_of_unresolved_derived(derived_table: Path | None, source: Path, cfg: dict, args: argparse.Namespace,
                               program: Program) -> None:
    """The functions whose C uses a derived name the table has no address for (program.py
    users_of_unresolved_derived) run their retail assembly instead: one warning names each, and how to bring
    the table up to the decompilation. A table written before the C started to use a name (the port's copy,
    derived_names.json, after a sync or with a decompilation ahead of its pin) is behind; a name the table
    lists as unresolved is one its build had no value for (its function was assembly there), said apart.
    Names the C uses that the table does not know but no function translated from C uses are said once,
    without the functions."""
    moved = getattr(program, "unresolved_derived", {})
    table = json.loads(derived_table.read_text()) if derived_table is not None and derived_table.suffix == ".json" else {}
    known_unresolved = set(table.get("unresolved", []))
    behind = {sym: names for sym, names in moved.items() if any(n not in known_unresolved for n in names)}
    if derived_table is None:
        name, how = "the derived names", "give hostgen.json a \"derived\" table"
    elif cfg.get("release"):
        name, how = derived_table.name, (f"build the decompilation for this release, then write the release's "
                                         f"tables again (port/game/{cfg.get('game', '<game>')}/README.md)")
    elif derived_table.is_relative_to(source):
        name, how = derived_table.name, f"build the decompilation again ({source})"
    else:
        name, how = derived_table.name, (f"build the decompilation, then run port/trespasser/translator/catalogue/derived.py "
                                         f"--game {args.game} --source <it>")
    if behind:
        lines = "".join(f"\n  {sym}: {', '.join(names)}" for sym, names in sorted(behind.items()))
        print(f"hostgen: warning: {name} is behind the decomp; regenerate it. {len(behind)} functions use names "
              f"it has no address for, and run their retail assembly instead of their C:{lines}\n"
              f"  To regenerate: {how}.", file=sys.stderr)
    rest = sorted(set(moved) - set(behind))
    if rest:
        lines = "".join(f"\n  {sym}: {', '.join(moved[sym])}" for sym in rest)
        print(f"hostgen: warning: {len(rest)} functions use names {name} lists as unresolved (the decomp's build "
              f"gave them no value when it was written: their functions were assembly there) and run their retail "
              f"assembly instead of their C:{lines}\n  If the decomp has matched them since, {name} is behind the "
              f"decomp; regenerate it: {how}.", file=sys.stderr)
    if derived_table is None or derived_table.is_relative_to(source) or behind:
        return
    missing = derived.uncovered(source, cfg, table)
    if missing:
        print(f"hostgen: warning: {derived_table} has no value for {len(missing)} names the C uses "
              f"({', '.join(missing[:8])}{', ...' if len(missing) > 8 else ''}), in no function this program "
              f"translates from C; {name} is behind the decomp; regenerate it: {how}.", file=sys.stderr)


# Another release's view of the decompilation (hostgen.json "release", release.py): its names
# for every address name, applied to every file prepared and every table of the decompilation read.
RELEASE: "release.Release | None" = None


def in_release(name: str) -> str:
    """NAME as the release names it, when this build is of a release."""
    return RELEASE.name(name) if RELEASE is not None else name


def read_replacements(args: argparse.Namespace, cfg: dict, source: Path) -> dict:
    """The port's own C that stands in for the decompilation's: what is read, as a dict of
    candidates (functions the decompilation has no C for), overrides (functions it matches),
    aliases, the "long long 128" names, and the overrides that define no function of their name."""
    # The port's own C for hand-written assembly first; a decompilation's
    # candidate for the same function stands aside.
    files: dict[str, str] = {}
    decomp = read_candidates(source, cfg, files)
    if RELEASE is None:
        # Another release's rows are carried from its primary's (release_carry*.py): checked there.
        # A row that leaves nothing out any more: the table stays true, so it goes with the change.
        stale = stale_candidates_left_out(source, cfg)
        for name in stale:
            print(f"hostgen: error: {name} has no candidate in {cfg['candidates']}: its "
                  "\"candidates_left_out\" row leaves nothing out: remove the row", file=sys.stderr)
        if stale:
            raise SystemExit(1)
    if RELEASE is not None:
        # The decompilation's own candidates name the primary's addresses; the port's (hand/) are
        # the release's already. Renamed apart, before the two are put together: a name of one
        # spelling can be another function in each (rac1 PAL v1.00's func_001F9F30 is PAL v2.00's
        # func_001FA5C8).
        # A candidate's file is a unit of the release table: names of its own there (rac3's front
        # end, a program of its own) are its file's.
        texts = {id(c): RELEASE.text(c, files.get(name)) for name, c in decomp.items()}
        decomp = {RELEASE.text(name, files.get(name)): texts[id(c)] for name, c in decomp.items()}
    candidates = {**decomp, **read_hand(args.game.parent, cfg)}
    # A candidate for a function the port writes itself (libraries.tsv host rows, "host_functions")
    # is not read: the port's version replaces the function, and what the candidate's file defines
    # besides is dead (rac1/pal's DIntr, func_0011D960, keeps the interrupt enable bit in a global
    # of its own, which the port's data has no place for). A file that is the candidate of other
    # functions too stays.
    replaced = set(cfg.get("host_functions", [])) | set(host_table(args.game.parent, cfg))
    names_of: dict[int, list[str]] = {}
    for name, text in candidates.items():
        names_of.setdefault(id(text), []).append(name)
    candidates = {name: text for name, text in candidates.items()
                  if not all(n in replaced for n in names_of[id(text)])}
    # The port's own C for functions the decompilation matches, in place of their definitions.
    overrides = read_overrides(args.game.parent, cfg)
    if cfg.get("play_queries"):
        from translator.lower import playqueries
        queries = playqueries.build(source, args.game.parent / cfg["play_queries"],
                                    cfg["id"].rsplit("-", 1)[-1], RELEASE)
        overlap = set(overrides) & set(queries)
        if overlap:
            raise ValueError("Gameplay query points conflict with private overrides: " + ", ".join(sorted(overlap)))
        overrides.update(queries)

    aliases = read_aliases(source, cfg)
    long_long_128 = read_long_long_128(source, cfg)
    if aliases:
        # One text for several functions stays one text (use_candidates puts it in once).
        texts = {id(c): prep.unalias(c, aliases) for c in [*candidates.values(), *overrides.values()]}
        candidates = {name: texts[id(c)] for name, c in candidates.items()}
        overrides = {name: texts[id(c)] for name, c in overrides.items()}
    # An override whose C defines no function of its name (it spells the definition with a readable
    # name the decompilation's names.h no longer has) would blank the matched definition and leave
    # the function to the assembly stage, silently: it stands aside, and the index says so.
    undefined = sorted(name for name, c in overrides.items() if not prep.defines(c, name))
    overrides = {name: c for name, c in overrides.items() if name not in undefined}
    return {"candidates": candidates, "overrides": overrides, "aliases": aliases,
            "long_long_128": long_long_128, "undefined": undefined,
            "candidate_scopes": candidate_scopes(cfg, files, decomp)}


def candidate_scopes(cfg: dict, files: dict[str, str], decomp: dict[str, str]) -> dict[str, str]:
    """The source directory each of the decompilation's candidates is for (hostgen.json
    "candidate_scopes": {candidate folder: source directory}): name -> directory, for the
    candidates whose file is under one of those folders. Programs whose functions share
    addresses (Up Your Arsenal's boot front end and frontbin both run at 0x381080 on) have
    candidates of one name for different functions, and each is C for its own program only."""
    scopes = cfg.get("candidate_scopes", {})
    if not scopes:
        return {}
    out: dict[str, str] = {}
    for name in decomp:
        rel = files.get(name, "")
        for folder, source_dir in scopes.items():
            if rel.startswith(folder.rstrip("/") + "/"):
                out[name] = source_dir
    return out


def scoped_candidates(candidates: dict[str, str], scopes: dict[str, str], source_dir: str) -> dict[str, str]:
    """The candidates that may replace stubs under SOURCE_DIR: every one without a scope, and those
    scoped to it (candidate_scopes)."""
    if not scopes:
        return candidates
    return {name: text for name, text in candidates.items()
            if scopes.get(name, source_dir) == source_dir}


def prepare_sources(args: argparse.Namespace, cfg: dict, source: Path, root: Path,
                    replacements: dict) -> tuple[set[str], set[str]]:
    """The prepared copy of the decompilation under root (prep.py), with the port's C put in.
    Returns the candidates used and the overrides used."""
    used: set[str] = set()
    overridden: set[str] = set()
    drafts = read_drafts(args.game.parent, cfg)
    for d in sorted(set(cfg["sources"] + cfg["includes"])):
        if (source / d).exists():
            candidates = scoped_candidates(replacements["candidates"], replacements.get("candidate_scopes", {}), d)
            hand, own = read_hand(args.game.parent, cfg, d), read_overrides(args.game.parent, cfg, d)
            if replacements["aliases"]:
                texts = {id(c): prep.unalias(c, replacements["aliases"]) for c in [*hand.values(), *own.values()]}
                hand, own = ({n: texts[id(c)] for n, c in table.items()} for table in (hand, own))
            prep.copy_tree(source / d, root / d, candidates={**candidates, **hand}, used=used, drafts=drafts,
                           prefix=d, aliases=replacements["aliases"], long_long_128=replacements["long_long_128"],
                           overrides={**replacements["overrides"], **own},
                           overridden=overridden, release=RELEASE,
                           jobs=args.jobs, set_aside=cfg.get("set_aside_c"), doubles=cfg.get("doubles_as_integers"),
                           second_w=cfg.get("second_w"), left_out=cfg.get("arguments_left_out"))
    if cfg.get("module_view"):
        view = args.out.resolve() / "view"
        cfg["module_view"].write(view, args.jobs)
        prep.copy_tree(view / module_view.UNITS, root / module_view.UNITS, prefix=module_view.UNITS,
                       overrides=replacements["overrides"], overridden=overridden, jobs=args.jobs)
    if cfg.get("headers"):
        # A quoted #include finds a header beside the source before any -I folder: there too the
        # port's copy takes the decompilation's place.
        folder = args.game.parent / cfg["headers"]
        for header in sorted(folder.rglob("*.h")):
            for d in cfg["sources"]:
                beside = root / d / header.relative_to(folder)
                if beside.is_file():
                    shutil.copyfile(header, beside)
    return used, overridden


def first_config(config: Path, cfg: dict) -> tuple[Path, dict] | None:
    """hostgen.json "frontbin_copies_of": the hostgen.json of the disc's first program, for a second executable whose
    "frontbin_copies" run that program's C (game_copies_rac3.py): its path and what load_config reads there."""
    if not cfg.get("frontbin_copies_of"):
        return None
    path = (config.parent / cfg["frontbin_copies_of"]).resolve()
    first = load_config(path)
    program_module.set_name_prefix(cfg.get("prefix", ""))  # load_config set the first's
    return path, first


def first_sources(args: argparse.Namespace, cfg: dict, source: Path, out: Path) -> Path | None:
    """The first program's C (first_config), prepared as that program's own translation prepares it: OUT/first."""
    global RELEASE
    found = first_config(args.game.resolve(), cfg)
    if found is None:
        return None
    path, first = found
    own, RELEASE = RELEASE, release.configured(source, path.parent, first)
    theirs = argparse.Namespace(**{**vars(args), "game": path})
    try:
        prepare_sources(theirs, first, source, out / "first", read_replacements(theirs, first, source))
    finally:
        RELEASE = own
    return out / "first"


FRONTBIN_COPIES_DIR = "src/levels/frontbin_copies"
CORE_COPIES_DIR = "src/core_copies"  # a second executable's copies of the first one's functions (game_copies_rac3.py)
_COPY_NAME = re.compile(r"\b(?:fe_)?(?:func|D)_(?:PAL_)?(?:U_)?(?:L\d\d_)?[0-9A-F]{5,8}\w*")


# An old-style definition up to its first parameter's `;`: a list of names, then a declaration.
_OLD_STYLE_HEAD = re.compile(r"\s*(?:/\*.*?\*/\s*)*(?!extern|typedef)[A-Za-z_][\w \t\n*]*\([\w\s,]*\)\s*(?!__asm__|__attribute__)[A-Za-z_]", re.S)
# After a `;` of an old-style definition's parameters: perhaps more of them, then the body.
_OLD_STYLE_BODY = re.compile(r"\s*(?:/\*.*?\*/\s*)*(?:[A-Za-z_][^;{}()#]*;\s*(?:/\*.*?\*/\s*)*)*\{", re.S)
_IDENTIFIER = re.compile(r"[A-Za-z_]\w*")


def top_level_items(text: str) -> list[tuple[str, bool]]:
    """TEXT's file-scope items in order, each (its text, whether it is a function's definition): a
    preprocessor line, a declaration (to its `;`) or a definition (to its body's `}`). Comments,
    strings and character constants are read past."""
    items: list[tuple[str, bool]] = []
    i, start, depth, n = 0, 0, 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and text.startswith("/*", i):
            i = text.find("*/", i + 2)
            i = n if i < 0 else i + 2
            continue
        if c == "/" and text.startswith("//", i):
            i = text.find("\n", i)
            i = n if i < 0 else i
            continue
        if c in "\"'":
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == "\\" else 1
            i = j + 1
            continue
        if c == "#" and depth == 0 and not re.sub(r"/\*.*?\*/|//[^\n]*", "", text[start:i], flags=re.S).strip():
            j = i
            while True:
                j = text.find("\n", j)
                if j < 0 or text[j - 1] != "\\":
                    break
                j += 1
            j = n if j < 0 else j
            items.append((text[start:j], False))
            i = start = j
            continue
        if c in "{([":
            depth += 1
        elif c in "})]":
            depth -= 1
            if c == "}" and depth == 0:
                before = text[start:text.find("{", start)] if "{" in text[start:i] else ""
                if re.sub(r"/\*.*?\*/", "", before, flags=re.S).rstrip().endswith((")", ";")):
                    items.append((text[start:i + 1], True))
                    start = i + 1
        elif c == ";" and depth == 0:
            if _OLD_STYLE_HEAD.match(text, start, i) and _OLD_STYLE_BODY.match(text, i + 1):  # `void f(p) u8 *p; {`: the parameter's, not the item's end
                i += 1
                continue
            items.append((text[start:i + 1], False))
            start = i + 1
        i += 1
    return items


def override_text(text: str, name: str) -> str:
    """The port's own C for NAME that prep.use_overrides put at the end of a prepared file; "" for none. (Its first
    line can have the name with an alias of clangast.py's, as the file's other lines after a declaration do.)"""
    found = re.search(rf"^/\* hostgen: {name}(?:__openrac_decl_\d+)* from the port's own C, not the matched C \(overrides\) \*/\n"
                      r".*?(?=^/\* hostgen: \w+ from |\Z)", text, re.S | re.M)
    return found.group(0) if found else ""


def candidate_text(text: str, name: str) -> str:
    """The port's own C for NAME, assembly in the decompilation, that prep.use_candidates put at the end of
    a prepared file ("hand"): its definition with what it needs of its section, the section's
    other routines declared only. "" for none."""
    for section in re.findall(r"^/\* hostgen: \w+ from a candidate, not the matched C \*/\n"
                              r".*?(?=^/\* hostgen: \w+ from |\Z)", text, re.S | re.M):
        items = top_level_items(section)
        for at, (item, definition) in enumerate(items):
            if definition and _defined_name(item) == name:
                rest = items[:at] + [i for i in items[at + 1:] if i[1]]
                # The prepared definition can have a name of its own (NAME__openrac_decl_44), which the
                # declaration before it gives the label NAME.
                return "".join(needed_items(rest, item)) + item + "\n"
    return ""


def _bare(item: str) -> str:
    """ITEM without its comments."""
    return re.sub(r"/\*.*?\*/|//[^\n]*", "", item, flags=re.S).strip()


def _defined_name(item: str) -> str:
    """What a file-scope item defines: a macro, a function, a datum. "" for none this reads."""
    bare = _bare(item)
    macro = re.match(r"#\s*define\s+(\w+)", bare)
    if macro:
        return macro.group(1)
    found = re.match(r"[^;{}()=\[#]*?\b(\w+)\s*[(\[=;]", re.sub(r"__attribute__\s*\(\(.*?\)\)", "", bare, flags=re.S))
    return found.group(1).split("__openrac_decl_")[0] if found else ""


def needed_items(items: list[tuple[str, bool]], body: str) -> list[str]:
    """What BODY needs of ITEMS (top_level_items), in order: every type, every header, the declarations
    of the names it uses, and the static helpers, static data and macros it uses with what those need in turn.
    Another function's definition is no part of it: one BODY names is declared."""
    bare = [_bare(item) for item, _ in items]
    names = [set(_COPY_NAME.findall(b)) for b in bare]
    types = {n for b in bare if b.startswith("typedef") for n in _COPY_NAME.findall(b)}
    words = set(_IDENTIFIER.findall(_bare(body)))
    helpers = {i: _defined_name(item) for i, (item, definition) in enumerate(items)
               if (re.match(r"#\s*define\b", bare[i]) or re.match(r"(?:static|(?:__)?inline(?:__)?)\b", bare[i]))
               and not _COPY_NAME.fullmatch(_defined_name(item))}
    chosen: set[int] = set()
    while more := {i for i, name in helpers.items() if i not in chosen and name in words}:
        chosen |= more
        for i in more:
            words |= set(_IDENTIFIER.findall(bare[i]))
    # A name prep.own_declarations gave (func_003D3A24__openrac_decl_665) is that function's.
    used = {w for word in words for w in (word, word.split("__openrac_decl_")[0]) if _COPY_NAME.fullmatch(w)}
    # What a declaration of its own gives BODY needs no other.
    own = {n for m in re.finditer(r"\bextern\b[^;{}]*;", _bare(body)) for n in _COPY_NAME.findall(m.group(0))}
    own |= {n for whole, (_, definition) in zip(names, items) if whole <= used and not definition for n in whole}
    kept: list[str] = []
    for i, (item, definition) in enumerate(items):
        if i in chosen:
            kept.append(item)
            continue
        if definition:
            name = _defined_name(item)
            if name in used - own:
                own.add(name)
                start = prep._definition(item, name)
                kept.append("\n" + prep._prototype(item[start[0]:], name) if start else "")
            continue
        # (`extern u32 D_001DA5C0_hc1 __asm__("D_001DA5C0")`: the name in the label is the one before it.)
        others = set(_COPY_NAME.findall(re.sub(r"__asm__\s*\(.*?\)", "", bare[i]))) - types
        if others and not bare[i].startswith("typedef"):
            # Another program's function or datum: a level unit's names would take it for the level's.
            if not others & (used - own) and not others <= used or bare[i].startswith("#") and not others <= used:
                continue
            for name in others - used:
                item = re.sub(rf"\b{name}\b", f"unused_{name}", item)
        # A datum the file defines (not a type, not a declaration): the front end's own.
        elif (bare[i] and not bare[i].startswith(("#", "typedef", "extern", "struct", "union", "enum"))
                and "(" not in bare[i]):
            continue
        kept.append(item)
    return kept


def frontbin_copy_parts(text: str, name: str) -> tuple[list[str], str] | None:
    """NAME's own C in its front-end C file TEXT, and what it needs of the file before it (needed_items):
    its block, with the override of it (override_text) whose definition it blanked, or the port's C for a routine
    the decompilation has as assembly (candidate_text). None when TEXT has neither."""
    block = re.search(rf"/\* localdecomp:start {name} \*/\n.*?/\* localdecomp:end {name} \*/", text, re.S)
    override = override_text(text, name)
    if block is not None and (override or prep.has_definition(block.group(0), name)):
        body = block.group(0) + "\n" + override
        return needed_items(top_level_items(text[:block.start()]), body), body
    body = candidate_text(text, name)
    if not body:
        return (needed_items(top_level_items(text[:block.start()]), block.group(0)), block.group(0)) if block else None
    return needed_items(top_level_items(text[:text.index("/* hostgen: ")]), body), body


def frontbin_copy_text(text: str, name: str, renames: dict[str, str], adapter: str = "") -> str | None:
    """The level unit of NAME's copy (frontbin_copy_units) from its front-end C file TEXT: what NAME's C
    needs of the file (frontbin_copy_parts), then that C, each name of RENAMES renamed. An address it has as
    a number (a key of RENAMES that is one) is that of the copy's global. None when TEXT has no C of NAME.
    ADAPTER: the definition with the type the port has the copy with, which calls the front end's C as a static
    function front_<level>_<address>."""
    parts = frontbin_copy_parts(text, name)
    if parts is None:
        return None
    if prep.has_definition(parts[1], name):
        # The file's own declaration of it goes where nothing before the definition needs one: the port's C of a
        # routine can have it with other types.
        own = [item for item in parts[0] if re.search(rf"\b{name}(?:__openrac_decl_\d+)?\b", _bare(item))]
        if all(re.fullmatch(rf"[^;{{}}#=]*\b{name}(?:__openrac_decl_\d+)?\s*\([^;{{}}]*\)[^;{{}}(]*;", _bare(item).strip())
               and not _bare(item).lstrip().startswith("typedef") for item in own):
            parts = [item for item in parts[0] if item not in own], parts[1]
    numbers = {n: new for n, new in renames.items() if n[0].isdigit()}
    values = {n: new if new[0].isdigit() else f"((unsigned int){new})" for n, new in numbers.items()}
    declared = "".join(f"extern unsigned char {new}[];\n" for new in dict.fromkeys(numbers.values()) if not new[0].isdigit())
    whole = declared + "".join(parts[0]) + "\n\n" + parts[1] + "\n"
    if numbers:
        whole = re.sub(r"(?<![\w.])(?:" + "|".join(map(re.escape, sorted(numbers, key=len, reverse=True))) + r")(?![\w.])",
                       lambda m: values[m.group(0)], whole)
    whole = _COPY_NAME.sub(lambda m: renames.get(m.group(0), m.group(0)), whole)
    if adapter:
        copy = renames[name]
        inner = f"front_{copy[5:]}"
        # Its declarations go: the function is static now.
        whole = re.sub(rf"^[^\n;{{}}#]*\b(?:{copy}|{name})(?:__openrac_decl_\d+)?\s*\([^;{{}}]*;", "", whole, flags=re.M)
        whole = re.sub(rf"\b(?:{copy}|{name})(?:__openrac_decl_\d+)?\b", inner, whole)
        at = prep._definition(whole, inner)
        if at is not None:
            whole = whole[:at[0]] + "static " + whole[at[0]:]
        whole += f"\n{adapter}\n"
    return whole


def frontbin_copy_rows(config_dir: Path, cfg: dict) -> list[tuple[str, str, str, dict[str, str], str]]:
    """hostgen.json "frontbin_copies"' rows (frontbin_copies_rac3.py): copy, front-end name, the
    front end's C file, the renames and the definition with the port's type ("" for none); none without the key."""
    table = cfg.get("frontbin_copies")
    if not table:
        return []
    rows = []
    for line in (config_dir / table).read_text().splitlines():
        cols = line.split("\t")
        if not line.startswith("#") and len(cols) >= 4:
            rows.append((cols[0], cols[1], cols[2], dict(item.split("=", 1) for item in cols[3].split(",") if item),
                         cols[4] if len(cols) > 4 else ""))
    return rows


def frontbin_copy_unit(copy: str) -> str:
    """The unit frontbin_copy_units writes for COPY: a level's, or its executable's."""
    return f"{FRONTBIN_COPIES_DIR if copy.startswith('func_L') else CORE_COPIES_DIR}/{copy}.c"


def frontbin_copy_units(cfg: dict, root: Path, first: Path | None = None) -> list[str]:
    """The levels' copies of front-end functions that run the front end's C (hostgen.json
    "frontbin_copies", a frontbin_copies_rac3.py table beside the game's configuration, read by
    load_config): for each, a level unit of its own in the prepared copy
    (src/levels/frontbin_copies/<copy>.c), the function's block of the front end's C file and what
    it needs of the file before it, with the table's renames applied (frontbin_copy_text), so the
    copy is translated as that level's C (its calls the level's copies, its globals the level's). A
    row whose block the file no longer has writes an empty unit: the copy is translated from its
    code. FIRST: first_sources', where the C is another program's. Returns the units written."""
    for folder in (FRONTBIN_COPIES_DIR, CORE_COPIES_DIR):
        shutil.rmtree(root / folder, ignore_errors=True)
    units = []
    texts: dict[str, str] = {}
    for copy, name, file, renames, *adapter in cfg.get("frontbin_copy_units", []):
        if file not in texts:
            path = (first or root) / file
            texts[file] = path.read_text(encoding="utf-8", errors="surrogateescape") if path.is_file() else ""
        renamed = frontbin_copy_text(texts[file], name, renames, *adapter)
        unit = frontbin_copy_unit(copy)
        (root / unit).parent.mkdir(parents=True, exist_ok=True)
        (root / unit).write_text(renamed if renamed is not None else f"/* {file} has no {name} */\n",
                                 encoding="utf-8", errors="surrogateescape", newline="\n")
        units.append(unit)
    return units


OWN_HEAD = '#include "common.h"\n'
OTHERS_C = re.compile(r'^((?:#define \w+ \w+\n)+)#include "([^"\n]*\.c)"\n', re.M)


def others_names(m: re.Match) -> dict[str, str]:
    """The names an OTHERS_C match gives the file it includes: that file's name -> this unit's."""
    return dict(line.split()[1:] for line in m[1].splitlines())


def own_unit_texts(config_dir: Path, cfg: dict) -> dict[str, str]:
    """hostgen.json "own_units": a table as "hand" (name<TAB>file, or the function itself) of the port's own C for
    functions that no file of the decompilation defines or has as assembly: a variant "split_places" gives its own
    name, a function only the level catalogue places, one only its callers name. There is no unit to put it in, so
    each is a unit of its own, in the source directory of its program (the levels, a group, the executable): unit ->
    its C, with common.h in front when it includes nothing. One file of several functions is one unit, named after the first.
    A file can include the decompilation's file of another function whose code is the same, with that one's name defined
    as this one's on the line before, and any of its data this one has elsewhere: the unit is that file under these
    names (own_units)."""
    table = cfg.get("own_units")
    if not table or not (config_dir / table).is_file():
        return {}
    out: dict[str, str] = {}
    of_name = read_table_of_c(config_dir / table, "", Shared(config_dir, cfg))
    seen: set[int] = set()   # the texts of of_name, which keeps them
    for name, whole in of_name.items():
        text = whole
        if text.count("\n") <= 1:
            # The function in the table, its callees' declarations in front: a line each, as a file has them.
            text = "\n".join(item.strip() for item, _ in top_level_items(text)) + "\n"
        if not prep.defines(text, name) and name not in (new for m in OTHERS_C.finditer(text) for new in others_names(m).values()):
            raise SystemExit(f"hostgen: {table}: the C for {name} defines no {name}")
        if id(whole) in seen:
            continue
        seen.add(id(whole))
        bare, _, suffix = name.partition("__")
        folder = next((g["path"] for g in cfg.get("groups", []) if suffix and g.get("suffix") == suffix), None)
        if folder is None:
            levels = re.match(r"func_L\d\d_", bare) is not None
            folder = next((s for s in cfg["sources"] if (Path(s).name == "levels") == levels), cfg["sources"][0])
        out[f"{folder}/port_own/{bare}.c"] = (text if "#include" in text else OWN_HEAD + text)
    return out


def own_units(cfg: dict, root: Path) -> list[str]:
    """Write own_unit_texts' units into the prepared copy under ROOT, prepared as its files are."""
    for unit, text in cfg.get("own_unit_texts", {}).items():
        path = root / unit
        path.parent.mkdir(parents=True, exist_ok=True)

        def others(m: re.Match, folder: Path = path.parent) -> str:
            names = others_names(m)
            return re.sub(rf"\b(?:{'|'.join(names)})\b", lambda n: names[n[0]],
                          (folder / m[2]).read_text(encoding="utf-8", errors="surrogateescape"))

        path.write_text(OTHERS_C.sub(others, prep.prepare(text)), encoding="utf-8", errors="surrogateescape", newline="\n")
    return list(cfg.get("own_unit_texts", {}))


def override_problems(root: Path, replacements: dict, overridden: set[str]) -> list[str]:
    """What the overrides did not do, as index problems: no matched definition to replace, or C
    that defines no function of its name."""
    undefined = replacements["undefined"]
    # Of those that stood aside, the ones with a matched definition (still in the prepared copy).
    prepared = [p.read_text(errors="replace") for p in root.rglob("*.c")] if undefined else []
    matched = {name for name in undefined if any(prep.has_definition(text, name) for text in prepared)}
    problems: list[str] = [f"overrides: {name} has no matched definition to replace"
                           for name in sorted((set(replacements["overrides"]) - overridden)
                                              | (set(undefined) - matched))]
    problems += [f"overrides: the C for {name} defines no {name} (a readable name names.h no longer has?); "
                 "the matched C stays" for name in sorted(matched)]
    return problems


def new_program(cfg: dict, source: Path, address_view: bool) -> Program:
    """The program's names, groups and symbol tables, read before any unit. ADDRESS_VIEW: SOURCE is
    decomp_view's copy of a decompilation that gives them readable names."""
    program = Program()
    program.release_view = RELEASE is not None
    program.address_view = address_view
    program.set_names(cfg["names"].get("code"), cfg["names"].get("data"))
    program.groups = cfg["groups"]
    program.copy_units = {frontbin_copy_unit(copy) for copy, *_ in cfg.get("frontbin_copy_units", [])}
    program.expanded_target_table_addresses = {
        int(str(address), 0) for address in cfg.get("expanded_target_table_addresses", [])
    }
    program.expanded_ram_top_addresses = {
        int(str(address), 0) for address in cfg.get("expanded_ram_top_addresses", [])
    }
    for table in cfg["symbols"]:
        read_symbols(source / table, program)
    return program


def read_corrections(path: Path | None) -> dict[tuple[int, int], int | None]:
    """rac3-pal/mp/copies.py's table: (level, the source level's address) -> its partner in the level, None for none."""
    right = {}
    for line in path.read_text().splitlines() if path else []:
        if line and not line.startswith("#"):
            level, address, ours, _ = line.split("\t")
            right[int(level), int(ours, 16)] = None if address == "-" else int(address, 16)
    return right


def correct_places(program: Program, source: int, right: dict[tuple[int, int], int | None]) -> int:
    """Give each place in `right` (read_corrections) to the function of level `source` it is a copy of; how many moved.

    The levels' function tables, and with them the pairs the runtime relocates by, come from
    program.places: a look-alike left at its neighbour's place read that one's globals on the maps
    (the widgets' set-the-anchor found another setter's handlers). A place whose function level
    `source` has no copy of (func_L40_005347C8, translated apart) keeps it."""
    owners = {place: name for name, places in program.places.items() for place in places}
    moved = 0
    for (level, ours), address in right.items():
        name, holder = owners.get((source, ours)), owners.get((level, address))
        if name is None or holder is None or holder == name:
            continue
        if all(at != source for at, _ in program.places[holder]):
            continue
        program.places[holder] = [place for place in program.places[holder] if place != (level, address)]
        program.places[name] = sorted({*program.places[name], (level, address)})
        owners[level, address] = name
        moved += 1
    return moved


def read_level_copies(path: Path, source: int, levels: set, corrections: Path | None = None) -> list:
    """(level, address, source level, its address) for each catalogue row with a place in `source`
    and in one of `levels` (rac3-decomp's config/levels/functions.tsv: places in the 7th column).

    The catalogue pairs the copies of one folded routine by their order, which slips where a level
    leaves one out. `corrections` (rac3-pal/mp/copies.py) has the partners it gets wrong or leaves
    out: level, address there (`-`: none), the source level's address, the catalogue's partner (`-`:
    none). A place the table gives one routine is no other's."""
    right = read_corrections(corrections)
    claimed = {(level, address): ours for (level, ours), address in right.items() if address is not None}
    out = [(level, address, source, ours) for (level, address), ours in claimed.items() if level in levels]
    for line in path.read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 7:
            continue
        places = {}
        for item in cols[6].split(","):
            if ":" in item:
                level, address = item.split(":")
                if level.isdigit():
                    places.setdefault(int(level), int(address, 16))
        if source not in places:
            continue
        for level in sorted(levels & set(places)):
            # The table's own rows are in already, and the places it gives another routine are not this one's.
            if (level, places[source]) not in right and (level, places[level]) not in claimed:
                out.append((level, places[level], source, places[source]))
    return sorted(out, key=lambda row: (row[3], row[0]))


class EveryFunction(set):
    """A "ps2_float" list that names every function (--ps2-floats)."""

    def __contains__(self, name: object) -> bool:
        return True

    def __or__(self, other: set) -> set:
        return self

    def __sub__(self, other: set) -> set:
        return self


def split_named_copies(program: Program, cfg: dict, host_text: str = "") -> set[str]:
    """Keep a map's named entries distinct when its C is shared with another level.

    RAC3's func_L39_0063FDA8, for instance, also has a place on each map. The map wrappers
    call their own originals. Give those places to their own names before indexing, so a
    shared caller follows its own jal and both the address table and __game agree on the body.
    A copy the port's own C (host_text) calls by name, as PAL's live scores do the maps' team names, is one too.

    With "run_c" in "level_copies", such a copy runs the C of the function it was split from (settle_map_copies), and
    one that only needs the EE's floats stays with that function, which computes with them on every map.
    """
    copies = cfg.get("level_copies")
    if not copies or not program.places:
        return set()
    maps = set(copies["levels"])
    levels = maps | {copies["from"]}
    run_c = bool(copies.get("run_c"))
    called = re.findall(rf"\b{cfg.get('prefix', '')}(func_L\d\d_[0-9A-F]{{8}})\b", host_text)
    entered = program.host | program.wrap | set(cfg.get("roots", [])) | set(called)
    named = entered | program.ps2_float
    for parent, places in list(program.places.items()):
        for level, address in places:
            if level not in levels:
                continue
            name = f"func_L{level:02}_{address:08X}"
            if name not in named or name == parent:
                continue
            if run_c and name not in entered:
                program.ps2_float = (program.ps2_float - {name}) | {parent}
                continue
            program_module.split_places(program, parent, name, [(level, address)])
            if run_c and name not in program.host:
                program.copy_of[name] = parent
    if run_c:
        return set()
    # A map can itself own the shared C (func_L40_0053F570). Its wrapper has the same
    # register prototype on every map, including this one, as given in copy_signatures.
    return {name for name in cfg["asm"].get("copy_signatures", {}) if name in program.wrap
            and any(level in maps for level, _ in program.places.get(name, []))}


def wide_functions(program: Program, cfg: dict, source: Path) -> dict[str, set[tuple[str, str]]]:
    """Functions containing asm.wide instructions, and the kinds of edit those have: (kind, table or "").

    A matched C loop (e.g. func_L39_006C30A0) would still use eight slots: wide_c.py finds the edits'
    places in the C, and asmc.py has them in the instructions. Look up sites in
    the catalogue after splitting copies and in the same core inventory used for PAL60.
    """
    wide = (cfg.get("asm") or {}).get("wide")
    if not wide or not program.places:
        return {}
    sites = {-1 if home == "core" else int(home): sorted(int(pc, 16) for pc in rows)
             for home, rows in wide["sites"].items()}

    out: dict[str, set[tuple[str, str]]] = {}

    def look(name: str, home: int, start: int, size: int) -> None:
        pcs = sites.get(home, ())
        rows = wide["sites"]["core" if home == -1 else str(home)] if pcs else {}
        for pc in pcs[bisect.bisect_left(pcs, start):bisect.bisect_left(pcs, start + size)]:
            for what in rows[f"{pc:08X}"].split(";"):
                kind, table = (what.split() + [""])[:2]
                out.setdefault(name, set()).add((kind, table if kind in ("ea", "value", "arg") else ""))

    for name, places in program.places.items():
        for level, address in places:
            look(name, level, address, program.sizes.get(name, 0))
    patches = cfg.get("retail_patches") or {}
    if -1 in sites and patches.get("sizes"):
        cores = {patches.get("sizes_programs", {}).get(key, key)
                 for key, home in patches["programs"].items() if home == -1}
        for row in tables.read_tsv(source / patches["sizes"]):
            if row[0] in cores:
                look(f"func_{int(row[2], 16):08X}", -1, int(row[2], 16), int(row[3]))
    return out


def widen_c(program: Program, cfg: dict, args: argparse.Namespace) -> None:
    """The edits of asm.wide the functions' C takes (wide_c.py): program.rooms, and program.wide_functions the functions
    left to their instructions, by the "asm" rows of asm "wide_c"."""
    wide = (cfg.get("asm") or {}).get("wide")
    needs, program.rooms = program.wide_functions, None
    if not needs:
        return
    path = args.game.parent / cfg["asm"]["wide_c"] if cfg["asm"].get("wide_c") else None
    hand = wide_c.read_hand(path)
    program.wide_functions = {name for name in needs if any(row.edit == "asm" for row in hand.get(name, ()))}
    program.rooms = wide_c.rooms(wide, {n: k for n, k in needs.items() if n not in program.wide_functions}, hand)


# The tables of hostgen.json whose first column is a function of this program.
FUNCTION_TABLES = ("split_places", "call_copies", "misnamed_calls", "data_copies", "folded_wrappers", "level_twins")


def unmatched_rows(program: Program, cfg: dict, base: Path) -> list[str]:
    """The rows of FUNCTION_TABLES for a function this program does not have, by any spelling. Such a
    row does nothing, and what it was written to mend is back. A table of another program that this
    one shares ("../") is judged there."""
    held = {place for places in program.places.values() for place in places}
    held.update((-1, start) for start in program.executable_starts)
    out = []
    for key in FUNCTION_TABLES:
        if not cfg.get(key) or cfg[key].startswith("../"):
            continue
        path = base / cfg[key]
        for name in dict.fromkeys(row[0].strip() for row in tables.read_tsv(path)):
            known = (name in program.functions or name in program.places or name in program.splits
                     or name in program.kind_renames or program.split_name(name) != name
                     or any(place in held or place in program.by_place for place in program.code_places(name)))
            if not known:
                out.append(f"{cfg[key]}: {name}")
    return out


def configure_program(program: Program, args: argparse.Namespace, cfg: dict, source: Path) -> dict:
    """The places, the host's functions and the hostgen.json lists the lowering reads, set on the
    program. Returns the signatures the port's own versions give (symbol -> text).
    Raises ValueError for a hook point libraries.tsv spells wrongly."""
    if cfg.get("places"):
        program.place_kinds_as_levels = tuple(cfg.get("place_kinds_as_levels", ()))
        read_places(source / cfg["places"], program)
        # hostgen.json "places_in_release": the catalogue is the release's own, in its names
        # (rac3-ntsc's config/us/levels/functions.tsv): renaming it again as the primary's would
        # take one of its names for another function's.
        program.release_places = bool(RELEASE is not None and cfg.get("places_in_release"))
        if RELEASE is not None and not program.release_places:
            program.places = {in_release(k): v for k, v in program.places.items()}
            program.boot_places = {in_release(k): v for k, v in program.boot_places.items()}
            program.sizes = {in_release(k): v for k, v in program.sizes.items()}
    if cfg.get("module_view"):
        found = cfg["module_view"].places(args.out.resolve() / "view")
        program.places.update({name: [tuple(place) for place in places] for name, places in found["functions"].items()})
        program.looked_up = {name: dict(map(tuple, places)) for name, places in found["looked_up"].items()}
        program.modules = found["modules"]
    if cfg.get("split_places"):
        read_split_places(args.game.parent / cfg["split_places"], program)
    # hostgen.json "level_copies": {"places": <catalogue>, "from": N, "levels": [...],
    # "corrections": <the partners the catalogue gets wrong, beside hostgen.json>}: for a program
    # whose levels are translated each at its own addresses (the multiplayer executable's maps), the
    # catalogue's places of each row in level N and in the levels listed, handed to the runtime
    # (openrac_guest_add_level_copies) so that OPENRAC_LDATA(N, ...) pairs level N's functions with
    # their copies in the loaded level, as it does for a program whose copies share one function.
    program.level_copies = []
    if cfg.get("level_copies"):
        copies = cfg["level_copies"]
        program.level_copies = read_level_copies(
            source / copies["places"], int(copies["from"]), {int(x) for x in copies["levels"]},
            args.game.parent / copies["corrections"] if copies.get("corrections") else None)
    if cfg.get("folded_wrappers"):
        # hostgen.json "folded_wrappers": a variant_callees.py table (its callers) of the wrappers
        # whose level copies call different functions (asmc.py: their jals follow the running copy),
        # under the levels' own names for them too (place_kinds_as_levels).
        callers = {row[0] for row in variant_check.read(args.game.parent / cfg["folded_wrappers"])}
        program.folded_wrappers = callers | {program.kind_renames[c] for c in callers if c in program.kind_renames}
    if cfg.get("call_copies"):
        read_call_copies(args.game.parent / cfg["call_copies"], program,
                         args.game.parent / cfg["misnamed_calls"] if cfg.get("misnamed_calls") else None)
    program.call_copies_same_shape = cfg.get("call_copies_same_shape", False)
    if cfg.get("data_copies"):
        rows = [line.split("\t") for line in (args.game.parent / cfg["data_copies"]).read_text().splitlines()
                if line and not line.startswith("#")]
        program.data_copies = {(row[0], int(row[1], 16)) for row in rows if len(row) == 2}
        program.data_misnamed = {(row[0], int(row[1], 16)): (int(row[2]), int(row[3], 16)) for row in rows
                                 if len(row) == 4}
        program.data_copies_by_place = cfg.get("data_copies_by_place", False)
    # Copies the catalogue has under another name, starting early (hostgen.json "more_places":
    # function -> "level:address,..."): rac2's Galactic Map list is matched at its level 0 place and
    # 16 bytes into a row of its own in every other level, so those rows hold no function.
    for sym, text in cfg.get("more_places", {}).items():
        program.places.setdefault(sym, []).extend(
            (int(level), int(address, 16)) for level, address in (item.split(":") for item in text.split(",")))
    # hostgen.json "place_levels": only the places in the levels this executable loads, each function
    # under a name of its own levels (program.keep_place_levels).
    if cfg.get("place_levels") is not None:
        program.place_levels = frozenset(int(n) for n in cfg["place_levels"])
        keep_place_levels(program)
    if program.level_copies and cfg["level_copies"].get("corrections"):
        correct_places(program, int(cfg["level_copies"]["from"]),
                       read_corrections(args.game.parent / cfg["level_copies"]["corrections"]))
    # Words put into the disc's code before the assembly stage reads it (hostgen.json
    # "retail_patches": {"table": TSV, "programs": {NAME: PROGRAM}, "places": CATALOGUE},
    # retail.read_patches): rac3-pal's 50 Hz numbers as NTSC-U's (tables/pal60.tsv). NAME is the
    # table's program column, PROGRAM where hostgen loads it (-1 the executable, an overlay's
    # number); a "levels" row is at each place of its function, from "places" (the decompilation's
    # catalogue, for a program that reads none of its own: the multiplayer executable's) or the
    # program's. Its functions are translated from that code (settle_signatures).
    patches = cfg.get("retail_patches") or {}
    program.retail_patches = retail.read_patches(args.game.parent / patches["table"]) if patches else []
    program.retail_patch_programs = {k: int(v) for k, v in patches.get("programs", {}).items()}
    # "c": the functions among them whose C takes the new words in its literals (patched_c.py), kept
    # as C; none while --patched-c-out writes the table again ("sizes": the core programs' functions'
    # sizes it reads their code by, rac3-decomp's config/inventory.tsv).
    program.patched_c = {}
    if patches.get("c") and not getattr(args, "patched_c_out", None):
        program.patched_c = patched_c.read(args.game.parent / patches["c"])
    program.literals_apart = set(args.literals_apart.read_text().split()) if getattr(args, "literals_apart", None) else set()
    for name in program.literals_apart:
        program.patched_c[name] = ("", {"f": {}, "i": {}})
    program.patched_c_probe = set()
    # "c_by_hand": the port's own C ("hand") written with the new words, checked against the changed
    # code (discdiff.py): name -> why.
    program.patched_by_hand = set(patches.get("c_by_hand", {}))
    # A level's copy that runs such a front-end function's C (frontbin_copy_units) has its words too.
    program.patched_by_hand |= {copy for copy, name, *_ in cfg.get("frontbin_copy_units", [])
                                if f"{name}__frontbin" in program.patched_by_hand}
    program.retail_patch_places = None
    if patches.get("places"):
        catalogue = Program()
        catalogue.place_kinds_as_levels = tuple(patches.get("place_kinds_as_levels", ()))
        read_places(source / patches["places"], catalogue)
        program.retail_patch_places = catalogue.places
    program.splits_keep_names = bool(cfg.get("splits_keep_names"))
    program.calls_as = cfg.get("calls_as", {})
    host_rows = host_table(args.game.parent, cfg)
    program.host = set(cfg.get("host_functions", [])) | set(host_rows)
    program.wrap = wrapped(args.game.parent, cfg)
    program.wrap_host = wrapped_by_host(args.game.parent, cfg)
    program.hook = hooked(args.game.parent, cfg)
    # The executable's data that level programs carry at other addresses (guest.h, per-level
    # relocation): [low, high), or none.
    program.relocate = cfg.get("relocate")
    program.bare_names_in_level_0 = cfg.get("bare_names_in_level_0", False)
    # hostgen.json "level_extents": a name the C only declares at a place strictly inside a level
    # function the catalogue sizes starts nothing there (retail.starts_of).
    program.level_extents = cfg.get("level_extents", False)
    program.small_copies_own_data = cfg.get("small_copies_own_data", 0)
    # hostgen.json "unit_aliases": a name in one file that is another function there (a twin written
    # from another level's copy, with that level's names): unit -> {name: the function}.
    program.aliases.update({(unit, name): symbol for unit, names in cfg.get("unit_aliases", {}).items()
                            for name, symbol in names.items()})
    program.global_views = bool(cfg.get("global_views", False))
    # hostgen.json "sda": {"story_gp": ..., "gp": ...}: $gp slots named under another program's $gp
    # (rac3-decomp's D_XXXXXXXX_sda) are at this program's (Program.data_address).
    sda = cfg.get("sda")
    program.sda = (int(sda["story_gp"], 0), int(sda["gp"], 0)) if sda else None
    # Keyed by the primary's names, as release_carry.py writes them; a release's C says the release's
    # (USA v2.00's D_001F0000, the particle textures' pointers, is D_001EFF80 there): unmatched, the
    # name went to OPENRAC_DATA alone and read another word, so the trail puffs took texture 0, the
    # rain's streak, and bolts on Oozla stood in cones of light (T-46).
    program.formed_as = {in_release(name): int(address, 16) for name, address in cfg.get("formed_as", {}).items()}
    # hostgen.json "cross_level_data": {name: reason}, a datum a level function may name by another
    # level's address with no copy of the function there to find its own from (lower.py _copy_named_in).
    program.cross_level_data = dict(cfg.get("cross_level_data", {}))
    # What the disc's calls reach (links/facts.py): it decides every call by name that it answers
    # (links/binder.py).
    links = None if args.links_out else facts.file_of(args.game)
    program.links = facts.read(links) if links else None
    program.address_rows = addresses.by_function(addresses.read(links.with_name("addresses.tsv"))) if links else {}
    program.returns_64 = set(cfg.get("returns_64", []))
    # hostgen.json "own_level_first": in a level's table of functions, the level's own function at an
    # address before another level's function the catalogue places there (program.py _table_order).
    program.own_level_first = bool(cfg.get("own_level_first"))
    # hostgen.json "jump_tables": the labels a computed goto's table in the game's data holds, by table and index
    # (lower.py _indirect_goto); a file beside hostgen.json when it is a name (jumptables.py writes it).
    jump_tables = cfg.get("jump_tables", {})
    if isinstance(jump_tables, str):
        jump_path = args.game.parent / jump_tables
        jump_tables = json.loads(jump_path.read_text()) if jump_path.is_file() else {}
    program.jump_tables = {k: v for k, v in jump_tables.items() if not k.startswith("#")}
    program.unpassed_registers = bool(cfg.get("unpassed_registers"))
    program.fallen_results = bool(cfg.get("fallen_results"))
    program.caller_aliases = bool(cfg.get("caller_aliases"))
    # The game's entry as an address (func_0013ADA8), which a required retail program must have.
    entry_name = re.fullmatch(r"func_([0-9A-Fa-f]{8})", cfg.get("entry") or "")
    program.entry_address = int(entry_name.group(1), 16) if entry_name else None
    program.executable_extents = read_extents(cfg.get("executable_extents"), source)
    if cfg.get("executable_functions"):
        rows = [row for row in tables.read_tsv(source / cfg["executable_functions"], strip=True) if len(row) >= 2]
        program.executable_starts = {int(row[1], 16) for row in rows}
        # A row whose name states an address before its entry (an alignment or fill word in front,
        # the catalogue's entry corrections: func_00128A48, entered at 0x00128A50) is entered there,
        # as the decompilation's build links it, and the entry's own spelling is that function
        # (PAL's func_002E7968, a callback its C takes, is its func_PAL_002E7964). Another
        # release's catalogue names what it shares by v1.01's names (func_0027C878 at 0x0027CD60),
        # so there only the rows of its own names (func_PAL_..., func_US2_...) state its addresses;
        # its build's values (below) cover the shared names its C uses.
        own = re.compile(r"(?:func|FUN)_([0-9A-Fa-f]{8})" if RELEASE is None
                         else r"(?:func|FUN)_(?!L\d\d_)[A-Z][A-Z0-9]*_([0-9A-Fa-f]{8})")
        shared = re.compile(r"(?:func|FUN)_([0-9A-Fa-f]{8})")
        for row in rows:
            m = own.fullmatch(row[0])
            if m is None and RELEASE is not None:
                # A shared row, in the release's name: a release's func_002C00F0 (its func_002C1010, named after
                # the fill word in front) is entered at 0x002C1018, which its callers' func_002C1018 spells.
                m = shared.fullmatch(RELEASE.name(row[0]))
            if m is not None and int(m.group(1), 16) != int(row[1], 16):
                program.executable_entry_at[int(m.group(1), 16)] = int(row[1], 16)
        # A function "more_places" gives level copies whose own name has no row in the level
        # catalogue (a release's own C for an engine function the levels carry, its copies listed
        # apart: USA v2.00's func_002CBED0, the pause menu's choices) has no size from it; its
        # calls to the level hooks need one (openrac_hook_in_copy), so it is the executable's.
        more = cfg.get("more_places", {})
        for row in rows:
            name = RELEASE.name(row[0]) if RELEASE is not None else row[0]
            if name in more and name not in program.sizes and len(row) >= 3 and row[2].isdigit():
                program.sizes[name] = int(row[2])
    table = derived.resolve(source, args.game.parent, cfg)
    if table is not None and table.suffix == ".json":
        for name, value in json.loads(table.read_text(encoding="utf-8")).get("values", {}).items():
            if isinstance(value, str) and re.fullmatch(r"(?:F[0-9a-f]{8}_)?(?:func|FUN)_[0-9A-Fa-f]{8}", name):
                program.derived_code[name] = int(value, 0)
    if cfg.get("level_twins"):
        read_level_twins(args.game.parent / cfg["level_twins"], program)
    short_names = cfg.get("level_short_names")
    program.level_short_names = re.compile(short_names) if short_names else None
    program.vu0_programs = {int(k, 0): v for k, v in cfg.get("asm", {}).get("vu0_programs", {}).items()}
    # Locals that receive a "returns_64" call's result but which the original keeps in a stack slot across calls,
    # where its 32-bit store and load leave the low half sign-extended (hostgen.json "spilled_locals": function ->
    # local names): lower.py keeps them 32-bit.
    program.spilled_locals = {sym: list(names) for sym, names in cfg.get("spilled_locals", {}).items()}
    program.entries = {sym: int(str(off), 0) for sym, off in cfg.get("entries", {}).items()}
    program.inner_entries = set(cfg.get("inner_entries", []))
    # hostgen.json "inner_extents": {"places": <catalogue>, "levels": [...]}: each catalogue row's
    # span (its place and size) in those levels, inside which no address starts a function
    # (retail.starts_of): a second executable's levels whose functions the catalogue sizes but no
    # C names (rac3's multiplayer maps). Each row's place there is an entry too (asmc.py).
    program.inner_extents = {}
    if cfg.get("inner_extents"):
        wanted = {int(n) for n in cfg["inner_extents"]["levels"]}
        for line in (source / cfg["inner_extents"]["places"]).read_text().splitlines():
            cols = line.split("\t")
            if line.startswith("#") or len(cols) < 7 or not cols[2].isdigit() or int(cols[2]) <= 4:
                continue
            for item in cols[6].split(","):
                level, _, address = item.partition(":")
                if address and level.isdigit() and int(level) in wanted:
                    start = int(address, 16)
                    program.inner_extents.setdefault(int(level), []).append((start, start + int(cols[2])))
        for spans in program.inner_extents.values():
            spans.sort()
    # Stubs of the executable that every level program fills with a function of its own.
    program.level_hooks = set(cfg.get("level_hooks", []))
    program.level_hooks_by_registers = cfg.get("level_hooks_by_registers", False)
    program.variadic_thunks = cfg.get("variadic_thunks", False)
    # Functions whose float arithmetic is the EE's, computed in software (hostgen.json "ps2_float";
    # openrac/ps2float.h): lower.py.
    program.ps2_float = EveryFunction() if args.ps2_floats else set(cfg.get("ps2_float", [])) | program.literals_apart
    program.ps2_float_helpers = bool(cfg.get("ps2_float_helpers"))
    program.records_by_address = bool(cfg.get("records_by_address"))
    program.records_in_registers = bool(cfg.get("records_in_registers"))
    program.map_wrappers = split_named_copies(program, cfg, port_host_text(args, cfg))
    # hostgen.json "same_c": {name: function}, an address the disc's code calls that is not the start of FUNCTION
    # but whose instructions do what its C does (a nop comes first): NAME runs that C.
    program.copy_of.update(cfg.get("same_c", {}))
    program.wide_functions = wide_functions(program, cfg, source)
    widen_c(program, cfg, args)
    # The scratchpad's copies (asm.spr_copies, asmc.py): C's volatile word stores to a scratchpad
    # DMA channel's registers stop the game, as the kernels' stores outside their copies do (lower.py).
    program.spr_copies = bool((cfg.get("asm") or {}).get("spr_copies"))
    return host_rows


# How often every unit is checked again because a unit's correction changed a header. Two units that
# define one function differently would each change it back for ever.
HEADER_ROUNDS = 4


def settle_units(ex: ProcessPoolExecutor, state: dict, units: list[str]) -> dict[str, list[str]]:
    """Corrects the C of the units that Clang refuses, until it takes them all: unit -> the changes."""
    fixes: dict[str, list[str]] = {}
    for _ in range(HEADER_ROUNDS):
        changed = False
        # One after the other, in the units' order: a correction can change a header the next unit
        # reads, and the result must not depend on which came first.
        for rel in [rel for part in ex.map(_refused, trees.batches(state["root"], units)) for rel in part]:
            made = clangast.settle_unit(state["clang"], state["root"], rel, state["flags"])
            if made:
                fixes[rel] = fixes.get(rel, []) + made
                changed = changed or any(clangast.changes_header(fix) for fix in made)
        if not changed:
            break
    return fixes


def read_units(state: dict, units: list[str], jobs: int) -> list[bytes]:
    """Every unit's definitions (in worker processes), each as _index_one_pickled gives them. The
    trees stay in the output folder for the lowering (trees.py)."""
    trees.new_folder(state["out"])
    command = trees.frontend_command(state["clang"], state["root"], state["flags"], units[0]) if units else None
    state = {**state, "command": command}
    _init(state)
    fixes: dict[str, list[str]] = {}
    answers: dict[str, bytes] = {}
    with ProcessPoolExecutor(jobs, initializer=_init, initargs=(state,)) as ex:
        if command is not None:
            fixes = settle_units(ex, state, units)
            for part in ex.map(_index_batch, trees.batches(state["root"], units)):
                answers.update(part)
        alone = [rel for rel in units if rel not in answers]
        answers.update(zip(alone, ex.map(_index_one_pickled, alone)))
    # A unit read while another rewrote a header they share can fail to read, and its definitions
    # would be missing from the program (the prototypes then said what a caller's declaration
    # said, and the unit's own definition, read again by the lowering, contradicted them). The
    # headers are settled now: such a unit is read once more, alone.
    for rel in alone:
        if pickle.loads(answers[rel])[1] is None:
            answers[rel] = _index_one_pickled(rel)
    for rel, made in fixes.items():
        _, part, problems, last = pickle.loads(answers[rel])
        if part is not None:
            note_aliases(part, rel, made)
            answers[rel] = pickle.dumps((rel, part, problems, made + last), protocol=4)
    return [answers[rel] for rel in units]


def merge_units(program: Program, indexed: list[bytes], fixes: dict[str, list[str]] | None = None) -> list[str]:
    """The units' definitions (read_units) merged into the program; the problems found. FIXES: takes
    the changes made to each unit's C."""
    problems: list[str] = []
    for blob in indexed:
        rel, part, probs, made = pickle.loads(blob)
        if fixes is not None and made:
            fixes[rel] = made
        problems += [f"{rel}: {p}" for p in probs]
        if part is not None:
            problems += merge(program, part)
    return problems


def prep_state(root: Path) -> dict[str, tuple[int, int]]:
    """Each file of the prepared copy, by its size and time: whether the copy is still as the units
    were read from it (main's FIRST)."""
    return {str(p): (st.st_size, st.st_mtime_ns) for p in sorted(root.rglob("*")) if p.is_file()
            for st in [p.stat()]}


MAP_COPY = "<copy>"  # the unit of a map's copy that runs another function's C (Program.copy_of)


def by_kind(sig: Signature, typedefs: dict) -> tuple[int, int]:
    """How many of SIG's parameters go in a float register, and how many in a general one."""
    floats = sum(1 for t in sig.params if canon(t, typedefs) == "float")
    return floats, len(sig.params) - floats


def settle_map_copies(program: Program, cfg: dict) -> None:
    """The maps' copies that run the C of the function they were split from (Program.copy_of): each a function of its
    own, with the prototype the port's C has it by ("copy_signatures") or that function's. One whose function has no
    C, or whose prototype gives its C fewer arguments than it reads, is left to its instructions."""
    prototypes = (cfg.get("asm") or {}).get("copy_signatures", {})
    for name, parent in list(program.copy_of.items()):
        f = program.functions.get(parent)
        sig = Signature.of(ctype.parse(prototypes[name])) if name in prototypes else f.sig if f else None
        if (f is None or f.unit is None or f.static or f.sig.variadic or sig.variadic
                or any(a < b for a, b in zip(by_kind(sig, program.typedefs), by_kind(f.sig, program.typedefs)))):
            del program.copy_of[name]
        else:
            program.functions[name] = Function(name, sig, MAP_COPY)


def give_copies_their_results(program: Program, prototypes: dict) -> None:
    """A copy the port has no prototype for ("copy_signatures") returns what its function does, once inherit_results
    has settled that: the maps' team names, whose C returns nothing and ends in the call that finds the name."""
    for name, parent in program.copy_of.items():
        if name not in prototypes and name in program.functions:
            program.functions[name].sig = program.functions[parent].sig


def settle_signatures(program: Program, cfg: dict, source: Path, host_sigs: dict[str, str]) -> list[str]:
    """What the program knows beyond its units' definitions: functions whose C is left to the
    assembly, the catalogues, the roots, the port's own signatures, the widened parameters and
    results. The problems found."""
    # C a game translates from the function's instructions instead (hostgen.json "from_assembly"):
    # matching C whose declaration leaves out what its callers pass in registers it forwards (a
    # wrapper that hands its second and third arguments on without naming them). Its definition
    # is left out and the function is a stub, which the assembly stage then writes, reading those
    # registers as parameters.
    # The levels this program loads ("asm" "retail" "levels", the multiplayer's maps): a "levels"
    # row of a function with no place among them patches nothing it runs (asmc.patched_rows).
    levels = ((cfg.get("asm") or {}).get("retail") or {}).get("levels")
    program.retail_patch_levels = {int(n) for n in levels} if levels is not None else None
    program.from_assembly = (set(cfg.get("from_assembly", [])) | asmc.patched_functions(program)) - program.literals_apart
    program.from_assembly.update(getattr(program, "map_wrappers", ()))
    program.from_assembly.update(getattr(program, "wide_functions", ()))
    # VU0 inline assembly in the C (vu0asm.py) flushes as the assembly's translation does.
    program.vu_flush = bool((cfg.get("asm") or {}).get("vu_flush"))
    program.c_left_out = set()
    for sym in sorted(program.from_assembly):
        f = program.functions.get(sym)
        if f is not None and f.unit is not None and not f.static:
            program.functions[sym] = Function(sym, f.sig, None, asm=True, declared=f.declared)
            program.c_left_out.add(sym)
    # A "ps2_float" name with no C hostgen translates (none, or the port's host C) changes nothing.
    problems = [f"ps2_float: {sym} has no C here to translate" for sym in sorted(program.ps2_float)
                if (getattr(program.functions.get(sym), "unit", None) is None
                    and not getattr(program.functions.get(sym), "asm", False)) or sym in program.host]
    for table in cfg.get("catalogues", []):
        read_catalogue(source / table, program)
    # A verified indirect entry can be absent even from the catalogue.
    # Keeping roots as declarations lets retail-backed translation find it.
    for sym in cfg.get("roots", []):
        f = program.functions.setdefault(sym, Function(
            sym, Signature(ctype.Base("int"), (), False, False), asm=True))
        # Another program's C may declare it (a level that calls it): still no C of its own.
        if f.unit is None and not f.asm and sym not in program.host:
            program.functions[sym] = Function(sym, f.sig, None, asm=True, declared=f.declared)
    # The levels' copies of another program's functions (place_kinds_as_levels) have no C or
    # assembly file of their own: they are functions of the levels all the same, translated from
    # the levels' instructions.
    for sym in program.kind_renames.values():
        program.functions.setdefault(sym, Function(
            sym, Signature(ctype.Base("int"), (), False, False), asm=True))
    # hostgen.json "places_are_functions": every function the level catalogue places is one of the
    # program's, translated from the levels' code where no unit defines it (a unit left out with
    # "skip", rac3-pal's L01_0045A6F0.c, which Clang cannot read: Veldin called its functions'
    # places and found none).
    # So is one the C only declares, to hand its address on: no instruction calls it, so its place
    # alone says it has code (NTSC-U's func_L19_003339D0, which level 19's C gives to the loop over
    # the objects, did nothing). A front-end function's plain name is the level's copy, declared above.
    if cfg.get("places_are_functions"):
        for sym in program.places:
            f = program.functions.setdefault(sym, Function(
                sym, Signature(ctype.Base("int"), (), False, False), asm=True))
            if f.unit is None and sym not in program.kind_renames:
                f.asm = True
    settle_map_copies(program, cfg)
    # A wrapped function no unit defines and no catalogue places (a second executable's, whose
    # functions its retail program alone gives): declared with its verified signature, so that the
    # port's C that wraps it compiles against one prototype whether the build reads the disc or not.
    for sym in sorted(program.wrap):
        text = (cfg.get("asm") or {}).get("signatures", {}).get(sym) or (
            (cfg.get("asm") or {}).get("copy_signatures", {}).get(sym))
        if sym not in program.functions and text:
            program.functions[sym] = Function(sym, Signature.of(ctype.parse(text)), None, asm=True)
    for sym, text in host_sigs.items():
        if text:
            # The port's own version decides the signature its callers are matched to.
            sig = Signature.of(ctype.parse(text))
            f = program.functions.get(sym)
            program.functions[sym] = Function(sym, sig, None, asm=f.asm if f else False)
    # A definition that calls another unit's function with no shared prototype (a record by value) is
    # left to its assembly (program.py callers_of_unprototyped): its unit could not declare the callee.
    program.unprototyped_callers = callers_of_unprototyped(
        program, bool((cfg.get("asm") or {}).get("wide_register_calls")))
    # A definition that uses a derived name with no address (a ref_ name a stale table does not value) is left to
    # its assembly too (program.py users_of_unresolved_derived): its call would reach a stub that does nothing.
    program.unresolved_derived = users_of_unresolved_derived(program)
    # hostgen.json "vu0_assembly_from_retail": a definition whose inline assembly runs VU0 instructions the lowering
    # would skip (explicit $vf registers) is left to its assembly as well (program.py users_of_vu0_assembly).
    program.vu0_assembly_moved = users_of_vu0_assembly(program) if cfg.get("vu0_assembly_from_retail") else {}
    # A parameter the C only passes on to 64-bit parameters is 64-bit itself (program.py widen_forwarded): the EE's
    # register carries all its bits through (FontPrintCenter's colour to FontPrint's u64).
    # A definition that names fewer parameters than its callers pass, which it hands on in their registers (program.py
    # params_from_declarations): the callers' extra parameters are its own too.
    if cfg.get("params_from_declarations"):
        # hostgen.json "extra_params": {function: [type, ...]}, the parameters its callers pass in registers it
        # hands on, where no declaration says so (the retail assembly shows them).
        program.extra_params = {k: v for k, v in cfg.get("extra_params", {}).items() if not k.startswith("#")}
        wanted = cfg["params_from_declarations"]
        program.params_only = set(wanted) if isinstance(wanted, list) else None
        program.params_added = params_from_declarations(program)
    program.widened = widen_forwarded(program)
    program.index_places()
    # A 32-bit result that is a "returns_64" function's result, returned as it is, is 64-bit itself (program.py
    # widen_returns): the EE's result register carries all its bits through (Pause_GetFadeColor's FastTweenColor).
    program.results_widened = widen_returns(program)
    problems += [f"spilled_locals: {sym} is not a function of the program"
                 for sym in sorted(program.spilled_locals) if sym not in program.functions]
    return problems


def port_host_text(args: argparse.Namespace, cfg: dict) -> str:
    """The port's own C for the game (its host/, and its game's shared one, rac1's ../rac1/host):
    what it calls keeps the signature it calls it by."""
    # hostgen.json "host_dir": where the program's host C is, if not its host/ (a second executable
    # of one disc built into the first's program: the first's).
    own_dir = args.game.parent / cfg.get("host_dir", "host")
    # hostgen.json "host_shared" (cmake/Games.cmake), else the game's folder (rac1's ../rac1/host).
    shared_dirs = [args.game.parent / d for d in cfg.get("host_shared", [])] or [
        args.game.parent.parent / str(cfg.get("game", "")) / "host"]
    own = "".join(p.read_text(errors="replace") for p in sorted(own_dir.glob("*.c"))) if own_dir.is_dir() else ""
    shared = "".join(p.read_text(errors="replace") for d in shared_dirs if d.is_dir() for p in sorted(d.glob("*.c")))
    # The shared C is written with the primary release's names; a release's table
    # (host/<game>_names.tsv) renames them, as its build does (release_host.py). The release's own
    # host C is in its names already. (A second executable of a release, rac3-ntsc's mp/, has no
    # release view of its own but reads the shared C through the release's table all the same.)
    from translator.match import release_host
    names = own_dir / f"{cfg.get('game', '')}_names.tsv"
    if names.is_file():
        shared = release_host.rename(shared, release_host.read_names(names))
    return own + shared


def patched_places(program: Program, found, name: str, rows: list, sizes: dict) -> list[tuple]:
    """A patched function's places: program, function, home, address, its words before and after."""
    out = []
    known = getattr(program, "retail_patch_places", None) or program.places
    homes = getattr(program, "retail_patch_programs", {})
    for prog, fn in sorted({(r[0], r[1]) for r in rows}):
        address = int(fn.split("_")[-1], 16)
        size = program.sizes.get(fn) or program.sizes.get(name) or sizes.get((prog, address)) or 0
        edits = {r[2]: r[3] for r in rows if (r[0], r[1]) == (prog, fn)}
        for home, at in ([(h, a) for h, a in known.get(fn, []) if h in found.levels] if prog == "levels"
                         else [(homes[prog], address)]):
            after = [found.word(home, at + 4 * k) for k in range(size // 4)]
            if None not in after:
                out.append((prog, fn, home, at, [edits.get(4 * k, w) for k, w in enumerate(after)], after))
    return out


def write_patched_c(path: Path, program: Program, found, reports: list[UnitReport],
                    sizes: dict[tuple[str, int], int], left_out: dict[str, str] | None = None, old: Path | None = None,
                    uses_out: Path | None = None) -> None:
    """--patched-c-out: the functions whose retail_patches words patched_c.py can write into their C,
    and why the others cannot, to stderr. SIZES: the programs' functions' sizes by (program,
    address) (retail_patches "sizes"), for those the catalogue has none of. LEFT_OUT (retail_patches
    "c_left_out"): functions kept to their patched code, each with the reason. OLD: the table as it is.
    USES_OUT (--patched-c-uses): a pickle of each function's literals and places, for literal_proof.py."""
    left_out = left_out or {}
    uses = {name: u for r in reports for name, u in getattr(r, "patched_c_uses", {}).items()}
    rows = asmc.patched_rows(program)
    known = getattr(program, "retail_patch_places", None) or program.places
    homes = getattr(program, "retail_patch_programs", {})
    table, why = {}, Counter()
    # Rows that name their literals (literal_proof.py) stay while the function's literals are the same.
    proved = {n: row for n, row in (patched_c.read(old) if old else {}).items() if row[1].get("n")}
    kept: dict[str, dict] = {}
    for name in sorted(program.patched_c_probe):
        if uses_out is not None and name in uses:
            kept[name] = {"fp": uses[name][0], "lits": uses[name][1],
                          "places": patched_places(program, found, name, rows[name], sizes)}
        if name in proved and name in uses and uses[name][0] == proved[name][0]:
            table[name] = proved[name]
            continue
        if name in left_out:
            why["left to its code by hand (retail_patches c_left_out)"] += 1
            continue
        if name not in uses:
            why["its C was not read"] += 1
            continue
        fp, lits = uses[name]
        change, reason = None, ""
        for prog, fn in sorted({(r[0], r[1]) for r in rows[name]}):
            size = (program.sizes.get(fn) or program.sizes.get(name)
                    or (sizes.get((prog, int(fn.split("_")[1], 16))) if prog != "levels" else None))
            places = ([(h, a) for h, a in known.get(fn, []) if h in found.levels] if prog == "levels"
                      else [(homes[prog], int(fn.split("_")[1], 16))])
            if not size or not places:
                reason = "no size or place"
                break
            edits = {off: (old, new) for p, f, off, old, new in rows[name] if (p, f) == (prog, fn)}
            for home, address in places:
                after = [found.word(home, address + 4 * k) for k in range(size // 4)]
                if None in after:
                    reason = "code not on the disc"
                    break
                if any(k // 4 >= len(after) or after[k // 4] != new for k, (old, new) in edits.items()):
                    reason = "the disc's code is not the table's"
                    break
                before = [edits[4 * k][0] if 4 * k in edits else w for k, w in enumerate(after)]
                one, reason = patched_c.decide(lits, before, after)
                if one is None:
                    break
                if change is not None and one != change:
                    one, reason = None, "its places change other numbers"
                    break
                change = one
            if reason:
                break
        if reason or change is None:
            why[(reason or "no place").split(":")[0].split(" (")[0]] += 1
            continue
        table[name] = (fp, change)
    patched_c.write(path, table)
    if uses_out is not None:
        uses_out.write_bytes(pickle.dumps(kept))
    print(f"hostgen: patched_c: {len(table)} of {len(program.patched_c_probe)} patched functions with C "
          f"keep it ({path})", file=sys.stderr)
    for reason, n in why.most_common(30):
        print(f"hostgen: patched_c:   {n:5} not: {reason}", file=sys.stderr)


def translate_from_assembly(program: Program, args: argparse.Namespace, cfg: dict, source: Path) -> tuple[dict, dict, list[str]]:
    """Functions with no C whose assembly the game's setup wrote (hostgen.json "asm"): C from
    their instructions, so the port runs them instead of stubs (asmc.py). Before the units, so
    calls to them are matched to the signatures they are written with. Returns the stage's
    report, its results and the functions whose results were inherited from tail calls."""
    host_text = port_host_text(args, cfg)
    # The results C wrappers pass on from their tail calls, before the assembly stage: a translated
    # caller reads such a wrapper's result in $v0 as the EE's did (Going Commando's menu read its
    # selection through a `void` wrapper and lost it). Only callees with C count, a function whose C
    # is left out for its assembly among them, so the assembly stage changes nothing of this.
    inherited_early = inherit_results(program)
    asm_stage, asm_results = asmc.run(program, cfg, source, host_text, args.jobs)
    if args.asm_console:
        names = None
        if args.asm_console_names:
            names = [l.split()[0] for l in args.asm_console_names.read_text().splitlines()
                     if l.strip() and not l.startswith("#")]
        for name, why in sorted(asmc.write_console(asm_stage, args.asm_console.resolve(), names).items()):
            print(f"hostgen: {name}: no console form: {why}", file=sys.stderr)
    inherited = inherited_early + asm_stage.inherited + inherit_results(program)
    uninherited = set(uninherit_void_results(program))
    inherited = [name for name in inherited if name not in uninherited]
    give_copies_their_results(program, (cfg.get("asm") or {}).get("copy_signatures", {}))
    return asm_stage, asm_results, inherited


def write_outputs(out: Path, args: argparse.Namespace, cfg: dict, program: Program, units: list[str],
                  reports: list[UnitReport], problems: list[str], host_rows: dict, used: set[str],
                  overridden: set[str], inherited: list[str], asm_stage: dict, asm_results: dict) -> dict | None:
    """Every file after the units': the program's files, the libraries, the hooks, the assembly's,
    units.txt and the report. Returns the report's summary, or None when a hook point has no
    signature a hook can take or a library row names no function (said)."""
    extra = write_program_files(program, out, cfg.get("title", cfg.get("name", args.game.parent.name)))
    # Places of functions with C that a call through their address does not reach (should be none).
    extra["places_without_function"] = program.places_without_function()
    extra["roots"] = cfg.get("roots", [])
    extra["candidates_used"] = sorted(used)
    extra["overrides_used"] = sorted(overridden)
    extra["results_inherited"] = sorted(inherited)
    if getattr(program, "resident_predicates", None):
        extra["resident_predicates"] = program.resident_predicates
    extra["params_widened"] = sorted(getattr(program, "widened", []))
    extra["params_from_declarations"] = sorted(getattr(program, "params_added", []))
    extra["results_widened"] = sorted(getattr(program, "results_widened", []))
    extra["unprototyped_callers"] = sorted(getattr(program, "unprototyped_callers", []))
    extra["unresolved_derived"] = dict(sorted(getattr(program, "unresolved_derived", {}).items()))
    extra["vu0_assembly_from_retail"] = dict(sorted(getattr(program, "vu0_assembly_moved", {}).items()))
    extra["bound_libraries"] = write_libraries(program, out, host_rows, library_api(args.game.parent, cfg))
    extra["rows_without_function"] = rows_without_function(program, host_rows)
    for sym in extra["rows_without_function"]:
        print(f"hostgen: error: libraries.tsv binds {sym}, which is no function of this program", file=sys.stderr)
    if extra["rows_without_function"]:
        return None
    write_game_info(program, out, cfg)
    extra["hooks"] = sorted(program.hook.values())
    extra["hooks_skipped"] = write_hooks(program, out, cfg.get("title", cfg.get("name", args.game.parent.name)))
    for sym in extra["hooks_skipped"]:
        print(f"hostgen: error: hook point {sym} has no signature a hook can take "
              "(no prototype, a record by value, a double or varargs)", file=sys.stderr)
    if extra["hooks_skipped"]:
        return None
    extra["index_problems"] = problems
    # An override that is not used leaves the port running C its table says it replaces: said.
    for p in problems:
        if p.startswith("overrides:"):
            print(f"hostgen: warning: {p}", file=sys.stderr)
    asm_files = asmc.write_files(out, cfg, asm_results, cfg.get("title", cfg.get("name", "")), asm_stage)
    extra["asm"] = asm_stage
    if (cfg.get("asm") or {}).get("signature_check") and (cfg.get("asm") or {}).get("variant_callees"):
        # The calls folded functions' copies make to different functions (variant_check.py).
        extra["variant_signature_drops"] = variant_check.findings(
            program, variant_check.read(args.game.parent / cfg["asm"]["variant_callees"]))
    extra["assembly_allow"] = read_assembly_allow(args.game.parent, cfg)
    if cfg.get("data_allow"):
        extra["data_allow"] = read_reason_table(args.game.parent, cfg["data_allow"])
        extra["wrapped"] = sorted(program.wrap)
        if cfg.get("data_refs"):
            # The places the disc's data holds (data_refs.py): what the port has at each now.
            extra["data_places"] = {f"{'boot' if ov < 0 else f'{ov:02d}'}:{a:08X}": program.function_at(ov, a)
                                    for ov, a in data_refs.read(args.game.parent / cfg["data_refs"])}
    if cfg.get("stub_allow"):
        extra["stub_allow"] = read_reason_table(args.game.parent, cfg["stub_allow"])
        extra["stub_callers_left_out"] = cfg.get("stub_callers_left_out", {})
    never_run = (cfg.get("asm") or {}).get("never_run")
    if never_run:
        extra["never_run"] = never_run
        extra["never_run_left_out"] = cfg.get("stub_callers_left_out", {})
    if cfg.get("result_allow"):
        extra["result_allow"] = read_result_allow(args.game.parent, cfg)
        # A stub nothing runs has no signature its code backs, and what calls it does not run.
        extra["result_unjudged"] = sorted(never_run or {})
        if asm_stage is not None and asm_stage.translator is None and not asm_stage.from_interface:
            # Nothing read from the disc (OPENRAC_HOSTGEN_NO_DISC, CI): whether a callee whose
            # result no code backs sets the register its callers read cannot be judged.
            verified = set((cfg.get("asm") or {}).get("signatures", {})) | set(
                (cfg.get("asm") or {}).get("copy_signatures", {}))
            extra["result_unjudged"] = sorted({*unbacked_results(program, verified), *(never_run or {})})
    (out / "units.txt").write_text("".join(generated_name(u) + "\n" for u in units)
                                   + "".join(f + "\n" for f in asm_files))
    return write_report(out, reports, program, extra, cfg.get("title", cfg.get("name", "")))


def read_assembly_allow(config_dir: Path, cfg: dict) -> dict[str, str]:
    """hostgen.json "assembly_allow": a table of name<TAB>reason, the functions the program may leave to
    their assembly although translated code reaches them (assembly_guard)."""
    table = cfg.get("assembly_allow")
    if not table:
        return {}
    out = {}
    for line in (config_dir / table).read_text().splitlines():
        if line.strip() and not line.startswith("#"):
            name, _, reason = line.partition("\t")
            if not reason.strip():
                raise SystemExit(f"hostgen: {table}: {name.strip()} has no reason")
            out[name.strip()] = reason.strip()
    return out


def assembly_guard(summary: dict, allow: dict[str, str], judged: set[str] = frozenset(),
                   callers_left_out: dict[str, str] | None = None, unit_of: dict[str, str] | None = None) -> dict:
    """The functions the port runs as their retail assembly, or as a stub in its place, although
    translated code reaches them: a call, or its address taken (in code or as a literal). Without the
    disc such a function is a stub that returns 0, and the game goes wrong quietly (Going Commando's
    72 routines in a release build without the disc's part); with it, it runs the assembly's
    translation, which nothing but play checks. Each needs C of the port's own (hand/hand.tsv, a host
    row) or a row of "assembly_allow" saying why not. main() fails the run on any other; the report
    keeps them all ("assembly_reached": name -> the functions that reach it). A game opts in by having
    the table (rac1, rac2: their release builds run without the disc's assembly).

    "judged" has the functions another table answers for (hostgen.json "stub_allow", "asm" "never_run"), and
    "callers_left_out" and "unit_of" are stub_guard's: calls from code this program never runs do not count."""
    asm = {n for n, p in summary["without_c_places"].items() if p.get("kind") == "asm" and "other_spelling" not in p}
    asm |= set(summary.get("from_assembly", {}))
    patterns = [re.compile(p) for p in (callers_left_out or {})]
    unit_of = unit_of or {}
    # A call by another spelling of the function (a derived r1_ name for the same place) is a call of it.
    # So is a name at the same place (r1_func_0012A418, the address the decompilation's derived names
    # give func_0012E238).
    spelling = {n: p["other_spelling"] for n, p in summary["without_c_places"].items() if "other_spelling" in p}
    at = {tuple(pl): n for n in asm for pl in summary["without_c_places"].get(n, {}).get("places", [])}
    for n, p in summary["without_c_places"].items():
        if n not in asm and n not in spelling:
            for pl in p.get("places", []):
                if tuple(pl) in at:
                    spelling[n] = at[tuple(pl)]
    reached: dict[str, set[str]] = {}
    for caller, callees in summary["call_graph"].items():
        if any(p.search(w) for p in patterns for w in (unit_of.get(caller, ""), caller)):
            continue
        for c in callees:
            c = spelling.get(c, c)
            if c in asm and c != caller:
                reached.setdefault(c, set()).add(caller)
    # A function translated from assembly is its assembly, reached or not: the disc's part, in the
    # report. Only a reached one fails, as without the disc: rac1's disc build translates 260 that
    # no translated code reaches, which a build without it never sees.
    for name in summary.get("from_assembly", {}):
        reached.setdefault(name, set())
    # A row stands for its code place: two names of one place (a release's catalogue name and a
    # reference into it) are one function, whichever of them the calls use in a build.
    def places(n: str) -> set:
        return {same_place(n)} | {tuple(pl) for pl in summary["without_c_places"].get(n, {}).get("places", [])}
    allowed = set().union(*(places(n) for n in allow))
    reached_at = set().union(*(places(n) for n in reached))
    # A row goes once its function has C. One still without it stays, reached or not here: a build
    # without the disc has no assembly to translate, so a call from the release's own assembly, or
    # to a stub of no C, does not show.
    without_c = set().union(*(places(n) for n in summary["without_c_places"]))
    return {"assembly_reached": {n: sorted(v) for n, v in sorted(reached.items())},
            "assembly_unallowed": sorted(n for n, by in reached.items()
                                         if by and n not in judged and not places(n) & allowed),
            "assembly_allow_unused": sorted(n for n in allow if not places(n) & (reached_at | without_c))}


def uncalled_statics(reports: list[UnitReport]) -> set[str]:
    """The functions hostgen could not translate that nothing calls, though another file's function
    of the same name is called: a static's file whose own function a release leaves out ("gone"),
    beside the release's file, which has the same static. NTSC-U's func_L08_0039CDC8 calls its own
    scale_0039E8C8, not the one in PAL's file, whose datum NTSC-U has elsewhere."""
    translated = {f.name for r in reports for f in r.functions if f.status == "translated"}
    dead: set[str] = set()
    called: set[str] = set()

    for r in reports:
        calls = {c for f in r.functions if f.status == "translated" for c in f.calls}

        for f in r.functions:
            if f.status == "stub":
                (dead if f.name in translated and f.name not in calls else called).add(f.name)

    return dead - called


GAME_TABLE = "a table of the game, by its address"


def stub_guard(summary: dict, allow: dict[str, str], callers_left_out: dict[str, str] | None = None,
               unit_of: dict[str, str] | None = None, uncalled: set[str] | None = None) -> dict:
    """The stubs that code the port runs calls, for a game whose port translates the disc's assembly
    (rac3). assembly_guard is for a build without it, where every function with no C is a stub. With
    it, the stubs left are what hostgen cannot translate (assembly_unsupported: system calls, COP0,
    VU0 microprograms, a register no caller passes), C it could not translate (stubbed) and the
    names no code is at (without_c_or_assembly), and each returns 0 having done nothing: two of rac3's levels called
    their particle spawner by names like that, and nothing said so.
    Each stub a translated function calls needs C (a host row) or a row of "stub_allow" saying why it
    may stay. main() fails the run on any other, and on a row for a function that is no longer a stub
    such code calls. Only calls count, as in call_graph: an address taken in data is data_guard's.
    C that could not be translated counts without a call too, as reached from GAME_TABLE: an object's
    update is reached only by its address, and two of NTSC-U's did nothing with no word said.

    "stub_callers_left_out" maps a pattern to its reason: a caller whose C file (unit_of) or own name
    matches one is code this program never runs (rac3's multiplayer levels, which the other
    executable runs), so its calls do not count: the report lists them apart, in
    stub_reached_left_out. "uncalled" is uncalled_statics's: no caller reaches those."""
    stubs = (set(summary.get("assembly_unsupported", {})) | (set(summary.get("stubbed", {})) - (uncalled or set()))
             | set(summary.get("without_c_or_assembly", [])))
    patterns = [re.compile(p) for p in (callers_left_out or {})]
    unit_of = unit_of or {}
    reached: dict[str, set[str]] = {}
    left_out: dict[str, set[str]] = {}
    for caller, callees in summary["call_graph"].items():
        where = (unit_of.get(caller, ""), caller)
        into = left_out if any(p.search(w) for p in patterns for w in where) else reached
        for c in callees:
            if c in stubs and c != caller:
                into.setdefault(c, set()).add(caller)
    for name in set(summary.get("stubbed", {})) - (uncalled or set()) - set(reached):
        if not any(p.search(w) for p in patterns for w in (unit_of.get(name, ""), name)):
            reached[name] = {GAME_TABLE}
    return {"stub_reached": {n: sorted(v) for n, v in sorted(reached.items())},
            "stub_reached_left_out": {n: sorted(v) for n, v in sorted(left_out.items())},
            "stub_unallowed": sorted(n for n in reached if n not in allow),
            "stub_allow_unused": sorted(n for n in allow if n not in reached)}


def never_run_guard(summary: dict, table: dict[str, dict], callers_left_out: dict[str, str],
                    unit_of: dict[str, str]) -> list[str]:
    """hostgen.json "asm" "never_run" (never_run.py): the calls of a function the table says nothing runs, from C
    that is not among the callers the table names, which do not run either. "stub_callers_left_out" are code this
    program never runs, and so is what the table names itself."""
    patterns = [re.compile(p) for p in callers_left_out]
    return [f"{caller} calls {callee}" for caller, callees in sorted(summary["call_graph"].items())
            if caller not in table and not any(p.search(w) for p in patterns for w in (unit_of.get(caller, ""), caller))
            for callee in callees if callee in table and caller not in table[callee]["callers"]]


def read_reason_table(config_dir: Path, table: str) -> dict[str, str]:
    """A table of name<TAB>reason (hostgen.json "data_allow"); every row needs its reason."""
    out = {}
    for line in (config_dir / table).read_text().splitlines():
        if line.strip() and not line.startswith("#"):
            name, _, reason = line.partition("\t")
            if not reason.strip():
                raise SystemExit(f"hostgen: {table}: {name.strip()} has no reason")
            out[name.strip()] = reason.strip()
    return out


def data_guard(summary: dict, allow: dict[str, str], wrapped: list[str],
               data_places: dict[str, str | None] | None = None) -> dict:
    """Functions with no C that the game reaches without a call in C, so no call check sees them:
    a global's initializer names them (a menu page's callbacks: rac1 NTSC's quit-game page ran
    a stub), a libraries.tsv wrap row's host C calls them as <name>__game (rac1 NTSC's ship
    computer list), or the disc's data holds their address (hostgen.json "data_refs", a table
    data_refs.py writes from the disc: place -> the function the port has there now, None for
    none). Without the disc each is a stub that does nothing. Each needs C (hand C, a host row)
    or a row of hostgen.json "data_allow" with the reason (by name, or by place for a place
    with no function); main() fails on any other."""
    # A function translated from the disc's assembly counts as one without C: a build without the
    # disc has it as a stub, and the finding must be the same with the disc and without it.
    places = summary["without_c_places"]

    def stub(name: str) -> str | None:
        p = places.get(name)
        if p is None:
            return None
        if "other_spelling" in p:
            return stub(p["other_spelling"]) if p["other_spelling"] != name else None
        return name

    found: dict[str, list[str]] = {}
    for name, where in summary.get("data_references", {}).items():
        s = stub(name)
        if s is not None:
            found.setdefault(s, []).extend(f"data: {w}" for w in where)
    for place, name in (data_places or {}).items():
        s = place if name is None else stub(name)
        if s is not None:
            found.setdefault(s, []).append(f"the disc's data holds {place}"
                                           + (", where the port has no function" if name is None else ""))
    for name in wrapped:
        s = stub(name)
        if s is not None:
            found.setdefault(s, []).append(f"libraries.tsv wrap row (host C calls {name}__game)")
    allowed = {same_place(n) for n in allow}
    return {"data_reached": {n: sorted(v) for n, v in sorted(found.items())},
            "data_unallowed": sorted(n for n in found if same_place(n) not in allowed),
            "data_allow_unused": sorted(n for n in allow if same_place(n) not in {same_place(f) for f in found})}


def extern_result_mismatch(fns) -> dict:
    """callee -> {"returns": its definition's kind, "read_as": {kind the call site reads: [callers]},
    "used_by": [callers whose read value is used]}, from the calls lowering recorded."""
    out: dict = {}
    for f in fns:
        for m in set(f.mismatches):
            hit = re.match(r"(\S+): .*reads a (\w+) result, returns (\w+)", m)
            if hit:
                e = out.setdefault(hit[1], {"returns": hit[3], "read_as": {}, "used_by": []})
                e["read_as"].setdefault(hit[2], []).append(f.name)
                if hit[1] in getattr(f, "zeroed_results", ()):
                    e["used_by"].append(f.name)
    for e in out.values():
        for v in e["read_as"].values():
            v.sort()
        e["used_by"].sort()
    return dict(sorted(out.items()))


# Two spellings of one place (a release view's FUN_<place> and func_<place>): one function to the
# allow tables, so a row survives the table's choice of spelling.
_SPELLING = re.compile(r"^(?:F[0-9a-f]+_)?FUN_")


def same_place(name: str) -> str:
    """NAME spelled with func_ (the spellings that name the same place)."""
    return _SPELLING.sub("func_", name)


def read_result_allow(config_dir: Path, cfg: dict) -> dict[tuple[str, str], str]:
    """hostgen.json "result_allow": a table of caller<TAB>callee<TAB>reason, the calls whose result
    the translation may take as 0 (result_guard)."""
    table = cfg["result_allow"]
    out = {}
    for line in (config_dir / table).read_text().splitlines():
        if line.strip() and not line.startswith("#"):
            caller, _, rest = line.partition("\t")
            callee, _, reason = rest.partition("\t")
            if not callee.strip() or not reason.strip():
                raise SystemExit(f"hostgen: {table}: {line.strip()}: a row is caller, callee and the reason")
            out[(caller.strip(), callee.strip())] = reason.strip()
    return out


def result_guard(summary: dict, allow: dict[tuple[str, str], str], unjudged: set[str] = frozenset()) -> dict:
    """The calls that read a result the callee does not hand back in that register: it returns
    nothing, or a float where the caller reads an integer (or the other way). On the console the
    caller read whatever the register held; the translation reads 0. Mostly that is the
    decompilation's own sloppiness about a value nobody uses, but a decompilation bump that changed
    a callee's C result type silenced Going Commando's 3D sounds this way (func_002E46C0 turned
    float, StartSoundEmitter reads its $v0). Each such call needs a row of "result_allow" with the
    reason the 0 is right, or the callee's real type (hand C, an "asm" "signatures" entry); main()
    fails the run on any other. A call to an `unjudged` callee (a stub of a build without the disc,
    whose signature no code backs) is neither a finding nor a row's use."""
    unjudged = {same_place(n) for n in unjudged}
    zeroed = {(caller, callee) for caller, callees in summary.get("results_zeroed", {}).items() for callee in callees
              if same_place(callee) not in unjudged}
    allowed = {(same_place(a), same_place(b)) for a, b in allow}
    seen = {(same_place(a), same_place(b)) for a, b in zeroed}
    return {"results_zeroed_unallowed": sorted(f"{a}\t{b}" for a, b in zeroed
                                               if (same_place(a), same_place(b)) not in allowed),
            "result_allow_unused": sorted(f"{a}\t{b}" for a, b in allow if (same_place(a), same_place(b)) not in seen
                                          and same_place(b) not in unjudged)}


def stop_for_unreadable_units(reports: list[UnitReport], allow_unreadable: bool) -> bool:
    """A unit Clang cannot read is left out whole: every function in it goes missing and the game
    fails somewhere else, much later. So it stops the build here, with Clang's own words. Returns
    whether it stops."""
    unreadable = [(r.unit, p) for r in reports for p in r.problems if p.startswith("Clang could not")]
    if unreadable and not allow_unreadable:
        for unit, problem in unreadable:
            print(f"hostgen: {unit}: {problem[:600]}", file=sys.stderr)
        print(f"hostgen: {len(unreadable)} source file(s) Clang cannot read; each would be left out of the game "
              "with all its functions. Fix the declarations named above (--allow-unreadable builds without them).",
              file=sys.stderr)
        return True
    return False


class SortedPickler(pickle._Pickler):
    """Writes sets sorted, so the same program gives the same bytes whatever the hash seed: an
    Android copy names its part's folder by them (tools/bundle_standalone.py part_tag). The C
    pickler writes a set in its own order and asks nothing first, hence the Python one."""

    dispatch = dict(pickle._Pickler.dispatch)

    def save_set(self, obj):
        try:
            items = sorted(obj)
        except TypeError:
            items = sorted(obj, key=repr)
        self.save_reduce(type(obj), (items,), obj=obj)

    dispatch[set] = save_set
    dispatch[frozenset] = save_set


def vu0_refusals(reports: list[UnitReport]) -> frozenset[str]:
    """The functions (static helpers included) whose VU0 inline assembly lower.py did not write as C:
    a statement vu0asm.py refused (a stub, or a barrier on named registers), or VU0 instructions
    it skipped."""
    return frozenset(f.name for r in reports for f in r.functions
                     if getattr(f, "asm_unsupported", None)
                     or any(_vu0_op(op) for op in f.asm_skipped))


# Instructions whose one job is a value the C after them uses: a helper of the decompilation's
# vu0.h or common.h written as one of these and skipped leaves that value unset.
VALUE_OPS = frozenset(("sq", "abs.s", "sqrt.s", "max.s", "min.s", "cvt.w.s", "cvt.s.w", "neg", "plzcw",
                       "pextlh", "psraw", "sub.s", "mula.s", "madd.s"))


def lost_values(reports: list[UnitReport]) -> dict[str, str]:
    """The functions (static helpers included) that skipped inline assembly whose result the game
    uses -> those instructions. Up Your Arsenal's multiplayer had no "headers" and so none of the
    port's helpers: its cleared vectors, square roots and absolute values were whatever the memory
    held, and a parked vehicle covered the picture."""
    lost = {f.name: ", ".join(op for op in f.asm_skipped if op in VALUE_OPS)
            for r in reports for f in r.functions}
    return {name: ops for name, ops in sorted(lost.items()) if ops}


def main(argv: list[str] | None = None, vu0_refused: frozenset[str] | None = None, first: dict | None = None) -> int:
    """VU0_REFUSED: hostgen.json "vu0_assembly_from_retail"'s second translation, the functions
    whose VU0 inline assembly the first did not write as C (vu0_refusals). FIRST: what the first
    translation read that does not depend on them (the fingerprint, the prepared copy, the units'
    definitions), which the second takes as it is while the prepared copy is unchanged. They were
    a minute of a translation of Up Your Arsenal's, which the second spent again."""
    global RELEASE
    args = parse_arguments(argv)
    cfg = load_config(args.game)
    apply_assembly_options(cfg, args)
    source = args.source.resolve()
    try:
        RELEASE = release.configured(source, args.game.resolve().parent, cfg)
    except FileNotFoundError as e:
        print(f"hostgen: error: {e}", file=sys.stderr)
        return 1
    out = args.out.resolve()
    try:
        derived_table = add_derived_names(cfg, args, source)
        add_modules(cfg, args, source)
    except (derived.Missing, module_view.ModuleError, FileNotFoundError) as e:
        print(f"hostgen: error: {e}", file=sys.stderr)
        return 1
    if args.list:
        print_outputs(source, cfg)
        return 0
    # The translation is skipped when what it reads is what it last wrote from.
    if first is not None:
        digest = first["digest"]
    else:
        digest = inputs_digest(source, args.game.resolve(), cfg, args.only + ["--allow-unreadable"] * args.allow_unreadable
                               + ["--ps2-floats"] * args.ps2_floats,
                               cache=out / "inputs.cache")
        if not args.asm_interface_out and not args.links_out and is_up_to_date(out, digest, source, cfg) and not (
                args.program_out and not args.program_out.is_file()):
            if not args.quiet:
                print(f"hostgen: {out} is up to date")
            return 0
        save_input_cache(out / "inputs.cache")
    stamp = out / "inputs.sha256"
    stamp.unlink(missing_ok=True)
    root = out / "prep"
    # The lock the units take to rewrite a prepared header (clangast.drop_superseded_declarations),
    # left behind by a translation that was stopped.
    shutil.rmtree(root / ".openrac-header.lock", ignore_errors=True)
    started = time.time()
    if first is not None and prep_state(root) != first["prep"]:
        first = None
    refused: int | tuple[frozenset[str], dict] = 1
    try:
        with decomp_view.address_view(source, cfg.get("game", "")) as view:
            refused = translate(args, cfg, view, view != source, out, digest, derived_table, started, vu0_refused, first)
    finally:
        if isinstance(refused, int):
            shutil.rmtree(out / trees.FOLDER, ignore_errors=True)
    if isinstance(refused, int):
        return refused
    return main(argv, *refused)


def translate(args: argparse.Namespace, cfg: dict, source: Path, address_view: bool, out: Path, digest: str,
              derived_table: Path | None, started: float, vu0_refused: frozenset[str] | None,
              first: dict | None) -> int | tuple[frozenset[str], dict]:
    """main's work once its inputs changed: SOURCE to C under OUT. The exit status, or main's
    VU0_REFUSED and FIRST for the second translation this one found it needs."""
    root, stamp = out / "prep", out / "inputs.sha256"
    if first is not None:
        used, overridden, units = first["used"], first["overridden"], first["units"]
    else:
        replacements = read_replacements(args, cfg, source)
        try:
            used, overridden = prepare_sources(args, cfg, source, root, replacements)
        except module_view.ModuleError as e:
            print(f"hostgen: error: {e}", file=sys.stderr)
            return 1
        frontbin_copy_units(cfg, root, first_sources(args, cfg, source, out))
        own_units(cfg, root)
        units = units_of(root, cfg)
        if args.only:
            units = [u for u in units if u in args.only]
    if cfg.get("module_view"):
        for key, added in cfg["module_view"].tables(out / "view").items():
            cfg[key] = cfg.get(key, []) + added
    program = new_program(cfg, source, address_view)
    # hostgen.json "headers": the port's own copies of headers of the decompilation, found first.
    headers = [(args.game.parent / cfg["headers"]).resolve()] if cfg.get("headers") else []
    flags = clangast.base_flags(headers + [Path(i) for i in cfg["includes"]] + [HERE / "include"], cfg["defines"])
    state = {"clang": clangast.clang_binary(), "root": root, "flags": flags, "out": out,
             "names": cfg["names"], "groups": cfg["groups"], "prefix": cfg.get("prefix", ""),
             "records_by_address": bool(cfg.get("records_by_address")),
             "records_in_registers": bool(cfg.get("records_in_registers")), "fixes": {}}

    if (cfg.get("asm") or {}).get("resident_predicates"):
        program.resident_excluded = set(used) | set(overridden)
    # The first translation writes every VU0 statement it can as C (vu0asm.py); those it cannot move
    # their functions to the assembly in a second one (users_of_vu0_assembly).
    program.vu0_refused = vu0_refused or frozenset()
    problems = list(first["override_problems"]) if first is not None else override_problems(root, replacements, overridden)
    keep = {"digest": digest, "used": set(used), "overridden": set(overridden), "units": list(units),
            "override_problems": list(problems)}
    try:
        host_rows = configure_program(program, args, cfg, source)
    except ValueError as e:
        print(f"hostgen: error: {e}", file=sys.stderr)
        return 1
    if first is not None:
        _init(state)
        indexed = first["indexed"]
    else:
        indexed = read_units(state, units, args.jobs)
    keep["indexed"] = indexed
    if cfg.get("vu0_assembly_from_retail") and vu0_refused is None:
        # The prepared copy as the units were read: a second translation takes their definitions
        # while it still is.
        keep["prep"] = prep_state(root)
    problems += merge_units(program, indexed, state["fixes"])
    # hostgen.json "place_levels": a unit of this executable's levels that defines another one's
    # function (other_levels_unit leaves out the units named after those levels).
    strays = sorted(f"{sym} ({f.unit})" for sym, f in program.functions.items()
                    if f.unit is not None and foreign_level(program, sym) is not None)
    for stray in strays:
        print(f"hostgen: error: {stray} is a function of a level this executable does not load "
              "(hostgen.json \"place_levels\"): its C is written with that executable's addresses",
              file=sys.stderr)
    if strays:
        return 1
    # What is another function in each module has no body to look for (lower.py calls it through its address).
    for sym in [s for s in program.functions if is_varying(s)]:
        del program.functions[sym]
    host_sigs = {sym: sig for sym, (_name, sig) in host_rows.items()}
    if cfg.get("params_from_declarations"):
        # What the port's own C calls keeps the signature it calls it by (params_from_declarations leaves it).
        program.host_called = set(re.findall(r"\b(?:func|FUN)_\w+", port_host_text(args, cfg)))
    problems += settle_signatures(program, cfg, source, host_sigs)
    for row in (unmatched := unmatched_rows(program, cfg, args.game.parent)):
        print(f"hostgen: error: {row} is no function of this program: the row does nothing. Correct the "
              "name or remove the row", file=sys.stderr)
    if unmatched:
        return 1
    warn_of_unresolved_derived(derived_table, source, cfg, args, program)
    if args.program_out:
        with open(args.program_out, "wb") as f:
            SortedPickler(f, protocol=4).dump({"format": asmext.FORMAT, "program": program,
                                               "host_text": port_host_text(args, cfg),
                                               "title": cfg.get("title", cfg.get("name", ""))})
    if args.links_out:
        return extract.write(program, cfg["asm"], source, args.links_out)
    if program.links is not None and (old := extract.out_of_date(
            program, cfg.get("asm") or {}, source, facts.file_of(args.game))):
        print(f"hostgen: error: the links file is not what the disc says. Write it again with the disc: "
              f"translate.py --links-out {facts.file_of(args.game)}\n  " + "\n  ".join(old), file=sys.stderr)
        return 1
    interface_path = (cfg.get("asm") or {}).get("interface_path")
    before = asmext.snapshot(program, cfg.get("asm")) if args.asm_interface_out or interface_path else None
    asm_stage, asm_results, inherited = translate_from_assembly(program, args, cfg, source)
    if args.asm_interface_out:
        if asm_stage is None or asm_stage.translator is None:
            print("hostgen: error: --asm-interface-out needs the disc (no code was read from it)",
                  file=sys.stderr)
            return 1
        data = asmext.interface(program, before)
        if args.asm_interface_base:
            if not program.address_view:
                print("hostgen: error: --asm-interface-base needs a source with an address view", file=sys.stderr)
                return 1
            try:
                data = asmext.with_type_names(asmext.read(args.asm_interface_base), data)
            except (OSError, ValueError) as e:
                print(f"hostgen: error: {e}", file=sys.stderr)
                return 1
        asmext.write(args.asm_interface_out, data)
    elif asm_stage is not None and asm_stage.from_interface and asmext.stale(
            asmext.read(Path(interface_path), named=program.address_view), before):
        # The disc's code was read for another program: its signatures may not be this one's.
        print(f"hostgen: error: {interface_path} was made from another program than this one (the "
              f"decompilation, the port's tables or hostgen.json's \"asm\" changed since): write it again "
              f"with the disc, "
              f"python3 port/trespasser/translate.py --game {args.game} --source <decompilation> --out <dir> "
              f"--retail-image <image> --asm-interface-out {interface_path}", file=sys.stderr)
        return 1
    if args.patched_c_out:
        # The functions with C the table's words change: their literals, read as the units are.
        program.patched_c_probe = set(asmc.patched_rows(program)) & program.c_left_out
    state["program"] = program
    with ProcessPoolExecutor(args.jobs, initializer=_init, initargs=(state,)) as ex:
        # The largest first, so that no worker is left alone with one at the end.
        largest = sorted(units, key=lambda rel: -(root / rel).stat().st_size)
        by_unit = dict(zip(largest, ex.map(_lower_one, largest)))
        reports = [by_unit[rel] for rel in units]
    if args.patched_c_out:
        if asm_stage is None or asm_stage.patched is None:
            print("hostgen: error: --patched-c-out needs the disc", file=sys.stderr)
            return 1
        sizes = {}
        table = (cfg.get("retail_patches") or {}).get("sizes")
        if table:
            # program, section, address, size (rac3-decomp's config/inventory.tsv); "sizes_programs":
            # the table's program names for the inventory's where they differ (the multiplayer
            # executable is the table's mp_boot, the inventory's mp_core).
            spelled = {v: k for k, v in (cfg.get("retail_patches") or {}).get("sizes_programs", {}).items()}
            sizes = {(spelled.get(row[0], row[0]), int(row[2], 16)): int(row[3])
                     for row in tables.read_tsv(source / table, strip=True) if len(row) >= 4}
        write_patched_c(args.patched_c_out, program, asm_stage.patched, reports, sizes,
                        (cfg.get("retail_patches") or {}).get("c_left_out", {}),
                        args.game.parent / cfg["retail_patches"]["c"] if cfg["retail_patches"].get("c") else None,
                        args.patched_c_uses)
    if cfg.get("vu0_assembly_from_retail") and vu0_refused is None:
        refused = vu0_refusals(reports)
        moves = vu0_moves(program, refused)
        if moves:
            # Their C would skip VU0 instructions: translated again with those functions left to their
            # assembly. Listed in hostgen.json "from_assembly", they cost no second translation.
            print(f"hostgen: {len(moves)} function(s) whose VU0 inline assembly is not C, translated again "
                  f"from their assembly: {', '.join(sorted(moves))}", file=sys.stderr)
            return refused, keep

    summary = write_outputs(out, args, cfg, program, units, reports, problems, host_rows, used, overridden,
                            inherited, asm_stage, asm_results)
    if summary is None:
        return 1
    without_c = shared_without_c(program, {f.name: f.reason for r in reports for f in r.functions if f.status == "stub"})
    for name in without_c:
        why = next((f.reason for r in reports for f in r.functions if f.name == name and f.status == "stub"), "no C")
        print(f"hostgen: error: {name} is in several modules and has no C that could be translated ({why}): list it in "
              "hostgen.json \"from_assembly\" (or its unit in \"skip\")", file=sys.stderr)
    if without_c:
        return 1
    strays = [(r.unit, p) for r in reports for p in r.problems if p.startswith(OTHER_LEVEL)]
    for unit, problem in strays:
        # A level's function or global of another executable, at that executable's address (#1408:
        # the multiplayer program wrote level 1's globals into its own data). The function's
        # instructions say where this program has it: list it in "from_assembly".
        print(f"hostgen: error: {unit}: {problem}; list its function in hostgen.json \"from_assembly\"",
              file=sys.stderr)
    if strays:
        return 1
    stale = [f for r in reports for f in r.functions if f.status == "stub" and f.reason.startswith(STALE_JUMP_TABLE)]
    for f in stale:
        # Its C would be left out for a table that is only out of date.
        print(f"hostgen: error: {f.reason}: the decompilation renamed its labels; write the table's again "
              "(port/trespasser/translator/disc/jumptables.py)", file=sys.stderr)
    if stale:
        return 1
    left = {name: why for r in reports for name, why in getattr(r, "wide_left", {}).items()}
    for name, why in sorted(left.items()):
        print(f"hostgen: error: {name}: the edits asm \"wide\" has for its instructions have no place in its C ({why}): "
              f"give it rows in {(cfg.get('asm') or {}).get('wide_c')} (wide_c.py)", file=sys.stderr)
    if left:
        return 1
    lost = lost_values(reports)
    for name, ops in lost.items():
        print(f"hostgen: error: {name} skips inline assembly whose result the game uses ({ops}): give the "
              "helper a C version in the port's own headers (hostgen.json \"headers\")", file=sys.stderr)
    if lost:
        return 1
    misses = [(r.unit, p) for r in reports for p in r.problems if p.startswith(LEVEL_SHORT_MISS)]
    if misses:
        # The decompilation's build reads such a name's value from the retail jal, so it still
        # matches; the port would call another function. The fix goes in the decompilation: the name
        # the level's own function has there (or the executable's name, which each level's copy takes).
        for unit, problem in misses:
            print(f"hostgen: error: {unit}: {problem}", file=sys.stderr)
        return 1
    if cfg.get("data_allow") and (summary["data_unallowed"] or summary["data_allow_unused"]):
        # data_guard: before the stamp, so the next build says it again.
        for name in summary["data_allow_unused"]:
            print(f"hostgen: error: {cfg['data_allow']} allows {name}, which now has C or is no longer "
                  "reached through data or a wrap row: remove the row", file=sys.stderr)
        for name in summary["data_unallowed"]:
            print(f"hostgen: error: {name} has no C, and the game reaches it without a call in C "
                  f"({'; '.join(summary['data_reached'][name][:3])}): it is a stub that does nothing. Give "
                  "it C (hand/hand.tsv, or a host row) or a row with the reason in hostgen.json \"data_allow\"",
                  file=sys.stderr)
        return 1
    if cfg.get("assembly_allow") and summary["assembly_allow_unused"]:
        # A row that allows nothing any more: the table stays true, so it goes with the change.
        for name in summary["assembly_allow_unused"]:
            print(f"hostgen: error: {cfg['assembly_allow']} allows {name}, which is no longer left to its "
                  "assembly where translated code reaches it: remove the row", file=sys.stderr)
        return 1
    if cfg.get("assembly_allow") and summary["assembly_unallowed"]:
        # assembly_guard: before the stamp, so the next build says it again.
        for name in summary["assembly_unallowed"]:
            by = summary["assembly_reached"][name]
            print(f"hostgen: error: {name} runs as its assembly ({'translated from it' if name in summary['from_assembly'] else 'a stub without the disc'}), "
                  f"and {', '.join(by[:3]) or 'the program'}{' and more' if len(by) > 3 else ''} reach it: give it C "
                  "(hand/hand.tsv, or a host row) or a row with the reason in hostgen.json \"assembly_allow\"",
                  file=sys.stderr)
        return 1
    if summary.get("never_run_called"):
        # never_run_guard: before the stamp, so the next build says it again.
        for what in summary["never_run_called"]:
            print(f"hostgen: error: {what}, which hostgen.json \"asm\" \"never_run\" leaves as a stub because nothing "
                  "ran it: write the table again with the disc (never_run.py)", file=sys.stderr)
        return 1
    if summary.get("stub_unallowed") or summary.get("stub_allow_unused"):
        # stub_guard: before the stamp, so the next build says it again.
        for name in summary["stub_allow_unused"]:
            print(f"hostgen: error: {cfg['stub_allow']} allows {name}, which is no longer a stub that "
                  "translated code calls: remove the row", file=sys.stderr)
        for name in summary["stub_unallowed"]:
            by = summary["stub_reached"][name]
            why = (summary["assembly_unsupported"].get(name) or summary.get("stubbed", {}).get(name)
                   or "no code at that name")
            print(f"hostgen: error: {name} is a stub that does nothing ({why}), reached from "
                  f"{', '.join(by[:3])}{' and more' if len(by) > 3 else ''}: give it C (a host row) "
                  f"or a row with the reason in {cfg['stub_allow']}", file=sys.stderr)
        return 1
    a_cfg = cfg.get("asm") or {}
    # The guard judges code translated from the disc: a build without it (OPENRAC_HOSTGEN_NO_DISC,
    # CI) translates none, its functions stubs with no derived signature, so its findings and its
    # allow list's use would be those of the stubs, not the game's.
    # Nor the run that writes the 60 Hz table again (--patched-c-out): it translates every patched
    # function from its code only to read that code, so a call between one of them and a function
    # with C disagrees there as it does in no build (rac3-pal's level 01 and 18 callers of
    # func_L01_003415F8 and func_L18_00351908, whose C returns nothing).
    if a_cfg.get("signature_check") and summary.get("functions_from_assembly") and not args.patched_c_out:
        # signature_guard: before the stamp, so the next build says it again.
        sig_allow = a_cfg.get("signature_allow", {})
        drops = summary.get("assembly_signature_drops", {})
        unallowed = {k: v for k, v in drops.items() if k not in sig_allow}
        # An entry is stale only when its function is translated from the disc here and agrees with
        # its signature. One that keeps its C in this run (tables/pal60_c.tsv) is translated in the
        # run that writes that table (--patched-c-out), which still needs the entry.
        unused = sorted(k for k in sig_allow if k not in drops
                        and getattr(program.functions.get(k), "unit", "<asm>") == "<asm>")
        for name in unused:
            print(f"hostgen: error: hostgen.json \"asm\" \"signature_allow\" allows {name}, whose code no longer "
                  "disagrees with its signature: remove the entry", file=sys.stderr)
        for name, what in sorted(unallowed.items()):
            for line in what:
                print(f"hostgen: error: {name} (translated from its assembly): {line}: give the function "
                      "its real signature (an \"asm\" \"signatures\" entry) or an entry with the reason in "
                      "\"asm\" \"signature_allow\"", file=sys.stderr)
        if unallowed or unused:
            return 1
    if cfg.get("result_allow") and (summary["result_allow_unused"] or summary["results_zeroed_unallowed"]):
        # result_guard: before the stamp, so the next build says it again.
        for row in summary["result_allow_unused"]:
            print(f"hostgen: error: {cfg['result_allow']} allows {row.replace(chr(9), ' -> ')}, a call that no "
                  "longer reads a result its callee does not set: remove the row", file=sys.stderr)
        for row in summary["results_zeroed_unallowed"]:
            caller, callee = row.split("\t")
            print(f"hostgen: error: {caller} reads a result of {callee} from a register it does not set, which "
                  f"the translation takes as 0: give {callee} its real result type (hand C, an \"asm\" "
                  f"\"signatures\" entry) or a row with the reason in hostgen.json \"result_allow\"",
                  file=sys.stderr)
        return 1
    if not args.quiet:
        print(f"hostgen: {summary['units']} units, {summary['functions_translated']} functions translated, "
              f"{summary['functions_from_assembly']} from assembly, "
              f"{summary['functions_stubbed']} stubbed, {summary['functions_without_c']} without C, "
              f"in {time.time() - started:.0f} s; report in {out / 'report.md'}")
    if stop_for_unreadable_units(reports, args.allow_unreadable):
        return 1
    stamp.write_text(digest + "\n")
    return 0


if __name__ == "__main__":
    status = main()
    # A translation from the disc holds gigabytes of objects, which the interpreter freed one by one
    # as it shut down: ten seconds and more before the build went on. The system takes them back
    # at once.
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(status)
