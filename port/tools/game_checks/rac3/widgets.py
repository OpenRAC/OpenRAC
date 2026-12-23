#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Up Your Arsenal: lists the widgets of a match's HUD in a memory dump.

    OPENRAC_DUMP_RAM=5200 <the game> ...        # writes ram_5200.bin in its working folder
    widgets.py ram_5200.bin [--all]

The game's HUD is made of widgets (func_003ED988 makes one): each has its class at +0x08, its flags
at +0x0C, its place and size at +0x10 to +0x1C as fractions of its view, and a text its string at
+0x3C. The two anchors in the flags say which side of the widget its place is: 1 left or top, 2 right
or bottom, 3 the middle. Without --all only the visible ones are listed."""
import argparse
import struct
import sys
from pathlib import Path

VISIBLE = 0x0001
CLASSES = {0x00245CA8: "screen", 0x00245D08: "sprite", 0x00245D38: "text", 0x00245D98: "model"}
ACROSS = {1: "left", 2: "right", 3: "centre"}
DOWN = {1: "top", 2: "bottom", 3: "middle"}
FIRST = 0x00240000  # where a map's own data starts
SIZE = 0x40


def text(ram: bytes, at: int) -> str:
    """The string at `at`, empty when there is none."""
    if not FIRST <= at < len(ram):
        return ""
    data = ram[at:at + 64].split(b"\0")[0]
    return data.decode("latin-1") if all(c >= 32 for c in data) else ""


def widgets(ram: bytes) -> list[dict]:
    """Every widget of the classes known, in memory's order."""
    found = []
    for at in range(FIRST, len(ram) - SIZE, 4):
        kind = CLASSES.get(struct.unpack_from("<I", ram, at + 8)[0])
        if not kind:
            continue
        flags, x, y, w, h = struct.unpack_from("<I4f", ram, at + 12)
        across, down = ACROSS.get(flags >> 9 & 3), DOWN.get(flags >> 11 & 3)
        if not across or not down or any(abs(v) > 8 for v in (x, y, w, h)):
            continue
        string = text(ram, struct.unpack_from("<I", ram, at + 0x3C)[0]) if kind == "text" else ""
        found.append({"at": at, "kind": kind, "visible": bool(flags & VISIBLE), "across": across,
                      "down": down, "x": x, "y": y, "w": w, "h": h, "text": string})
    return found


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("dump", type=Path)
    parser.add_argument("--all", action="store_true", help="the hidden ones too")
    a = parser.parse_args(argv)
    for w in widgets(a.dump.read_bytes()):
        if a.all or w["visible"]:
            print(f"{w['at']:08X} {w['kind']:6} {w['across']:>6} {w['down']:<6} "
                  f"x {w['x']:7.4f} y {w['y']:7.4f} w {w['w']:7.4f} h {w['h']:7.4f}  {w['text']}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
