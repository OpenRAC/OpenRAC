# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Reads many prepared C files in one Clang process, and keeps their trees for the second pass.

A translation needs every file's syntax tree twice: to learn what the whole program defines, and to
write the C. Clang took most of that time, once for each file and pass. Here one Clang reads a batch
of files, and each tree is stored (marshal, in FOLDER of the output) without the parts nobody
reads, so the second pass starts no Clang.

The files are checked first (refused), which takes a fifth of the time: a file that Clang refuses is
read alone and corrected (clangast.parse_unit), and a correction may change a header of the others.
"""
from __future__ import annotations

import contextlib
import gc
import json
import marshal
import os
import re
import shlex
import shutil
import subprocess
from pathlib import Path

from translator.csource import clangast

# The folder of the trees in a translation's output.
FOLDER = ".trees"
# A batch: at most this many files and bytes of C, so that its JSON stays small in memory.
FILES = 32
BYTES = 400_000
_SPACE = re.compile(r"\s*")
# Tree fields that no reader uses.
_UNREAD = ("range", "_spelling_file", "isUsed", "isReferenced", "canOverflow", "isPartOfExplicitCast")


def batches(root: Path, units: list[str]) -> list[list[str]]:
    """UNITS in their order, cut into batches."""
    out: list[list[str]] = []
    size = 0
    for rel in units:
        own = (root / rel).stat().st_size
        if not out or len(out[-1]) >= FILES or size + own > BYTES:
            out.append([])
            size = 0
        out[-1].append(rel)
        size += own
    return out


def frontend_command(clang: str, root: Path, flags: list[str], unit: str) -> list[str] | None:
    """The compiler proper's command for these flags, to which file names are added: Clang's driver
    starts one process for each file. None when this Clang does not say it."""
    run = subprocess.run([clang, *flags, "-Xclang", "-ast-dump=json", "-###", unit], cwd=root,
                         capture_output=True, text=True, errors="replace", check=False)
    line = next((x for x in run.stderr.splitlines() if '"-cc1"' in x), None)
    if run.returncode != 0 or line is None:
        return None
    command = shlex.split(line)
    if "-main-file-name" not in command or command[-1] != unit:
        return None
    at = command.index("-main-file-name")
    return command[:at] + command[at + 2:-1]


def stored(folder: Path, rel: str) -> Path:
    """Where REL's tree is kept."""
    return folder / rel.replace("/", "@")


def trim(node: dict) -> None:
    """Takes the parts nobody reads out of a tree. A variable keeps its place in the file, which
    names a static's storage (lower.py)."""
    for key in _UNREAD:
        node.pop(key, None)
    loc = node.pop("loc", None)
    if loc and "offset" in loc and node.get("kind") == "VarDecl":
        node["loc"] = {"offset": loc["offset"]}
    for child in node.get("inner", ()):
        trim(child)


def store(folder: Path, unit: clangast.Unit, rel: str) -> None:
    """Keeps a unit for the second pass."""
    trim(unit.ast)
    with open(stored(folder, rel), "wb") as f:
        marshal.dump((unit.fixes, unit.ast), f)


def load(folder: Path, root: Path, rel: str) -> clangast.Unit | None:
    """The unit kept, or None."""
    try:
        with open(stored(folder, rel), "rb") as f, quiet_collector():
            fixes, ast = marshal.load(f)
    except FileNotFoundError:
        return None
    return clangast.Unit(root / rel, ast, fixes)


def _documents(text: str, rels: list[str]):
    """The JSON documents one Clang wrote one after the other, with their files' names."""
    decode, at = json.JSONDecoder().raw_decode, 0
    for rel in rels:
        ast, at = decode(text, _SPACE.match(text, at).end())
        yield rel, ast


def _clang(command: list[str], root: Path, rels: list[str]) -> tuple[int, bytes, str]:
    """Clang's exit status, output and errors for these files (no compiler cache: clangast.run)."""
    env = dict(os.environ, CCACHE_DISABLE="1")
    run = subprocess.run([*command, *rels], cwd=root, capture_output=True, env=env, check=False)
    return run.returncode, run.stdout, run.stderr.decode("utf-8", "replace")


def refused(command: list[str], root: Path, rels: list[str]) -> list[str]:
    """The files of a batch that Clang refuses. After some errors it says nothing of the files that
    follow, so those it did not name are checked again without the ones it did."""
    status, _, said = _clang([arg for arg in command if arg != "-ast-dump=json"], root, rels)
    if status == 0:
        return []
    named = [rel for rel in rels if rel in said]
    if not named or len(named) == len(rels):
        return rels
    return named + refused(command, root, [rel for rel in rels if rel not in named])


def read_batch(command: list[str], root: Path, rels: list[str], use) -> None:
    """Calls USE(rel, unit) for each file of a batch, but for those that have to be read alone: one
    whose C is corrected (clangast.finish), or all of a batch that Clang refuses after all."""
    status, out, _ = _clang(command, root, rels)
    if status != 0:
        return
    text = out.decode("utf-8", "replace")
    del out
    for rel, ast in _documents(text, rels):
        unit = clangast.finish(root, rel, ast)
        if unit is not None:
            use(rel, unit)


@contextlib.contextmanager
def quiet_collector():
    """Python's garbage collector off while trees are read: that makes millions of objects, none of
    them garbage, and it walked the whole program again and again."""
    gc.disable()
    try:
        yield
    finally:
        gc.enable()


def new_folder(out: Path) -> Path:
    """An empty folder for the trees of a translation into OUT."""
    folder = out / FOLDER
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    return folder
