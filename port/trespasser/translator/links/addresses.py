# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""The addresses in the generated C: the forms the translator writes them in, and the few that are
wrong (games/<version>/addresses.tsv): the runtime's search of another program's code finds another
place, or the decompilation's name for a global is not the global that the disc's code uses.

proof/address_proof.py finds the first kind with the disc and writes the file; --is adds one of the
second. A row has what every copy of the function forms there, and the translator writes that.
"""
from __future__ import annotations

import re
from collections import defaultdict
from collections.abc import Iterator
from dataclasses import dataclass
from pathlib import Path

from translator.links.linkmap import Place

HEADER = ("# Written by address_proof.py (--write, --is) from the disc; do not edit. Addresses that the search of\n"
          "# another program's code gets wrong, or that the decompilation names wrong.\n"
          "# function\tprogram\taddress there\tthe address in each copy (program:place=address)\n")
PLAIN = r"\bOPENRAC_(?:L(?P<{0}data>DATA|CODE)\((?P<{0}home>\d+), |(?P<{0}exe>DATA|CODE)\()0x(?P<{0}address>[0-9A-F]+)u\)"
FORM = re.compile(
    r"\b(?P<form>openrac_data_in_copy|openrac_code_in_copy|openrac_code_formed)\((?P<home>-?\d+), 0x(?P<canon>[0-9A-F]+)u, "
    r"(?P<size>\d+)u, openrac_self_, 0x(?P<address>[0-9A-F]+)u(?:, OPENRAC_L?CODE\([^()]*\))?\)|" + PLAIN.format("plain_"))
# A plain address of the executable's range, and what is no address of the function's own: a table of links.
ANY = re.compile(r"(?P<table>\(const uint32_t\[\]\)\{[^}]*\})|" + FORM.pattern + r"|\b0x(?P<bare>00[0-9A-F]{6})u\b")
Rows = dict[tuple[str, int, int], dict[Place, int]]    # (function, program, address) -> each copy's


@dataclass(frozen=True)
class Asked:
    """An address in a function's C."""
    form: str                          # "DATA", "CODE", or the runtime function that is called
    home: int                          # the program whose address it is, -1 the executable
    address: int
    canon: int = 0                     # for a runtime function: this function's place in `home`
    size: int = 0


def _asked(m: re.Match) -> Asked:
    if form := m["form"]:
        return Asked(form, int(m["home"]), int(m["address"], 16), int(m["canon"], 16), int(m["size"]))
    return Asked(m["plain_data"] or m["plain_exe"], int(m["plain_home"] or -1), int(m["plain_address"], 16))


def asked_in(text: str) -> Iterator[Asked]:
    """The addresses in a piece of generated C."""
    return (_asked(m) for m in FORM.finditer(text))


def read(path: Path) -> Rows:
    """The rows of an addresses.tsv; none when there is no file."""
    out: Rows = {}
    if path.is_file():
        for line in path.read_text(encoding="utf-8").splitlines():
            if not line.startswith("#"):
                function, program, address, copies = line.split("\t")
                out[function, int(program), int(address, 16)] = {
                    (int(c[0]), int(c[1], 16)): int(c[2], 16) for c in map(re.compile("[:=]").split, copies.split())}
    return out


def write(path: Path, rows: Rows) -> None:
    """Writes the file."""
    path.write_text(HEADER + "".join(
        f"{function}\t{program}\t{address:08X}\t"
        + " ".join(f"{p}:{at:08X}={to:08X}" for (p, at), to in sorted(copies.items())) + "\n"
        for (function, program, address), copies in sorted(rows.items())), encoding="utf-8")


def by_function(rows: Rows) -> dict[str, dict[tuple[int, int], dict[Place, int]]]:
    """The rows of each function."""
    out: dict[str, dict[tuple[int, int], dict[Place, int]]] = defaultdict(dict)
    for (function, program, address), copies in rows.items():
        out[function][program, address] = copies
    return dict(out)


def put(text: str, rows: dict[tuple[int, int], dict[Place, int]]) -> tuple[str, bool]:
    """A function's C with ROWS (its own) in place of the searches, and whether it needs to know which
    copy runs."""
    several = False

    def link(m: re.Match) -> str:
        nonlocal several
        if m["table"]:
            return m.group()
        asked = Asked("", -1, int(m["bare"], 16)) if m["bare"] else _asked(m)
        copies = rows.get((asked.home, asked.address))
        if copies is None:
            return m.group()
        # The copy the C is written for goes first: a program without one asks for its address.
        order = sorted(copies, key=lambda place: (place[0] != asked.home, place))
        if len(order) == 1 and m["bare"]:
            return f"0x{copies[order[0]]:08X}u"
        if len({program for program, _ in order}) == len(order):
            places = ", ".join(f"0x{(p + 1) << 24 | copies[p, at]:08X}u" for p, at in order)
            return f"openrac_link((const uint32_t[]){{{places}}}, {len(order)})"
        several = True
        places = ", ".join(f"0x{(p + 1) << 24 | at:08X}u" for p, at in order)
        to_each = ", ".join(f"0x{copies[place]:08X}u" for place in order)
        return (f"openrac_link_copy((const uint32_t[]){{{places}}}, (const uint32_t[]){{{to_each}}}, "
                f"{len(order)}, openrac_self_)")

    return ANY.sub(link, text), several
