# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The primary release's hand C, read in another release's names.

A release whose hand tables name files of its primary's hand folder (hostgen.json "hand_shared":
{"dir": that folder, "names": a table}) keeps no copy of them: each file is read with every name
and address the table gives it written as the release's. rac3-ntsc's table is written by
release_carry_rac3.py from release/hand_pairs.json, where rac3_hand_pairs.py put each one's evidence.
"""
from __future__ import annotations

import os
import re
from pathlib import Path

# A name (func_0038D348, D_001DA5C0), a hexadecimal number or a float's (0.02f), whole. A global below $gp, as the routines
# reach it (0x001DC8B0 - 0x2414), is one address: $gp is the same on both discs, the offset is not.
WORD = re.compile(r"\b(?:0[xX](?P<number>[0-9A-Fa-f]+)(?P<suffix>[uUlL]*)"
                  r"(?: - 0[xX](?P<below>[0-9A-Fa-f]{1,4})[uUlL]*)?|[A-Za-z_]\w*|\d+\.\d+f)\b")
# func_0038E548_00390D70: a function as one caller of it has it (the caller's address last), and
# D_00222480_00388258 a datum, whose end can be any word (D_001D6410_sda, D_L20_001E029C_d; _1, a level global's
# second name, where another one's has its number: rac3_hand_pairs.py name_of). fe_: a level's copy of a
# front-end function (program.py level_copy_named). func_11B2E8: a name written without its zeros (long_name).
GAME_NAME = re.compile(r"(?:fe_)?func_(?:L\d\d_)?[0-9A-F]{8}(?:_[0-9A-F]{8})?|D_(?:L\d\d_)?[0-9A-F]{8}(?:_\w+)?"
                       r"|(?:func|D)_[0-9A-F]{5,7}")
# What is one by its look: a name of another form would keep the primary's address, unseen.
LOOKS_LIKE_ONE = re.compile(r"(?:\w*_)?(?:func|D)_(?:L\d\d_)?[0-9A-F]{5,}\w*")
MEMORY = range(0x00100000, 0x00400000)  # where the programs and their globals are


def strip_comments(text: str) -> str:
    """C text with its comments taken out, its line count kept."""
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def long_name(name: str) -> str:
    """A name with its address's eight digits: func_0011B2E8 for func_11B2E8, which C can write too."""
    kind, _, digits = name.partition("_")
    return f"{kind}_{digits:0>8}" if re.fullmatch(r"(?:func|D)_[0-9A-F]{5,7}", name) else name


def number_of(m: re.Match) -> str | None:
    """The number of a WORD as the tables write one (0x00000000; one below 0 as the console's 32 bits
    have it); None for a name."""
    if m["number"] is None:
        return None
    return f"0x{(int(m['number'], 16) - int(m['below'] or '0', 16)) & 0xFFFFFFFF:08X}"


def words(text: str) -> set[str]:
    """What a hand file's C says of the game's program: its names, and the numbers (0x00000000)
    that may be addresses there."""
    out = set()

    for m in WORD.finditer(strip_comments(text)):
        number = number_of(m)
        if number is not None and int(number, 16) in MEMORY:
            out.add(number)
        elif GAME_NAME.fullmatch(m[0]):
            out.add(m[0])
        elif LOOKS_LIKE_ONE.fullmatch(m[0]):
            raise ValueError(f"{m[0]} is no form of name release_hand.py knows")

    return out


def read_names(table: Path) -> dict[str, dict[str, str]]:
    """The names table: file -> {the primary's name or 0x00000000 address: the release's}."""
    out: dict[str, dict[str, str]] = {}

    for line in table.read_text(encoding="utf-8").splitlines():
        cols = line.split("\t")

        if line and not line.startswith("#") and len(cols) >= 3:
            out.setdefault(cols[0], {})[cols[1]] = cols[2]

    return out


def rename(text: str, names: dict[str, str]) -> str:
    """TEXT with each name and address of NAMES written as the release's, in one pass."""
    def one(m: re.Match) -> str:
        number = number_of(m)
        if number is None:
            return names.get(m[0], m[0])

        new = names.get(number)
        return m[0] if new is None else new + m["suffix"]

    return WORD.sub(one, text)


class Shared:
    """A release's "hand_shared": the primary's folder and the release's names of each file."""

    def __init__(self, config_dir: Path, cfg: dict):
        shared = cfg.get("hand_shared")
        self.folder = (config_dir / shared["dir"]).resolve() if shared else None
        self.names = read_names(config_dir / shared["names"]) if shared else {}

    def path(self, table: Path, file: str) -> Path:
        """The file a hand TABLE's row names: beside the table, else the primary's."""
        own = (table.parent / file).resolve()
        return own if self.folder is None or own.is_file() else self.folder / file

    def text(self, path: Path, file: str = "") -> str:
        """The text of PATH. One of the primary's is in the release's names of hand FILE (default:
        the file itself; a check's seed file takes those of the C it checks). So is one beside the
        primary's folder that the names table lists as the rows write it (../../hand/boot_11C180.c:
        a second program's row for a routine of the first)."""
        text = path.read_text(encoding="utf-8", errors="surrogateescape")

        if self.folder is None:
            return text

        within = Path(os.path.relpath(path, self.folder)).as_posix()
        if not file and within not in self.names and not path.is_relative_to(self.folder):
            return text

        return rename(text, self.names.get(file or within, {}))
