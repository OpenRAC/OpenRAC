# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The disc's programs for the test programs that link the port's runtime (tests/support/programs.h reads
what this writes)."""
from __future__ import annotations

import json
import re
import struct
from pathlib import Path

from translator.disc.retail import Retail

# What such a test program is linked with, below port/.
RUNTIME = ("runtime/guest.cpp", "runtime/memory.cpp", "common/log.cpp", "common/env.cpp")


def words(*numbers: int) -> bytes:
    """Numbers as the test program reads them."""
    return struct.pack(f"<{len(numbers)}I", *(n & 0xFFFFFFFF for n in numbers))


def setup(game: Path, disc: Retail, low: int, gp: int) -> bytes:
    """The relocation as the game's host code sets it (programs.h's read_setup): rac1/host/boot.c,
    rac2/host/level.c, rac3-pal/host/program.c."""
    name = next(p for p in (game.parent.name, game.parent.parent.name) if p.startswith("rac"))[:4]
    if name == "rac3":
        return words(0, 0, gp, low, 0x700000, 0, 0)
    base, size, high, own_range = 0x100000, 0x140000, 0x250000, (0, 0)
    if name == "rac2":
        header = (game.parent / "host/rac2_version.h").read_text(encoding="utf-8")
        size = int(re.search(r"#define RAC2_EXE_SIZE (0x\w+?)u", header).group(1), 16)
        high = 0x500000
        own_range = low, high
    code = bytearray(size)
    for part in disc.exe:
        start, end = max(base, part.base), min(base + size, part.base + len(part.data))
        if start < end:
            code[start - base:end - base] = part.data[start - part.base:end - part.base]
    return words(low, high, gp, *own_range, base, size) + bytes(code)


def loaded_elsewhere(game: Path) -> frozenset[int]:
    """The level programs that only the game's other executable loads (rac3's multiplayer one, mp/hostgen.json):
    this one's $gp is not theirs, and its translation of them is never called."""
    other = game.parent / "mp/hostgen.json"
    if not other.is_file():
        return frozenset()
    return frozenset(json.loads(other.read_text(encoding="utf-8"))["asm"]["retail"]["levels"])


def numbers(disc: Retail) -> list[int]:
    """The programs in the order of `programs`: the executable, then the levels."""
    return [-1, *sorted(disc.levels)]


def programs(disc: Retail) -> bytes:
    """Every program's parts (programs.h's read_programs)."""
    out = [words(len(disc.levels) + 1)]
    for program in numbers(disc):
        parts = disc.exe if program < 0 else disc.levels[program]
        out.append(words(program, len(parts)))
        for part in parts:
            out += [words(part.base, len(part.data)), bytes(part.data)]
    return b"".join(out)
