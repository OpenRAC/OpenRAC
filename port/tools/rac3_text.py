#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Up Your Arsenal's text bank: every text number and its string, as text_get returns them.

The multiplayer menus (level 39) read their words through level 39's copy of text_get
(func_L39_0059A970, the frontbin's func_00381FF0), from the one table the front end loads per
language (port/game/rac3-pal/mp/text_table.py reads it). This dumps that table, for one disc or
several side by side, so a screen of the port can use the game's own words: find a string, then
pass its number to mp_func_L39_0059A970 (docs/port/MULTIPLAYER_LOBBY.md).

Each source is a disc image or a data folder of the extractor (its iso_data/rac3/disc.iso). Both
discs carry five text languages: 0 English, 1 French, 2 German, 3 Spanish, 4 Italian. Button glyphs
(0x10 Cross, 0x11 Circle, 0x12 Triangle, 0x13 Square and the others) are shown as \\xNN escapes.

    python3 port/tools/rac3_text.py PAL.iso NTSC.iso                 every text, a column per disc
    python3 port/tools/rac3_text.py PAL.iso NTSC.iso --find ignore   texts containing a word
    python3 port/tools/rac3_text.py DATA --ids 0xF88,0xF90 --language 2

Disc data is read, never kept.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "game" / "rac3-pal" / "mp"))
from text_table import read_texts  # noqa: E402

LANGUAGES = ("English", "French", "German", "Spanish", "Italian")


def disc_image(source: Path) -> Path:
    """The disc image of SOURCE: the image itself, or a data folder's iso_data/rac3/disc.iso."""
    if source.is_dir():
        image = source / "iso_data" / "rac3" / "disc.iso"
        if not image.exists():
            raise SystemExit(f"{source}: no iso_data/rac3/disc.iso (an extractor data folder?)")
        return image
    if not source.is_file():
        raise SystemExit(f"{source}: no such disc image or data folder")
    return source


def shown(text: str | None) -> str:
    """TEXT for a terminal or a TSV cell: control bytes and tabs escaped, nothing for no text."""
    if text is None:
        return ""
    return "".join(c if " " <= c <= "~" or c >= "\xa0" else f"\\x{ord(c):02x}" for c in text)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("sources", type=Path, nargs="+", help="disc images or extractor data folders")
    ap.add_argument("--language", type=int, default=0, choices=range(len(LANGUAGES)),
                    help="0 English (default), 1 French, 2 German, 3 Spanish, 4 Italian")
    ap.add_argument("--ids", default="", help="comma-separated text numbers (0x... or decimal)")
    ap.add_argument("--find", default="", help="only texts matching this regular expression (any case)")
    a = ap.parse_args()

    tables = [read_texts(disc_image(s), a.language) for s in a.sources]
    numbers = sorted({n for t in tables for n in t})
    if a.ids:
        numbers = [int(n, 0) for n in a.ids.split(",") if n.strip()]
    if a.find:
        pattern = re.compile(a.find, re.IGNORECASE)
        numbers = [n for n in numbers if any(pattern.search(t.get(n) or "") for t in tables)]

    print("\t".join(["id", *(s.name for s in a.sources)]))
    for n in numbers:
        print("\t".join([f"{n:#06x}", *(shown(t.get(n)) for t in tables)]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
