#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
Compares what two versions of the translator write, for every program of every game.

  tree_compare.py list                                      the programs
  tree_compare.py translate --out DIR [--tree TREE] [--discs DIR] [PROGRAM...]
  tree_compare.py compare DIR_A DIR_B [--objects] [PROGRAM...]

translate runs TREE's translator (default: this checkout) for each PROGRAM (default: all) into
DIR/<program> (a second program of a disc: <version>.<folder>). Without --discs it runs as CI
does, with no disc. With it, a program whose disc is in that folder as <version>.iso is read from
the disc.

compare says what kind of change it is: "same bytes", "same machine code" (--objects compiles the
files that differ, with the flags the games ship with), or "changed", and prints the first
differences. Exit status: 0 for the first two, 1 for a change, 2 for a program that is missing.
"""
from __future__ import annotations

import argparse
import difflib
import json
import os
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = next(p for p in Path(__file__).resolve().parents if (p / "CONTRIBUTING.md").is_file())
# The translator's command, newest place first: an older tree has the older one.
COMMANDS = ("port/trespasser/translate.py", "port/tools/hostgen/hostgen.py")
# What the translator writes for itself or for people, not for the build.
NOT_OUTPUT = ("prep", ".trees", "inputs.cache", "inputs.sha256", "hostgen.stamp", "report.md", "report.json",
              "translate.log")
# The games' C flags (cmake/Games.cmake OPENRAC_GAME_C_FLAGS and the release preset's).
C_FLAGS = ("-O2", "-DNDEBUG", "-std=gnu11", "-fno-strict-aliasing", "-fwrapv", "-fsigned-char",
           "-ffp-contract=off", "-w", "-fPIC", "-g0")
SHOWN = 3


def programs(tree: Path) -> dict[str, Path]:
    """Every program TREE translates -> its hostgen.json. A second program of a disc is
    <version>/<folder>."""
    game = tree / "port" / "game"
    found = [*game.glob("*/hostgen.json"), *game.glob("*/*/hostgen.json")]
    return {str(p.parent.relative_to(game)): p for p in sorted(found)}


def folder_of(out: Path, program: str) -> Path:
    """Where OUT has PROGRAM's translation: apart from the first program's of the same disc."""
    return out / program.replace("/", ".")


def version_of(program: str) -> str:
    """The version whose disc and decompilation PROGRAM has."""
    return program.partition("/")[0]


def source_of(tree: Path, program: str) -> Path:
    """The decompilation PROGRAM is translated from."""
    config = tree / "port" / "game" / version_of(program) / "hostgen.json"
    return tree / json.loads(config.read_text(encoding="utf-8"))["source"]


def translate(tree: Path, program: str, out: Path, disc: Path | None) -> bool:
    """TREE's translation of PROGRAM into OUT. Whether it ended well; its words are in translate.log."""
    command = next(tree / c for c in COMMANDS if (tree / c).is_file())
    out.mkdir(parents=True, exist_ok=True)
    env = {k: v for k, v in os.environ.items() if k != "OPENRAC_HOSTGEN_NO_DISC"}
    args = [sys.executable, str(command), "--game", str(programs(tree)[program]),
            "--source", str(source_of(tree, program)), "--out", str(out)]
    if disc is None:
        env["OPENRAC_HOSTGEN_NO_DISC"] = "1"
    else:
        args += ["--retail-image", str(disc)]
    started = time.monotonic()
    with open(out / "translate.log", "w", encoding="utf-8") as log:
        status = subprocess.run(args, env=env, stdout=log, stderr=subprocess.STDOUT, check=False).returncode
    print(f"{program}: {'ok' if status == 0 else f'FAILED ({status})'}, {time.monotonic() - started:.1f} s"
          f"{'' if disc is None else ', with the disc'}", flush=True)
    return status == 0


def outputs(folder: Path) -> dict[str, Path]:
    """The files of a translation that a build reads, by their path in FOLDER."""
    out = {}
    for path in folder.rglob("*"):
        name = path.relative_to(folder)
        if path.is_file() and name.parts[0] not in NOT_OUTPUT:
            out[name.as_posix()] = path
    return out


def machine_code(folder: Path, name: str, clang: str) -> bytes:
    """The object code of FOLDER's NAME, or the compiler's words if it does not compile."""
    include = [ROOT / "port/runtime/include", ROOT / "port/game/common/include", folder]
    done = subprocess.run([clang, *C_FLAGS, *(f"-I{i}" for i in include), "-c", name, "-o", "-"],
                          cwd=folder, capture_output=True, check=False)
    return done.stdout if done.returncode == 0 else done.stderr


def show(name: str, a: Path, b: Path) -> None:
    """The first lines that differ between two files."""
    lines = difflib.unified_diff(a.read_text(encoding="utf-8", errors="replace").splitlines(),
                                 b.read_text(encoding="utf-8", errors="replace").splitlines(),
                                 f"a/{name}", f"b/{name}", lineterm="", n=0)
    for _, line in zip(range(14), lines):
        print(f"    {line[:200]}")


def text_of(path: Path) -> bytes:
    """A file of a translation, with the translator's old folder written as the new one: both name it
    in their files' first line."""
    return path.read_bytes().replace(b"port/tools/hostgen", b"port/trespasser")


def compare(program: str, a: Path, b: Path, objects: bool) -> int:
    """How PROGRAM's two translations differ: main's exit status for it."""
    for side in (a, b):
        if not (side / "inputs.sha256").is_file():
            print(f"{program}: no finished translation in {side}")
            return 2
    files_a, files_b = outputs(a), outputs(b)
    only = sorted(files_a.keys() ^ files_b.keys())
    changed = sorted(n for n in files_a.keys() & files_b.keys() if text_of(files_a[n]) != text_of(files_b[n]))
    if not only and not changed:
        print(f"{program}: same bytes ({len(files_a)} files)")
        return 0
    if objects and not only:
        clang = os.environ.get("OPENRAC_CLANG", "clang")
        units = [n for n in changed if n.endswith(".c")]
        rest = [n for n in changed if not n.endswith((".c", ".h"))]
        if any(n.endswith(".h") for n in changed):
            units = sorted(n for n in files_a if n.endswith(".c"))
        with ThreadPoolExecutor(os.cpu_count()) as pool:
            same = pool.map(lambda n: machine_code(a, n, clang) == machine_code(b, n, clang), units)
            changed = rest + [n for n, equal in zip(units, same) if not equal]
        if not changed:
            print(f"{program}: same machine code ({len(units)} files compiled)")
            return 0
    print(f"{program}: changed, {len(changed)} files differ, {len(only)} on one side only")
    for name in only[:SHOWN]:
        print(f"  only in {'A' if name in files_a else 'B'}: {name}")
    for name in changed[:SHOWN]:
        show(name, files_a[name], files_b[name])
    return 1


def main(argv: list[str] | None = None) -> int:
    """The command line: list, translate or compare."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("list")
    run = commands.add_parser("translate")
    run.add_argument("--out", type=Path, required=True)
    run.add_argument("--tree", type=Path, default=ROOT)
    run.add_argument("--discs", type=Path)
    judge = commands.add_parser("compare")
    judge.add_argument("a", type=Path)
    judge.add_argument("b", type=Path)
    judge.add_argument("--objects", action="store_true")
    for command in (run, judge):
        command.add_argument("programs", nargs="*", metavar="PROGRAM")
    args = parser.parse_args(argv)

    known = programs(ROOT)
    if args.command == "list":
        print("\n".join(known))
        return 0
    if unknown := sorted(set(args.programs) - known.keys()):
        parser.error(f"no such program: {', '.join(unknown)} (known: {', '.join(known)})")
    chosen = args.programs or list(known)
    if args.command == "compare":
        return max(compare(p, folder_of(args.a, p), folder_of(args.b, p), args.objects) for p in chosen)
    done = True
    for program in chosen:
        disc = args.discs / f"{version_of(program)}.iso" if args.discs else None
        done &= translate(args.tree.resolve(), program, folder_of(args.out, program).resolve(),
                          disc if disc and disc.exists() else None)
    return 0 if done else 1


if __name__ == "__main__":
    sys.exit(main())
