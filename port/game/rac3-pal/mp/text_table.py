#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Up Your Arsenal's text table: what text_get (func_00381FF0) returns for a text number.

The front end loads one block of text per language at start (func_00381250 in rac3-decomp's
src/frontbin/381140.c; func_003B6280 reloads it when the language changes). The block comes from a
file the disc's table of contents names at +0x688 (its sector, relative to the sector at +0x64C)
and +0x68C (its length in sectors). The file opens with one (offset, size) pair per language,
each a WAD-compressed block (extractor/formats.py `wad`). A block opens with a word whose top bits
are the entry count times 16, then one 16-byte entry per text: the string's offset in the block,
the text number (its key), and two more words (a flag and a sound index the code reads at +0xC).
Strings end at a zero byte. text_get (func_00381F80) finds the entry whose key is the number.

This reads that table, to name the screens of the multiplayer menus (docs/port/MULTIPLAYER_LOBBY.md
section 9). Disc data is read, never kept.

    python3 port/game/rac3-pal/mp/text_table.py DISC.iso 0x10C7 [more numbers] [--language N]

Language 0 is the English of the PAL disc.
"""
from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(ROOT / "extractor"))
from formats import wad  # noqa: E402

SECTOR = 2048
TOC_SECTOR = 1001
TOC_BASE = 0x64C  # the sector the table's other sectors count from
TOC_TEXT_SECTOR = 0x688
TOC_TEXT_SECTORS = 0x68C
ENTRY_BYTES = 16
LANGUAGES = 6


def parse_table(block: bytes) -> dict[int, str]:
    """The text of each text number in a language block (Latin-1, button tokens kept as bytes)."""
    count = struct.unpack_from("<I", block, 0)[0] >> 4
    texts: dict[int, str] = {}
    for n in range(count):
        offset, key, _flag, _sound = struct.unpack_from("<IIII", block, n * ENTRY_BYTES)
        end = block.index(0, offset)
        texts.setdefault(key, block[offset:end].decode("latin-1"))
    return texts


def language_block(image: bytes, language: int) -> bytes:
    """The decompressed block of `language` in the text file `image`."""
    if not 0 <= language < LANGUAGES:
        raise ValueError("no such language")
    offset, size = struct.unpack_from("<II", image, language * 8)
    return wad(image[offset:offset + size])


def read_texts(disc: Path, language: int = 0) -> dict[int, str]:
    """The text table of one language of the disc image at `disc`."""
    with open(disc, "rb") as f:
        f.seek(TOC_SECTOR * SECTOR)
        toc = f.read(SECTOR * 4)
        base, = struct.unpack_from("<I", toc, TOC_BASE)
        sector, count = struct.unpack_from("<II", toc, TOC_TEXT_SECTOR)
        f.seek((base + sector) * SECTOR)
        image = f.read(count * SECTOR)
    return parse_table(language_block(image, language))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("disc", type=Path)
    parser.add_argument("numbers", nargs="*", help="text numbers (0x... or decimal); none for all")
    parser.add_argument("--language", type=int, default=0)
    args = parser.parse_args()
    texts = read_texts(args.disc, args.language)
    for number in [int(n, 0) for n in args.numbers] or sorted(texts):
        print(f"{number:#06x}\t{texts.get(number)!r}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
