# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Runs the functions of a translation against the disc's own instructions, all with one build.

    run_proof.py --game port/game/rac1-pal/hostgen.json --program FILE --image ISO --work DIR GENERATED
                 [--trials N] [--only NAME ...] [--every-copy]

The generated C is compiled once, with the flags the game ships with, into a library. Every call it
makes to another function reaches a stub that notes it, through the generated function tables and the
port's own runtime, so a call that goes to another level's function shows. Each function is tried in
the first program that has it, or in all of them (--every-copy).

It needs the disc, so CI does not run it. DIR keeps the compiled files; results.tsv there has a line
for each function. What the lines mean is in `verdict`. The kinds of differences that are not the
translation's are listed there too: this finds functions to look at, it does not say all others are
right. A function that changes only registers no one compares passes.
"""
from __future__ import annotations

import argparse
import json
import os
import pickle
import re
import struct
import subprocess
import sys
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path

if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from translator.checks.abicheck import read_tables
from translator.links import addresses, extract
from translator.mips import asmc
from translator.proof import link_proof, programs

TRESPASSER = Path(__file__).resolve().parents[2]
PORT = TRESPASSER.parent
INTERPRETER = PORT.parent / "tools/interpreter/src"
RUNTIME = (*programs.RUNTIME, "runtime/ps2float.cpp", "runtime/ee.cpp", "common/ps2_float.cpp")
# The flags of the game's generated C (cmake/Games.cmake). A call must stay a call: the compiler may
# not put one function of a file in another.
C_FLAGS = ["-O2", "-w", "-fPIC", "-fsemantic-interposition", "-fno-strict-aliasing", "-fwrapv", "-fsigned-char",
           "-ffp-contract=off"]
PROTOTYPE = re.compile(r"^(\w[\w *]*?)\s*\b(\w+)\(([^)]*)\);", re.M)
KINDS = {"void": "v", "float": "f", "double": "d", "long long": "q", "unsigned long long": "q", "__int128": "q"}
NARROW = {"unsigned char": "B", "signed char": "b", "char": "b", "unsigned short": "H", "short": "h"}
JR_RA = 0x03E00008
COP, STORES = (0x10, 0x11, 0x12), (0x1F, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x3F)
BRANCHES, BC1 = {4, 5, 6, 7, 20, 21, 22, 23}, 0x11 << 5 | 8
# The most integers and floats that run_proof.cpp's call_c passes.
MOST_WHOLE, MOST_SINGLE = 10, 8
NOT_THE_GAMES = {"functions.c", "stubs.c", "hooks.c", "libraries.c", "game_info.c"}
# What the game's C takes from the port's own C, as rac1/host/hand.c has it. Any other of its functions
# (PORTS) stops the trial.
HELPERS = {
    "game_openrac_sqrt": "return __builtin_sqrtf(__builtin_fabsf(a0));",
    "game_openrac_rsqrt": "float q = a0 / __builtin_sqrtf(__builtin_fabsf(a1)); "
                          "return __builtin_isfinite(q) ? q : __builtin_copysignf(3.40282347e38f, a0 * __builtin_copysignf(1, a1));",
    "game_rac1_expanded_ram": "return 0;",
}
PORTS = re.compile(r"^game_(openrac|rac\d)_")
# The C's floats are the host's in most of rac1 and rac2: this many units in the last place are no finding.
CLOSE = 64


@dataclass
class Function:
    """A function of the game as the generated C declares it."""
    name: str
    result: str
    parameters: list[str]
    variadic: bool

    @property
    def kinds(self) -> str:
        """Its parameters' kinds (run_proof.cpp's ProofStub)."""
        return "".join(KINDS.get(p, "w") for p in self.parameters)

    def runs(self) -> bool:
        """Whether the test program can call it."""
        wide = "__int128" in (*self.parameters, self.result) or "va_list" in self.parameters
        floats = sum(k in "fd" for k in self.kinds)
        return not self.variadic and not wide and floats <= MOST_SINGLE and len(self.kinds) - floats <= MOST_WHOLE


@dataclass
class Row:
    """A line of the test program."""
    program: int
    address: int
    name: str
    what: str = ""                     # the first difference
    counts: tuple[int, ...] = field(default=(0, 0, 0, 0, 0))   # instructions, those run, trials: same, other, not run


def read_prototypes(header: Path) -> dict[str, Function]:
    """The functions of game_protos.h."""
    out = {}
    for result, name, parameters in PROTOTYPE.findall(header.read_text(encoding="utf-8")):
        types = [re.sub(r"\ba\d+$", "", p.strip()).strip() for p in parameters.split(",")]
        out[name] = Function(name, result.strip(), [t for t in types if t not in ("", "void", "...")], "..." in types)
    return out


def _to_word(kind: str, at: int) -> str:
    """The C that puts parameter AT into the call's words."""
    if kind in "fd":
        return f"memcpy(&x[{at}], &a{at}, sizeof a{at});"
    return f"x[{at}] = (unsigned long long)(long long)a{at};"


def integers_touched(word: int) -> tuple[set[int], int]:
    """The integer registers that an instruction reads, and the one it writes (0 for none)."""
    op, rs, rt, rd = word >> 26, (word >> 21) & 31, (word >> 16) & 31, (word >> 11) & 31
    if op in (0, 0x1C):
        return {rs, rt}, rd
    if op in COP:
        return ({rt}, 0) if rs & 4 and rs < 8 else (set(), rt if rs < 3 else 0)
    if op in (4, 5, 20, 21) or op in STORES:
        return {rs, rt}, 0
    if op in (1, 6, 7, 22, 23, 0x31, 0x33, 0x36, 0x39, 0x3E):
        return {rs}, 0
    return {rs}, rt


def unread(words: tuple[int, ...], kinds: str) -> int:
    """The integer parameters that a function's code never reads, as a set of bits."""
    left, out, register = {}, 0, 4
    for i, kind in enumerate(kinds):
        if kind != "f" and register < 12:
            left[register] = i
            register += 1
    for w in words:
        if w >> 26 in (2, 3) or w >> 26 == 0 and w & 63 == 9:
            return out   # Another function may read what this one passes on.
        reads, writes = integers_touched(w)
        for r in reads:
            left.pop(r, None)
        if writes in left:
            out |= 1 << left.pop(writes)
    return out | sum(1 << i for i in left.values())


def write_stubs(functions: dict[str, Function], twins: dict[str, int], silent: dict[str, int], used: set[str],
                out: Path) -> dict[str, int]:
    """The stub of every function; returns their numbers. SILENT: `unread` of each. USED: the names in the C."""
    numbers = {name: i for i, name in enumerate(functions)}
    lines = ['#include <stdlib.h>', '#include <string.h>', '#include "game_protos.h"',
             "typedef struct { openrac_host_fn stub; const char *name, *kinds; char result; "
             "int variadic, twin, unread; char narrow; int helper; } ProofStub;",
             "unsigned long long proof_call(int, const unsigned long long *);",
             "void *proof_real(int);", "int proof_passes(int);"]
    for f in functions.values():
        i, kinds, result = numbers[f.name], f.kinds, KINDS.get(f.result, "w")
        named = ", ".join(f"{p} a{k}" for k, p in enumerate(f.parameters)) + (", ..." if f.variadic else "")
        given = ", ".join(f"a{k}" for k in range(len(f.parameters)))
        if PORTS.match(f.name):
            lines.append(f"{f.result} {f.name}({named or 'void'}) {{ {HELPERS.get(f.name, 'abort();')} }}")
            continue
        put = " ".join(f"x[{k}] = GUEST_STACK_BOTTOM;" if p == "va_list" else _to_word(kinds[k], k)
                       for k, p in enumerate(f.parameters))
        back = {"v": "(void)v;", "f": "float r; memcpy(&r, &v, 4); return r;",
                "d": "double r; memcpy(&r, &v, 8); return r;"}.get(result, f"return ({f.result})v;")
        real = "" if f.variadic else (
            f"if (proof_passes({i})) {{ {'' if result == 'v' else 'return '}(({f.result} (*)({', '.join(f.parameters) or 'void'}))"
            f"proof_real({i}))({given}); {'return; ' if result == 'v' else ''}}} ")
        lines.append(f"{f.result} {f.name}({named or 'void'}) {{ {real}unsigned long long x[{len(kinds) + 1}] = {{0}}; {put} "
                     f"unsigned long long v = proof_call({i}, x); {back} }}")
    lines.append("const ProofStub proof_stubs[] = {")
    lines += [f'    {{(openrac_host_fn){f.name}, "{f.name}", "{f.kinds}", \'{KINDS.get(f.result, "w")}\', {int(f.variadic)}, '
              f"{twins.get(f.name, len(functions) + numbers[f.name])}, {silent.get(f.name, 0)}, "
              f"'{NARROW.get(f.result, KINDS.get(f.result, 'w'))}', {int(f.name not in used)}}},"
              for f in functions.values()]
    lines += ["};", "const int proof_stub_count = sizeof proof_stubs / sizeof proof_stubs[0];", ""]
    out.write_text("\n".join(lines), encoding="utf-8")
    return numbers


def _newer(output: Path, *inputs: Path) -> bool:
    return output.is_file() and all(output.stat().st_mtime >= i.stat().st_mtime for i in inputs)


def _run(command: list) -> str:
    return subprocess.run([str(c) for c in command], check=True, capture_output=True, text=True).stdout


def build_library(generated: Path, work: Path, jobs: int) -> Path:
    """Compiles the generated C as one shared library. A file that did not change is not compiled again."""
    units = [p for p in sorted(generated.rglob("*.c")) if p.relative_to(generated).as_posix() not in NOT_THE_GAMES
             and not p.relative_to(generated).parts[0].startswith((".", "prep", "check", "first", "host_shared"))]
    header = generated / "game_protos.h"

    def compile_unit(unit: Path) -> Path:
        out = work / "o" / unit.relative_to(generated).with_suffix(".o")
        if not _newer(out, unit, header):
            out.parent.mkdir(parents=True, exist_ok=True)
            _run(["clang", *C_FLAGS, "-I", generated, "-I", PORT / "runtime/include", "-I", PORT / "game/common/include",
                  "-c", unit, "-o", out])
        return out

    with ThreadPoolExecutor(jobs) as pool:
        objects = list(pool.map(compile_unit, units))
    library = work / "libgame.so"
    if not _newer(library, *objects):
        (work / "objects").write_text("\n".join(map(str, objects)), encoding="utf-8")
        _run(["clang", "-shared", "-Wl,-z,lazy", f"@{work / 'objects'}", "-o", library])
    return library


def _symbols(which: str, *files: Path) -> set[str]:
    return {line.split()[-1].partition("@")[0] for line in _run(["nm", *which.split(), *files]).splitlines()
            if len(line.split()) >= 2}


def build_program(generated: Path, work: Path, library: Path) -> Path:
    """The test program with the stubs, the function tables, the runtime and the interpreter."""
    include = ["-I", generated, "-I", PORT / "runtime/include", "-I", PORT, "-I", INTERPRETER, "-I", TRESPASSER / "tests/support"]
    support = TRESPASSER / "tests/support"
    cpp = [support / "run_proof.cpp", *(PORT / p for p in RUNTIME), *sorted((INTERPRETER / "ps2").glob("*.cpp"))]
    # A program with a prefix (rac3's multiplayer, "mp_") has it on this name too.
    register = re.search(r"\w*openrac_game_register_functions", (generated / "functions.c").read_text(encoding="utf-8"))
    names = [f"-Dopenrac_game_register_functions={register[0]}"] if register else []
    jobs = [(["clang++", "-std=c++20", "-O2", "-ffp-contract=off", "-w", *names], path) for path in cpp]
    jobs += [(["clang", "-O1", "-w"], path) for path in (generated / "functions.c", work / "stubs.c")]

    def compile_one(job) -> Path:
        command, path = job
        out = work / f"main_{path.stem}_{path.parent.name}.o"
        # (The headers of the runtime are not looked at: remove DIR after a change there.)
        if not _newer(out, path, support / "programs.h"):
            _run([*command, *include, "-c", path, "-o", out])
        return out

    with ThreadPoolExecutor(os.cpu_count()) as pool:
        objects = list(pool.map(compile_one, jobs))
    # What the game's C takes from the port's own C, which is not here: a call to it stops the trial.
    known = _symbols("--defined-only", *objects)
    system = {"openrac_guest_base"}
    missing = sorted(s for s in _symbols("-D --undefined-only", library) - known - system
                     if s.startswith(("openrac_", "game_", "func_", "FUN_", "rac")) or "__game" in s)
    (work / "missing.c").write_text("#include <stdlib.h>\n" + "".join(f"void {s}(void) {{ abort(); }}\n" for s in missing),
                                    encoding="utf-8")
    _run(["clang", "-O1", "-w", "-c", work / "missing.c", "-o", work / "missing.o"])
    program = work / "run_proof"
    _run(["clang++", "-rdynamic", *objects, work / "missing.o", "-o", program, "-ldl", "-lm", "-pthread"])
    return program


def _constants(words: tuple[int, ...]) -> list[int]:
    """The numbers a function's code compares with or loads."""
    out = set()
    for w in words:
        op, zero = w >> 26, (w >> 21) & 31 == 0
        if op in (0x0A, 0x0B) or op in (0x09, 0x0D, 0x19) and zero:
            out.add(((w & 0xFFFF) - ((w & 0x8000) << 1)) & 0xFFFFFFFF)
    return sorted(out)[:24]


def whole_size(part, links, place: tuple[int, int], size: int) -> int:
    """The size of the code at PLACE up to where it ends: the tables cut some functions in two where one part
    runs into the next, or branches into it. LINKS: where they start, if known."""
    program, start = place
    while part.holds(start, size + 4):
        words = struct.unpack_from(f"<{size // 4}I", part.data, start - part.base)
        ends = size >= 8 and (words[-2] == JR_RA or words[-2] >> 26 == 2 or words[-2] >> 16 == 0x1000)
        reach = max((4 * (i + 1) + 4 * ((w & 0xFFFF) - ((w & 0x8000) << 1)) + 4 for i, w in enumerate(words)
                     if w >> 26 in BRANCHES or w >> 26 == 1 and (w >> 16) & 31 < 4 or w >> 21 == BC1), default=0)
        if ends and reach <= size:
            break
        after = links.at.get(links.place(program, start + size)) if links else None
        size = max(size + (after[0].size if after else 4), reach if ends else 0)
    return size


def _places(args) -> dict[tuple[int, int], list[str]]:
    """The functions' places, in the programs that the game's executable loads."""
    skip = programs.loaded_elsewhere(args.game)
    at, _ = read_tables(args.generated / "functions.c")
    return {place: names for place, names in at.items() if place[0] not in skip}


def write_tests(args, disc, links, functions: dict[str, Function], numbers: dict[str, int], in_library: set[str],
                out: Path) -> int:
    """The tests file (run_proof.cpp's read_tests); returns how many there are."""
    at = _places(args)
    bodies: dict[str, str] = {}
    for (_, name), body in link_proof.read_bodies(args.generated).items():
        bodies.setdefault(name, body)
    in_place: dict[tuple[str, tuple[int, int]], list[str]] = defaultdict(list)
    for d in link_proof.compare(args.generated, links).differences:
        in_place[d.function, d.place] = [*d.only_c, *d.only_disc]
    lines, seen = [], set()
    for place, names in sorted(at.items()):
        name = names[0]
        symbol = f"{name}__game" if f"{name}__game" in in_library else name
        found = links.at.get(links.place(*place))
        if (symbol not in in_library or found is None or not functions[name].runs() or name in seen
                or args.only and name.removeprefix("game_") not in args.only):
            continue
        if not args.every_copy:
            seen.add(name)
        family, _ = found
        part = next(p for p in disc.program(place[0]) if p.holds(place[1], family.size))
        size = whole_size(part, links, place, family.size)
        words = struct.unpack_from(f"<{size // 4}I", part.data, place[1] - part.base)
        f = functions[name]
        text = bodies.get(name, "")
        used = sorted({a.address & ~3 for a in addresses.asked_in(text) if a.form == "DATA" and a.address < 0x01800000
                       and (a.home == place[0] or place[0] < 0)})
        # Inside a function the disc has in place, or the C has: it runs there too.
        passed = [numbers[n] for n in in_place.get((name, place), ()) if n in numbers and (
            n in in_library or f"{n}__game" in in_library)]
        lines.append(" ".join((
            str(place[0]), f"{place[1]:x}", str(size), str(numbers[name]), symbol,
            "".join(NARROW.get(p, "-") for p in f.parameters) or "-",
            ",".join(str(int(p == "gaddr")) for p in f.parameters) or "-",
            ",".join(f"{a:x}" for a in used[:64]) or "-", ",".join(f"{c:x}" for c in _constants(words)) or "-",
            ",".join(map(str, passed)) or "-", str(int(" return 0;" in text)))))
    out.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return len(lines)


def read_rows(text: str) -> list[Row]:
    """The test program's lines."""
    out = []
    for line in text.splitlines():
        cells = line.split("\t")
        row = Row(int(cells[0]), int(cells[1], 16), cells[2])
        if len(cells) < 9:
            row.what = cells[3]
        else:
            row.counts, row.what = tuple(map(int, cells[3:8])), cells[9]
        out.append(row)
    return out


def _close(a: int, b: int) -> bool:
    """Two float patterns that differ in the last places only, or by the console's lack of infinity."""
    exponent = 0x7F800000
    if (a | b) == 0x80000000:
        return True
    if a & exponent == exponent or b & exponent == exponent or (b & 0x7FFFFFFF) >= 0x7F7FFFFE:
        return True
    if a & exponent == 0 and b & exponent == 0:
        return True
    return a >> 31 == b >> 31 and abs(a - b) <= CLOSE


def verdict(row: Row) -> str:
    """What a line says: "same" (with every instruction run or not), "float" when a float differs in its last
    places, "own" when the port's own C or a trap stopped it, "not run", and "calls", "argument", "result",
    "memory" by the first difference."""
    size, ran, same, other, _ = row.counts
    if other == 0:
        return "stopped" if row.what else "same" if same and ran >= size - 1 else "same in part" if same else "not run"
    if "stopped" in row.what:
        return "own" if row.what.endswith("signal 6") else "stopped"
    if pair := re.search(r" ([wfqd]|memory \w+ w): disc (\w+), C (\w+)$|w: disc (\w+), C (\w+)$", row.what):
        a, b = (int(n, 16) for n in ((pair[2], pair[3]) if pair[2] else (pair[4], pair[5])))
        if a < 1 << 32 and b < 1 << 32 and ((a | b) == 0x80000000 or a >> 24 and b >> 24) and _close(a, b):
            return "float"
    return ("calls" if row.what.startswith("calls") else "call" if "argument" not in row.what and row.what.startswith("call")
            else "argument" if row.what.startswith("call") else row.what.split()[0])


def main(argv: list[str] | None = None) -> int:
    """The command line."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--game", type=Path, required=True, help="the game's hostgen.json")
    parser.add_argument("--program", type=Path, required=True, help="what translate.py --program-out wrote")
    parser.add_argument("--image", type=Path, required=True, help="the game's disc")
    parser.add_argument("--work", type=Path, required=True, help="where to build; kept for the next run")
    parser.add_argument("--trials", type=int, default=40)
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    parser.add_argument("--only", nargs="+", metavar="NAME", help="these functions")
    parser.add_argument("--every-copy", action="store_true", help="in every program, not only the first")
    parser.add_argument("generated", type=Path, help="the translation")
    args = parser.parse_args(argv)
    args.work.mkdir(parents=True, exist_ok=True)

    game = pickle.loads(args.program.read_bytes())["program"]
    asm = json.loads(args.game.read_text(encoding="utf-8"))["asm"]
    asm["retail"] = {**asm.get("retail", {}), "image": str(args.image.resolve())}
    disc = asmc.retail_source(asm, game, Path())
    links = extract.link_map(game, asm, Path())
    functions = read_prototypes(args.generated / "game_protos.h")
    at = _places(args)
    reader = link_proof.Reader(links, at)
    classes = {c: i for i, c in enumerate(dict.fromkeys(reader.twin.values()))}
    code = {}
    for place, names in at.items():
        if found := links.at.get(links.place(*place)):
            part = next((p for p in disc.program(place[0]) if p.holds(place[1], found[0].size)), None)
            if part is not None:
                words = struct.unpack_from(f"<{found[0].size // 4}I", part.data, place[1] - part.base)
                for n in (n for n in names if n in functions):
                    code[n] = code.get(n, -1) & unread(words, functions[n].kinds)
    # What the C calls by name, or by its place (openrac_link's list has the program in the top byte).
    text = "\n".join(link_proof.read_bodies(args.generated).values())
    asked = {int(n, 16) & 0xFFFFFF for n in set(re.findall(r"\b0x([0-9A-F]{8})u\b", text))}
    used = set(re.findall(r"\b\w+(?=\()", text)) | {n for (_, a), names in at.items() if a in asked for n in names}
    numbers = write_stubs(functions, {n: classes[c] for n, c in reader.twin.items()}, code, used, args.work / "stubs.c")
    library = build_library(args.generated, args.work, args.jobs)
    program = build_program(args.generated, args.work, library)
    count = write_tests(args, disc, links, functions, numbers, _symbols("-D --defined-only", library),
                        args.work / "tests")
    (args.work / "programs").write_bytes(
        programs.setup(args.game, disc, links.low, int(asm["gp"], 0)) + programs.programs(disc))
    running = [subprocess.Popen([program, library.resolve(), args.work / "programs", args.work / "tests",
                                 str(args.trials), str(part), str(args.jobs)], stdout=subprocess.PIPE,
                                stderr=subprocess.DEVNULL, text=True) for part in range(args.jobs)]
    with ThreadPoolExecutor(args.jobs) as pool:
        texts = list(pool.map(lambda p: p.communicate()[0], running))
    rows = sorted(read_rows("".join(texts)), key=lambda r: (r.program, r.address))
    verdicts = Counter(verdict(row) for row in rows)
    lines = [f"{row.program}\t{row.address:08X}\t{row.name}\t{verdict(row)}\t" + " ".join(map(str, row.counts)) + f"\t{row.what}"
             for row in rows]
    (args.work / "results.tsv").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"run_proof: {count} functions; " + ", ".join(f"{v} {n}" for v, n in verdicts.most_common()), file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
